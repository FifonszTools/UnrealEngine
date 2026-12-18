// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ReplicationEntityComponent.h"

#include "Algo/Transform.h"
#include "Algo/RemoveIf.h"

#include "Assets/AssetTypes.h"
#include "AsyncPreloadStallSimulatorInternal.h"

#include "Entity.h"
#include "EntityReplicationSupport.h"
#include "EntityReplicationUtil.h"

#include "Engine/NetDriver.h"
#include "Engine/World.h"

#include "ExecutionEngine.h"
#include "ExecutionManager.h"
#include "TransformEntityComponent.h"

#include "Iris/ReplicationSystem/NetObjectFactoryRegistry.h"
#include "Iris/ReplicationSystem/ObjectReplicationBridgeConfig.h"
#include "Iris/ReplicationSystem/ReplicationSystem.h"

#include "NetEntityFactory.h"

#include "Net/Iris/ReplicationSystem/EngineReplicationBridge.h"
#include "Net/Iris/ReplicationSystem/ReplicationSystemUtil.h"

#include "SceneGraph.replication_component.gen.h"
#include "SceneGraph.replication_component.gen.ipp"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ReplicationEntityComponent)

DEFINE_LOG_CATEGORY(LogNetEntity);

namespace UE::SceneGraphUtil::Private
{
	// Find to which parent the entity should be added to
	verse::entity* FindInitialParent(verse::entity* NewEntity)
	{
		// First ask the entity directly, in case it's a class that doesn't use the Outer as the parent
		verse::entity* Parent = NewEntity->GetParentNative();
		if (!Parent)
		{
			// If no parents were set yet see if the outer is an entity, then it should be the parent
			Parent = Cast<verse::entity>(NewEntity->GetOuter());
		}

		return Parent;
	}
}

static bool bEnableNetAsyncLoading = true;
static FAutoConsoleVariableRef CVarEnableNetAsyncLoading(
	TEXT("Entity.Net.EnableNetAsyncLoading"),
	bEnableNetAsyncLoading,
	TEXT("When true only add replicated entities to their parent after preloading all verse assets in the entity, its children and its subobjects. Will cause sync loads when false"),
	ECVF_Default);

namespace UE::Net::Private
{

// ----------------------------------------------------------------
//	FReplicatedDataRegistry
// ----------------------------------------------------------------

bool FReplicatedDataRegistry::AddOwnedSubObject(const UObject* Parent, UObject* SubObject, ELifetimeCondition NetCondition)
{
	const FObjectKey ParentKey = Parent;
	const FObjectKey SubObjectKey = SubObject;

	// Start by looking if the subobject is already owned by somebody else
	if (FObjectKey* PreviousParentKey = SubObjectToParentMap.Find(SubObjectKey))
	{
		ensureMsgf((*PreviousParentKey) == ParentKey, TEXT("SubObject: %s cannot be added to parent: %s because it is already registered with parent: %s"), *GetNameSafe(SubObject), *GetNameSafe(Parent), *GetNameSafe(PreviousParentKey->ResolveObjectPtr()));
		
		// A subobject can only be added once
		return false;
	}

	// Store the child->parent relationship
	SubObjectToParentMap.Add(SubObjectKey, ParentKey);

	// Find the subobject list of the parent
	const int32 ParentListIndex = ChildrenLists.IndexOfByKey(ParentKey);
	
	// If this parent is adding it's first child
	if (ParentListIndex == INDEX_NONE)
	{
		FSubObjectsOfParent NewList
		{
			.ParentKey = ParentKey,
		};

		NewList.Children.Emplace(FSubObjectEntry
		{
			.SubObject = SubObject,
			.NetCondition = (uint8)NetCondition,
		});

		ChildrenLists.Emplace(MoveTemp(NewList));
	}
	// If the parent already had a subobject list
	else
	{
		FSubObjectsOfParent& List = ChildrenLists[ParentListIndex];
		
		// Add the subobject to the owner's list
		List.Children.Emplace(FSubObjectEntry
		{
			.SubObject = SubObject,
			.NetCondition = (uint8)NetCondition,
		});
	}

	return true;
}

bool FReplicatedDataRegistry::RemoveOwnedSubObject(const UObject* SubObject)
{
	const FObjectKey SubObjectKey = SubObject;

	// Make sure all the subobjects owned by this subobject have been popped
	ensureMsgf(ChildrenLists.IndexOfByKey(SubObjectKey) == INDEX_NONE, TEXT("SubObject %s still has a list of subobjects he owns. Something is wrong"), *GetNameSafe(SubObject));

	FObjectKey ParentKey;
	if (SubObjectToParentMap.RemoveAndCopyValue(SubObjectKey, ParentKey))
	{
		// Remove the subobject from his parent's list
		FSubObjectsOfParent* SubObjectList = ChildrenLists.FindByKey(ParentKey);
		if (ensure(SubObjectList))
		{
			const int32 ListIndex = SubObjectList->Children.IndexOfByKey(SubObject);
			if (ListIndex != INDEX_NONE)
			{
				SubObjectList->Children.RemoveAt(ListIndex);
			}
		}

		return true;
	}

	return false;
}


void FReplicatedDataRegistry::RemoveSubObjectFromParent(const UObject* SubObject)
{
	const FObjectKey SubObjectKey = SubObject;

	const FObjectKey* ParentKeyPtr = SubObjectToParentMap.Find(SubObjectKey);
	if (ParentKeyPtr)
	{
		const FObjectKey ParentKey = *ParentKeyPtr;

		// Remove the subobject from his parent's list
		FSubObjectsOfParent* SubObjectList = ChildrenLists.FindByKey(ParentKey);
		if (ensure(SubObjectList))
		{
			const int32 ListIndex = SubObjectList->Children.IndexOfByKey(SubObject);
			if (ensure(ListIndex != INDEX_NONE))
			{
				SubObjectList->Children.RemoveAt(ListIndex);
			}
		}
	}
}

ELifetimeCondition FReplicatedDataRegistry::GetSubObjectNetCondition(const UObject* SubObject) const
{
	const FObjectKey* ParentKey = SubObjectToParentMap.Find(FObjectKey(SubObject));

	if (!ParentKey)
	{
		return COND_Max;
	}

	const FSubObjectsOfParent* SubObjectList = ChildrenLists.FindByKey(*ParentKey);
	if (!SubObjectList)
	{
		return COND_Max;
	}

	const FSubObjectEntry* SubObjectEntry = SubObjectList->Children.FindByKey(SubObject);
	if (!SubObjectEntry)
	{
		return COND_Max;
	}

	return SubObjectEntry->GetNetCondition();
}

bool FReplicatedDataRegistry::SetSubObjectNetCondition(const UObject* SubObject, ELifetimeCondition NetCondition)
{
	const FObjectKey* ParentKey = SubObjectToParentMap.Find(FObjectKey(SubObject));

	if (!ParentKey)
	{
		ensureMsgf(false, TEXT("Cannot set the net condition of SubObject: %s to %s because it was never registered with a parent"), *GetNameSafe(SubObject), *UEnum::GetValueAsString(NetCondition));
		return false;
	}

	FSubObjectsOfParent* SubObjectList = ChildrenLists.FindByKey(*ParentKey);
	if (!SubObjectList)
	{
		ensureMsgf(false, TEXT("Cannot set the net condition of SubObject: %s to %s because its parent: %s has no subobject list"), *GetNameSafe(SubObject), *UEnum::GetValueAsString(NetCondition), *GetNameSafe(ParentKey->ResolveObjectPtr()));
		return false;
	}

	FSubObjectEntry* SubObjectEntry = SubObjectList->Children.FindByKey(SubObject);
	if (!SubObjectEntry)
	{
		ensureMsgf(false, TEXT("Cannot set the net condition of SubObject: %s to %s because it is missing from the subobject list of its parent: %s"), *GetNameSafe(SubObject), *UEnum::GetValueAsString(NetCondition), *GetNameSafe(ParentKey->ResolveObjectPtr()));
		return false;
	}

	const bool bIsChanged = SubObjectEntry->GetNetCondition() != NetCondition;
	SubObjectEntry->SetNetCondition(NetCondition);
	return bIsChanged;
}

} // end namespace UE::Net::Private


namespace verse 
{

// ----------------------------------------------------------------
// replication_component
// ----------------------------------------------------------------
REPLICATION_COMPONENT_IMPL()

void replication_component::OnInitializedInternal()
{
	Super::OnInitializedInternal();
}

void replication_component::OnAddedToSceneInternal()
{
	Super::OnAddedToSceneInternal();

	// Exclude CDO/archetype owners from this path in case it's directly added to a scene (e.g. Prefab editor).
	if (IsTemplate())
	{
		return;
	}

	bAreAllParentsReplicating = true;

	// Check if our immediate parent is replicating.  Since we are AddedToScene we can assume our Parent was previously AddedToScene and cached it's parent's status.
	if (verse::entity* Parent = Entity->GetParentNative())
	{
		// Create a replication component here as it forces component-less entities to be activated for replication later.
		verse::replication_component* ParentRepComponent = UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(Parent);
		bAreAllParentsReplicating = ParentRepComponent->IsReplicationEnabled();

		// If we were previously stored in our parent's stable cache
		if (bIsDetachedStableEntity)
		{
			// Remove the entity from the cache now that we have a parent again
			ParentRepComponent->RemoveStoredStableChildEntity(Entity);
			bIsDetachedStableEntity = false;
		}
	}

	if (!IsReplicationEnabled())
	{
		//TODO: We could clear the ReplicatedDataRegistry to save memory since non-replicated entities don't use it.
		return;
	}

	// Listen to every transform change since we need to be dirty when our global transform moves
	// TODO: Move this to PreBeginSimulation
	RegisterTransformConnector();
}

void replication_component::OnRemovingFromSceneInternal()
{
	Super::OnRemovingFromSceneInternal();

	// Force this true since we no longer have any parent
	bAreAllParentsReplicating = true;

	UnregisterTransformConnector();
}

void replication_component::PreBeginSimulation()
{
	ensure(bIsAddedToIris == false);
	if (IsReplicationEnabled())
	{
		StartReplication();
	}
}

void replication_component::PostEndSimulation()
{
	if (IsReplicationEnabled())
	{
		StopReplication();
	}
	ensure(bIsAddedToIris == false);
}

void replication_component::StartReplicationPostBeginSim()
{
	if (IsSimulating() && IsReplicationEnabled() && !bIsAddedToIris)
	{
		// Make sure all components are registered
		TArray<TNonNullPtr<component>> Components;
		Entity->GetComponents(Components);
		for (TNonNullPtr<component> Component : Components)
		{
			if (Component->IsSupportedForNetworking() && !ReplicatedDataRegistry.IsRegistered(Component))
			{
				AddReplicatedComponent(Component);
			}
		}

		StartReplication();
	}
}

void replication_component::StopReplicationDuringSim()
{
	if (IsSimulating() && IsReplicationEnabled() && bIsAddedToIris)
	{
		StopReplication();
	}

}

void replication_component::StartReplication()
{
	ensureMsgf(IsReplicationEnabled(), TEXT("StartReplication called on entity %s while their replication_component is disabled"), *GetNameSafe(Entity));

	if (!bIsAddedToIris)
	{
		bIsAddedToIris = UE::Net::EntityReplicationUtil::StartReplicatingEntity(Entity, this);
	}
}

void replication_component::StopReplication()
{
	//TODO: Add support for other EndPlay Reason's ?
	UE::Net::EntityReplicationUtil::StopReplicatingEntity(Entity, this, UE::Net::EStopReplicatingReason::Destroyed);

	bIsAddedToIris = false;
}

void replication_component::StoreEntityInParent()
{
	ensureMsgf(IsReplicationEnabled(), TEXT("%hs for %s should only be called for replicatable entities"), __FUNCTION__, *GetNameSafe(Entity));

	ensureMsgf(Entity->IsNameStableForNetworking(), TEXT("%hs for %s should only be called on stable entities"), __FUNCTION__, *GetNameSafe(Entity));

	if (!Entity->IsRootEntity())
	{
		if (verse::entity* Parent = Entity->GetParentNative())
		{
			replication_component* ParentRepComp = Parent->GetComponentByType<replication_component>();
			if (ensureMsgf(ParentRepComp, TEXT("%hs for %s. Could not find a replication component in parent: %s."), __FUNCTION__, *GetNameSafe(Entity), *GetNameSafe(Parent)))
			{
				ParentRepComp->StoreStableChildEntity(Entity);
				bIsDetachedStableEntity = true;
			}
		}
	}
}

void replication_component::StoreStableChildEntity(verse::entity* ChildEntity)
{
	StableChildEntitiesCache.Add(ChildEntity);
}

void replication_component::RemoveStoredStableChildEntity(verse::entity* ChildEntity)
{
	StableChildEntitiesCache.RemoveSwap(ChildEntity);
}

void replication_component::OnEntityPostNetInit()
{
	using namespace UE::SceneGraphUtil::Private;

	// Remove components that should no longer be in the entity.
	{
		TArray<TNotNull<component*>> ComponentsToRemove;
		ComponentsToRemove.Reserve(StableComponentClassesRemoved.Num());

		for (UClass* ComponentClassToRemove : StableComponentClassesRemoved)
		{
			if (ComponentClassToRemove)
			{
				if (component* Component = Entity->GetComponentByType(TSubclassOf<verse::component>(ComponentClassToRemove)))
				{
					UE_LOGF(LogNetEntity, Verbose, "%s removing component: %ls of class: %ls from entity: %ls", __FUNCTION__, *GetNameSafe(Component), *GetNameSafe(ComponentClassToRemove), *GetNameSafe(Entity));
					
					ComponentsToRemove.Emplace(TNotNull<component*>(Component));
				}
			}
		}

		if (!ComponentsToRemove.IsEmpty())
		{
			Entity->RemoveComponentsNative(ComponentsToRemove);
		}

		// Empty the array filled by the CreationInfo to save client memory, it won't be needed anymore
		StableComponentClassesRemoved.Empty();
	}

	// Next look if any preloading is necessary before initializing the entity
	bool bIsPreloading = false;

	// TODO: We need to rethink the entire preloading strategy if roots are user configurable and may contain assets themselves.
	if (!Entity->IsRootEntity())
	{
		bIsPreloading = PreloadAllAssets();
	}

	// If no preloading necessary, immediately add the entity to the scene
	if (!bIsPreloading)
	{
		entity* ParentEntity = FindInitialParent(Entity);
		if (ParentEntity)
		{
			// If this happens to be called twice with the same entity, they will not be duplicated (The preloading callback and then this)
			ParentEntity->AddEntitiesNative({Entity});
		}
		else
		{
			ensureMsgf(Entity->IsRootEntity(), TEXT("Only root entities can be parentless. Entity: %s with Outer: %s is not setup correctly."), *GetNameSafe(Entity), *GetNameSafe(Entity->GetOuter()));
		}
	}
	
	bIsEntityNetInit = true;
}

void replication_component::OnEntityDetached()
{
	bIsEntityNetInit = false;
}

bool replication_component::PreloadAllAssets()
{
	if (!bEnableNetAsyncLoading)
	{
		return false;
	}

	// Assume that a RootEntity does not have assets to preload.
	// We want to let the child entities do their own preloading instead
	if (Entity->IsRootEntity())
	{
		ensureMsgf(false, TEXT("Preloading not expected on root entity: %s"), *GetNameSafe(Entity));
		return false;
	}

	if (bRunningAsyncLoadRequests)
	{
		ensureMsgf(false, TEXT("Entity %s was asked to replication_component::PreloadAllAssets, but it already has assets preloading!"), *GetNameSafe(Entity));
		return false;
	}

	int32 EntityIndex = 0;
	TArray<entity*> Entities{ Entity };

	while (Entities.IsValidIndex(EntityIndex))
	{
		entity* CurrentEntity = Entities[EntityIndex++];
		FForEachEntityHelper::ForEachEntity(CurrentEntity, [&Entities, CurrentEntity](entity* OwnedEntity)
		{
			Entities.Add(OwnedEntity);
			FEntityNetworkAccess::SetParent(OwnedEntity, CurrentEntity);
			return true;
		});
	}

	TWeakObjectPtr<entity> WeakEntity = Entity;
	const Assets::FPreloadAssetsAsyncDelegate EntityFinishedLoadingCallback = Assets::FPreloadAssetsAsyncDelegate::CreateWeakLambda(this, [this, WeakEntity](const EAsyncLoadingResult::Type InResult)
	{
		bRunningAsyncLoadRequests = false;

		if (WeakEntity.IsValid() == false)
		{
			return;
		}

		entity* LoadedEntity = WeakEntity.Get();

		UE_CLOGF(InResult != EAsyncLoadingResult::Succeeded, LogNetEntity, Warning, "replication_component::PreloadAllAssets failed preloading assets for entity: %ls.", *GetNameSafe(LoadedEntity));

		replication_component* RepComp = LoadedEntity->GetComponentByType<replication_component>();
		if (!RepComp)
		{
			UE_LOGF(LogNetEntity, Warning, "replication_component::PreloadAllAssets failed. Entity: %ls is missing its replication_component", *GetNameSafe(LoadedEntity));
			return;
		}

		if (!RepComp->bIsEntityNetInit)
		{
			// The entity is no longer replicated, we cannot add it to it's parent
			return;
		}

		// We know root entities won't get here, so the LoadedEntity must have a parent
		entity* ParentAsOuter = UE::SceneGraphUtil::Private::FindInitialParent(LoadedEntity);
		if (ensureMsgf(ParentAsOuter, TEXT("Only root entities can be parentless. Entity: %s with Outer: %s is not setup correctly."), *GetNameSafe(LoadedEntity), *GetNameSafe(LoadedEntity->GetOuter())))
		{
			// If this happens to be called twice with the same entity, they will not be duplicated
			ParentAsOuter->AddEntitiesNative({ LoadedEntity });
		}
	});

#if WITH_REPLICATION_COMPONENT_ASYNC_STALL_DEBUG
	if (UE::SceneGraphUtil::Private::ShouldStallPreload(Entity.Get()))
	{
		UE::SceneGraphUtil::Private::RunStalledPreload(Entity.Get(), {}, EntityFinishedLoadingCallback, [this](const verse::Assets::FPreloadAssetsAsyncDelegate& HeldCallback)
		{
			return UE::SceneGraphAPI::PreloadEntityNative(Entity.Get(), HeldCallback);
		});

		bRunningAsyncLoadRequests = true;
		UE_LOGF(LogNetEntity, Verbose, "replication_component::PreloadAllAssets entity: %ls preload completion is held by FAsyncPreloadStallSimulator", *GetNameSafe(Entity));
		return true;
	}
#endif // WITH_REPLICATION_COMPONENT_ASYNC_STALL_DEBUG

	bRunningAsyncLoadRequests = UE::SceneGraphAPI::PreloadEntityNative(Entity.Get(), EntityFinishedLoadingCallback);
	UE_LOGF(LogNetEntity, Verbose, "replication_component::PreloadAllAssets entity: %ls %ls preload assets", *GetNameSafe(Entity), bRunningAsyncLoadRequests ? TEXT("is") : TEXT("is not"));

	return bRunningAsyncLoadRequests;
}

void replication_component::OnDynamicComponentNetInit(verse::component* Component)
{
	if (!bIsEntityNetInit)
	{
		// Wait for the entire entity to be initialized and do a single streaming request with this new component already added
		RegisterComponentToEntity(Component);
		return;
	}

	const bool bPreloading = PreloadComponentsAssets({Component});

	// If no preloading needed, add the component to the entity immediately
	if (!bPreloading)
	{
		UE_LOGF(LogNetEntity, Verbose, "%s : %ls (0x%p) is now net-initialized", __FUNCTION__, *GetNameSafe(Component), Component);
		RegisterComponentToEntity(Component);
	}
	else
	{
		UE_LOGF(LogNetEntity, Verbose, "%s : %ls (0x%p) is preloading and queued before added to it's entity: %ls.", __FUNCTION__, *GetNameSafe(Component), Component, *GetNameSafe(Entity));
	}
}

void replication_component::OnComponentsNetInit(TArrayView<const TNotNull<component*>> NewComponents)
{
	if (!bIsEntityNetInit)
	{
		// Add the components immediately as the preload request will be handled by OnEntityPostNetInit
		RegisterComponentsToEntity(NewComponents);
		return;
	}

	const bool bIsPreloading = PreloadComponentsAssets(NewComponents);

	if (bIsPreloading)
	{
		return;
	}

	RegisterComponentsToEntity(NewComponents);
}

bool replication_component::RegisterComponentToEntity(verse::component* Component)
{
	//TODO: Deprecated function should be deleted along with Entity.Net.AddComponentsInBatch
	const bool bWasAdded = Entity->AddComponentsNative({ Component });

	// The component MUST be added or it will receive replicated data while eternally inactive.
	if (UNLIKELY(!bWasAdded))
	{
		UE_LOGF(LogNetEntity, Warning, "%s failed to add component: %ls '(0x%p)' to entity: %ls '(0x%p)' in state: %ls", __FUNCTION__, *GetNameSafe(Component), Component, *GetNameSafe(Entity), Entity.Get().Get(), *UEnum::GetValueAsString(Entity->GetLifetimeState()));
	}

	return bWasAdded;
}

bool replication_component::RegisterComponentsToEntity(TArrayView<const TNotNull<component*>> Components)
{
	const bool bWasAdded = Entity->AddComponentsNative(Components);

	// The components MUST be added here or they will never be part of the entity.
	if (UNLIKELY(!bWasAdded))
	{
		UE_LOGF(LogNetEntity, Error, "%s failed to add (%d) components to entity: %ls '(0x%p)' in state: %ls", __FUNCTION__, Components.Num(), *GetNameSafe(Entity), Entity.Get().Get(), *UEnum::GetValueAsString(Entity->GetLifetimeState()));

		ensureMsgf(false, TEXT("Could not add components to entity: %s. The replicated components will be stuck in limbo"), *GetNameSafe(Entity));
	}

	return bWasAdded;
}

bool replication_component::PreloadComponentsAssets(TArrayView<const TNotNull<component*>> Components)
 {
	if (!bEnableNetAsyncLoading)
	{
		return false;
	}

	TWeakObjectPtr<entity> WeakEntity = Entity;
	
	TArray<TWeakObjectPtr<component>> WeakComponents;
	WeakComponents.Reserve(Components.Num());
	WeakComponents = Components;

	verse::Assets::FPreloadAssetsAsyncDelegate FinishedLoadingCallback = verse::Assets::FPreloadAssetsAsyncDelegate::CreateLambda([WeakEntity, WeakComponents](const EAsyncLoadingResult::Type InResult)
	{
		// Make sure the entity is still valid by the time we received this callback
		if (!WeakEntity.IsValid())
		{
			return;
		}

		UE_CLOGF(InResult != EAsyncLoadingResult::Succeeded, LogNetEntity, Warning, "replication_component::PreloadComponentsAssets failed preloading assets for entity: %ls.", *WeakEntity->GetName());

		// Convert the valid components back into TNotNull
		TArray<const TNotNull<component*>> LoadedComponents;
		LoadedComponents.Reserve(WeakComponents.Num());

		for(const TWeakObjectPtr<component>& WeakComponent : WeakComponents)
		{
			if (component* ValidComponent = WeakComponent.Get())
			{
				// Only add the component if it is still replicated when the preloading finished
				if (FComponentNetworkAccess::IsNetRelevant(ValidComponent))
				{
					LoadedComponents.Emplace(ValidComponent);
				}
			}
		}

		UE_CLOGF(LoadedComponents.Num() != WeakComponents.Num(), LogNetEntity, Warning, "replication_component::PreloadComponentsAssets had invalid components when entity %ls received the loading callback", *WeakEntity->GetName());

		if (LoadedComponents.Num())
		{
			if (replication_component* RepComp = WeakEntity->GetComponentByType<replication_component>())
			{
				RepComp->RegisterComponentsToEntity(LoadedComponents);
			}
		}
	});

	TArray<TObjectPtr<UVerseAssetPtr>> AssetsToPreload;
	for (component* Component : Components)
	{
		verse::Assets::CollectReferencedAssets(Component, AssetsToPreload);
	}

#if WITH_REPLICATION_COMPONENT_ASYNC_STALL_DEBUG
	if (UE::SceneGraphUtil::Private::ShouldStallPreload(Entity.Get(), Components))
	{
		UE::SceneGraphUtil::Private::RunStalledPreload(Entity.Get(), Components, FinishedLoadingCallback, [&AssetsToPreload](const verse::Assets::FPreloadAssetsAsyncDelegate& HeldCallback)
		{
			return !AssetsToPreload.IsEmpty() && verse::Assets::PreloadAssets(AssetsToPreload, HeldCallback);
		});

		UE_LOGF(LogNetEntity, Verbose, "replication_component::PreloadComponentsAssets entity: %ls preload completion is held by FAsyncPreloadStallSimulator", *GetNameSafe(Entity));
		return true;
	}
#endif // WITH_REPLICATION_COMPONENT_ASYNC_STALL_DEBUG

	if (AssetsToPreload.IsEmpty())
	{
		// We have no preloading to do, tell the caller by returning false
		return false;
	}


	return verse::Assets::PreloadAssets(AssetsToPreload, FinishedLoadingCallback);
}

bool replication_component::AddOwnedSubObject(const UObject* Parent, UObject* SubObject, ELifetimeCondition NetCondition)
{
	// TODO: We could save memory by not storing subobjects when IsReplicationEnabled() is false

	const bool bWasAdded = ReplicatedDataRegistry.AddOwnedSubObject(Parent, SubObject, NetCondition);

	// If the entity is already replicating, we need to add the subobject to Iris immediately
	if (bWasAdded && bIsAddedToIris)
	{
		UE::Net::EntityReplicationUtil::StartReplicatingSubObject(Entity, this, Parent, SubObject, NetCondition);
	}

	return bWasAdded;
}

void replication_component::RemoveOwnedSubObject(UObject* SubObject)
{
	ensureMsgf(SubObject->IsA<verse::component>() == false, TEXT("Components can only be removed via StopReplicatingComponent"));

	TArray<UObject*> SubObjectsToStop;
	DestroySubObjectTreeOf(SubObject, SubObjectsToStop);

	if (bIsAddedToIris && IsReplicationEnabled())
	{
		UE::Net::EntityReplicationUtil::StopReplicatingSubObjects(Entity, this, SubObjectsToStop);
	}
}

void replication_component::AddReplicatedComponent(component* Component)
{
	// Let's not handle this component if it is not meant to be replicated.
	if (!Component->IsSupportedForNetworking())
	{
		return;
	}

	const bool bIsOnServer = UE::Net::EntityReplicationUtil::IsServerWorld(Entity);

	UE_LOGF(LogNetEntity, Verbose, "%s: [%s] '%ls(0x%p)' in '%ls(0x%p)'", __FUNCTION__, bIsOnServer?"Server":"Client", *GetNameSafe(Component), Component, *GetNameSafe(Entity), Entity.Get().Get());

	const ELifetimeCondition NetCondition = Component->GetReplicationCondition();

	ReplicatedDataRegistry.AddOwnedSubObject(Entity, Component, NetCondition);

	// On the server when any component gets added, make sure the class type is no longer in the remove list
	if (bIsOnServer)
	{
		StableComponentClassesRemoved.RemoveSwap(Component->GetClass(), EAllowShrinking::No);
	}
	// On the client, stop referencing any stable component when they get added back
	else if (Component->IsNameStableForNetworking())
	{
		StableComponentsRemovedCache.RemoveSwap(Component);
	}

	if (NetCondition == COND_Never)
	{
		// If this component is not replicated, we have nothing else to do here
		return;
	}

	if (transform_component* TransformComponent = Cast<transform_component>(Component))
	{
		if(!CachedTransformComponent)
		{
			CachedTransformComponent = TransformComponent;

			RegisterTransformConnector();

			//TODO UE-243472: Detect if the transform was added or removed at runtime and change the replicated object filter + needs world loc update.
		}
	}
}

void replication_component::StartReplicatingComponent(component* Component)
{
	// Let's not handle this component if it is not meant to be replicated.
	if (!Component->IsSupportedForNetworking())
	{
		return;
	}

	// On clients replicated objects are only registered directly by Iris
	if (!UE::Net::EntityReplicationUtil::IsServerWorld(Entity))
	{
		return;
	}

	UE_LOGF(LogNetEntity, Verbose, "%s: '%ls(0x%p)' in '%ls(0x%p)'", __FUNCTION__, *GetNameSafe(Component),Component, *GetNameSafe(Entity), Entity.Get().Get());

	const ELifetimeCondition NetCondition = Component->GetReplicationCondition();

	const bool bWasRegistered = ReplicatedDataRegistry.IsRegistered(Component);
	if (!bWasRegistered)
	{
		// A component might not be registered if it was initialized when the world did not have a NetDriver yet
		AddReplicatedComponent(Component);
	}
	else
	{
		// Update the netcondition in case it changed between Initialize and BeginSimulation
		ReplicatedDataRegistry.SetSubObjectNetCondition(Component, NetCondition);
	}

	if (ensure(Entity->IsSimulating()) && IsReplicationEnabled())
	{
		const bool bIsAlreadyInIris = bWasRegistered && FEntityNetworkAccess::IsInsideBeginSimulation(Entity);
		if (!bIsAlreadyInIris)
		{
			UE::Net::EntityReplicationUtil::StartReplicatingSubObject(Entity, this, Entity, Component, NetCondition);
		}
	}
}

void replication_component::StopReplicatingComponent(component* Component)
{
	// Let's not handle this component if it is not meant to be replicated.
	if (!Component->IsSupportedForNetworking())
	{
		return;
	}

	// On clients replicated objects are currently only un-registered directly by Iris
	if (!UE::Net::EntityReplicationUtil::IsServerWorld(Entity))
	{
		return;
	}

	UE_LOGF(LogNetEntity, Verbose, "%s: '%ls(0x%p)' in '%ls(0x%p)'", __FUNCTION__, *GetNameSafe(Component),Component, *GetNameSafe(Entity), Entity.Get().Get());

	if (ensure(Entity->IsSimulating()) && IsReplicationEnabled())
	{
		// Tell Iris to stop replicating this component and all it's subobjects immediately.
		UE::Net::EntityReplicationUtil::StopReplicatingSubObject(Entity, this, Component);
	}

	PopReplicatedComponent(Component);
}

void replication_component::UnregisterReplicatedComponent(component* Component)
{
	UE_LOGF(LogNetEntity, Verbose, "%s: '%ls(0x%p)' owned by '%ls(0x%p)'", __FUNCTION__, *GetNameSafe(Component), Component, *GetNameSafe(Entity), Entity.Get().Get());

	// Remove from the registry the component and all child subobjects owned by it.
	TArray<UObject*> SubObjectsToStop;
	DestroySubObjectTreeOf(Component, SubObjectsToStop);

	// Stable components need special treatment
	if (Component->IsNameStableForNetworking())
	{
		if (UE::Net::EntityReplicationUtil::IsServerWorld(Entity))
		{
			// On the server, store their class so we can replicate the removed list when a client discovers the object.
			// COND_Never components are not replicated so clients keep managing them locally.
			if (Component->GetReplicationCondition() != COND_Never)
			{
				StableComponentClassesRemoved.AddUnique(Component->GetClass());
			}
		}
		else
		{
			// On the client, cache every removed stable components so they don't get GC'd until we get a confirmation the server did destroy them.
			StableComponentsRemovedCache.AddUnique(Component);
		}
	}
		
	if (transform_component* TransformComponent = Cast<transform_component>(Component))
	{
		if(CachedTransformComponent == TransformComponent)
		{
			UnregisterTransformConnector();

			//TODO UE-243472: Switch filter to always relevant and remove NeedsWorldLocUpdate for entity if the entity is still simulating

			CachedTransformComponent = nullptr;
		}
	}
}

void replication_component::DestroySubObjectTreeOf(UObject* Parent, TArray<UObject*>& OutSubObjectsRemoved)
{
	const FObjectKey ParentKey = Parent;

	// Add the parent first
	OutSubObjectsRemoved.Emplace(Parent);
	
	// Grab the list of subobjects the parent owned
	TArray<int32> ChildrenListIndexes;
	BuildSubObjectTreeRecursive(ParentKey, OutSubObjectsRemoved, ChildrenListIndexes);

	// Remove the parent from it's parent list
	ReplicatedDataRegistry.RemoveSubObjectFromParent(Parent);	
	
	// Destroy the obsolete children lists
	{
		// Sort in inverse order so we delete from back to front
		ChildrenListIndexes.Sort([](int32 lhs, int32 rhs) { return rhs < lhs; });

		for (int32 IndexToDelete : ChildrenListIndexes)
		{
			ReplicatedDataRegistry.ChildrenLists.RemoveAt(IndexToDelete, 1, EAllowShrinking::No);
		}
		ReplicatedDataRegistry.ChildrenLists.Shrink();
	}

	// Destroy the obsolete child -> parent mappings
	for (UObject* StoppedSubObject : OutSubObjectsRemoved)
	{
		ReplicatedDataRegistry.SubObjectToParentMap.Remove(FObjectKey(StoppedSubObject));
	}
}

void replication_component::BuildSubObjectTreeRecursive(FObjectKey ParentKey, TArray<UObject*>& OutSubObjects, TArray<int32>& OutChildrenListIndexes) const
{
	using namespace UE::Net::Private;

	// Look if the parent has any children
	const int32 Index = ReplicatedDataRegistry.ChildrenLists.IndexOfByKey(ParentKey);
	if (Index != INDEX_NONE)
	{
		// Store the index for removal later
		OutChildrenListIndexes.Emplace(Index);

		const FSubObjectsOfParent& ChildrenList = ReplicatedDataRegistry.ChildrenLists[Index];
		OutSubObjects.Reserve(OutSubObjects.Num() + ChildrenList.Children.Num());

		for (const FSubObjectEntry& ChildEntry : ChildrenList.Children)
		{
			OutSubObjects.Emplace(ChildEntry.SubObject);
			BuildSubObjectTreeRecursive(FObjectKey(ChildEntry.SubObject), OutSubObjects, OutChildrenListIndexes);
		}
	}
}

bool replication_component::IsSupportedForNetworking() const
{
	// This component is only a utility to handle the state of replication locally but does not need replication itself.
	return false;
}

void replication_component::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);

	replication_component* ReplicationComponent = (replication_component*)InThis;
	check(ReplicationComponent);

	Collector.AddReferencedObject(ReplicationComponent->CachedTransformComponent, ReplicationComponent);

	const UScriptStruct* StructType = UE::Net::Private::FReplicatedDataRegistry::StaticStruct();
	TWeakObjectPtr<const UScriptStruct> StructTypePtr{StructType};
	Collector.AddReferencedObjects(StructTypePtr, &ReplicationComponent->ReplicatedDataRegistry, ReplicationComponent);

	Collector.AddReferencedObjects(ReplicationComponent->StableComponentClassesRemoved, ReplicationComponent);
	Collector.AddReferencedObjects(ReplicationComponent->StableComponentsRemovedCache, ReplicationComponent);
	Collector.AddReferencedObjects(ReplicationComponent->StableChildEntitiesCache, ReplicationComponent);
}

void replication_component::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	Super::GetResourceSizeEx(CumulativeResourceSize);
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(StableComponentClassesRemoved.GetAllocatedSize() +
		StableComponentsRemovedCache.GetAllocatedSize() + 
		StableChildEntitiesCache.GetAllocatedSize() +
		ReplicatedDataRegistry.ChildrenLists.GetAllocatedSize() +
		ReplicatedDataRegistry.SubObjectToParentMap.GetAllocatedSize());
}

void replication_component::SetReplicationEnabled(bool InEnable)
{
	if (ensureMsgf(!IsInScene().IsSet(), TEXT("%s: Replication cannot be enabled or disabled once the component was added to the scene"), *GetNameSafe(GetEntity())))
	{
		EnableReplication.Init(InEnable, this);
	}
}

void replication_component::SetAlwaysRelevant(bool InAlwaysRelevant)
{
	if (ensureMsgf(!bIsAddedToIris, TEXT("%s: SetAlwaysRelevant cannot be modified once the entity is replicating"), *GetNameSafe(GetEntity())))
	{
		AlwaysRelevant.Init(InAlwaysRelevant, this);
	}
}

void replication_component::SetSubtreeAlwaysRelevant(bool bInSubtreeAlwaysRelevant)
{
	if (ensureMsgf(!bIsAddedToIris, TEXT("%s: SetSubtreeAlwaysRelevant cannot be modified once the entity is replicating"), *GetNameSafe(GetEntity())))
	{
		bSubtreeAlwaysRelevant = bInSubtreeAlwaysRelevant;
	}
}

void replication_component::RegisterTransformConnector()
{
	if (CachedTransformComponent && !OnTransformChangedConnector.IsConnected())
	{
		if (UE::Net::EntityReplicationUtil::IsServerWorld(Entity))
		{
			// Marks the entity net-dirty right after the TransformComputation graph, so its world location replicates
			FUpdateDependencies Deps;
			Deps.SignaledBy.Add(CachedTransformComponent->GetTransformChangedConnector());
			OnTransformChangedConnector = UWorldExecutionSubsystem::GetPrePhysicsTransformUpdatedOrGlobal(GetExecutionSubsystem()).RegisterObject(this, &replication_component::OnTransformChanged, Deps);
		}
		else
		{
			// A client does not replicate the entity out, so the mark would do nothing there and the node is not registered.
			// Still register the transform's changed connector: the transform graph is built with or without it, and consumers that register later need it.
			CachedTransformComponent->GetTransformChangedConnector();
		}
	}
}

void replication_component::UnregisterTransformConnector()
{
	if (OnTransformChangedConnector.IsConnected())
	{
		FExecutionManager::Get().Unregister(OnTransformChangedConnector);
	}
}

void replication_component::OnTransformChanged(float DeltaTime)
{
	using namespace UE::Net;

	// Set the entity dirty to make sure it updates it's world location even if the local transform was not modified.
	if (UReplicationSystem* RepSystem = FReplicationSystemUtil::GetReplicationSystem(Entity->GetWorld()))
	{
		if (UObjectReplicationBridge* Bridge = RepSystem->GetReplicationBridge())
		{
			const FNetRefHandle NetRefHandle = Bridge->GetReplicatedRefHandle(FReplicationSystemUtil::GetNetHandle(Entity));
			if (NetRefHandle.IsValid())
			{
				RepSystem->MarkDirty(NetRefHandle);
			}
		}
	}
}

bool replication_component::IsAlwaysRelevant() const
{
	// Replicate to all from anywhere when true
	if (AlwaysRelevant.Get() || !HasLocation())
	{
		return true;
	}

	for (const entity* Ancestor = GetEntity(); Ancestor != nullptr; Ancestor = Ancestor->GetParentNative())
	{
		const replication_component* AncestorReplicationComponent = Ancestor->GetComponentByType<replication_component>();
		if (AncestorReplicationComponent && AncestorReplicationComponent->bSubtreeAlwaysRelevant)
		{
			return true;
		}
	}

	return false;
}

bool replication_component::HasLocation() const
{
	return Entity->HasComponentOfType<transform_component>();
}

ULevel* replication_component::GetLevel() const
{
	return Entity->GetLevel();
}

void replication_component::SetNetCullDistance(Eaccessor Accessor, const double NewValue)
{
	SetNetCullDistance(NewValue);
}

void replication_component::SetNetCullDistance(double NewValue)
{
	using namespace UE::Net;

	if (!FMath::IsNearlyEqual(NewValue, NetCullDistanceInternal.Get()))
	{
		NetCullDistanceInternal.Set(NewValue, this);

		// Always relevant entities don't have a cull distance property so no need to update them immediately.
		if (IsAlwaysRelevant())
		{
			return;
		}

		EntityReplicationUtil::SetObjectNeedsWorldLocationUpdate(Entity, true);
	}
}

void replication_component::SetNetCullDistanceOverride(double NetCullOverride)
{
	using namespace UE::Net;

	// Always relevant entities don't have a cull distance and ignore override requests
	if (IsAlwaysRelevant())
	{
		return;
	}

	// If the entity is replicated, force a netupdate so we can take into account it's new relevancy immediately.
	if (UReplicationSystem* RepSystem = FReplicationSystemUtil::GetReplicationSystem(Entity->GetWorld()))
	{
		if (UObjectReplicationBridge* Bridge = RepSystem->GetReplicationBridge())
		{
			const FNetRefHandle EntityNetHandle = Bridge->GetReplicatedRefHandle(FReplicationSystemUtil::GetNetHandle(Entity));
			if (EntityNetHandle.IsValid())
			{
				RepSystem->SetCullDistanceOverride(EntityNetHandle, (float)NetCullOverride);
			}
			else
			{
				UE_LOGF(LogNetEntity, Warning, "SetNetCullDistanceOverride: %f was ignored for entity: %ls.  Entity is not yet replicated.", NetCullOverride, *GetNameSafe(Entity));
			}
		}
	}
}

void replication_component::ClearNetCullDistanceOverride()
{
	using namespace UE::Net;

	if (IsAlwaysRelevant())
	{
		return;
	}

	// If the entity is replicated, force a netupdate so we can take into account it's new relevancy immediately.
	if (UReplicationSystem* RepSystem = FReplicationSystemUtil::GetReplicationSystem(Entity->GetWorld()))
	{
		if (UObjectReplicationBridge* Bridge = RepSystem->GetReplicationBridge())
		{
			const FNetRefHandle EntityNetHandle = Bridge->GetReplicatedRefHandle(FReplicationSystemUtil::GetNetHandle(Entity));
			if (EntityNetHandle.IsValid())
			{
				RepSystem->ClearCullDistanceOverride(EntityNetHandle);
			}
		}
	}
}

void replication_component::SetStaticReplicationPriority(float Priority)
{
	using namespace UE::Net;

	if (!IsSimulating().IsSet())
	{
		ensureMsgf(false, TEXT("Cannot call SetStaticReplicationPriority on entity %s before BeginSimulation."), *GetNameSafe(Entity));
		return;
	}

	if (!IsReplicationEnabled())
	{
		return;
	}

	if (UReplicationSystem* RepSystem = FReplicationSystemUtil::GetReplicationSystem(Entity->GetWorld()))
	{
		if (UObjectReplicationBridge* Bridge = RepSystem->GetReplicationBridge())
		{
			const FNetRefHandle EntityNetHandle = Bridge->GetReplicatedRefHandle(FReplicationSystemUtil::GetNetHandle(Entity));
			if (ensureMsgf(EntityNetHandle.IsValid(), TEXT("Entity: %s is not replicated yet"), *GetNameSafe(Entity)))
			{
				RepSystem->SetStaticPriority(EntityNetHandle, Priority);
			}
		}
	}
}

void replication_component::OnUninitializing()
{
	Super::OnUninitializing();

	LastReplicatedComponent.Reset();
}

void replication_component::PushReplicatedComponent(TNotNull<verse::component*> StartedComponent)
{
	LastReplicatedComponent = StartedComponent;
}

void replication_component::PopReplicatedComponent(TNotNull<verse::component*> StoppedComponent)
{
	if (StoppedComponent == LastReplicatedComponent)
	{
		// Find the component added before this one
		TArray<TNonNullPtr<component>> Components;
		Entity->GetComponents(Components);

		for (int32 i=Components.Num()-1; i >= 0; --i)
		{
			component* Component = Components[i];
			if (Component != StoppedComponent && Component->IsSupportedForNetworking())
			{
				const ELifetimeCondition NetCondition = ReplicatedDataRegistry.GetSubObjectNetCondition(Component);
				if (NetCondition != COND_Never && NetCondition != COND_Max)
				{
					// Found a valid replicated component, use it to know where to add new replicated components
					LastReplicatedComponent = Component;
					return;
				}
			}
		}

		// There aren't any other replicated components
		LastReplicatedComponent.Reset();
	}
}

} // end namespace verse

//------------------------------------------------------------------------
// FEntityNetAccess
//------------------------------------------------------------------------

namespace UE::Net
{

void FEntityNetAccess::UnregisterReplicatedComponents(verse::entity* Entity, const TArray<TNotNull<verse::component*>>& RemovedComponents)
{
	using namespace verse;

	UWorld* EntityWorld = EntityReplicationUtil::GetAnyWorld(Entity);

	if (!EntityReplicationUtil::IsInReplicatedWorld(EntityWorld))
	{
		return;
	}

	replication_component* RepComp = Entity->GetComponentByType<replication_component>();
	if  (!RepComp)
	{
		return;
	}

	for (TNotNull<component*> RemovedComponent : RemovedComponents)
	{
		if (!RemovedComponent->IsTemplate() && RemovedComponent->IsSupportedForNetworking())
		{
			RepComp->UnregisterReplicatedComponent(RemovedComponent);
		}
	}
}

} // end namespace UE::Net