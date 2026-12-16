// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LevelEntity.h"

#include "Engine/World.h"
#include "Engine/Level.h"
#include "Engine/LevelStreaming.h"
#include "LevelUtils.h"
#include "EntityProxyActor.h"
#include "EntityPrefab.h"
#include "EntityReferenceCleanup.h"
#include "Misc/Paths.h"
#include "ReplicationEntityComponent.h"
#include "SceneGraphUtil.h"
#include "SimulationEntity.h"
#include "SimulationLifetimeComponent.h"
#include "TransformEntityComponent.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/OverridableManager.h"
#include "VerseVM/VVMNames.h"
#include "EntityNameHelpers.h"

#include "SceneGraph.level_entity.gen.ipp"
#include "SceneGraph.level_subsim_component.gen.ipp"

#if WITH_EDITOR
#include "DataStorage/Features.h"
#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "Editor/UnrealEdEngine.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Engine/Blueprint.h"
#include "EntityDynamicLoading.h"
#include "EntityNameHelpers.h"
#include "EntityReInstancingHelpers.h"
#include "EntityStreamingSubsystem.h"
#include "ISolarisEditorModule.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Kismet2/KismetReinstanceUtilities.h"
#include "ScopedTransaction.h"
#include "SolarisLoadCompilerModule.h"
#include "UnrealEdGlobals.h"
#include "UObject/GarbageCollection.h"
#include "VerseVM/VVMVerseClass.h"
#endif // WITH_EDITOR

#include UE_INLINE_GENERATED_CPP_BY_NAME(LevelEntity)

DEFINE_LOG_CATEGORY(LogEntityLevel);

#define LOCTEXT_NAMESPACE "EntityLevel"

/** Set to true to prevent the temporary actor creation */
bool GPreventTemporaryActorCreation = false;

namespace UE::LevelEntityStatics
{
	static const FName LevelEntityName = "LevelEntity";
	static const FName LevelEntityName_DEPRECATED = "EntityLevel";
	static const FName StaleLevelEntityName = "LevelEntity_STALE";

	bool bMakeLevelEntityAlwaysRelevant = true;
	static FAutoConsoleVariableRef CVarMakeLevelEntityAlwaysRelevant(
		TEXT("Entity.Net.MakeLevelEntityAlwaysRelevant"),
		bMakeLevelEntityAlwaysRelevant,
		TEXT("When true the level_entity will be set always relevant."),
		ECVF_Default);

	bool bShowLevelEntityInOutliner = false;
	static FAutoConsoleVariableRef CVarShowLevelEntityInOutliner(
		TEXT("LevelEntity.ShowLevelEntityInOutliner"),
		bShowLevelEntityInOutliner,
		TEXT("When true, selecting the world root row in the scene outliner selects the level_entity."),
		ECVF_Default);

	bool bAllowLevelEntityPrefabs = false;
	static FAutoConsoleVariableRef CVarAllowLevelEntityPrefabs(
		TEXT("LevelEntity.AllowLevelEntityPrefabs"),
		bAllowLevelEntityPrefabs,
		TEXT("When true, prefabs can be created from level_entity and a level's level_entity can be replaced with an instance of one."),
		ECVF_Default);

	bool bUseOwnedObjects = true;
	static FAutoConsoleVariableRef CVarUseOwnedObjects(
		TEXT("LevelEntity.UseOwnedObjects"),
		bUseOwnedObjects,
		TEXT("When true, the legacy OwnedObjects is used by the level entity. Note that even if set to false, "
			"OwnedObjects will still be populated (but unused) if legacy actor proxies are enabled."),
		ECVF_Default);
} // UE::LevelEntityStatics

namespace
{
	bool IsSaveableLevelEntityComponent(TNotNull<const verse::component*> Component)
	{
		// The transform component holds a streamed level's transform, which SyncLevelTransform reapplies on every load.
		// It is created along with the actor, so counting it would save every sublevel that ever had an ALevelEntity.
		return !Component->HasAnyFlags(RF_Transient) && !Component->IsA<verse::transform_component>();
	}
}

namespace verse
{
LEVEL_ENTITY_IMPL();
LEVEL_SUBSIM_COMPONENT_IMPL();

entity* level_entity::GetParentInternal() const
{
	return ParentAttachedTo.Get();
}

void level_entity::SetParentInternal(entity* InParent)
{
	// Not calling super as the entity class is using the Outer as a Parent, but we do not want this behavior for the level_entity so that we keep all subobject name stable for replication.

	// Parent could be already set before initialization when building entity hierarchy explicitly (i.e., CreateEntity()),
	// when serializing or not be set in case an entity is initialized after being created from a class (i.e., from a prefab)
	ensureMsgf(!ParentAttachedTo.IsValid() || ParentAttachedTo == InParent || InParent == nullptr, TEXT("level_entity: %s is already attached to %s. New parent: %s"), *GetNameSafe(this), *GetNameSafe(ParentAttachedTo.Get()), *GetNameSafe(InParent));
	ParentAttachedTo = InParent;
#if WITH_EDITOR
	// Just keeping in sync the editor parent for now.
	Parent = InParent;
#endif // WITH_EDITOR
}

void level_entity::ValidateParent(TNotNull<entity*> InParent) const
{
#if WITH_EDITOR
	checkf(ParentAttachedTo == Parent, TEXT("Expecting the parent to be %s(0x%p) but was %s(0x%p)"),
		*GetNameSafe(InParent), (entity*)InParent,
		*GetNameSafe(ParentAttachedTo.Get()), ParentAttachedTo.Get());
#endif // WITH_EDITOR

	checkf(!ParentAttachedTo.IsValid() || ParentAttachedTo.Get() == &*InParent, TEXT("Expecting the parent to be %s(0x%p) but was %s(0x%p)"),
		*GetNameSafe(InParent), (entity*)InParent,
		*GetNameSafe(ParentAttachedTo.Get()), ParentAttachedTo.Get());

	checkf(InParent->ContainsEntity(this),
		TEXT("Expecting the entity %s(0x%p) to be contained in the parent entity %s(0x%p)"),
		*GetNameSafe(InParent), (entity*)InParent,
		*GetNameSafe(GetOuter()), GetOuter());
}

bool level_entity::IsRootEntity() const
{
	return true;
}

void level_entity::AddedToScene(TNotNull<UWorld*> InWorld)
{
	Super::AddedToScene(InWorld);

	if (ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(this))
	{
		LevelEntityActor->NotifyLevelEntityAddedToScene();
	}
}

#if WITH_EDITOR
// The level entity's components can only be selected and edited with LevelEntity.ShowLevelEntityInOutliner on. With it on, follow the
// base entity behaviour so edits to them take effect.
void level_entity::OnPreEditChange(const FChangeInfo& Info)
{
	if (UE::LevelEntityStatics::bShowLevelEntityInOutliner)
	{
		Super::OnPreEditChange(Info);
	}
}

void level_entity::OnPostEditChange(const FChangeInfo& Info)
{
	if (UE::LevelEntityStatics::bShowLevelEntityInOutliner)
	{
		Super::OnPostEditChange(Info);
	}
}
#endif // WITH_EDITOR

} // verse

namespace UE::LevelEntityUtils
{
	verse::entity* RetrieveComponentOwningEntity(TNotNull<verse::component*> Component)
	{
		verse::entity* OwningEntity = nullptr;
		if (verse::entity* OuterEntity = Cast<verse::entity>(Component->GetOuter()))
		{
			// Find the owning entity from the outer entity
			FForEachEntityHelper::ForEachEntityAndDescendants(OuterEntity, [&OwningEntity, Component](TNotNull<verse::entity*> PotentialOwner)
			{
				if (PotentialOwner->ContainsComponent(Component))
				{
					OwningEntity = PotentialOwner;
					return false;
				}
				return true;
			}, /*bIncludeStartingEntity*/true);
		}
		return OwningEntity;
	}

	/**
	* Gives each entity in the tree a universally unique name, except for inherited children.
	* Inherited children need to keep the original name, otherwise the name-based archetype chain would break.
	* @param Entity The (root) entity to start renaming from (inclusive).
	* @param DestProxy The entity's proxy.
	* @param Outer The entity's outer.
	* @param NameOverride [optional] The name to use instead of the entity's.
	* @param bSkipDescendants [optional] Whether the entity's descendants should be renamed as well.
	*/
	static void RenameDuplicatedEntityTree(ALevelEntity* LevelEntityActor, TNotNull<verse::entity*> Entity, AEntityProxyActor* DestProxy,
		UObject* Outer, FName NameOverride = NAME_None, bool bSkipDescendants = false)
	{
		FName NewEntityName = NameOverride.IsNone() ? Entity->GetFName() : NameOverride;
#if WITH_EDITOR
		if (!Entity->HasAnyFlags(RF_Transient))
		{
			// Entity needs a universally unique name in the outer context, to allow multiple users creating entities at the same time and avoid name clashes
			// The copy is a new entity, so give it a legal name even when the source predates entity name validation.
			const FName BaseName = UE::EntityNameHelpers::MakeValidEntityName(UE::EntityNameHelpers::GetEntityNameWithoutGuid(NewEntityName));

			NewEntityName = MakeUniversallyUniqueObjectName(Outer, BaseName);

			Entity->Rename(*NewEntityName.ToString(), Outer, REN_DoNotDirty | REN_DontCreateRedirectors);
		}
		else
#endif
		{
			// As above, the copy is a new entity: give it a legal name even when the source predates entity name
			// validation. Only an illegal name changes, so legal names keep their suffix and number as they are.
			const FName ValidEntityName = UE::EntityNameHelpers::MakeValidEntityName(NewEntityName);
			if (ValidEntityName != NewEntityName)
			{
				NewEntityName = StaticFindObjectFast( /*Class=*/ nullptr, Outer, ValidEntityName, EFindObjectFlags::None)
					? MakeUniqueObjectName(Outer, Entity->GetClass(), ValidEntityName)
					: ValidEntityName;
				Entity->Rename(*NewEntityName.ToString(), Outer, REN_DontCreateRedirectors);
			}
			else if (StaticFindObjectFast( /*Class=*/ nullptr, Outer, NewEntityName, EFindObjectFlags::None))
			{
				NewEntityName = MakeUniqueObjectName(Outer, Entity->GetClass(), NewEntityName);
				Entity->Rename(*NewEntityName.ToString(), Outer, REN_DontCreateRedirectors);
			}
			else if (DestProxy)
			{
				// Make sure all the UI elements get the loaded label from the ImportText as it was spawned with a name,
				// but label loaded afterward and there was no notification sent to them about the label being different.
				FCoreDelegates::OnActorLabelChanged.Broadcast(DestProxy);
			}
		}

		if (!bSkipDescendants)
		{
			FForEachEntityHelper::ForEachEntity(Entity, [LevelEntityActor](TNotNull<verse::entity*> Child)
				{
					AEntityProxyActor* Proxy = nullptr;
		#if WITH_EDITOR
					Proxy = LevelEntityActor ? LevelEntityActor->GetEntityProxyFromEntity(Child) : nullptr;
		#endif					
					RenameDuplicatedEntityTree(LevelEntityActor, Child, Proxy, Child->GetOuter(), NAME_None, UE::SceneGraphUtil::IsPrefabInstanceRoot(Child));
					return true;
				}, EEntityIterationFlags::IncludePending);
		}
	}

	static TNotNull<verse::entity*> DuplicateEntityTree(TNotNull<const verse::entity*> SourceEntity, UObject* Outer, FName NameOverride)
	{
		// Whatever was public, transactional, transient or archetype must remain the same.
		verse::entity* NewEntity = CastChecked<verse::entity>(StaticDuplicateObject(SourceEntity, Outer, NAME_None, RF_Public | RF_Transactional | RF_Transient | RF_ArchetypeObject));

		// Each entity needs a universally unique name within its outer context, to allow multiple users to create
		// entities in parallel without name conflicts. Thus, we rename the whole tree after duplication.
		// Don't rename inherited descendants, otherwise the name-based archetype-chain will break.
		const FName NewEntityName = NameOverride.IsNone() ? SourceEntity->GetFName() : NameOverride;
		RenameDuplicatedEntityTree(nullptr, NewEntity, nullptr, Outer, NewEntityName, UE::SceneGraphUtil::IsPrefabInstanceRoot(NewEntity));

#if WITH_EDITOR
		verse::entity* ParentEntity = Cast<verse::entity>(Outer);
		if (ParentEntity && ParentEntity->GetSaveOwnedEntitiesAsExternalFiles())
		{
			UE::EntityOverrideHelpers::CreateExternalObjectPackage(ParentEntity, NewEntity, true);
		}
#endif // WITH_EDITOR

		return NewEntity;
	}

	static void FilterEntitiesToReboot(TSet<TNotNull<verse::entity*>>& EntitiesToReboot)
	{
		// Filter and skip over entities that
		// 1. were removed from their parent
		// 2. will already be rebooted by their parent

		TSet<TNotNull<verse::entity*>> Unfiltered;
		Swap(Unfiltered, EntitiesToReboot);
		EntitiesToReboot.Reserve(Unfiltered.Num());

		for (TNotNull<verse::entity*> Entity : Unfiltered)
		{
			bool bAdd = true;

			TNotNull<verse::entity*> Current = Entity;
			while (verse::entity* Outer = Current->GetTypedOuter<verse::entity>())
			{
				if (Unfiltered.Contains(Outer) || !Outer->ContainsEntity(Current))
				{
					bAdd = false;
					break;
				}
				Current = Outer;
			}

			if (bAdd)
			{
				EntitiesToReboot.Add(Entity);
			}
		}
	}
}


FDelegateHandle ALevelEntity::OnLevelAddedHandle;

#if WITH_EDITOR
FDelegateHandle ALevelEntity::DeadObjectReferenceHandle;
FDelegateHandle ALevelEntity::OnVerseBuildStartedHandle;
TObjectPtr<UClass> ALevelEntity::PrevEntityClass = nullptr;
TObjectPtr<UClass> ALevelEntity::PrevComponentClass = nullptr;

void ALevelEntity::UnregisterEntitiesFromTeds(TArrayView<TObjectPtr<verse::entity>> InEntities)
{
	using namespace UE::Editor::DataStorage;
	ICompatibilityProvider* DataStorageCompatibility = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
	if (DataStorageCompatibility)
	{
		// Recursively unregister from TEDS leaf objects first
		auto UnregisterFromEditor = [](
			verse::entity* Entity,
			ICompatibilityProvider* DataStorageCompatibility,
			const auto& UnregisterFromEditorRef )->void
		{
			if (!Entity)
			{
				return;
			}

			// Don't unregister CDO entities since we don't own them and they only get registered once when a prefab is opened for the first time
			if(Entity->HasAnyFlags(RF_ClassDefaultObject))
			{
				return;
			}

			constexpr bool bSkipValidCheck = true;
			
			FForEachEntityHelper::ForEachEntity(Entity, [DataStorageCompatibility, &UnregisterFromEditorRef](verse::entity* OwnedEntity)
			{
				UnregisterFromEditorRef(OwnedEntity, DataStorageCompatibility, UnregisterFromEditorRef);
				return true;
			}, bSkipValidCheck ? EEntityIterationFlags::SkipValidCheck : EEntityIterationFlags::None);
			DataStorageCompatibility->RemoveCompatibleObject(Entity);
		};

		for (verse::entity* Entity : InEntities)
		{
			UnregisterFromEditor(Entity, DataStorageCompatibility, UnregisterFromEditor);
		}
	}

}
#endif // WITH_EDITOR

void ALevelEntity::DestroyProxyActor(AEntityProxyActor* InProxyActor) const
{
	if(!InProxyActor)
	{
		return;
	}

	UWorld* World = GetWorld();
	checkf(World, TEXT("Expecting the world to be valid at this point"));
	
#if WITH_EDITOR
	// Hack to deselect any proxies belonging to the level editor before deleting them so we don't run into errors because of
	// lingering references. We have to go through GEditor here because we don't have access to the selection set the proxy belongs
	// to at this level.
	if(GEditor && InProxyActor->IsSelected())
	{
		constexpr bool bInSelected = false;
		constexpr bool bNotify = true;
		GEditor->SelectActor(InProxyActor, bInSelected, bNotify);
	}
#endif
	
	World->DestroyActor(InProxyActor);
}


ALevelEntity::ALevelEntity()
{
	bAlwaysRelevant = true;
#if WITH_EDITORONLY_DATA
	bIsSpatiallyLoaded = false;
#endif
	RootComponent = CreateDefaultSubobject<ULevelEntitySceneComponent>(TEXT("LevelEntityRootComponent"));
	RootComponent->TransformUpdated.AddUObject(this, &ALevelEntity::OnTransformUpdated);
}

void ALevelEntity::OnTransformUpdated(USceneComponent* UpdatedComponent, EUpdateTransformFlags /*UpdateTransformFlags*/, ETeleportType /*Teleport*/)
{
	check(UpdatedComponent == RootComponent);

	SyncLevelTransform();
}

void ALevelEntity::SyncLevelTransform()
{
	if (const ULevelStreaming* LevelStreaming = FLevelUtils::FindStreamingLevel(GetLevel()))
	{
		UE::SceneGraphAPI::SetGlobalFTransform(CastChecked<verse::entity>(LevelEntity), LevelStreaming->LevelTransform);
	}
}

void ALevelEntity::OnLevelAdded(ULevel* InLevel, UWorld* InWorld)
{
	// Pre-create the ALevelEntity for Live-edit support
	// Only on game world and not on streaming cells
	if (InWorld && InWorld->IsGameWorld() && !InWorld->bIsTearingDown && 
		InLevel && !InLevel->IsWorldPartitionRuntimeCell())
	{
		GetOrCreateLevelEntityActor(InLevel);
	}
}

void ALevelEntity::ApplyLevelTransform(const FTransform& Transform)
{
	SyncLevelTransform();
}

void ALevelEntity::CreateLevelEntity()
{
	// Don't do any of this on the CDO 
	if (HasAnyFlags(RF_ClassDefaultObject))
	{
		return;
	}

	if (!LevelEntity)
	{
		LevelEntity = NewObject<verse::level_entity>(this, TEXT("LevelEntity"));
	}

	if (ULevel* Level = GetLevel())
	{
		if (!Level->OnApplyLevelTransform.IsBoundToObject(this))
		{
			Level->OnApplyLevelTransform.AddUObject(this, &ALevelEntity::ApplyLevelTransform);
		}
	}

	SyncLevelTransform();
}

void ALevelEntity::PostInitProperties()
{
	Super::PostInitProperties();

	if (HasAnyFlags(RF_ClassDefaultObject))
	{
		// Bind the static accessor delegate once the CDO is constructed
		GetReplicationSupportForLevelDelegate.BindStatic([](ULevel* Level) -> IEntityReplicationSupport*
		{
			return ALevelEntity::GetOrCreateLevelEntityActor(Level);
		});
	}
	
#if WITH_EDITOR
	if (!HasAnyFlags(RF_ClassDefaultObject))
	{
		ObjectReplaceHandle = FCoreUObjectDelegates::OnObjectsReplaced.AddUObject(this, &ALevelEntity::HandleObjectsReplaced);
		ObjectsReInstantiatedHandle = FCoreUObjectDelegates::OnObjectsReinstanced.AddUObject(this, &ALevelEntity::HandleObjectsReInstantiated);
		if (GEditor)
		{
			CopiedActorsHandle = GEditor->OnFilterCopiedActors().AddUObject(this, &ALevelEntity::HandleCopiedActors);
		}
		if (UTransBuffer* TransBuffer = GUnrealEd ? Cast<UTransBuffer>(GUnrealEd->Trans) : nullptr)
		{
			BeforeRedoUndoHandle = TransBuffer->OnBeforeRedoUndo().AddUObject(this, &ALevelEntity::BeforeUndoRedo);
			UndoHandle = TransBuffer->OnUndo().AddUObject(this, &ALevelEntity::AfterUndoRedo);
			RedoHandle = TransBuffer->OnRedo().AddUObject(this, &ALevelEntity::AfterUndoRedo);
		}
	}
	else
	{
		// Hook in the proper function to make it possible for UE::SceneGraphAPI::NotifyLevelEntityOfEntityChange
		// to notify ALevelEntity despite not having a dependency on our plugin.
		verse::entity::SetNotifyLevelEntityChangeConnector(
			[](TNotNull<const UWorld*> World)
			{
				if (ALevelEntity* LevelEntityActor = GetLevelEntityActor(World->PersistentLevel))
				{
					LevelEntityActor->NotifyEntityChanged();
				}
			});
	}
	if (!DeadObjectReferenceHandle.IsValid())
	{
		DeadObjectReferenceHandle = FCoreUObjectDelegates::OnVerseDeadObjectReferences.AddStatic(&ALevelEntity::HandleDeadObjectReferences);
	}
	if (!OnVerseBuildStartedHandle.IsValid() && ISolarisLoadCompilerModule::IsLoaded())
	{
		OnVerseBuildStartedHandle = ISolarisLoadCompilerModule::Get().OnBuildStarted().AddStatic(&ALevelEntity::HandleOnVerseBuildStarted);
	}

#endif // WITH_EDITOR

	if (!OnLevelAddedHandle.IsValid())
	{
		OnLevelAddedHandle = FWorldDelegates::LevelAddedToWorld.AddStatic(&ALevelEntity::OnLevelAdded);
	}
}

void ALevelEntity::BeginDestroy()
{
#if WITH_EDITOR
	if (!HasAnyFlags(RF_ClassDefaultObject))
	{
		UnregisterEntitiesFromTeds(GetEntities(/*bSkipInvalid*/true));
		
		FCoreUObjectDelegates::OnObjectsReplaced.Remove(ObjectReplaceHandle);
		FCoreUObjectDelegates::OnObjectsReinstanced.Remove(ObjectsReInstantiatedHandle);
		if (GEditor)
		{
			GEditor->OnFilterCopiedActors().Remove(CopiedActorsHandle);
		}
		if (UTransBuffer* TransBuffer = GUnrealEd ? Cast<UTransBuffer>(GUnrealEd->Trans) : nullptr)
		{
			TransBuffer->OnBeforeRedoUndo().Remove(BeforeRedoUndoHandle);
			TransBuffer->OnUndo().Remove(UndoHandle);
			TransBuffer->OnRedo().Remove(RedoHandle);
		}
	}
#endif // WITH_EDITOR

	if (ULevel* Level = GetLevel())
	{
		Level->OnApplyLevelTransform.RemoveAll(this);
	}

	if (RootComponent)
	{
		RootComponent->TransformUpdated.RemoveAll(this);
	}

	Super::BeginDestroy();
}

void ALevelEntity::PreRegisterAllComponents()
{
	CreateLevelEntity();

	Super::PreRegisterAllComponents();

	if (bSuspendWorldNotification)
	{
		return;
	}

	if (UWorld* World = GetWorld(); World && IsValidWorldForSimulation(World))
	{
		AddAllEntitiesAndCreateProxies();
	}
}

void ALevelEntity::UnregisterAllComponents(bool bForReregister)
{
	{
		TGuardValue<bool> SuspendWorldNotificationScope(bSuspendWorldNotification, true);
		Super::UnregisterAllComponents(bForReregister);
	}

	if (bSuspendWorldNotification)
	{
		return;
	}

	RemoveAllEntitiesAndProxies();
}

void ALevelEntity::CleanupAllEntities()
{
	RemoveAllEntitiesAndProxies();
}

void ALevelEntity::RemoveAllEntitiesAndProxies()
{
	RemoveEntitiesFromScene();

#if WITH_EDITORONLY_DATA
	if (UE::SceneGraph::AreEntityProxyActorsEnabled())
	{
		RemoveAllProxies();
	}

	// Empty the list of OwnedObjects
	OwnedObjects.Empty();
#endif
}

void ALevelEntity::RemoveAllProxies()
{
	// Note that the following is not gated behind UE::SceneGraph::AreEntityProxyActorsEnabled
	//  because it may be called when actor proxies are first disabled, to clean up
	//  any existing ones.

#if WITH_EDITORONLY_DATA
	for (auto& Pair : EntityProxies)
	{
		if (Pair.Value)
		{
			Pair.Value->ResetProxyActor();
		}
	}

	// Destroy the proxies if we still have a world
	TGuardValue<bool> ScopeGuard(bSynchingProxies, true);
	if (UWorld* World = GetWorld())
	{
		for (auto& Pair : EntityProxies)
		{
			DestroyProxyActor(Pair.Value);
		}
	}

	// Remove all proxies
	EntityProxies.Empty();
#endif
}

bool ALevelEntity::HasSaveableContent() const
{
	bool bHasSaveableContent = GetLevelEntity()->GetClass() != verse::level_entity::StaticClass();

#if WITH_EDITORONLY_DATA
	bHasSaveableContent |= GetLevelEntity()->GetSaveOwnedEntitiesAsExternalFiles();
#endif

	if (!bHasSaveableContent)
	{
		FForEachEntityComponentHelper::ForEachComponent(GetLevelEntity(),
			[&bHasSaveableContent](TNotNull<verse::component*> Component)
			{
				bHasSaveableContent = IsSaveableLevelEntityComponent(Component);
				return !bHasSaveableContent;
			});
	}

	if (!bHasSaveableContent)
	{
		FForEachEntityHelper::ForEachEntity(GetLevelEntity(),
			[&bHasSaveableContent](verse::entity* Entity)
			{
				bHasSaveableContent = !Entity->HasAnyFlags(RF_Transient);
				return !bHasSaveableContent;
			});
	}

	return bHasSaveableContent;
}

void ALevelEntity::ClearTransientFlags()
{
	ClearFlags(RF_Transient);
	RootComponent->ClearFlags(RF_Transient);
}

void ALevelEntity::AddEntitiesToScene()
{
	if (!bEntitiesAddedToScene)
	{
		TGuardValue<bool> ScopeGuard(bSynchingProxies, true);

		OnAddEntitiesToScene.Broadcast(this);
		
#if WITH_EDITORONLY_DATA
		// Transfer all entities into the level_entity
		if (Entities_DEPRECATED.Num())
		{
			TNotNull<verse::entity*> Entity = GetLevelEntity();
			for (TObjectPtr<UObject> EntityObject : Entities_DEPRECATED)
			{
				// Need to specify REN_AllowPackageLinkerMismatch because the new level_entiy was just created and it does not have a linker.
				// So the rename code upon linker mismatched resets the export and those entities will be recreated if the linker is being ask to load again.
				// Which it is being done upon saving a package as it is a failsafe to make sure all object are loaded before saving the package.
				// When that happens, we end up with 2 different entities but sharing the same subobjects.
				EntityObject->Rename(nullptr, Entity, REN_DontCreateRedirectors|REN_AllowPackageLinkerMismatch);
				UE::SceneGraphAPI::AddEntity(Entity, CastChecked<verse::entity>(EntityObject));
			}

			Entities_DEPRECATED.Empty();
		}
#endif // WITH_EDITORONLY_DATA

		// @TODO (fredrik.lindh): With my lifetime refactor, these now add themselves flatly to the active lifetime scope. 
		// We don't want this though as nested ULevels should end up nested in SG. See JIRA for more context: FORT-855507


		if (UE::LevelEntityStatics::bMakeLevelEntityAlwaysRelevant)
		{
			// Make the level_entity always relevant, because it has a transform component but it shouldn't be spatially filtered.
			// Instead the only relevancy setting will be via level group filters.
			verse::replication_component* RepComponent = UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(GetLevelEntity());
			RepComponent->SetAlwaysRelevant(true);
		}

		// The world's simulation lifetime policy may defer the automatic add to sim entity here
		if (const ASimulationEntity* WorldRootSEA = ASimulationEntity::GetSimulationEntityActor(GetWorld()))
		{
			const USimulationLifetimeComponent* LifetimeComponent = WorldRootSEA->FindComponentByClass<USimulationLifetimeComponent>();
			if (LifetimeComponent && LifetimeComponent->ShouldDeferLevelEntitySceneAdd(GetWorld(), GetLevel()))
			{
				UE_LOGF(LogEntityLevel, Verbose, "ALevelEntity::AddEntitiesToScene: deferring scene add for level '%ls' until its parent replicates", *GetNameSafe(GetLevel()));
				return;
			}
		}

		UWorld* World = GetWorld();
		checkf(World, TEXT("Expecting the world to be valid at this point"));
		checkf(IsValidWorldForSimulation(World), TEXT("Expecting a valid world at this point (active, not tearing down)"));
		verse::simulation_entity* SimulationEntity = ASimulationEntity::GetSimulationEntity(World, GetLevel());
		checkf(SimulationEntity, TEXT("ALevelEntity::AddEntitiesToScene: no simulation entity for world '%s'"), *World->GetName());
		SimulationEntity->AddEntitiesInternal({ GetLevelEntity() });
		bEntitiesAddedToScene = true;
	}
}

void ALevelEntity::NotifyLevelEntityAddedToScene()
{
	bEntitiesAddedToScene = true;
}

void ALevelEntity::RemoveEntitiesFromScene()
{
	if (bEntitiesAddedToScene)
	{
		OnRemoveEntitiesFromScene.Broadcast(this);

		// Only process if world is valid (can be invalid when performing world cleanup)
		if (ULevel* Level = GetLevel())
		{
			GetLevelEntity()->RemoveFromParent();
			bEntitiesAddedToScene = false;
		}
	}
}

void ALevelEntity::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

#if WITH_EDITORONLY_DATA
	// Only here for the saving object reference for undo redo and blueprint object reinstancing
	if (!Ar.IsPersistent())
	{
		// A remote transaction is applying non-local transaction state (i.e., Concert)
		// We don't want to load the EntityProxies or OwnedObjects in that case as we'll re-sync them against 
		// the current entity state post-undo, as Concert doesn't sync the proxies with its transaction data
		const bool bIsRemoteTransaction = Ar.IsTransacting() && !(GUndo || GIsTransacting);
		if (Ar.IsLoading() && bIsRemoteTransaction)
		{
			TMap<TObjectPtr<verse::entity>, TObjectPtr<AEntityProxyActor>> DummyEntityProxies;
			Ar << DummyEntityProxies;

			TSet<TObjectPtr<UObject>> DummyOwnedObjects;
			Ar << DummyOwnedObjects;
		}
		else
		{
			Ar << EntityProxies;
			Ar << OwnedObjects;
		}
	}
#endif // WITH_EDITORONLY_DATA
}

#if	WITH_EDITOR
void ALevelEntity::PreRenameFromRoot(const FWorldRenameFromRootContext& RenameContext)
{
	Super::PreRenameFromRoot(RenameContext);
	GetLevelEntity()->PreRenameFromRoot(RenameContext);
}

void ALevelEntity::PostRenameFromRoot(const FWorldRenameFromRootContext& RenameContext)
{
	Super::PostRenameFromRoot(RenameContext);
	GetLevelEntity()->PostRenameFromRoot(RenameContext);
}
#endif

void ALevelEntity::PreDuplicateFromRoot(FObjectDuplicationParameters& DupParams)
{
	Super::PreDuplicateFromRoot(DupParams);

#if WITH_EDITOR
	if (DupParams.DuplicateMode == EDuplicateMode::PIE)
	{
		if (UE::EntityStreaming::IsEntityStreamingEnabledForWorld(GetWorld()))
		{
			FForEachEntityHelper::ForEachEntity(GetLevelEntity(), [&DupParams](verse::entity* Entity)
			{
				// We want to duplicate the entities that are part of the world package, since we won't be able to stream them from
				// disk because the package is already loaded. Keep them around and initialize/uninitialize them as part of streaming
				// in PIE.
				if (Entity->IsPackageExternal())
				{
					DupParams.DuplicationSeed.Add(Entity, INVALID_OBJECT);
				}
				return true;
			});
		}
	}
	else
	{
		const UPackage* SourcePackage = GetPackage();
		const FString SourcePackageName = SourcePackage->GetName();
		const UPackage* DestinationPackage = DupParams.DestOuter->GetPackage();
		const FString LevelPackageName = DestinationPackage->GetName();

		for (verse::entity* Entity : GetEntities())
		{
			if (UPackage* EntityPackage = Entity->GetExternalPackage())
			{
				const FString EntityPackageName = FPaths::Combine(LevelPackageName, Entity->GetName());
				UPackage* DupEntityPackage = CreatePackage(*EntityPackageName);

				if (ensureMsgf(DupEntityPackage, TEXT("CreatePackage returned null")))
				{
					DupEntityPackage->SetPackageFlags(PKG_EditorOnly | PKG_ContainsMapData | PKG_NewlyCreated);
					DupEntityPackage->MarkPackageDirty();

					DupParams.DuplicationSeed.Add(EntityPackage, DupEntityPackage);
				}
			}
		}
	}
#endif
}

void ALevelEntity::PreSaveFromRoot(FObjectPreSaveRootContext ObjectSaveContext)
{
	Super::PreSaveFromRoot(ObjectSaveContext);
	GetLevelEntity()->PreSaveFromRoot(ObjectSaveContext);

	// When cooking, we need to keep the level entity actor present even if it has no owned entities (they might have been removed for streaming)
	if (!ObjectSaveContext.IsCooking() && !HasSaveableContent())
	{
		// Nothing worth saving so exclude it from the save.
		SetFlags(RF_Transient);
		RootComponent->SetFlags(RF_Transient);
	}
}

void ALevelEntity::PostSaveFromRoot(FObjectPostSaveRootContext ObjectSaveContext)
{
	Super::PostSaveFromRoot(ObjectSaveContext);
	GetLevelEntity()->PostSaveFromRoot(ObjectSaveContext);

	// Undoes PreSaveFromRoot leaving the actor out of the save.
	ClearTransientFlags();
}

TArray<TObjectPtr<verse::entity>> ALevelEntity::GetEntities(bool bSkipInvalid /* = false*/) const
{
	TArray<TObjectPtr<verse::entity>> Results;
	if (LevelEntity)
	{
		FForEachEntityHelper::CopyOwnedEntitiesToArray(GetLevelEntity(), Results, bSkipInvalid);
	}
	return Results;
}

#if WITH_EDITOR

FName ALevelEntity::GetEntityDataStorageTableName()
{
	static FName Name(TEXT("EntityTable"));
	return Name;
}

void ALevelEntity::PreEditChange(FProperty* PropertyAboutToChange)
{
	TGuardValue<bool> SuspendWorldNotificationScope(bSuspendWorldNotification, true);
	Super::PreEditChange(PropertyAboutToChange);
}

void ALevelEntity::PreEditChange(FEditPropertyChain& PropertyChainAboutToChange)
{
	TGuardValue<bool> SuspendWorldNotificationScope(bSuspendWorldNotification, true);
	Super::Super::PreEditChange(PropertyChainAboutToChange);
}

void ALevelEntity::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	TGuardValue<bool> SuspendWorldNotificationScope(bSuspendWorldNotification, true);
	Super::PostEditChangeProperty(PropertyChangedEvent);
}

void ALevelEntity::PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent)
{
	TGuardValue<bool> SuspendWorldNotificationScope(bSuspendWorldNotification, true);
	Super::PostEditChangeProperty(PropertyChangedEvent);
}

void ALevelEntity::PreEditUndo()
{
	TGuardValue<bool> SuspendWorldNotificationScope(bSuspendWorldNotification, true);
	Super::PreEditUndo();
}

void ALevelEntity::PostEditUndo()
{
	TGuardValue<bool> SuspendWorldNotificationScope(bSuspendWorldNotification, true);
	Super::PostEditUndo();
}

void ALevelEntity::SyncProxyForEntity(TNotNull<verse::entity*> Entity, const AEntityProxyActor* OwnerProxy, TNotNull<UWorld*> World, TMap<TObjectPtr<verse::entity>, TObjectPtr<AEntityProxyActor>>& ExistingEntityProxies)
{
	if (!UE::SceneGraph::AreEntityProxyActorsEnabled())
	{
		return;
	}
	
	OwnedObjects.Add(Entity);

	TObjectPtr<AEntityProxyActor> Proxy;
	if (ExistingEntityProxies.RemoveAndCopyValue(Entity, Proxy))
	{
		checkf(Proxy, TEXT("Proxy has been deleted but not its corresponding entity"));
		Proxy->SyncProxyActor(Entity, OwnedObjects);
	}
	else
	{
		// Need to spawn a proxy actor
		FActorSpawnParameters SpawnParameters;
		SpawnParameters.CustomPreSpawnInitialization = [Entity, &OwnedObjects = OwnedObjects](AActor* SpawnedActor)
		{
			AEntityProxyActor* Proxy = Cast<AEntityProxyActor>(SpawnedActor);
			checkf(Proxy, TEXT("Expecting a entity proxy actor"));

			FString VerseName = Verse::Names::UEPropToVerseName(Entity->GetFName());
			if (Proxy->GetName() != VerseName)
			{
				Proxy->SetActorLabel(VerseName, false);
			}

			Proxy->SetupProxyActor(Entity, OwnedObjects);
		};

		// Spawn the proxy actor in the corresponding level 
		SpawnParameters.OverrideLevel = Entity->GetLevel();

		Proxy = World->SpawnActor<AEntityProxyActor>(AEntityProxyActor::StaticClass(), SpawnParameters);
		if (!Proxy)
		{
			// Entity proxy may not be available during editor content loading
			UE_LOGF(LogEntityLevel, Verbose, "Unable to create proxy for %ls", *GetNameSafe(Entity));
		}
		else
		{
			Modify(/*bAlwaysMarkDirty*/false);
			EntityProxies.Add(Entity, Proxy);
		}
	}

	if (Proxy)
	{
		if (UEntitySceneComponent* RootProxy = Cast<UEntitySceneComponent>(Proxy->GetRootComponent()))
		{
			if (!OwnerProxy)
			{
				// In this case we don't have an owner proxy, i.e. we're a top-level entity. We still need to detach
				// from anything if we happen to be attached.
				if (RootProxy->GetAttachParentActor() != nullptr)
				{
					RootProxy->Modify(/*bAlwaysMarkDirty*/false);
					RootProxy->DetachFromComponent(FDetachmentTransformRules::KeepWorldTransform);
				}
			}
			else if (RootProxy->GetAttachParentActor() != OwnerProxy)
			{
				if (UEntitySceneComponent* RootOwnerProxy = Cast<UEntitySceneComponent>(OwnerProxy->GetRootComponent()))
				{
					RootProxy->Modify(/*bAlwaysMarkDirty*/false);
					RootOwnerProxy->Modify(/*bAlwaysMarkDirty*/false);
					
					RootProxy->AttachToComponent(RootOwnerProxy, FAttachmentTransformRules::KeepWorldTransform);
				}
			}
		}
	}

	// Recursively do the same to all sub entities
	FForEachEntityHelper::ForEachEntity(Entity, [this, &Proxy, &World, &ExistingEntityProxies](verse::entity* OwnedEntity)
	{
		SyncProxyForEntity(OwnedEntity, Proxy, World, ExistingEntityProxies);
		return true;
	});
}

void ALevelEntity::SyncEntityProxies()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ALevelEntity::SyncEntityProxies);

	// Prevent any synching during re-instantiation as the state is not good and half updated.
	if (GIsReinstancing)
	{
		return;
	}

	if (UE::SceneGraph::AreEntityProxyActorsEnabled())
	{
		SyncEntityProxiesInternal();
	}
	else if (UE::LevelEntityStatics::bUseOwnedObjects)
	{
		// No proxy actors to sync, but OwnedObjects must still mirror the entity hierarchy.
		RefreshOwnedObjects();
	}
}

void ALevelEntity::RefreshOwnedObjects()
{
	if (!UE::SceneGraphUtil::IsAuthoringEntityData(GetLevelEntity()))
	{
		return;
	}

	OwnedObjects.Reset();
	OwnedObjects.Add(GetLevelEntity());

	// GetEntities only returns the root entities this entity level handles;
	// walk all descendants to gather the complete set of owned entities and their components.
	for (verse::entity* RootEntity : GetEntities())
	{
		FForEachEntityHelper::ForEachEntityAndDescendants(RootEntity, [this](TNotNull<verse::entity*> Entity)
		{
			OwnedObjects.Add(Entity);
			FForEachEntityComponentHelper::ForEachComponent(Entity, [this](TNotNull<verse::component*> Component)
			{
				OwnedObjects.Add(Component);
				return true;
			});
			return true;
		}, /*bIncludeStartingEntity*/ true);
	}
}

void ALevelEntity::SyncEntityProxiesInternal()
{
	if (!UE::SceneGraph::AreEntityProxyActorsEnabled() || !UE::SceneGraphUtil::IsAuthoringEntityData(GetLevelEntity()))
	{
		return;
	}
	
	if(bSynchingProxies)
	{
		return;
	}
	TGuardValue<bool> ScopeGuard(bSynchingProxies, true);

	// Even if we do not create proxy actors, we still need to populate the OwnedObjects list
	if (GPreventTemporaryActorCreation)
	{
		RefreshOwnedObjects();
		return;
	}

	OwnedObjects.Reset();
	OwnedObjects.Add(GetLevelEntity());

	UWorld* World = GetWorld();
	checkf(World, TEXT("Expecting the world to be valid at this point"));

	if (World->bIsTearingDown)
	{
		UE_LOGF(LogEntityLevel, Verbose, "Early exit from SyncEntityProxiesInternal as the world is tearing down");
		return;
	}

	// Loop through all the entities and make sure the proxies still exist or create one
	TMap<TObjectPtr<verse::entity>, TObjectPtr<AEntityProxyActor>> ExistingEntityProxies = EntityProxies;
	TArray<TObjectPtr<verse::entity>> CurrentEntities = GetEntities();

	for (verse::entity* Entity : CurrentEntities)
	{
		checkf(Entity && IsValid(Entity), TEXT("Always expecting a valid entity"));
		SyncProxyForEntity(Entity, nullptr, World, ExistingEntityProxies);
	}
	// Sanity check. Not perfect since it wouldn't catch errors that cancel out, but better than nothing.
	ensureMsgf(GetEntities().Num() == CurrentEntities.Num(),
				TEXT("SyncProxyForEntity should not change number of entities in the level."));

    // Here we make sure the parent of all owned entities is set to avoid problems when syncing proxies.
    // After reinstancing we might end up with hierarchies where the owned entities are set
    // but parents pointers are not (those are not serialized and require entity to be initialized).
    // So depending on the order in which the "dangling" proxies are processed we might destroy some child
    // entities first and they won't be able to remove themselves from their parent.
	for (const auto& Pair : ExistingEntityProxies)
	{
		if (verse::entity* Entity = Pair.Key)
		{
			FForEachEntityHelper::ForEachEntity(Entity, [Entity](verse::entity* Child)
				{
					if (Child)
					{
						Child->Parent = Entity;
					}
					return true;
				}, EEntityIterationFlags::SkipValidCheck);
		}
	}

	// Fail-safe code, keeping proxies and entities in sync and destroy any proxies that does not have a corresponding entity
	for (const auto& Pair : ExistingEntityProxies)
	{
		const verse::entity* Entity = Pair.Key;
		AEntityProxyActor* Proxy = Pair.Value;
		Modify(/*bAlwaysMarkDirty*/false);
		EntityProxies.Remove(Entity);
		DestroyProxyActor(Proxy);
	}
}

void ALevelEntity::RemoveProxiesForEntityAndDescendants(TNotNull<verse::entity*> Entity, bool bKeepProxy, bool bResetNotificationState)
{
	if (!UE::SceneGraph::AreEntityProxyActorsEnabled())
	{
		return;
	}

	constexpr bool bSkipValidCheck = WITH_EDITOR;
	FForEachEntityHelper::ForEachEntity(Entity, [this, bKeepProxy, bResetNotificationState](verse::entity* OwnedEntity)
	{
		if (OwnedEntity)
		{
			RemoveProxiesForEntityAndDescendants(OwnedEntity, bKeepProxy, bResetNotificationState);
		}
		return true;
	}, bSkipValidCheck ? EEntityIterationFlags::SkipValidCheck : EEntityIterationFlags::None);

	if (bResetNotificationState)
	{
		Entity->NotificationState = EEntityNotificationState::Created;
	}

	// Find the proxy and reset it
	if (TObjectPtr<AEntityProxyActor>* ProxyPtrRef = EntityProxies.Find(Entity))
	{
		TObjectPtr<AEntityProxyActor> ProxyPtr = *ProxyPtrRef;
		ProxyPtr->ResetProxyActor();
		EntityProxies.Remove(Entity);
		if (!bKeepProxy)
		{
			UWorld* World = GetWorld();
			checkf(World, TEXT("Expecting the world to be valid at this point"));
			DestroyProxyActor(ProxyPtr);
		}
	}
}

void ALevelEntity::HandleObjectsReplaced(const TMap<UObject*, UObject*>& OldToNewInstanceMap)
{
	if (UWorld* World = GetWorld())
	{
		TArray<verse::entity*> EntitiesToTearDown;
		TArray<verse::component*> ComponentsToTearDown;

		for(TMap<UObject*, UObject*>::TConstIterator Itr(OldToNewInstanceMap); Itr; ++Itr)
		{
			UObject* OldObject = Itr.Key();
			const UObject* NewObject = Itr.Value();
			
			bool bOldObjectOwned;
			if (UE::LevelEntityStatics::bUseOwnedObjects)
			{
				bOldObjectOwned = OldObject && (OwnedObjects.Contains(OldObject) || OldObject->IsIn(this));
			}
			else
			{
				bOldObjectOwned = OldObject && (IsVerseObjectInLevel(OldObject) || OldObject->IsIn(this));
			}
			
			UE_LOGF(LogEntityLevel, Verbose, "HandleObjectReplaced: Old: %ls(0x%p) New: %ls(0x%p) %ls by %ls(0x%p) in World %ls(0x%p)", 
				*GetNameSafe(OldObject), OldObject, 
				*GetNameSafe(NewObject), NewObject, 
				bOldObjectOwned ? TEXT("Owned") : TEXT("NotOwned"),
				*GetName(), this,
				*World->GetName(), World);

			// Only managed owned entities
			// Either the object is in the tracked list of owned object
			// Or level editor is one of its outer
			if(!bOldObjectOwned)
			{
				continue;
			}

			if (!UE::LevelEntityStatics::bUseOwnedObjects)
			{
				// Record that this old object belongs to this level so HandleObjectsReInstantiated
				// can determine ownership without walking the entity parent chain (which doesn't
				// work on newly created objects whose parent pointer hasn't been established yet).
				ObjectsInLevelPendingReInstantiation.Add(OldObject);
			}
			// Cast might not work as we are in the middle of replacing all classes from verse compiler
			if (OldObject->GetClass()->IsChildOf<verse::entity>() ||
				OldObject->GetClass()->IsChildOf(PrevEntityClass) )
			{
				verse::entity* ReplacedEntity = static_cast<verse::entity*>(OldObject); // Need c++ cast as the class has been replaced and Cast<> will return null
				if (ReplacedEntity->NotificationState != EEntityNotificationState::TearedDown)
				{
					UE_LOGF(LogEntityLevel, Verbose, "Tearing down Entity %ls(0x%p), replaced by %ls(0x%p)", *GetNameSafe(OldObject), OldObject, *GetNameSafe(NewObject), NewObject);
					EntitiesToTearDown.Add(ReplacedEntity);
				}
				// Support deleted objects during reinstantiation
				if (!NewObject)
				{
					EntityProxies.Remove(ReplacedEntity);
				}
			}
			// Cast might not work as we are in the middle of replacing all classes from verse compiler
			else if (OldObject->GetClass()->IsChildOf<verse::component>() ||
					 OldObject->GetClass()->IsChildOf(PrevComponentClass))
			{
				verse::component* ReplacedComp = static_cast<verse::component*>(OldObject); // Need c++ cast as the class has been replaced and Cast<> will return null
				if (ReplacedComp->NotificationState != EEntityNotificationState::TearedDown)
				{
					UE_LOGF(LogEntityLevel, Verbose, "Tearing down Component %ls(0x%p), replaced by %ls(0x%p)", *GetNameSafe(OldObject), OldObject, *GetNameSafe(NewObject), NewObject);
					ComponentsToTearDown.Add(ReplacedComp);
				}
			}
			else if (UE::FPropertyBagRepository::IsPropertyBagPlaceholderObject(OldObject))
			{
				using namespace UE::Editor::DataStorage;

				// A placeholder-typed object is being replaced by some other object; make sure we clean up the reference in TEDS, as the placeholder object will be destroyed.
				ICompatibilityProvider* DataStorageCompatibility = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
				if (DataStorageCompatibility)
				{
					DataStorageCompatibility->RemoveCompatibleObject(OldObject);
				}
			}
		}

		UE::EntityReInstancingHelpers::TearDownReplaced(ComponentsToTearDown, EntitiesToTearDown,
			[World](verse::component* ReplacedComp) { ReplacedComp->TearDownForReInstantiation(World); },
			[World](verse::entity* ReplacedEntity) { ReplacedEntity->TearDownForReInstantiation(World); });
	}
}

void ALevelEntity::HandleObjectsReInstantiated(const TMap<UObject*, UObject*>& OldToNewInstanceMap)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("VerseIteration/OnReinst_ALevelEntity");
	if (UWorld* World = GetWorld())
	{
		TSet<TNotNull<verse::entity*>> EntitiesToReboot;
		for (const auto& ReplacedPair : OldToNewInstanceMap)
		{
			UObject* NewObject = ReplacedPair.Value;
			UObject* OldObject = ReplacedPair.Key;

			// Only managed owned entities/components
			// Either the object is in the tracked list of owned object
			// Or level editor is one of its outer
			if (UE::LevelEntityStatics::bUseOwnedObjects)
			{
				if ( (!NewObject || (!OwnedObjects.Contains(NewObject) && !NewObject->IsIn(this))) &&
					 (!OldObject || (!OwnedObjects.Contains(OldObject) && !OldObject->IsIn(this))) )
				{
					continue;
				}
			}
			else
			{
				// Use the set populated during HandleObjectsReplaced to determine ownership.
				// We cannot walk the entity parent chain here because newly created objects
				// are in Created/ReInstantiated state and GetParentNative() returns null.
				if (!ObjectsInLevelPendingReInstantiation.Contains(OldObject) &&
					(!NewObject || !NewObject->IsIn(this)))
				{
					continue;
				}
			}

			if (!IsValid(NewObject))
			{
				UE_LOGF(LogEntityLevel, Verbose, "Replacing object %ls(0x%p) is not valid", *GetNameSafe(NewObject), NewObject);
				continue;
			}

			if (verse::entity* NewEntity = Cast<verse::entity>(NewObject))
			{
				UE_LOGF(LogEntityLevel, Verbose, "Reinstantiated Entity %ls(0x%p), replaced by %ls(0x%p)", *GetNameSafe(OldObject), OldObject, *GetNameSafe(NewEntity), NewEntity);

				// Note: The old object may be a placeholder type rather than an entity type. In that case we are replacing the placeholder-typed object with a valid entity.
				checkf(!OldObject->IsA<verse::entity>() || Cast<verse::entity>(OldObject)->NotificationState == EEntityNotificationState::TearedDown, TEXT("Entity is in an unexpected state (%s). Expected the entity to be TearedDown by now."), *UEnum::GetValueAsString(CastChecked<verse::entity>(OldObject)->NotificationState));
				checkf(NewEntity->NotificationState == EEntityNotificationState::Created, TEXT("Entity is in an unexpected state (%s). Expecting the new reinstantiated entity to be Created by now."), *UEnum::GetValueAsString(NewEntity->NotificationState));
				NewEntity->NotificationState = EEntityNotificationState::ReInstantiated;

				EntitiesToReboot.Add(NewEntity);
			}
			else if(verse::component* NewComponent = Cast<verse::component>(NewObject))
			{
				UE_LOGF(LogEntityLevel, Verbose, "Reinstantiated Component %ls(0x%p), replaced by %ls(0x%p)", *GetNameSafe(OldObject), OldObject, *GetNameSafe(NewComponent), NewComponent);

				// Note: The old object may be a placeholder type rather than a component type. In that case we are replacing the placeholder-typed object with a valid component.
				checkf(!OldObject->IsA<verse::component>() || Cast<verse::component>(OldObject)->NotificationState == EEntityNotificationState::TearedDown, TEXT("Component is in an unexpected state (%s). Expected the component to be TearedDown by now."), *UEnum::GetValueAsString(CastChecked<verse::component>(OldObject)->NotificationState));
				checkf(NewComponent->NotificationState == EEntityNotificationState::Created, TEXT("Component is in an unexpected state (%s). Expecting the new reinstantiated component to be Created by now."), *UEnum::GetValueAsString(NewComponent->NotificationState));
				NewComponent->NotificationState = EEntityNotificationState::ReInstantiated;

				if (IsValid(NewComponent->GetOuter()))
				{
					// The outer is not necessary an entity, (ex:having an array of components in any other object.
					if (verse::entity* OwningEntity = UE::LevelEntityUtils::RetrieveComponentOwningEntity(NewComponent))
					{
						EntitiesToReboot.Add(OwningEntity);
					}
					else
					{
						UE_LOGF(LogEntityLevel, Verbose, "Reinstantiated Component %ls(0x%p) SKIPPED outer %ls(0x%p) is not an entity", *GetNameSafe(NewComponent), NewComponent, *GetNameSafe(NewComponent->GetOuter()), NewComponent->GetOuter() );
					}
				}
				else
				{
					UE_LOGF(LogEntityLevel, Verbose, "Reinstantiated Component %ls(0x%p) SKIPPED invalid Outer %ls(0x%p)", *GetNameSafe(NewComponent), NewComponent, *GetNameSafe(NewComponent->GetOuter()), NewComponent->GetOuter() );
				}
			}
			else if (UE::FPropertyBagRepository::IsPropertyBagPlaceholderObject(NewObject))
			{
				// Note: In this case we are replacing an entity or component with a placeholder-typed object (e.g. because the old object's type may no longer be available). This means it was reinstanced as an opaque property bag.
				UE_CLOGF(OldObject->IsA<verse::entity>(), LogEntityLevel, Verbose, "Reinstantiated Entity %ls(0x%p), replaced by placeholder object %ls(0x%p)", *GetNameSafe(OldObject), OldObject, *GetNameSafe(NewObject), NewObject);
				UE_CLOGF(OldObject->IsA<verse::component>(), LogEntityLevel, Verbose, "Reinstantiated Component %ls(0x%p), replaced by placeholder object %ls(0x%p)", *GetNameSafe(OldObject), OldObject, *GetNameSafe(NewObject), NewObject);

				// If we've replaced an owned entity or component with a placeholder-typed object, we need to reboot its owner as well in order to re-sync actor proxies, etc.
				if (verse::entity* OuterEntity = Cast<verse::entity>(NewObject->GetOuter()))
				{
					checkf(!OldObject->IsA<verse::entity>() || Cast<verse::entity>(OldObject)->NotificationState == EEntityNotificationState::TearedDown, TEXT("Entity is in an unexpected state (%s). Expected the entity to be TearedDown by now."), *UEnum::GetValueAsString(CastChecked<verse::entity>(OldObject)->NotificationState));
					checkf(!OldObject->IsA<verse::component>() || Cast<verse::component>(OldObject)->NotificationState == EEntityNotificationState::TearedDown, TEXT("Component is in an unexpected state (%s). Expected the component to be TearedDown by now."), *UEnum::GetValueAsString(CastChecked<verse::component>(OldObject)->NotificationState));

					EntitiesToReboot.Add(OuterEntity);
				}
			}
		}

		// Reboot entities
		bool bNeedsSyncProxy = false;
		{
			auto RebootEntity = [this, &World](TNotNull<verse::entity*> EntityToReboot, TNotNull<verse::entity*> ParentEntity)
			{
				const EEntityNotificationState NotificationState = ParentEntity->NotificationState;

				// With partial builds we might be re-instantiating a component but not its parent entity. We need
				// to pull the parent entity through shutdown (but not teardown) so we can properly re-instantiate
				// the whole context along with the re-instantiated components.
				switch (NotificationState)
				{
				case EEntityNotificationState::BeganSimulation:
					EntityToReboot->EndSimulation();
					// Intentional fall through
				case EEntityNotificationState::AddedToScene:
					EntityToReboot->RemovingFromScene(World);
					// Intentional fall through
				case EEntityNotificationState::Initialized:
					EntityToReboot->Uninitialize();
					// Intentional fall through
				case EEntityNotificationState::Created:
					break;
				default:
					break;
				}

				switch (NotificationState)
				{
				case EEntityNotificationState::BeganSimulation:
					EntityToReboot->Initialize(ParentEntity);
					EntityToReboot->AddedToScene(World);
					EntityToReboot->BeginSimulation();
					break;
				case EEntityNotificationState::AddedToScene:
					EntityToReboot->Initialize(ParentEntity);
					EntityToReboot->AddedToScene(World);
					break;
				case EEntityNotificationState::Initialized:
					EntityToReboot->Initialize(ParentEntity);
					break;
				case EEntityNotificationState::Created:
					break;
				default:
					break;
				}
			};

			if (EntitiesToReboot.Num())
			{
				UE::LevelEntityUtils::FilterEntitiesToReboot(EntitiesToReboot);

				verse::entity* LevelEntityPtr = GetLevelEntity();
				if (EntitiesToReboot.Contains(LevelEntityPtr))
				{
					checkf(EntitiesToReboot.Num() == 1, TEXT("Expecting the EntityLevel to be the only one rebooting in this case"))

					if (bEntitiesAddedToScene)
					{
						bool bReadded = false;

						// Find the corresponding parent for this level in the old to new instances
						if (UObject*const* OldLevelEntity = OldToNewInstanceMap.FindKey(LevelEntityPtr))
						{
							verse::entity* OldLevelEntityPtr = (verse::entity*)(*OldLevelEntity);
							// Do not use GetParent() here as it will return null because objects are mark as garbage
							if (verse::entity* Parent = OldLevelEntityPtr->Parent.GetEvenIfUnreachable())
							{
								if (UObject*const* NewParent = OldToNewInstanceMap.Find(Parent))
								{
									verse::entity* NewParentPtr = CastChecked<verse::entity>(*NewParent);
									NewParentPtr->AddEntitiesNative( {LevelEntityPtr} );
									bNeedsSyncProxy = true;
									bReadded = true;
								}
								else
								{
									checkf(IsValid(Parent), TEXT("Expecting non-reinstantiated, valid parent."));
									RebootEntity(LevelEntityPtr, Parent);
									bNeedsSyncProxy = true;
									bReadded = true;
								}
							}
						}
						else if (verse::entity* Parent = LevelEntityPtr->GetParentNative())
						{
							// The level entity was not reinstanced, only one of its components was. It is still in its parent, so reboot it in place.
							RebootEntity(LevelEntityPtr, Parent);
							bNeedsSyncProxy = true;
							bReadded = true;
						}

						ensureMsgf(bReadded, TEXT("Level%s(0x%p) not readded to scene"), *GetNameSafe(LevelEntityPtr), LevelEntityPtr);
					}
				}
				else 
				{ 
					// Since we are during the reboot, we do not have direct access to the Owner. One other way is to iterate through all the owned entities of the outer to find it back.
					auto RetrieveParentEntity = [this](verse::entity* OuterEntity, TNotNull<verse::entity*> Entity, const auto& RetrieveParentEntityFn) -> verse::entity*
					{
						if (OuterEntity)
						{
							if (OuterEntity->ContainsEntity(Entity))
							{
								return OuterEntity;
							}

							verse::entity* FoundParentEntity = nullptr;
							FForEachEntityHelper::ForEachEntity(OuterEntity, [&FoundParentEntity, &Entity, &RetrieveParentEntityFn](TNotNull<verse::entity*> OwnedEntity)
							{
								if (verse::entity* ParentEntity = RetrieveParentEntityFn(OwnedEntity, Entity, RetrieveParentEntityFn))
								{
									FoundParentEntity = ParentEntity;
									return false;
								}
								return true;
							});

							if (FoundParentEntity)
							{
								return FoundParentEntity;
							}
						}
						return GetLevelEntity();
					};

					for(verse::entity* EntityToReboot : EntitiesToReboot)
					{
						UE_LOGF(LogEntityLevel, Verbose, "Rebooting Entity %ls(0x%p)", *GetNameSafe(EntityToReboot), EntityToReboot);

						verse::entity* ParentEntity = RetrieveParentEntity(Cast<verse::entity>(EntityToReboot->GetOuter()), EntityToReboot, RetrieveParentEntity);

						RebootEntity(EntityToReboot, ParentEntity);
					}
					bNeedsSyncProxy = true;
				}
			}

			// SyncEntityProxiesInternal might call back into verse to unregister some components
			if (bNeedsSyncProxy)
			{
				if (UE::SceneGraph::AreEntityProxyActorsEnabled())
				{
					SyncEntityProxiesInternal();
				}
				else if (UE::LevelEntityStatics::bUseOwnedObjects)
				{
					RefreshOwnedObjects();
				}
			}
		}
	}

	if (!UE::LevelEntityStatics::bUseOwnedObjects)
	{
		ObjectsInLevelPendingReInstantiation.Empty();
	}
}

void ALevelEntity::HandleCopiedActors(TArray<AActor*>& ActorsToCopy)
{
	if (UE::SceneGraph::AreEntityProxyActorsEnabled())
	{
		for (AActor* ActorToCopy : ActorsToCopy)
		{
			if (AEntityProxyActor* Proxy = Cast<AEntityProxyActor>(ActorToCopy))
			{
				if (EntityProxies.FindKey(Proxy))
				{
					Proxy->PrepareEntityDuplication();
				}
			}
		}
	}
}

void ALevelEntity::BeforeUndoRedo(const FTransactionContext& TransactionContext)
{
	if (UE::SceneGraph::AreEntityProxyActorsEnabled())
	{
		// Prevent any synchronization of proxies during any undo redo is done
		bSynchingProxies = true;
	}
}

void ALevelEntity::AfterUndoRedo(const FTransactionContext& TransactionContext, const bool bSucceeded)
{
	if (!GetLevelEntity()->GetWorld())
	{
		// This can happen if this LevelEntity is from a PrefabEditor that was closed and then undo/redo-ed.
		// In that case we don't want to sync, since we are practically garbage.
		return;
	}

	if (UE::SceneGraph::AreEntityProxyActorsEnabled())
	{
		bSynchingProxies = false;
		SyncEntityProxies();
	}
	else if (UE::LevelEntityStatics::bUseOwnedObjects)
	{
		// No proxies to resync, but keep the OwnedObjects snapshot consistent with the restored hierarchy.
		RefreshOwnedObjects();
	}
}

// can't use TGuardValue<enum> for ..reasons
struct FGuardClassFlagsHelper
{
	UClass* Class;
	EClassFlags OrgValue;

	FGuardClassFlagsHelper() : Class(nullptr), OrgValue((EClassFlags)0) {}
	FGuardClassFlagsHelper(UClass* InClass) : Class(InClass), OrgValue((EClassFlags)0)
	{
		if (Class)
		{
			OrgValue = InClass->ClassFlags;
		}
	}

	~FGuardClassFlagsHelper()
	{
		if (Class)
		{
			Class->ClassFlags = OrgValue;
		}
	}
};

void ALevelEntity::HandleDeadObjectReferences(const TSet<UClass*>& DeadClasses, const TSet<UObject*>& ActiveInstances, const TSet<UObject*>& TemplateInstances)
{
	TArray<FGuardClassFlagsHelper> ScopedDeadClassFlags;
	auto AddToScopedDeadClassFlags = [&ScopedDeadClassFlags](UClass* DeadClass)
	{
		if (DeadClass && DeadClass->HasAnyClassFlags(CLASS_NewerVersionExists))
		{
			ScopedDeadClassFlags.Emplace(DeadClass);
			DeadClass->ClassFlags &= ~CLASS_NewerVersionExists;
		}
	};

	TArray<ALevelEntity*> ExistingLevelEntityActors;
	GetObjectsOfClass(StaticClass(), (TArray<UObject*>&)ExistingLevelEntityActors, false, RF_ClassDefaultObject);
	auto FindOwningLevelEntityActor = [&ExistingLevelEntityActors](UObject* Object)
	{
		ALevelEntity* OwningLevelEntityActor = nullptr;
		for (ALevelEntity* ExistingLevelEntityActor : ExistingLevelEntityActors)
		{
			if (UE::LevelEntityStatics::bUseOwnedObjects)
			{
				if (ExistingLevelEntityActor->OwnedObjects.Contains(Object) || Object->IsIn(ExistingLevelEntityActor))
				{
					OwningLevelEntityActor = ExistingLevelEntityActor;
					break;
				}
			}
			else
			{
				if (ExistingLevelEntityActor->IsVerseObjectInLevel(Object) || Object->IsIn(ExistingLevelEntityActor))
				{
					OwningLevelEntityActor = ExistingLevelEntityActor;
					break;
				}
			}
		}
		return OwningLevelEntityActor;
	};

	TMap<verse::entity*, ALevelEntity*> DeadEntities;
	TSet<UWorld*> WorldsWithDeadEntities;
	auto CleanupDeadReferences = [&AddToScopedDeadClassFlags, &FindOwningLevelEntityActor, &DeadEntities, &WorldsWithDeadEntities](const TSet<UObject*>& DeadObjects)
	{
		for (UObject* DeadInstance : DeadObjects)
		{
			ALevelEntity* OwningLevelEntityActor = FindOwningLevelEntityActor(DeadInstance);

			// Cast might not work as we are in the middle of replacing all classes from verse compiler
			if (DeadInstance->GetClass()->IsChildOf<verse::entity>() ||
				DeadInstance->GetClass()->IsChildOf(PrevEntityClass))
			{
				verse::entity* DeadEntity = static_cast<verse::entity*>(DeadInstance);

				// Defer disposal of dead entities until after all components have been processed.
				DeadEntities.Add(DeadEntity, OwningLevelEntityActor);
				if (OwningLevelEntityActor)
				{
					WorldsWithDeadEntities.Add(OwningLevelEntityActor->GetWorld());
				}
			}
			// Cast might not work as we are in the middle of replacing all classes from verse compiler
			else if (DeadInstance->GetClass()->IsChildOf<verse::component>() ||
					 DeadInstance->GetClass()->IsChildOf(PrevComponentClass))
			{
				verse::component* DeadComponent = static_cast<verse::component*>(DeadInstance);

				// Remove this component only if its owning entity is not also a dead instance. This ensures that any dead references are removed.
				if (!DeadObjects.Contains(DeadComponent->GetOuter()))
				{
					if (verse::entity* OwningEntity = UE::LevelEntityUtils::RetrieveComponentOwningEntity(DeadComponent))
					{
						// Temporarily clear the dead class flag so that script code can be run during cleanup.
						AddToScopedDeadClassFlags(DeadComponent->GetClass());

						// Remove this component from its owning entity.
						OwningEntity->RemoveComponentInternal(DeadComponent);

						// Ensure that component proxies no longer hold a reference to the dead instance. Otherwise, this can result in warnings to the message log.
						if (AEntityProxyActor* EntityProxy = OwningLevelEntityActor ? OwningLevelEntityActor->GetEntityProxyFromEntity(OwningEntity) : nullptr)
						{
							TArray<UEntityProxyActorComponent*, TInlineAllocator<5>> ProxyComponents;
							EntityProxy->GetComponents(ProxyComponents);
							for (UEntityProxyActorComponent* ProxyComponent : ProxyComponents)
							{
								if (ProxyComponent && ProxyComponent->GetEntityComponent() == DeadComponent)
								{
									ProxyComponent->ResetProxyComponent();
									break;
								}
							}
						}
					}
				}
			}
		}
	};
	CleanupDeadReferences(ActiveInstances);
	CleanupDeadReferences(TemplateInstances);

	for (UWorld* WorldWithDeadEntities : WorldsWithDeadEntities)
	{
		UE::SceneGraphAPI::BeginBatchOperation(WorldWithDeadEntities);
	}

	{
		UE::SceneGraphAPI::FScopedEntityReferenceCleanup ReferenceCleanup;

		// Destroy all dead entity instances. This ensures that they are no longer referenced by the level/proxy, as those references will otherwise be set to NULL.
		for (auto& DeadEntityPair : DeadEntities)
		{
			verse::entity* DeadEntity = DeadEntityPair.Key;
			ALevelEntity* OwningLevelEntityActor = DeadEntityPair.Value;

			// Temporarily clear the dead class flag so that script code can be run during cleanup. Also include any owned entity/component class types that may also be dead.
			AddToScopedDeadClassFlags(DeadEntity->GetClass());

			constexpr bool bSkipValidCheck = WITH_EDITOR;
			FForEachEntityHelper::ForEachEntity(DeadEntity, [&DeadClasses, &AddToScopedDeadClassFlags](const verse::entity* Entity)
			{
				if (Entity)
				{
					UVerseClass* EntityClass = Cast<UVerseClass>(Entity->GetClass());
					if (EntityClass && DeadClasses.Contains(EntityClass))
					{
						AddToScopedDeadClassFlags(EntityClass);
					}
				}

				return true;
			}, bSkipValidCheck ? EEntityIterationFlags::SkipValidCheck : EEntityIterationFlags::None);

			FForEachEntityComponentHelper::ForEachComponent(DeadEntity, [&DeadClasses, &AddToScopedDeadClassFlags](const verse::component* Component)
			{
				if (Component)
				{
					UVerseClass* ComponentClass = Cast<UVerseClass>(Component->GetClass());
					if (ComponentClass && DeadClasses.Contains(ComponentClass))
					{
						AddToScopedDeadClassFlags(ComponentClass);
					}
				}

				return true;
			}, bSkipValidCheck ? EEntityIterationFlags::SkipValidCheck : EEntityIterationFlags::None);

			if (OwningLevelEntityActor)
			{
				// Intentionally using the "internal" method here b/c we don't want to sync proxies in this case, which would otherwise try to mutate dead components we've already disposed of (see above).
				OwningLevelEntityActor->DestroyEntityInternal(DeadEntity, OwningLevelEntityActor->GetEntityProxyFromEntity(DeadEntity), /*bKeepProxy*/true, ReferenceCleanup);
			}
			else if (verse::entity* ParentEntity = DeadEntity->GetParentNative())
			{
				UE::SceneGraphAPI::RemoveOwnedEntity(ParentEntity, DeadEntity);
			}
		}

		for (UWorld* WorldWithDeadEntities : WorldsWithDeadEntities)
		{
			UE::SceneGraphAPI::EndBatchOperation(WorldWithDeadEntities);
		}
	}

	// Restore the dead class flags before running GC.. there's a side effect in the dtor of the entries of
	// this array and it deref's a uobject (uclass)
	ScopedDeadClassFlags.Empty();

	// Do a GC pass to clean up any "TRASH_" objects that are marked as garbage. Otherwise, the user will see some extra verbose warning messages from the Verse subsystem about the remaining artifacts.
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
}

void ALevelEntity::HandleOnVerseBuildStarted(const TSharedRef<FSolBuildResults>&)
{
	// Take a snapshot of the classes before they changed so that we can check against those during a reinstantiation of a verse build
	PrevEntityClass = verse::entity::StaticClass();
	PrevComponentClass = verse::component::StaticClass();
}

bool ALevelEntity::IsVerseObjectInLevel(const UObject* ObjectIn) const
{
	// Note that this has to be safe to call during verse recompilation, and should not use Cast

	if (!ObjectIn || !LevelEntity)
	{
		return false;
	}

	UClass* ObjectClass = ObjectIn->GetClass();
	if (!ensure(ObjectClass))
	{
		return false;
	}

	const verse::entity* Entity = nullptr;

	// If the object is a component, then it is a part of an entity
	// Use the same code below to walk up entity hierarchy to find if it is in this level
	if (ObjectClass->IsChildOf<verse::component>()
		|| (PrevComponentClass && ObjectClass->IsChildOf(PrevComponentClass)))
	{
		Entity = static_cast<const verse::component*>(ObjectIn)->GetEntity();
	}
	else if (ObjectClass->IsChildOf<verse::entity>()
		|| (PrevEntityClass && ObjectClass->IsChildOf(PrevEntityClass)))
	{
		Entity = static_cast<const verse::entity*>(ObjectIn);
	}

	const int32 SanityCheckLimit = 10000;
	int32 SanityCheckCount = 0;
	while (Entity && ensure(SanityCheckCount++ < SanityCheckLimit))
	{
		if (Entity == LevelEntity)
		{
			return true;
		}
		Entity = Entity->GetParentNative();
	}
	return false;
}

#endif // WITH_EDITOR

void ALevelEntity::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);

	ALevelEntity* thisPtr = (ALevelEntity*)InThis;
	check(thisPtr);

#if WITH_EDITORONLY_DATA
	Collector.AddReferencedObjects(thisPtr->EntityProxies, thisPtr);
	Collector.AddReferencedObjects(thisPtr->OwnedObjects, thisPtr);
#endif // WITH_EDITORONLY_DATA
}

ALevelEntity* ALevelEntity::GetLevelEntityActor(TNotNull<const ULevel*> InLevel)
{
	TArray<ALevelEntity*> ExistingLevelEntityActors;
	GetObjectsOfClass(ALevelEntity::StaticClass(), (TArray<UObject*>&)ExistingLevelEntityActors, false, RF_ClassDefaultObject);

	for (ALevelEntity* ExistingLevelEntityActor : ExistingLevelEntityActors)
	{
		// If the existing level is marked for garbage collection, we discard it and rename it to avoid unique name errors.
		// NOTE: We're doing this to avoid unique name errors during object spawn, when calling GetOrCreateLevelEntitys
		// right after an LevelEntity was just garbage collected (e.g., during replay scrubbing).
		if (ExistingLevelEntityActor->HasAnyInternalFlags(EInternalObjectFlags::Garbage))
		{
			const FName Name = ExistingLevelEntityActor->GetFName();
			if (Name == UE::LevelEntityStatics::LevelEntityName || Name == UE::LevelEntityStatics::LevelEntityName_DEPRECATED )
			{
				const FName StaleObjectName = MakeUniqueObjectName(ExistingLevelEntityActor->GetOuter(), ALevelEntity::StaticClass(), UE::LevelEntityStatics::StaleLevelEntityName);
				ExistingLevelEntityActor->Rename(*StaleObjectName.ToString(), nullptr, REN_DontCreateRedirectors);
			}

			continue;
		}

		if (ExistingLevelEntityActor->IsInLevel(InLevel))
		{
			return ExistingLevelEntityActor;
		}
	}

	return nullptr;
}

ALevelEntity* ALevelEntity::GetLevelEntityActor(TNotNull<const verse::entity*> InEntity)
{
	ULevel* OuterLevel = InEntity->GetLevel();
	return OuterLevel ? GetLevelEntityActor(OuterLevel) : nullptr;
}


TNotNull<ALevelEntity*> ALevelEntity::GetLevelEntityActorChecked(TNotNull<const verse::entity*> InEntity)
{	
	ALevelEntity* LevelEntityActor = GetLevelEntityActor(InEntity);
	check(LevelEntityActor);
	return LevelEntityActor;
}

#if WITH_EDITOR

AEntityProxyActor* ALevelEntity::GetEntityProxyFromUObject(const UObject* PossibleEntity)
{
	if (!PossibleEntity)
	{
		return nullptr;
	}

	// The object passed might not cast to a entity as we might be in the middle of reinstantiation.
	if (PossibleEntity->GetClass()->IsChildOf<verse::entity>() ||
		PossibleEntity->GetClass()->IsChildOf(PrevEntityClass))
	{
		// Using a static_cast because the entity might be in a reinstantiated state.
		const verse::entity* Entity = static_cast<const verse::entity*>(PossibleEntity);

		// Find the root entity, dont not use GetRootEntity nor GetParentNative for the same above reason
		const verse::entity* RootEntity = Entity;
		while (RootEntity && !RootEntity->IsRootEntity())
		{
			if (verse::entity* Parent = RootEntity->Parent.Get() ? RootEntity->Parent.Get() : Cast<verse::entity>(RootEntity->RestoreParent))
			{
				RootEntity = Parent;
			}
			else
			{
				break;
			}
		}

		if (ULevel* Level = RootEntity ? RootEntity->GetTypedOuter<ULevel>() : nullptr)
		{
			if (ALevelEntity* LevelEntity = GetLevelEntityActor(Level))
			{
				return LevelEntity->GetEntityProxyFromEntity(Entity);
			}
		}
	}

	return nullptr;
}

#endif // WITH_EDITOR

TNotNull<ALevelEntity*> ALevelEntity::GetOrCreateLevelEntityActor(TNotNull<ULevel*> InLevel)
{
	ULevel* TargetLevel = InLevel;

	// Resolve streaming cell levels to their persistent level
	if (TargetLevel->IsWorldPartitionRuntimeCell())
	{
		if (ULevelStreaming* LevelStreaming = ULevelStreaming::FindStreamingLevel(TargetLevel))
		{
			if (UWorld* StreamingWorld = LevelStreaming->GetStreamingWorld())
			{
				TargetLevel = StreamingWorld->PersistentLevel;
			}
		}
	}

	// see if there is one already and we've missed it somehow
	if (ALevelEntity* ExistingLevelEntityActor = GetLevelEntityActor(TargetLevel))
	{
		return ExistingLevelEntityActor;
	}

	UWorld* InWorld = TargetLevel->GetWorld();
	check(InWorld);

	FActorSpawnParameters SpawnParameters;
	SpawnParameters.Name = UE::LevelEntityStatics::LevelEntityName; // Use a fixed name so that dynamically created ALevelEntity's have a consistent name between the editor/server/client
	SpawnParameters.NameMode = FActorSpawnParameters::ESpawnActorNameMode::Required_ErrorAndReturnNull;
	SpawnParameters.OverrideLevel = TargetLevel;
	// Transient while it spawns, so the content the spawn itself adds (a streamed level's transform component) doesn't dirty the level
	SpawnParameters.ObjectFlags = RF_Transient;
#if WITH_EDITOR
	SpawnParameters.bHideFromSceneOutliner = true;
#endif
	ALevelEntity* LevelEntity = nullptr;
	{
		// Keep the spawn out of the caller's transaction. The actor spawn adds the level_entity, which is already transactional, to the scene.
		// Undo would restore its uninitialised state and leave it out of the scene.
		TGuardValue<ITransaction*> NoUndo(GUndo, nullptr);
		LevelEntity = InWorld->SpawnActor<ALevelEntity>(StaticClass(), SpawnParameters);
	}
	checkf(LevelEntity, TEXT("Failed to create a LevelEntity for '%s'"), *TargetLevel->GetPathName());

	// Subsequent changes need to be part of the transactions, so enable it
	LevelEntity->SetFlags(RF_Transactional);

	// From here on content added to the level entity dirties the level. PreSave leaves the actor out of saves while it has none.
	LevelEntity->ClearTransientFlags();

	UE_LOGF(LogEntityLevel, Verbose, "Creation of ALevelEntity:%ls(0x%p) in Level:%ls(0x%p) with Outer:%ls(0x%p) and World:%ls(0x%p)",
		*GetNameSafe(LevelEntity), LevelEntity,
		*GetNameSafe(TargetLevel), TargetLevel,
		*GetNameSafe(TargetLevel->GetOuter()), TargetLevel->GetOuter(),
		*GetNameSafe(InWorld), InWorld);

	return LevelEntity;
}

verse::simulation_entity* ALevelEntity::GetSimulationEntity(TNotNull<ULevel*> InLevel)
{
	if (ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(InLevel))
	{
		TNotNull<verse::entity*> LevelEntity = LevelEntityActor->GetLevelEntity();
		return ASimulationEntity::GetSimulationEntity(LevelEntity);
	}

	return nullptr;
}

#if WITH_EDITOR
ALevelEntity::FOnEntityCreated& ALevelEntity::OnEntityCreated()
{
	static FOnEntityCreated EntityCreatedEvent;
	return EntityCreatedEvent;
}
#endif // WITH_EDITOR

TNotNull<verse::entity*> ALevelEntity::CreateEntity(const UE::SceneGraphUtil::FCreateEntityParams& InParams)
{
	verse::entity* ParentEntity = (IsValid(InParams.ParentEntity) ? InParams.ParentEntity : NotNullGet(GetLevelEntity()));
	bool bForceExactName = false;
	TNotNull<verse::entity*> NewEntity = CreateEntityInternal(InParams.EntityType.Get(), ParentEntity, InParams.InitialTransform.GetPtrOrNull(), InParams.TransformedElements, InParams.ProxyActor, InParams.EntityName, InParams.EntityFlags, bForceExactName, InParams.EnableReplication, InParams.NameGenerator);
	
	if (ParentEntity && !ParentEntity->IsRootEntity())
	{
		UE::SceneGraphAPI::AddEntity(ParentEntity, NewEntity);
	}
	else
	{
		AddEntityInternal(NewEntity, InParams.ProxyActor);
	}
#if WITH_EDITOR
	SyncEntityProxies();
	OnEntityCreated().Broadcast(NewEntity);
#endif // WITH_EDITOR
	return NewEntity;
}

TNotNull<verse::entity*> ALevelEntity::DuplicateEntity(TNotNull<const verse::entity*> SourceEntity, AEntityProxyActor* DestProxy, FName NameOverride)
{
	verse::entity* ParentEntity = SourceEntity->GetParentNative();
#if WITH_EDITORONLY_DATA
	if (!IsValid(ParentEntity))
	{
		// Try the RestoreParent that was saved in the paste buffer
		ParentEntity = SourceEntity->GetRestoreParent();
	}
#endif // WITH_EDITORONLY_DATA
	const bool bIsSubEntity = IsValid(ParentEntity) && !ParentEntity->IsRootEntity();
	UObject* Outer = bIsSubEntity ? (UObject*)ParentEntity : (UObject*)this;

	verse::entity* NewEntity = UE::LevelEntityUtils::DuplicateEntityTree(SourceEntity, Outer, NameOverride);

#if WITH_EDITOR
	if (UE::SceneGraph::AreEntityProxyActorsEnabled())
	{
		if (DestProxy)
		{
			DestProxy->SetupProxyActor(NewEntity, OwnedObjects);
		}
	}
#endif // WITH_EDITOR

	if (bIsSubEntity)
	{
#if WITH_EDITOR
		// Maybe also EEntityProxyFeature::UndoRedo...
		if (UE::SceneGraph::AreEntityProxyActorsEnabled())
		{
			if (DestProxy)
			{
				Modify(/*bAlwaysMarkDirty*/false);
				EntityProxies.Add(NewEntity, DestProxy);
			}
		}
#endif // WITH_EDITOR
		UE::SceneGraphAPI::AddEntity(ParentEntity, NewEntity);
	}
	else
	{
		AddEntityInternal(NewEntity, DestProxy);
	}

#if WITH_EDITOR
	SyncEntityProxies();
	OnEntityCreated().Broadcast(NewEntity);
#endif // WITH_EDITOR
	return NewEntity;
}

TNotNull<verse::entity*> ALevelEntity::DuplicateEntityAsSibling(TNotNull<const verse::entity*> SourceEntity, FName NameOverride)
{
#if WITH_EDITOR
	verse::entity* ParentEntity = SourceEntity->GetParentNative();
	if (IsValid(ParentEntity) && !ParentEntity->IsRootEntity() && !SourceEntity->GetLevel() && UE::SceneGraphUtil::IsAuthoringEntityData(SourceEntity))
	{
		TNotNull<verse::entity*> NewEntity = UE::LevelEntityUtils::DuplicateEntityTree(SourceEntity, ParentEntity, NameOverride);
		UE::SceneGraphAPI::AddEntity(ParentEntity, NewEntity);

		// Outside a world, AddEntity only caches the copy's parent, but undo reads every descendant's.
		FForEachEntityHelper::ForEachEntityAndDescendants(NewEntity, [](TNotNull<verse::entity*> Descendant)
		{
			Descendant->SetParentInternal(CastChecked<verse::entity>(Descendant->GetOuter()));
			return true;
		}, /*bIncludeStartingEntity=*/ false);

		return NewEntity;
	}
#endif // WITH_EDITOR

	return GetLevelEntityActorChecked(SourceEntity)->DuplicateEntity(SourceEntity, /*DestProxy=*/ nullptr, NameOverride);
}

void ALevelEntity::RenameDuplicatedEntityTree(TNotNull<verse::entity*> Entity, AEntityProxyActor* DestProxy, UObject* Outer, FName NameOverride)
{
	// Don't rename inherited descendants, otherwise the name-based archetype-chain will break.
	bool bSkipDescendants = UE::SceneGraphUtil::IsPrefabInstanceRoot(Entity);
	UE::LevelEntityUtils::RenameDuplicatedEntityTree(this, Entity, DestProxy, Outer, NameOverride, bSkipDescendants);
}

void ALevelEntity::AssignDuplicatedEntity(TNotNull<verse::entity*> Entity, AEntityProxyActor* DestProxy)
{
#if WITH_EDITORONLY_DATA
	verse::entity* ParentEntity = Entity->GetParentNative();
	if (!IsValid(ParentEntity))
	{
		// Try the RestoreParent that was saved in the paste buffer

		// An LevelEntity with a single entity that is a CDO indicates that we are pasting an entity in the PrefabEditor.
		// In that case, we try to find the parent under that CDO using the relative path.
		// Otherwise, (i.e., LevelEditor) we use the relative path from the package.
		const TArray<TObjectPtr<verse::entity>>& Entities = GetEntities();
		const bool bIsInPrefabEditor = (Entities.Num() == 1 && Entities[0]->HasAnyFlags(RF_ClassDefaultObject));
		UObject* Outer = bIsInPrefabEditor ? (UObject*)Entities[0] : GetPackage();

		ParentEntity = FindObject<verse::entity>(Outer, *Entity->RestoreParentForPaste);

		// If the parent is not found in the PrefabEditor we use the current root.
		if (!IsValid(ParentEntity) && bIsInPrefabEditor)
		{
			ParentEntity = Cast<verse::entity>(Outer);
		}
	}

	// Reset the cached path after to prevent accidental reuse.
	Entity->RestoreParentForPaste.Reset();

	const bool bIsSubEntity = IsValid(ParentEntity) && ParentEntity != GetLevelEntity();

	verse::entity* Outer = bIsSubEntity ? ParentEntity : static_cast<verse::entity*>(GetLevelEntity());

	// Each entity needs a universally unique name within its outer context, to allow multiple users to create
	// entities in parallel without name conflicts. Thus, we rename the whole tree after duplication.
	FName DuplicateNameOverride = UE::EntityNameHelpers::GetEntityNameWithoutGuid(Entity->GetFName());
	DuplicateNameOverride = UE::EntityNameHelpers::MakeIncrementedEntityName(Outer, DuplicateNameOverride.ToString());
	RenameDuplicatedEntityTree(Entity, DestProxy, Outer, DuplicateNameOverride);

	if (bIsSubEntity)
	{
		// Maybe also EEntityProxyFeature::UndoRedo...
		if (UE::SceneGraph::AreEntityProxyActorsEnabled())
		{
			if (DestProxy)
			{
				DestProxy->SetupProxyActor(Entity, OwnedObjects);
				Modify(/*bAlwaysMarkDirty*/false);
				EntityProxies.Add(Entity, DestProxy);
			}
		}

		UE::SceneGraphAPI::AddEntity(ParentEntity, Entity);
#if WITH_EDITOR
		SyncEntityProxies();
#endif // WITH_EDITOR
	}
	else
	{
		// Maybe also EEntityProxyFeature::UndoRedo...
		if (UE::SceneGraph::AreEntityProxyActorsEnabled())
		{
			if (DestProxy)
			{
				DestProxy->SetupProxyActor(Entity, OwnedObjects);
			}
		}

		AddEntity(Entity, DestProxy);
	}
#endif // WITH_EDITOR
}

void ALevelEntity::AddEntity(TNotNull<verse::entity*> Entity, AEntityProxyActor* Proxy)
{
	AddEntityInternal(Entity, Proxy);
#if WITH_EDITOR
	SyncEntityProxies();
#endif // WITH_EDITOR
}

void ALevelEntity::DestroyEntity(TNotNull<verse::entity*> Entity, AEntityProxyActor* Proxy/*= nullptr*/, bool bKeepProxy /*= false*/, UE::SceneGraphAPI::FScopedEntityReferenceCleanup* ReferenceCleanup /*= nullptr*/)
{
#if WITH_EDITOR
	// Before DestroyEntityInternal modifies the owners, so that their undo state includes the loaded entities
	UE::SceneGraphAPI::EnsureExternalEntitiesLoaded(Entity);
#endif

	UE::SceneGraphAPI::FScopedEntityReferenceCleanup TempReferenceCleanup;
	DestroyEntityInternal(Entity, Proxy, bKeepProxy, ReferenceCleanup != nullptr ? *ReferenceCleanup : TempReferenceCleanup);

#if WITH_EDITOR
	SyncEntityProxies();
#endif // WITH_EDITOR
}

#if WITH_EDITOR
void ALevelEntity::DestroyAllEntities()
{
	// Batch every entity's reference cleanup into a single pass when this goes out of scope.
	UE::SceneGraphAPI::FScopedEntityReferenceCleanup ReferenceCleanup;
	for (TObjectPtr<verse::entity> EntityPtr : GetEntities())
	{
		TNotNull<verse::entity*> Entity = EntityPtr.Get();
		DestroyEntityInternal(Entity, GetEntityProxyFromEntity(Entity), /*bKeepProxy*/false, ReferenceCleanup);
	}

	SyncEntityProxies();
}
#endif // #if WITH_EDITOR

bool ALevelEntity::AreEntitiesInScene()
{
	return bEntitiesAddedToScene;
}

void ALevelEntity::SetEntityParent(TNotNull<verse::entity*> Entity, verse::entity* NewParent)
{
	if (!IsValid(Entity))
	{
		return;
	}

	if (!NewParent)
	{
		NewParent = GetLevelEntity();
	}

	checkf(Entity != NewParent, TEXT("Cannot set the Parent entity to be itself!"));

	verse::entity* PrevParent = Entity->GetParentNative();
	if (PrevParent == NewParent)
	{
		return;
	}

	// Remove
	UE::SceneGraphAPI::FBatchOperationScope BatchOperationScope(GetWorld());

	if (PrevParent && !UE::SceneGraphUtil::IsTopRootEntityInWorld(PrevParent))
	{
		UE::SceneGraphAPI::RemoveOwnedEntity(PrevParent, Entity);
	}
	else
	{
		UE::SceneGraphAPI::RemoveOwnedEntity(GetLevelEntity(), Entity);
	}

	// Add
	if (!UE::SceneGraphUtil::IsTopRootEntityInWorld(NewParent))
	{
		UE::SceneGraphAPI::AddEntity(NewParent, Entity);
	}
	else
	{
		UE::SceneGraphAPI::AddEntity(GetLevelEntity(), Entity);
	}
}

void ALevelEntity::NotifyEntityChanged()
{
#if WITH_EDITOR
	SyncEntityProxies();
#endif // WITH_EDITOR
}

verse::entity* ALevelEntity::CreatePrefabFromEntity(TNotNull<verse::entity*> SourceEntity, TNotNull<UEntityPrefab*> Prefab)
{
#if WITH_EDITOR
	if (!ensureMsgf(SourceEntity->GetWorldChecked()->IsEditorWorld(), TEXT("Prefab creation in non-editor worlds is not yet implemented.")))
	{
		return nullptr;
	}

	UE::SceneGraphAPI::FBatchOperationScope BatchOperationScope(GetWorld());

	TStrongObjectPtr<verse::entity> SourceEntityPin(SourceEntity); // Pin it, so it doesn't get gc'd.

	// Keep Owner entity to attach new prefab instance to
	verse::entity* ParentEntity = SourceEntity->GetParentNative();

	// Keep Source entity name in order to name the converted entity properly
	const FName SourceEntityName = SourceEntity->GetFName();

	ETransformElements Elements = ETransformElements::None;
	FTransform SavedTransform;

	// Abort if any owned entities use external packages since we use reinstanciation + copy properties and this will not deal with this properly
	bool bCancelCreation = false;
	FForEachEntityHelper::ForEachEntityAndDescendants(SourceEntity, [&bCancelCreation, SourceEntity](TNotNull<verse::entity*> Descendant)
	{
		ensureAlwaysMsgf(!Descendant->GetSaveOwnedEntitiesAsExternalFiles(), TEXT("Entity %s can't be converted to a prefab, one of it's owned entity %s is saving it's sub entities as external files"), *SourceEntity->GetFullName(), *Descendant->GetFullName());
		if (Descendant->GetSaveOwnedEntitiesAsExternalFiles())
		{
			bCancelCreation = true;
		}
		return true;
	});

	if (bCancelCreation)
	{
		return nullptr;
	}

	// Opened before the source entity is changed, so that undo restores it under its parent with its transform.
	FScopedTransaction CreatePrefabTransaction(LOCTEXT("CreatePrefab", "Prefab"));
	SourceEntity->Modify(/*bAlwaysMarkDirty*/false);

	// Copy Entity tree to asset's CDO
	{
		verse::entity* NewEntityCDO = CastChecked<verse::entity>(Prefab->GeneratedClass->GetDefaultObject());

		if (verse::transform_component* TransComp = SourceEntity->GetComponentByType<verse::transform_component>())
		{
			TransComp->Modify(/*bAlwaysMarkDirty*/false);

			FName UEVerseLocalTransformName = Verse::Names::VersePropToUEFName(TEXT("LocalTransformInternal"));
			FProperty* TransformProperty = verse::transform_component::StaticClass()->FindPropertyByName(UEVerseLocalTransformName);
			checkf(TransformProperty, TEXT("Expecting to have a Transform property"));

			FName UEVerseTranslationName = Verse::Names::VersePropToUEFName(TEXT("Translation"));
			FProperty* TranslationProperty = ::StaticStruct<FVTransform>()->FindPropertyByName(UEVerseTranslationName);
			checkf(TranslationProperty, TEXT("Expecting to have a Translation property"));

			FName UEVerseRotationName = Verse::Names::VersePropToUEFName(TEXT("Rotation"));
			FProperty* RotationProperty = ::StaticStruct<FVTransform>()->FindPropertyByName(UEVerseRotationName);
			checkf(RotationProperty, TEXT("Expecting to have a Rotation property"));

			FName UEVerseForwardVectorName = Verse::Names::VersePropToUEFName(TEXT("Forward"));
			FProperty* ForwardVectorProperty = ::StaticStruct<FVVector3>()->FindPropertyByName(UEVerseForwardVectorName);
			checkf(ForwardVectorProperty, TEXT("Expecting to have a X property"));

			FName UEVerseLeftVectorName = Verse::Names::VersePropToUEFName(TEXT("Left"));
			FProperty* LeftVectorProperty = ::StaticStruct<FVVector3>()->FindPropertyByName(UEVerseLeftVectorName);
			checkf(LeftVectorProperty, TEXT("Expecting to have a Y property"));

			FName UEVerseUpVectorName = Verse::Names::VersePropToUEFName(TEXT("Up"));
			FProperty* UpVectorProperty = ::StaticStruct<FVVector3>()->FindPropertyByName(UEVerseUpVectorName);
			checkf(UpVectorProperty, TEXT("Expecting to have a Z property"));

			// Check if there is any part of the translation is overridden
			FEditPropertyChain TranslationXChain;
			TranslationXChain.AddTail(TransformProperty);
			TranslationXChain.AddTail(TranslationProperty);
			TranslationXChain.AddTail(ForwardVectorProperty);

			FEditPropertyChain TranslationYChain;
			TranslationYChain.AddTail(TransformProperty);
			TranslationYChain.AddTail(TranslationProperty);
			TranslationYChain.AddTail(LeftVectorProperty);

			FEditPropertyChain TranslationZChain;
			TranslationZChain.AddTail(TransformProperty);
			TranslationZChain.AddTail(TranslationProperty);
			TranslationZChain.AddTail(UpVectorProperty);

			if (FOverridableManager::Get().GetOverriddenPropertyOperation(TransComp, FPropertyChangedEvent(ForwardVectorProperty), TranslationXChain) == EOverriddenPropertyOperation::Replace ||
				FOverridableManager::Get().GetOverriddenPropertyOperation(TransComp, FPropertyChangedEvent(LeftVectorProperty), TranslationYChain) == EOverriddenPropertyOperation::Replace ||
				FOverridableManager::Get().GetOverriddenPropertyOperation(TransComp, FPropertyChangedEvent(UpVectorProperty), TranslationZChain) == EOverriddenPropertyOperation::Replace)
			{
				// Ideally we would keep each part of the translation independent, but it is not yet possible to specified them in the ETransformElements yet
				Elements |= ETransformElements::Translation;
			}

			// Check if there is any part of the rotation is overridden
			FEditPropertyChain RotationChain;
			RotationChain.AddTail(TransformProperty);
			RotationChain.AddTail(RotationProperty);

			// Any override counts: a rotation edit is recorded on its sub-properties, which reads as Modified here.
			if (FOverridableManager::Get().GetOverriddenPropertyOperation(TransComp, FPropertyChangedEvent(RotationProperty), RotationChain) != EOverriddenPropertyOperation::None)
			{
				Elements |= ETransformElements::Rotation;
			}

			FName UEVerseScaleName =  Verse::Names::VersePropToUEFName(TEXT("Scale"));
			FProperty* ScaleProperty = StaticStruct<FVTransform>()->FindPropertyByName(UEVerseScaleName);
			checkf(ScaleProperty, TEXT("Expecting to have a Scale property"));

			FEditPropertyChain ScaleXChain;
			ScaleXChain.AddTail(TransformProperty);
			ScaleXChain.AddTail(ScaleProperty);
			ScaleXChain.AddTail(ForwardVectorProperty);

			FEditPropertyChain ScaleYChain;
			ScaleYChain.AddTail(TransformProperty);
			ScaleYChain.AddTail(ScaleProperty);
			ScaleYChain.AddTail(LeftVectorProperty);

			FEditPropertyChain ScaleZChain;
			ScaleZChain.AddTail(TransformProperty);
			ScaleZChain.AddTail(ScaleProperty);
			ScaleZChain.AddTail(UpVectorProperty);

			SavedTransform = TransComp->GetGlobalFTransform();
			// Parent-relative only without a transform origin: with one, the new instance does not follow its parent.
			FTransform ParentTransform = FTransform::Identity;
			if (!TransComp->GetOrigin().IsSet())
			{
				UE::SceneGraphUtil::GetParentTransform(SourceEntity, ParentTransform);
			}
			FTransform PrefabTransform = SavedTransform.GetRelativeTransform(ParentTransform);

			// If any part of the scale is overridden, let's keep it in the prefab and reset the rest of the transform
			if (FOverridableManager::Get().GetOverriddenPropertyOperation(TransComp, FPropertyChangedEvent(ForwardVectorProperty), ScaleXChain) == EOverriddenPropertyOperation::Replace ||
				FOverridableManager::Get().GetOverriddenPropertyOperation(TransComp, FPropertyChangedEvent(LeftVectorProperty), ScaleYChain) == EOverriddenPropertyOperation::Replace ||
				FOverridableManager::Get().GetOverriddenPropertyOperation(TransComp, FPropertyChangedEvent(UpVectorProperty), ScaleZChain) == EOverriddenPropertyOperation::Replace)
			{
				// Try clear the translation
				FEditPropertyChain TransChain;
				TransChain.AddTail(TransformProperty);
				TransChain.AddTail(TranslationProperty);
				FOverridableManager::Get().ClearOverriddenProperty(TransComp, FPropertyChangedEvent(TranslationProperty), TransChain);
				PrefabTransform.SetTranslation(FVector::ZeroVector);

				// Try clear the rotation
				FEditPropertyChain RotChain;
				RotChain.AddTail(TransformProperty);
				RotChain.AddTail(RotationProperty);
				FOverridableManager::Get().ClearOverriddenProperty(TransComp, FPropertyChangedEvent(RotationProperty), RotChain);
				PrefabTransform.SetRotation(FQuat::Identity);
			}
			else
			{
				// Clear overrides on the entire transform
				FEditPropertyChain Chain;
				Chain.AddTail(TransformProperty);
				FOverridableManager::Get().ClearOverriddenProperty(TransComp, FPropertyChangedEvent(TransformProperty), Chain);
				PrefabTransform = FTransform::Identity;
			}
			{
				verse::FScopeSuspendAutomaticPropertyEvents Scope;
				TransComp->SetLocalFTransform(PrefabTransform);
			}
		}

		UE::SceneGraphAPI::RemoveOwnedEntity(ParentEntity, SourceEntity);

		// We generally don't make asset creation undoable: undoing the CDO copy or the compile puts us into an invalid state.
		TGuardValue<ITransaction*> NoUndo(GUndo, nullptr);

		// Before copying into the CDO, make sure all subobjects are default subobjects
		TArray<TPair<UObject*, EObjectFlags>> AddedSubObjectFlags;
		ForEachObjectWithOuter(SourceEntity, [&AddedSubObjectFlags](UObject* SubObject)
		{
			// All subobjects should be considered archetypes
			const EObjectFlags ArchetypeFlags = RF_Public | RF_ArchetypeObject;
			AddedSubObjectFlags.Emplace(SubObject, ArchetypeFlags & ~SubObject->GetFlags());
			SubObject->SetFlags(ArchetypeFlags);
		});

		TMap<UClass*, UClass*> InOutOldToNewClassMap;
		TMap<UObject*, UObject*> CreatedInstanceMap;
		TArray< TTuple<UObject*, UObject*>> OrderedListOfObjectToCopy;
		FBlueprintCompileReinstancer::PreCreateSubObjectsForReinstantiation(InOutOldToNewClassMap, SourceEntity, NewEntityCDO, CreatedInstanceMap, nullptr, &OrderedListOfObjectToCopy);

		// We only need to copy properties of the pre-created instances, the rest of the default sub object is done inside the UEditorEngine::CopyPropertiesForUnrelatedObjects
		TMap<UObject*, UObject*> OldToNewInstanceMap(CreatedInstanceMap);
		UEngine::FCopyPropertiesForUnrelatedObjectsParams Params;
		Params.OptionalReplacementMappings = &OldToNewInstanceMap;
		Params.bOnlyHandleDirectSubObjects = true;
		Params.bReplaceInternalReferenceUponRead = true;
		for (const auto& Pair : OrderedListOfObjectToCopy)
		{
			UEngine::CopyPropertiesForUnrelatedObjects(Pair.Key, Pair.Value, Params);
		}

		// Undo brings the source entity back, and its subobjects must not stay archetypes.
		for (const TPair<UObject*, EObjectFlags>& Pair : AddedSubObjectFlags)
		{
			Pair.Key->ClearFlags(Pair.Value);
		}

		FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	}

	// Destroy passed entity to recreate with new prefab
	AEntityProxyActor* DestProxy = GetEntityProxyFromEntity(SourceEntity);
	bool bForceDestroy = true; // If "IsAuthoringEntityData" is false, the entity would be kept alive. But in this case it will be replaced, so it needs to be destroyed.
	{
		UE::SceneGraphAPI::FScopedEntityReferenceCleanup ReferenceCleanup;
		DestroyEntityInternal(SourceEntity, DestProxy, false, ReferenceCleanup, bForceDestroy);
	}

	// The instance keeps the source entity's name. No proxy is passed.
	TNotNull<verse::entity*> NewEntity = CreateEntityInternal(Prefab->GeneratedClass.Get(), GetLevelEntity(), /*CreationTransform*/nullptr, ETransformElements::None, /*Proxy*/nullptr, /*EntityName*/SourceEntityName, RF_Transactional, /*bForceExactName*/true);

	if (ParentEntity && !ParentEntity->IsRootEntity())
	{
		UE::SceneGraphAPI::AddEntity(ParentEntity, NewEntity);
	}
	else
	{
		AddEntityInternal(NewEntity, nullptr);
	}

	// Set after adding: an entity with no parent or origin yet would store the global transform as its local one.
	if (Elements != ETransformElements::None)
	{
		if (verse::transform_component* NewTransComp = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(NewEntity))
		{
			UE::SceneGraphAPI::SetGlobalTransformOnComponent(NewTransComp, SavedTransform, Elements);
		}
	}

	return NewEntity;
#else
	checkf(false,TEXT("NYI"));
	return nullptr;
#endif // WITH_EDITOR
}

#if WITH_EDITOR
bool ALevelEntity::CanReplaceLevelEntity(FText* OutReason) const
{
	return true;
}

TNotNull<verse::level_entity*> ALevelEntity::ReplaceLevelEntity(TNotNull<TSubclassOf<verse::level_entity>> NewClass)
{
	TNotNull<verse::entity*> OldLevelEntity = GetLevelEntity();
	TNotNull<UClass*> NewLevelEntityClass = NotNullGet(NewClass).Get();
	if (OldLevelEntity->GetClass() == NewLevelEntityClass)
	{
		return CastChecked<verse::level_entity>(OldLevelEntity);
	}

	if (!ensureMsgf(CanReplaceLevelEntity(), TEXT("ReplaceLevelEntity on '%s' refused: check CanReplaceLevelEntity first"), *GetPathName()))
	{
		return CastChecked<verse::level_entity>(OldLevelEntity);
	}

	UE::SceneGraphAPI::FBatchOperationScope BatchOperationScope(GetWorld());
	Modify();

	const bool bWasInScene = bEntitiesAddedToScene;
	if (bWasInScene)
	{
		RemoveEntitiesFromScene();
	}

	// Turn external files off across the swap so the old level entity has no external packages left when renamed aside,
	// and turn it back on after re-parenting so moved children take over their original packages.
	const bool bSaveOwnedEntitiesAsExternalFiles = OldLevelEntity->GetSaveOwnedEntitiesAsExternalFiles();
	if (bSaveOwnedEntitiesAsExternalFiles)
	{
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(OldLevelEntity, false);
	}

	// Only the children added to the level move over. The old level entity's components and the
	// children that belong to its prefab's template get cleared.
	TArray<TNotNull<verse::entity*>> ChildEntities;
	FForEachEntityHelper::ForEachEntity(OldLevelEntity, [&ChildEntities](TNotNull<verse::entity*> ChildEntity)
	{
		if (!UE::SceneGraphUtil::IsPrefabInstanceDescendant(ChildEntity))
		{
			ChildEntities.Add(ChildEntity);
		}
		return true;
	});
	for (TNotNull<verse::entity*> ChildEntity : ChildEntities)
	{
		UE::SceneGraphAPI::RemoveOwnedEntity(OldLevelEntity, ChildEntity);
	}

	// The new level entity takes the old one's name, so the old one moves aside until it is destroyed.
	const FName LevelEntityName = OldLevelEntity->GetFName();
	OldLevelEntity->Rename(nullptr, nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
	TNotNull<verse::level_entity*> NewLevelEntity = NewObject<verse::level_entity>(this, NewLevelEntityClass, LevelEntityName);
	LevelEntity = NewLevelEntity;

	// Re-add before the old level entity is destroyed: the children are still outered to it until they are parented again.
	for (TNotNull<verse::entity*> ChildEntity : ChildEntities)
	{
		UE::SceneGraphAPI::AddEntity(NewLevelEntity, ChildEntity);
	}
	DestroyEntity(OldLevelEntity);

	if (bSaveOwnedEntitiesAsExternalFiles)
	{
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(NewLevelEntity, true);
	}

	SyncLevelTransform();
	if (bWasInScene)
	{
		AddEntitiesToScene();
	}
	SyncEntityProxies();

	return NewLevelEntity;
}
#endif // WITH_EDITOR

bool ALevelEntity::IsValidWorldForSimulation(TNotNull<const UWorld*> InWorld)
{
	return (InWorld->WorldType != EWorldType::Inactive) && !InWorld->bIsTearingDown;
}

void ALevelEntity::AddAllEntitiesAndCreateProxies()
{
	AddEntitiesToScene();

#if WITH_EDITOR
	SyncEntityProxies();
#endif // WITH_EDITOR
}

TNotNull<verse::entity*> ALevelEntity::CreateEntityInternal(TNotNull<const UClass*> EntityClass, UObject* EntityOuter, const FTransform* CreationTransform, const ETransformElements TransformedElements, AEntityProxyActor* Proxy, const FName EntityName, EObjectFlags EntityFlags, bool bForceExactName, TOptional<bool> EnableReplication, const FUniversallyUniqueObjectNameGenerator* NameGenerator)
{
	FName NewEntityName = EntityName;

	if (NewEntityName.IsNone())
	{
		FString EntityClassName = EntityClass->GetName();
		EntityClassName.RemoveFromEnd(TEXT("_C"));
		NewEntityName = *EntityClassName;
	}

	UPackage* EntityPackage = nullptr;

#if WITH_EDITOR
	// If the entity is not transient, store it in its own package if the parent entity supports it
	const verse::entity* ParentEntity = Cast<verse::entity>(EntityOuter);
	const bool bCreateEntityPackage = ParentEntity && ParentEntity->GetSaveOwnedEntitiesAsExternalFiles() && !(EntityFlags & RF_Transient) && UE::EntityPackage::ShouldCreateEntityPackage(ParentEntity);

	// Entity needs a universally unique name in the outer context, to allow multiple users creating entities at the same time and avoid name clashes
	if (!bForceExactName)
	{
		NewEntityName = UE::EntityNameHelpers::MakeIncrementedEntityName(ParentEntity, NewEntityName.ToString());
		NewEntityName = MakeUniversallyUniqueObjectName(EntityOuter, NewEntityName, NameGenerator);
	}
#else
	// Same legal name as the editor gives the entity (there through MakeIncrementedEntityName).
	if (!bForceExactName)
	{
		NewEntityName = UE::EntityNameHelpers::MakeValidEntityName(NewEntityName);
	}
	if (!bForceExactName && NameGenerator)
	{
		NewEntityName = MakeUniversallyUniqueObjectName(EntityOuter, NewEntityName, NameGenerator);
	}
	else if (StaticFindObjectFast( /*Class=*/ nullptr, EntityOuter, NewEntityName, EFindObjectFlags::None))
	{
		NewEntityName = MakeUniqueObjectName(EntityOuter, EntityClass, NewEntityName);
	}
#endif

#if WITH_EDITOR
	if (bCreateEntityPackage)
	{
		const FString EntityPackageName = UE::EntityPackage::GetEntityPackageName(FName( UE::EntityPackage::GetEntityPackageName(ParentEntity)), NewEntityName);
		EntityPackage = UE::EntityPackage::CreateEntityPackage(EntityPackageName, ParentEntity->IsTemplate());
	}
#endif

	EObjectFlags FlagsToUse = RF_Transactional | EntityFlags;
	if (verse::entity* OuterEntity = Cast<verse::entity>(EntityOuter))
	{
		FlagsToUse |= OuterEntity->GetMaskedFlags(RF_Public | RF_ArchetypeObject);
	}
	
	verse::entity* NewEntity = NewObject<verse::entity>(EntityOuter, EntityClass, NewEntityName, FlagsToUse, nullptr, false, nullptr, EntityPackage);
	check(NewEntity);

	// If user provided a transform, let's make sure the transform component always exist
	if (CreationTransform)
	{
		if (verse::transform_component* TransComp = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(NewEntity))
		{
			UE::SceneGraphAPI::SetGlobalTransformOnComponent(TransComp, *CreationTransform, TransformedElements);
		}
	}

	if (EnableReplication.IsSet())
	{
		if (verse::replication_component* ReplicationComponent = NewEntity->GetOrCreateComponentByType<verse::replication_component>())
		{
			ReplicationComponent->SetReplicationEnabled(EnableReplication.GetValue());
		}
	}

#if WITH_EDITOR
	if (UE::SceneGraph::AreEntityProxyActorsEnabled())
	{
		if (Proxy)
		{
			Proxy->SetupProxyActor(NewEntity, OwnedObjects);
		}
	}
#endif // WITH_EDITOR

	return NewEntity;
}

void ALevelEntity::AddEntityInternal(TNotNull<verse::entity*> Entity, AEntityProxyActor* Proxy)
{
#if WITH_EDITOR
	if (UE::SceneGraph::AreEntityProxyActorsEnabled())
	{
		if (Proxy)
		{
			checkf(!EntityProxies.Contains(Entity), TEXT("Adding an entity that already have a proxy is not allowed"));
			EntityProxies.Add(Entity, Proxy);
		}
	}
#endif // WITH_EDITOR

	UE::SceneGraphAPI::AddEntity(GetLevelEntity(), Entity);
}

void ALevelEntity::DestroyEntityInternal(TNotNull<verse::entity*> Entity, AEntityProxyActor* Proxy, bool bKeepProxy, UE::SceneGraphAPI::FScopedEntityReferenceCleanup& ReferenceCleanup, bool bForce)
{
	UE::SceneGraphAPI::FBatchOperationScope BatchOperationScope(GetWorld());

	// We're going to be uninitializing and renaming the entity
	Entity->Modify(/*bAlwaysMarkDirty*/false);

	Modify(/*bAlwaysMarkDirty*/false);

	if (verse::entity* ParentEntity = Entity->GetParentNative())
	{
		UE_LOGF(LogEntityLevel, Verbose, "Entity %ls(0x%p) is being destroyed and removed from %ls(0x%p)", *Entity->GetName(), static_cast<verse::entity*>(Entity), *ParentEntity->GetName(), ParentEntity);
		UE::SceneGraphAPI::RemoveOwnedEntity(ParentEntity, Entity);
	}
	else
	{
		if (Entity->NotificationState > EEntityNotificationState::Created && Entity->NotificationState < EEntityNotificationState::Uninitialized)
		{
			UE_LOGF(LogEntityLevel, Error, "Entity %ls(0x%p) is being destroyed without being teared down", *Entity->GetName(), static_cast<verse::entity*>(Entity));
		}
		else
		{
			UE_LOGF(LogEntityLevel, Verbose, "Entity %ls(0x%p) is being destroyed without being removed from an entity", *Entity->GetName(), static_cast<verse::entity*>(Entity));
		}
	}


#if WITH_EDITOR
	{
		TObjectPtr<verse::entity> EntityPtr = Entity;
		UnregisterEntitiesFromTeds(MakeArrayView(&EntityPtr, 1));
	}

	// Do not Entity.Dispose() as this isn't supported by the undo/redo system
	// Do not destroy CDOs
	if (!Entity->HasAnyFlags(RF_ClassDefaultObject))
	{
		if (bForce || UE::SceneGraphUtil::IsAuthoringEntityData(Entity))
		{
			MarkEntityAndOwnedObjectsAsGarbage(Entity, bKeepProxy, ReferenceCleanup);
		}
	}
	else
	{
		// As this is a CDO or archetype, set it back to a state so it can be used again including being correctly registered again.
		bool bResetNotificationState = true;
		
		RemoveProxiesForEntityAndDescendants(Entity, bKeepProxy, bResetNotificationState);
	}
#endif
}

#if WITH_EDITOR
void ALevelEntity::MarkEntityAndOwnedObjectsAsGarbage(TNotNull<verse::entity*> Entity, bool bKeepProxy, UE::SceneGraphAPI::FScopedEntityReferenceCleanup& ReferenceCleanup)
{
	RemoveProxiesForEntityAndDescendants(Entity, bKeepProxy, false);
	Entity->EditorDestroy(ReferenceCleanup);
}
#endif // WITH_EDITOR


verse::entity* ALevelEntity::GroupEntities(TArrayView<const TNotNull<verse::entity*>> SourceEntities)
{
#if WITH_EDITOR
	if (!ensureMsgf(!SourceEntities.IsEmpty(), TEXT("Empty entities list passed to ALevelEntity::GroupEntitiesInternal")))
	{
		UE_LOGF(LogEntityLevel, Error, "Empty entities list passed to ALevelEntity::GroupEntitiesInternal");
		return nullptr;
	}

	verse::entity* ParentEntity = SourceEntities[0]->GetParentNative();

	for (TNotNull<const verse::entity*> Entity : SourceEntities)
	{
		if (!ensureMsgf(IsValid(Entity), TEXT("Invalid entity passed in entities list to ALevelEntity::GroupEntitiesInternal")))
		{
			UE_LOGF(LogEntityLevel, Error, "Invalid entity passed in entities list to ALevelEntity::GroupEntitiesInternal");
			return nullptr;
		}
	}

	// Create the actual group entity
	UObject* Outer = Cast<UObject>((ParentEntity && !ParentEntity->IsRootEntity()) ? ParentEntity : NotNullGet(GetLevelEntity()));
	verse::entity* GroupEntity = CreateEntityInternal(verse::entity::StaticClass(), Outer, nullptr, ETransformElements::None, nullptr, FName(UE::SceneGraphUtil::DefaultGroupPrefix + SourceEntities[0]->GetClass()->GetName()), RF_NoFlags);

	// Add it to the parent entity if any, otherwise just to the level
	if (ParentEntity && !ParentEntity->IsRootEntity())
	{
		UE::SceneGraphAPI::AddEntity(ParentEntity, GroupEntity);
	}
	else
	{
		AddEntityInternal(GroupEntity, nullptr);
	}

	// Figure out the transform that the group entity should have (average of the child positions)
	int32 Count = 0;
	FVector3d Center = FVector3d::Zero();
	for (TNotNull<verse::entity*> SourceEntity : SourceEntities)
	{
		FTransform SourceEntityTransform;
		if (UE::SceneGraphUtil::GetEntityTransform(SourceEntity, SourceEntityTransform))
		{
			Center += SourceEntityTransform.GetTranslation();
			++Count;
		}
	}
	if (Count > 0)
	{
		Center /= Count;
	}
	FTransform AbsoluteTransform(Center);

	// We could just convert to a relative transform and then do this:
	//  UE::SceneGraphAPI::AddTransformComponent(*GroupEntity, &RelativeTransform);
	// However, it's safer to do the transform setting separately because if we ever rearrange the code,
	// for example to place a constraint component first, that might cause a transform component to be 
	// added as a side effect, and our AddTransformComponent call (and therefore the transform setting) 
	// would be ignored.
	if (verse::transform_component* GroupTransformComponent = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(GroupEntity))
	{
		UE::SceneGraphAPI::SetGlobalTransformOnComponent(GroupTransformComponent, AbsoluteTransform);
	}

	for (TNotNull<verse::entity*> Entity : SourceEntities)
	{
		SetEntityParent(Entity, GroupEntity);
	}

	SyncEntityProxies();

	return GroupEntity;
#else
	checkf(false,TEXT("NYI"));
	return nullptr;
#endif // WITH_EDITOR

}

#if WITH_EDITOR
AEntityProxyActor* ALevelEntity::GetEntityProxyFromEntity(TNotNull<const verse::entity*> Entity)
{
	if (UE::SceneGraph::AreEntityProxyActorsEnabled())
	{
		TObjectPtr<AEntityProxyActor>* Proxy = EntityProxies.Find(Entity);
		return Proxy ? *Proxy : nullptr;
	}
	else
	{
		return nullptr;
	}
}
#endif // WITH_EDITOR

#undef LOCTEXT_NAMESPACE
