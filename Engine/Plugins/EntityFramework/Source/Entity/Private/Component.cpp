// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Component.h"

#include "Assets/AssetTypes.h"
#include "AutoRTFM.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityContentScopeGuard.h"
#include "EntityReferenceCleanup.h"
#include "EntityRegistryBase.h"
#include "EntityReplicationUtil.h"
#include "EntityStats.h"
#include "EntityTypedElementSupport.h"
#include "EntityVerseEngineSubsystem.h"
#include "ExecutionEngine.h"
#include "ObjectTrace.h"
#include "ReplicationEntityComponent.h"
#include "SceneGraphContext.h"
#include "SceneGraphScope.h"
#include "SimulationEntity.h"
#include "UObject/ObjectInstancingGraph.h"
#include "UObject/ObjectKey.h"
#include "UObject/OverridableManager.h"
#include "UObject/UObjectGlobals.h"
#include "Utils/ContentScopeRepository.h"
#include "VerseDiagnostic.h"
#include "VerseStmLibrary.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseClass.h"


#if WITH_EDITORONLY_DATA
#include "UObject/PropertyStateTracking.h"
#endif

#if WITH_EDITOR
#include "EditChangeInfoUtil.h"
#include "EntityTedsRowDestroyStrategy.h"
#include "VerseFields/VerseFieldsAPI.h"
#endif

#include "Verse.h"

#include "SceneGraph.base_component.gen.ipp"
#include "SceneGraph.component.gen.ipp"
#include "DataStorage/Features.h"

#include "Iris/ReplicationSystem/ReplicationFragment.h"

#if TRACK_SUPER_IS_CALLED
	#define markSuperCalled() bSuperCalled = true
	#define resetSuperCalled() bSuperCalled = false
	#define ensureSuperCalled() UE_CLOGF(!bSuperCalled, LogEntity, Warning, "Super method chain is broken during %s -> '%ls(0x%p)'", __FUNCTION__, *GetName(), this);
#else // TRACK_SUPER_IS_CALLED
	#define markSuperCalled()
	#define resetSuperCalled()
	#define ensureSuperCalled()
#endif // TRACK_SUPER_IS_CALLED

int32 CVar_EntityComponentPostLoadHack = 1;
FAutoConsoleVariableRef CVarEntityComponentPostLoadHack(TEXT("EntityFramework.PostLoadHack"), CVar_EntityComponentPostLoadHack, TEXT(""));

namespace ComponentPrivate
{
	static bool bSkipUserOnReceiveWhereVerseDisallowed = true;
	static FAutoConsoleVariableRef CVarSkipUserOnReceiveWhereVerseDisallowed(
		TEXT("EntityFramework.SkipUserOnReceiveWhereVerseDisallowed"), bSkipUserOnReceiveWhereVerseDisallowed,
		TEXT("Whether scene event dispatch skips components whose OnReceive is creator-authored Verse when such code may not run (clients)"));

}

namespace verse
{

COMPONENT_IMPL()

/*************************
* VERSE API
**************************/

void component::BeginDestroy()
{
#if WITH_EDITOR

	using namespace UE::Editor::DataStorage;
	
	ICompatibilityProvider* DataStorageCompatibility = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
	if (DataStorageCompatibility)
	{
		DataStorageCompatibility->RemoveCompatibleObject(this);
	}
	
	UE::EntityTypedElementSupport::DestroyTypedElementHandleForComponent(this);

#endif // WITH_EDITOR

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING)
	UE_AUTORTFM_ONCOMMIT(this)
	{
		UE::Entity::CSVStats::OnComponentDestroyed(this);
	};
#endif // (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING)


	Super::BeginDestroy();
}

void component::RemoveFromEntity()
{
	Entity->RemoveComponent(this);
}

bool component::IsInEntity() const
{
	// While initialized, we can be sure the component is part of an entity
	if (NotificationState >= EEntityNotificationState::Initializing && NotificationState <= EEntityNotificationState::Uninitializing)
	{
		return true;
	}

	// While Created or Uninitialized, we need to check if we are still in our Entity's component list
	if (NotificationState == EEntityNotificationState::Created || NotificationState >= EEntityNotificationState::Uninitialized)
	{
		if (entity* ValidEntity = GetEntity())
		{
			TArray<TNonNullPtr<component>> EntityComponents;
			ValidEntity->GetComponents(EntityComponents);
			for (component* Component : EntityComponents)
			{
				if (Component == this)
				{
					return true;
				}
			}
		}
	}

	return false;
}

bool component::IsOnReceiveClientRunnable(TNotNull<UClass*> ComponentClass)
{
	check(IsInGameThread());

	// if we're not worried about skipping then we'll just assume it's runnable
	if (!ShouldSkipUserOnReceive())
	{
		return true;
	}

	return CastChecked<UVerseClass>(ComponentClass)->IsSceneEventOnReceiveClientRunnable();
}

bool component::ShouldSkipUserOnReceive()
{
	return ComponentPrivate::bSkipUserOnReceiveWhereVerseDisallowed && UE::Verse::IsUserVerseCodeDisallowed();
}

TOptional<EVerseTrue> component::IsInitialized() const
{
	return (NotificationState >= EEntityNotificationState::Initializing && NotificationState <= EEntityNotificationState::Uninitializing) ? TOptional<EVerseTrue>{EVerseTrue::Value} : NullOpt;
}

TOptional<EVerseTrue> component::IsInScene() const
{
	return (NotificationState >= EEntityNotificationState::AddingToScene && NotificationState <= EEntityNotificationState::RemovingFromScene) ? TOptional<EVerseTrue>{EVerseTrue::Value} : NullOpt;
}

TOptional<EVerseTrue> component::IsSimulating() const
{
	return (NotificationState >= EEntityNotificationState::BeginningSimulation && NotificationState <= EEntityNotificationState::EndingSimulation) ? TOptional<EVerseTrue>{EVerseTrue::Value} : NullOpt;
}

bool component::SendDown(TInterfaceInstance<verse::scene_event> SceneEvent)
{
	if (!IsInScene())
	{
		return false;
	}

	if (!IsOnReceiveClientRunnable(GetClass()))
	{
		return false;
	}

	bool Handled = OnReceive(verse::FExecutionContext::GetActiveContext(), SceneEvent).Get(false);
	// Future: Iterate over fields if not already handled.
	return Handled;
}

void component::OnInitialized()
{
	markSuperCalled();
	// This method should not contain any logic, please use the notify version of it as there is no guarantee that the user will call it
}

void component::OnInitializedInternal()
{
	markSuperCalled();
	// This method should not contain any logic, please use the notify version of it as there is no guarantee that the user will call it
}

void component::OnUninitializing()
{
	markSuperCalled();
	// This method should not contain any logic, please use the notify version of it as there is no guarantee that the user will call it
}

void component::OnUninitializingInternal()
{
	markSuperCalled();
	// This method should not contain any logic, please use the notify version of it as there is no guarantee that the user will call it
}

void component::OnAddedToScene()
{
	markSuperCalled();
	// This method should not contain any logic, please use the notify version of it as there is no guarantee that the user will call it
}

void component::OnAddedToSceneInternal()
{
	markSuperCalled();
	// This method should not contain any logic, please use the notify version of it as there is no guarantee that the user will call it
}

void component::OnRemovingFromScene()
{
	markSuperCalled();
	// This method should not contain any logic, please use the notify version of it as there is no guarantee that the user will call it
}

void component::OnRemovingFromSceneInternal()
{
	markSuperCalled();
	// This method should not contain any logic, please use the notify version of it as there is no guarantee that the user will call it
}

void component::OnBeginSimulation()
{
	markSuperCalled();
	// This method should not contain any logic, please use the notify version of it as there is no guarantee that the user will call it
}

void component::OnBeginSimulationInternal()
{
	markSuperCalled();
	// This method should not contain any logic, please use the notify version of it as there is no guarantee that the user will call it
}

void component::OnEndSimulation()
{
	markSuperCalled();
	// This method should not contain any logic, please use the notify version of it as there is no guarantee that the user will call it
}

void component::OnPredictsClientSetObjectID()
{
}

void component::OnEndSimulationInternal()
{
	markSuperCalled();
	// This method should not contain any logic, please use the notify version of it as there is no guarantee that the user will call it
}

const UWorldExecutionSubsystem* component::GetExecutionSubsystem() const
{
	const UWorld* World = GetWorldOrOuterWorldInternal();
	const UWorldExecutionSubsystem* ExecSubSystem = World ? UWorld::GetSubsystem<UWorldExecutionSubsystem>(World) : nullptr;
	return ExecSubSystem;
}

TNonNullPtr<tick_events> component::GetTickEvents(Eaccessor) const
{
	const UWorldExecutionSubsystem* ExecSubSystem = GetExecutionSubsystem();
	checkf(ExecSubSystem, TEXT("Expecting the world to have an execution subsystem"));
	return ExecSubSystem->GetTickEvents();
}

void component::SetTickEvents(Eaccessor, TNonNullPtr<tick_events>)
{
	// KSTODO: Throw error here as this should never be used
}

bool component::CanRunUserCode(const UWorld* World)
{
	return World && 
			World->IsGameWorld() && 
			!World->IsNetMode(NM_Client) && 
			(!IsRunningClientOnly() || GIsEditor || WITH_VERSE_COMPILER);
}

/*************************
* C++ Only APIs
**************************/
component::component()
{
#if WITH_EDITOR
	// For now, we don't allow entity components with the RF_Public flag, unless we're loading entities saved before this change, in such case the flag will be cleared for the entity and all subobjects in entity::Serialize.
	// This isn't fatal per-se, but it's important to keep consistency and reduce the package export tables.
	ensureMsgf(!HasAnyFlags(RF_Public) || HasAnyFlags(RF_NeedLoad | RF_WasLoaded | RF_ClassDefaultObject | RF_DefaultSubObject | RF_ArchetypeObject), TEXT("Creating public component \"%s\": components should not be public"), *GetName());
#endif // WITH_EDITOR

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING)
	UE_AUTORTFM_ONCOMMIT(this)
	{
		UE::Entity::CSVStats::OnComponentCreated(this);
	};
#endif // (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING)

	FOverridableManager::Get().Enable(this);
}

void component::PostLoadSubobjects(FObjectInstancingGraph* OuterInstanceGraph)
{
	FObjectInstancingGraph InstanceGraph;

	bool bEnablePostLoadHack = !!CVar_EntityComponentPostLoadHack;
	if (UVerseClass* VerseClass = Cast<UVerseClass>(GetClass()))
	{
		bEnablePostLoadHack &= VerseClass->HasInstancedSemantics();
	}

	// FORT-564105 Horrible hack to allow us to maintain references from one UVerseCreativeDevice to another, despite the object property being flagged CPF_InstancedReference
	// Note: Do not remove this code - it is required for backwards compatibility.
	if (bEnablePostLoadHack)
	{
		if (OuterInstanceGraph == nullptr)
		{
			// Same as graph init in UObject::PostLoadSubobjects
			InstanceGraph.SetDestinationRoot(this);
			InstanceGraph.SetLoadingObject(true);
			OuterInstanceGraph = &InstanceGraph;
		}

		for (FProperty* Property = GetClass()->PropertyLink; Property; Property = Property->PropertyLinkNext)
		{
			FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property);
			if (ObjectProperty && ObjectProperty->PropertyClass && ObjectProperty->HasAnyPropertyFlags(CPF_InstancedReference) && !ObjectProperty->HasAnyPropertyFlags(CPF_AllowSelfReference) && (
				//ObjectProperty->PropertyClass->IsChildOf(UVerseAssetPtr::StaticClass()) ||
				ObjectProperty->PropertyClass->IsChildOf(UBaseEntity::StaticClass()) ||
				ObjectProperty->PropertyClass->IsChildOf(component::StaticClass())
			))
			{
				const UObject* Object = ObjectProperty->GetObjectPropertyValue_InContainer(this);
				const UObject* Outer = Object ? Object->GetOuter() : nullptr;
				const UObject* Archetype = GetArchetype();
				if (Object && (Outer != this) && (Outer != Archetype))
				{
					OuterInstanceGraph->AddPropertyToSubobjectExclusionList(ObjectProperty);
				}
			}
		}
	}

	Super::PostLoadSubobjects(OuterInstanceGraph);
}

void component::InitializeEntityPropertyInternal(TNotNull<entity*> InEntity)
{
	// Only calling Init in the case the entity is not initialized or it is different.
	// When user are renaming verse classes we get dead classes here and 
	// the code tracking initialized value in the TVerseField barf on dead classes.
	// Dead classes will be handled in the other method HandleDeadObjectReferences later
	const TNonNullPtr<entity>& CurrentEntity = Entity.Get();
	if (!CurrentEntity.IsInitialized())
	{
		Entity.Init(TNonNullPtr<entity>(InEntity), this);
	}
	else if (CurrentEntity != InEntity)
	{
#if WITH_EDITORONLY_DATA
		// Code to unlink any entity automatically created by core for TNonNullPtr
		if (CurrentEntity->IsIn(this))
		{
			CurrentEntity->Rename(nullptr, GetTransientPackage());
		}
		else if (GetOuter() != InEntity)
		{
			UE_LOGF(LogEntity, Warning, "Entity owner should already point to the correct parent at this point. Changing from %ls(0x%p) to %ls(0x%p).", *GetNameSafe(CurrentEntity), (entity*)CurrentEntity, *GetNameSafe(InEntity), static_cast<entity*>(InEntity));
		}
#endif// WITH_EDITORONLY_DATA

		Entity.Init(TNonNullPtr<entity>(InEntity), this);
	}
}

UWorld* component::GetWorld() const
{
	if (Entity.Get().IsInitialized())
	{
		return Entity->GetWorld();
	}

	return nullptr;
}

UWorld* component::GetWorldOrOuterWorldInternal() const
{
	UWorld* World = nullptr;
	const entity* EntityItr = Entity;
	while (!World && EntityItr)
	{
		// If the entity has been added to a scene already, the world will be valid
		// Otherwise try to see if it is already outer to a world.
		World = EntityItr->GetWorld() ? EntityItr->GetWorld() : EntityItr->UObject::GetWorld();

		// Search on the parent if any as it might be different from the outer
		// This can happen for spawned entities
		if (const entity* Parent = EntityItr->GetParentNative())
		{
			EntityItr = Parent;
		}
		else
		{
			EntityItr = nullptr;
		}
	}

	return World;
}

void component::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);
	component* This = (component*)InThis;
	This->OnSimulateTask.AddReferencedObjects(Collector);
}

bool component::NotifyInitialized(TNotNull<entity*> InEntity)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(component::NotifyInitialized);
	UE_LOGF(LogEntity, VeryVerbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);

	// TEMP HACK! Entity should have already been set at this point. We're clearly missing a path to ensure this pointer is valid before entering this state.
	InitializeEntityPropertyInternal(InEntity);

	// Check if the component is already initialized (can be caused by calling GetComponentByType during initialization)
	if (NotificationState == EEntityNotificationState::Initialized)
	{
		// @TODO Validate it was initialized OoO by the GetComponentByType
		UE_LOGF(LogEntity, VeryVerbose, "Component %ls(0x%p) is already initialized. Entity: %ls(0x%p)", *GetNameSafe(this), this, *GetNameSafe(Entity), (entity*)Entity);
		return true;
	}

	checkf(NotificationState == EEntityNotificationState::Created || 
		NotificationState == EEntityNotificationState::Uninitialized || 
		NotificationState == EEntityNotificationState::ReInstantiated, TEXT("Entity is in an unexpected state (%s) to call this method"), *UEnum::GetValueAsString(NotificationState));

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(component::NotifyInitialized), InEntity);
	TContentScopeGuard<verse::entity> ScopeGuard(SceneGraphScope.GetMutableContext());

	const UWorld* World = GetWorldOrOuterWorldInternal();
	const bool bIsInReplicatedWorld = UE::Net::EntityReplicationUtil::IsInReplicatedWorld(World);

	if (IsSupportedForNetworking() && !IsTemplate())
	{
		// Automatically inject a replication component the first time a networked component is added to an entity, except for standalone games.
		if (bIsInReplicatedWorld)
		{
			if (!this->IsA<replication_component>())
			{
				verse::replication_component* ReplicationComponent = UE::SceneGraphAPI::GetOrCreateTransientComponentByType<replication_component>(Entity);

				ensureMsgf(ReplicationComponent->GetEntity() == this->GetEntity(), TEXT("%s is bound to entity: %s while %s is bound to a different entity: %s"), *GetNameSafe(ReplicationComponent), *GetNameSafe(ReplicationComponent->GetEntity()), *GetNameSafe(this), *GetNameSafe(GetEntity()));
			}
		}
	}
#if WITH_EDITOR
	const bool bIsComponentEditorRelevant = GIsEditor && !GetClass()->HasAnyClassFlags(CLASS_Hidden);
	const bool bNotifyEditorCreated = bIsComponentEditorRelevant && (NotificationState == EEntityNotificationState::Created);
	const bool bNotifyEditorReinitialized = bIsComponentEditorRelevant&& (NotificationState == EEntityNotificationState::ReInstantiated);
#endif
	
	NotificationState = EEntityNotificationState::Initializing;

#if WITH_EDITOR
	if (bNotifyEditorCreated || bNotifyEditorReinitialized)
	{
		NotifyEditorCreated();
	}
#endif

	// If this is a replicated component, register it
	if (!IsTemplate() && IsSupportedForNetworking())
	{
		if (bIsInReplicatedWorld)
		{
			if (replication_component* ReplicationComponent = Entity->GetComponentByType<replication_component>())
			{
				UE::Net::FEntityNetAccess::AddReplicatedComponent(ReplicationComponent, this);
			}
		}
	}

	resetSuperCalled();
	OnInitializedInternal(FExecutionContext::GetActiveContext());
	ensureSuperCalled();

	if (CanRunUserCode(World))
	{
		resetSuperCalled();
		OnInitialized(FExecutionContext::GetActiveContext());
		ensureSuperCalled();
	}

	NotificationState = EEntityNotificationState::Initialized;
	return true;
}

void component::NotifyUninitializing()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(component::NotifyUninitializing);
	UE_LOGF(LogEntity, VeryVerbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);

	// This object was reinstantiated, nothing to do here
	if (NotificationState == EEntityNotificationState::ReInstantiated)
	{
		return;
	}

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(component::NotifyUninitializing), Entity.Get());
	TContentScopeGuard<verse::entity> ScopeGuard(SceneGraphScope.GetMutableContext());

	const bool bTearingDown = NotificationState == EEntityNotificationState::TearingDown;
	checkf(NotificationState == EEntityNotificationState::RemovedFromScene || NotificationState == EEntityNotificationState::Initialized || bTearingDown, TEXT("Entity is in an unexpected state (%s) to call this method"), *UEnum::GetValueAsString(NotificationState));
	NotificationState = !bTearingDown ? EEntityNotificationState::Uninitializing : EEntityNotificationState::TearingDown;

	const UWorld* World = GetWorldOrOuterWorldInternal();

	if (CanRunUserCode(World))
	{
		resetSuperCalled();
		OnUninitializing(FExecutionContext::GetActiveContext());
		ensureSuperCalled();
	}

	resetSuperCalled();
	OnUninitializingInternal(FExecutionContext::GetActiveContext());
	ensureSuperCalled();

	NotificationState = !bTearingDown ? EEntityNotificationState::Uninitialized : EEntityNotificationState::TearingDown;
}

void component::NotifyAddedToScene(TNotNull<UWorld*> World)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(component::NotifyAddedToScene);
	UE_LOGF(LogEntity, VeryVerbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);

	// Check if the component is already added to scene (can be caused by calling GetComponentByType during initialization)
	if (NotificationState == EEntityNotificationState::AddedToScene)
	{
		// @TODO Validate it was added to scene OoO by the GetComponentByType
		UE_LOGF(LogEntity, VeryVerbose, "Component %ls(0x%p) is already added to scene. Entity: %ls(0x%p)", *GetNameSafe(this), this, *GetNameSafe(Entity), (entity*)Entity);
		return;
	}

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(component::NotifyAddedToScene), Entity.Get());
	TContentScopeGuard<verse::entity> ScopeGuard(SceneGraphScope.GetMutableContext());

	checkf(NotificationState == EEntityNotificationState::Initialized, TEXT("Entity is in an unexpected state (%s) to call this method"), *UEnum::GetValueAsString(NotificationState));
	NotificationState = EEntityNotificationState::AddingToScene;

	const UWorld* CurrentWorld = GetWorld();
	checkf(!CurrentWorld || CurrentWorld == World, TEXT("Expecting the world to not be set or to be the same"));

	const UE::SceneGraphAPI::FSceneGraphContext& ActiveSGContext = SceneGraphScope.GetContext();
	if (UEntityRegistryBase* EntityRegistry = ActiveSGContext.GetEntityRegistry())
	{
		checkf(IsValid(Entity), TEXT("Expecting a valid Entity at this point"));
		EntityRegistry->Register(this, Entity);
	}

	resetSuperCalled();
	OnAddedToSceneInternal(FExecutionContext::GetActiveContext());
	ensureSuperCalled();

	if (CanRunUserCode(World))
	{
		resetSuperCalled();
		OnAddedToScene(FExecutionContext::GetActiveContext());
		ensureSuperCalled();
	}

	NotificationState = EEntityNotificationState::AddedToScene;
}

void component::NotifyRemovingFromScene(TNotNull<UWorld*> World)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(component::NotifyRemovingFromScene);
	UE_LOGF(LogEntity, VeryVerbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);

	// This object was reinstantiated, nothing to do here
	if (NotificationState == EEntityNotificationState::ReInstantiated)
	{
		return;
	}

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(component::NotifyRemovingFromScene), Entity.Get());
	TContentScopeGuard<verse::entity> ScopeGuard(SceneGraphScope.GetMutableContext());

	const bool bTearingDown = NotificationState == EEntityNotificationState::TearingDown;
	checkf(NotificationState == EEntityNotificationState::EndedSimulation || NotificationState == EEntityNotificationState::AddedToScene || bTearingDown, TEXT("Entity is in an unexpected state (%s) to call this method"), *UEnum::GetValueAsString(NotificationState));
	NotificationState = !bTearingDown ? EEntityNotificationState::RemovingFromScene : EEntityNotificationState::TearingDown;

	const UWorld* CurrentWorld = GetWorld();
	checkf(CurrentWorld != nullptr, TEXT("GetWorld() returned nullptr during RemovingFromScene. Entity may have been GCd while this function was running."))
	checkf(CurrentWorld == World, TEXT("Removing from a world that was not previously the one added to"))

	if (CanRunUserCode(World))
	{
		resetSuperCalled();
		OnRemovingFromScene(FExecutionContext::GetActiveContext());
		ensureSuperCalled();
	}

	resetSuperCalled();
	OnRemovingFromSceneInternal(FExecutionContext::GetActiveContext());
	ensureSuperCalled();

	const UE::SceneGraphAPI::FSceneGraphContext& ActiveSGContext = SceneGraphScope.GetContext();
	if (UEntityRegistryBase* EntityRegistry = ActiveSGContext.GetEntityRegistry())
	{
		checkf(IsValid(Entity), TEXT("Expecting a valid Entity at this point"));
		EntityRegistry->Unregister(this, Entity);
	}

	NotificationState = !bTearingDown ? EEntityNotificationState::RemovedFromScene : EEntityNotificationState::TearingDown;
}

void component::NotifyBeginSimulation()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(component::NotifyBeginSimulation);
	UE_LOGF(LogEntity, VeryVerbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);

	// Check if the component is already begun simulation (can be caused by calling GetComponentByType during initialization)
	if (NotificationState == EEntityNotificationState::BeganSimulation)
	{
		// @TODO Validate it is begun simulation OoO by the GetComponentByType
		UE_LOGF(LogEntity, VeryVerbose, "Component %ls(0x%p) is already begun simulation. Entity: %ls(0x%p)", *GetNameSafe(this), this, *GetNameSafe(Entity), (entity*)Entity);
		return;
	}

	// If this is a replicated component, start it in the Iris replication system
	if (!IsTemplate() && IsSupportedForNetworking())
	{
		const UWorld* World = GetWorldOrOuterWorldInternal();
		if (UE::Net::EntityReplicationUtil::IsInReplicatedWorld(World))
		{
			if (replication_component* RepComp = UE::SceneGraphAPI::GetOrCreateTransientComponentByType<replication_component>(Entity))
			{
				UE::Net::FEntityNetAccess::StartReplicatingComponent(RepComp, this);
			}
		}
	}

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(component::NotifyBeginSimulation), Entity.Get());
	TContentScopeGuard<verse::entity> ScopeGuard(SceneGraphScope.GetMutableContext());

	checkf(NotificationState == EEntityNotificationState::AddedToScene || NotificationState == EEntityNotificationState::EndedSimulation, TEXT("Entity is in an unexpected state (%s) to call this method"), *UEnum::GetValueAsString(NotificationState));
	NotificationState = EEntityNotificationState::BeginningSimulation;
	TRACE_OBJECT_LIFETIME_BEGIN(this);

	const UWorld* World = GetWorldOrOuterWorldInternal();

	resetSuperCalled();
	OnBeginSimulationInternal(FExecutionContext::GetActiveContext());
	ensureSuperCalled();

	if (CanRunUserCode(World))
	{
		resetSuperCalled();
		OnBeginSimulation(FExecutionContext::GetActiveContext());
		ensureSuperCalled();
	}

	OnSimulateTask = nullptr;
	if (CanRunUserCode(World))
	{
		// OnSimulate<suspends> must be kicked off after synchronous OnBeginSimulation has completed
		OnSimulateTask = OnSimulate(FExecutionContext::GetActiveContext());

		if (OnSimulateTask)
		{
			OnSimulateTask.Await(
				FExecutionContext::GetActiveContext(),
				[this](FVerseTask) { OnSimulateTask = nullptr; });
		}
	}

	NotificationState = EEntityNotificationState::BeganSimulation;
}

void component::NotifyEndSimulation()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(component::NotifyEndSimulation);
	UE_LOGF(LogEntity, VeryVerbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);

	// This object was reinstantiated, nothing to do here
	if (NotificationState == EEntityNotificationState::ReInstantiated)
	{
		return;
	}

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(component::NotifyEndSimulation), Entity.Get());
	TContentScopeGuard<verse::entity> ScopeGuard(SceneGraphScope.GetMutableContext());

	const bool bTearingDown = NotificationState == EEntityNotificationState::TearingDown;
	checkf(NotificationState == EEntityNotificationState::BeganSimulation || bTearingDown, TEXT("Entity is in an unexpected state (%s) to call this method"), *UEnum::GetValueAsString(NotificationState));
	NotificationState = !bTearingDown ? EEntityNotificationState::EndingSimulation : EEntityNotificationState::TearingDown;

	// Cancel suspended user tasks before completing the C++ EndSimulation
	if (OnSimulateTask)
	{
		OnSimulateTask.Cancel(FExecutionContext::GetActiveContext());
	}

	const UWorld* World = GetWorldOrOuterWorldInternal();

	if (CanRunUserCode(World))
	{
		resetSuperCalled();
		OnEndSimulation(FExecutionContext::GetActiveContext());
		ensureSuperCalled();
	}

	resetSuperCalled();
	OnEndSimulationInternal(FExecutionContext::GetActiveContext());
	ensureSuperCalled();

	// If this is a replicated component, stop replicating it in the Iris replication system
	if (!IsTemplate() && IsSupportedForNetworking())
	{
		if (UE::Net::EntityReplicationUtil::IsInReplicatedWorld(World))
		{
			if (replication_component* RepComp = Entity->GetComponentByType<replication_component>())
			{
				UE::Net::FEntityNetAccess::StopReplicatingComponent(RepComp, this);
			}
		}
	}

	NotificationState = !bTearingDown ? EEntityNotificationState::EndedSimulation : EEntityNotificationState::TearingDown;
	TRACE_OBJECT_LIFETIME_END(this);
}

#if WITH_EDITOR
void component::NotifyEditorCreated()
{
	using namespace UE::Editor::DataStorage;
	ICoreProvider* CoreProvider = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	ICompatibilityProvider* DataStorageCompatibility = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);

	if (DataStorageCompatibility)
	{
		RowHandle ComponentRow = DataStorageCompatibility->AddCompatibleObject(this);
		
		const verse::entity* Parent = GetEntity();
		if (ensureMsgf(Parent, TEXT("No entity set for component OnInitialized()")))
		{
			FHierarchyHandle HierarchyHandle = CoreProvider->FindHierarchyByName(TEXT("EditorObjectHierarchy"));
			if (ensureMsgf(CoreProvider->IsValidHierarchyHandle(HierarchyHandle), TEXT("Invalid HierarchyHandle")))
			{
				RowHandle EntityRow = DataStorageCompatibility->FindRowWithCompatibleObject(Parent);
				CoreProvider->SetParentRow(HierarchyHandle, ComponentRow, EntityRow);
				UE_LOGF(LogEntity, VeryVerbose, "Component %ls(0x%p) initializing TEDS Row (%llu). Entity: %ls(0x%p) with row (%llu)",
					*GetNameSafe(this), this,
					ComponentRow.AsNumber(),
					*GetNameSafe(Entity), (entity*)Entity,
					EntityRow.AsNumber());
			}
		}
	}
}
	
void component::NotifyEditorDestroy(UE::SceneGraphAPI::FScopedEntityReferenceCleanup& ReferenceCleanup)
{
	UE_LOGF(LogEntity, VeryVerbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);

	resetSuperCalled();
	OnEditorDestroy();
	ensureSuperCalled();

	Modify(/*bAlwaysMarkDirty*/false);

	using namespace UE::Editor::DataStorage;
	ICompatibilityProvider* DataStorageCompatibility = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);

	if (DataStorageCompatibility)
	{
		DataStorageCompatibility->RemoveCompatibleObject(this);
	}

	// Everything marked as garbage must be recorded so EditorDestroy can null all live references to them.
	ReferenceCleanup.Add(this);
	MarkAsGarbage();

	if (FString Name = GetName();
		!Name.StartsWith(TEXT("TRASH_")))
	{
		Rename(*MakeUniqueObjectName(GetOuter(), GetClass(), *FString::Printf(TEXT("TRASH_%s"), *Name)).ToString(), nullptr, REN_DontCreateRedirectors);
	}
}

void component::OnEditorDestroy()
{
	markSuperCalled();

	UE_LOGF(LogEntity, VeryVerbose, "%s: '%ls(0x%p)' in state %ls", __FUNCTION__, *GetName(), this, *UEnum::GetValueAsString(NotificationState));

	// This method should not contain any logic, please use the notify version of it as there is no guarantee that the user will call it
}

void component::TearDownForReInstantiation(TNotNull<UWorld*> InWorld)
{
	UE_LOGF(LogEntity, VeryVerbose, "%s: '%ls(0x%p)' in state %ls", __FUNCTION__, *GetName(), this, *UEnum::GetValueAsString(NotificationState));

	if (NotificationState == EEntityNotificationState::TearedDown)
	{
		return;
	}

	resetSuperCalled();
	OnTearDownForReInstantiation(InWorld);
	ensureSuperCalled();

	const EEntityNotificationState NotificationStateToTearDown = NotificationState;
	NotificationState = EEntityNotificationState::TearingDown;
	switch (NotificationStateToTearDown)
	{
	case EEntityNotificationState::BeganSimulation:
		NotifyEndSimulation();
	// Intentional fall thru
	case EEntityNotificationState::EndedSimulation:
	case EEntityNotificationState::AddedToScene:
		NotifyRemovingFromScene(InWorld);
	// Intentional fall thru
	case EEntityNotificationState::RemovedFromScene:
	case EEntityNotificationState::Initialized:
		NotifyUninitializing();
		// Reinstanced components are never removed from their entity, so they must leave replication here.
		UE::Net::FEntityNetAccess::UnregisterReplicatedComponents(Entity, {this});

	// Intentional fall thru
	case EEntityNotificationState::Uninitialized:
	case EEntityNotificationState::Created:
	case EEntityNotificationState::ReInstantiated:
		break;
	default:
		checkf(false, TEXT("Entity is in a unsupported state(%s) to be reinstantiated"), *UEnum::GetValueAsString(NotificationStateToTearDown));
		break;
	}

#if WITH_EDITOR
	// This callback fires inside HandleObjectsReplaced, which can be invoked many times in
	// the middle of a single reinstantiation pass. 
	if (UE::Entity::TEDS::Private::EntityTedsRowDestroyStrategy() == EEntityTedsRowReinstanceDestroyStrategy::OnTearDown)
	{
		using namespace UE::Editor::DataStorage;
		ICompatibilityProvider* DataStorageCompatibility = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
		if (DataStorageCompatibility)
		{
			DataStorageCompatibility->RemoveCompatibleObject(this);
		}
	}
	else
	{
		// When not using OnTearDown, removal done in a static function on verse::entity since there is a 1:1 correspondence
		// Saves on duplicate processing in multi simulation_entity cases
	}
#endif // WITH_EDITOR

	NotificationState = EEntityNotificationState::TearedDown;
}

void component::OnTearDownForReInstantiation(TNotNull<UWorld*> InWorld)
{
	markSuperCalled();
	// This method should not contain any logic, please use the notify version of it as there is no guarantee that the user will call it
}

#endif // WITH_EDITOR

TSubclassOf<component> component::GetComponentKeyType() const
{
	return GetComponentKeyType(GetClass());
}

TSubclassOf<component> component::GetComponentKeyType(const TSubclassOf<component>& ComponentClass)
{
	UClass* UniqueClass = ComponentClass;
	checkf(UniqueClass, TEXT("Expecting a valid component class"));
	if (UniqueClass == StaticClass())
	{
		return TSubclassOf<component>();
	}

	TOptional<castable_type> Result = Verse::GetCastableFinalSuperClassFromType(StaticClass(), ComponentClass.Get());
	checkf(Result.IsSet(), TEXT("Expecting a valid castable final super subtype of component"));
	return TSubclassOf<component>(Result.GetValue().AsUEClassCheckedUnsafeDoNotUse());
}

bool component::IsSupportedForNetworking() const
{
	// Even creator components not allowed on the client are required to support networking to support replication of their subobjects
	return true;
}

ELifetimeCondition component::GetReplicationCondition() const
{
	return COND_None;
}

bool component::HasReplicatedProperties() const
{
	for (TFieldIterator<FProperty> It(GetClass(), EFieldIterationFlags::IncludeSuper); It; ++It)
	{
		FProperty* Prop = *It;
		if (Prop && Prop->HasAnyPropertyFlags(CPF_Net))
		{
			return true;
		}
	}

	return false;
}

#if WITH_EDITOR

bool component::IsCapturingAsRootObjectForTransaction() const
{
	return true;
}

void component::PreEditChange(FEditPropertyChain& PropertyChainAboutToChange)
{
	Super::PreEditChange(PropertyChainAboutToChange);

	// Nothing special to do with garbaged objects
	if (!IsValidChecked(this))
	{
		return;
	}

	// Let handle the last entity that get notified in the chain
	if (!PropertyChainAboutToChange.GetActiveNode() ||
		!PropertyChainAboutToChange.GetActiveNode()->GetPrevNode() ||
		!PropertyChainAboutToChange.GetActiveNode()->GetPrevNode()->GetValue() ||
		!PropertyChainAboutToChange.GetActiveNode()->GetPrevNode()->GetValue()->GetOwner<UClass>() ||
		!PropertyChainAboutToChange.GetActiveNode()->GetPrevNode()->GetValue()->GetOwner<UClass>()->IsChildOf(entity::StaticClass()))
	{
		if (entity* OwnerOuter = Cast<verse::entity>(GetOuter()))
		{
			entity::FChangeInfo Info;
			EPropertyChangeType::Type ChangeType;
			if (UE::Editor::EditChangeInfoUtil::GetChangeType(this, ChangeType))
			{
				Info.ChangeType = ChangeType;
			}
			OwnerOuter->OnPreEditChange(Info);
		}
	}
}

void component::PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent)
{
	Super::PostEditChangeChainProperty(PropertyChangedEvent);

	// Nothing special to do with garbaged objects
	if (!IsValidChecked(this))
	{
		return;
	}

	// Let handle the last entity that get notified in the chain
	if (!PropertyChangedEvent.PropertyChain.GetActiveNode() ||
		!PropertyChangedEvent.PropertyChain.GetActiveNode()->GetPrevNode() ||
		!PropertyChangedEvent.PropertyChain.GetActiveNode()->GetPrevNode()->GetValue() ||
		!PropertyChangedEvent.PropertyChain.GetActiveNode()->GetPrevNode()->GetValue()->GetOwner<UClass>() ||
		!PropertyChangedEvent.PropertyChain.GetActiveNode()->GetPrevNode()->GetValue()->GetOwner<UClass>()->IsChildOf(entity::StaticClass()))
	{
		if (entity* OwnerOuter = Cast<verse::entity>(GetOuter()))
		{
			entity::FChangeInfo Info;
			Info.ChangeType = PropertyChangedEvent.ChangeType;
			OwnerOuter->OnPostEditChange(Info);
		}
	}
}

void component::PreEditUndo()
{
	Super::PreEditUndo();

	if (entity* OwnerOuter = Cast<verse::entity>(GetOuter()))
	{
		OwnerOuter->PreEditUndo();
	}
}

void component::PostEditUndo()
{
	Super::PostEditUndo();

	if (entity* OwnerOuter = Cast<verse::entity>(GetOuter()))
	{
		OwnerOuter->PostEditUndo();
	}
}

TSharedPtr<ITransactionObjectAnnotation> component::FactoryTransactionAnnotation(const ETransactionAnnotationCreationMode InCreationMode) const
{
	if (!UE::EntityEditor::VerseFields::IsEnabled())
	{
		return Super::FactoryTransactionAnnotation(InCreationMode);
	}
	if (InCreationMode == ETransactionAnnotationCreationMode::DefaultInstance)
	{
		return UE::EntityEditor::VerseFields::MakeFieldTransactionAnnotation(nullptr);
	}
	return UE::EntityEditor::VerseFields::MakeFieldTransactionAnnotation(this);
}

void component::PostEditUndo(TSharedPtr<ITransactionObjectAnnotation> TransactionAnnotation)
{
	if (UE::EntityEditor::VerseFields::IsEnabled() && TransactionAnnotation.IsValid())
	{
		UE::EntityEditor::VerseFields::RestoreFieldTransactionAnnotation(*this, *TransactionAnnotation);
	}

	PostEditUndo();
}

#endif // WITH_EDITOR

TNonNullPtr<diagnostic> component::GetDiagnostic()
{
	return diagnostic::New(FStringToVerseString(GetFullNameSafe(this)));
}

void component::OnNetAttach()
{
	bIsNetRelevant = true;
}

void component::OnNetDetach()
{
	bIsNetRelevant = false;
}

namespace SceneGraph
{
	TNonNullPtr<entity> GetSelfEntityForComponentInitialization()
	{
		entity* Entity = CastChecked<entity>(GetInstantiationOuter());
		return Entity;
	}
} // SceneGraph

} // verse
