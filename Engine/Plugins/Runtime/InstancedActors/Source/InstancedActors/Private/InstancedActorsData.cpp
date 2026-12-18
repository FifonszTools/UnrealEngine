// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "InstancedActorsData.h"
#include "InstancedActorsComponent.h"
#include "InstancedActorsCustomVersion.h"
#include "InstancedActorsInitializerProcessor.h"
#include "InstancedActorsManager.h"
#include "InstancedActorsRepresentationActorManagement.h"
#include "InstancedActorsRepresentationSubsystem.h"
#include "InstancedActorsSubsystem.h"
#include "InstancedActorsVisualizationTrait.h"
#include "InstancedActorsSettingsTypes.h"
#include "InstancedActorsSettings.h"
#include "InstancedActorsCommands.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/GCObject.h"
#include "Algo/Count.h"
#include "Algo/BinarySearch.h"
#include "Algo/NoneOf.h"
#include "Containers/BitArray.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/AssetManager.h"
#include "Engine/StaticMesh.h"
#include "Iris/ReplicationSystem/ReplicationFragmentUtil.h"
#include "InstancedActorsVisualizationProcessor.h"
#include "MassActorSubsystem.h"
#include "MassCommonFragments.h"
#include "MassEntityConfigAsset.h"
#include "MassEntityTemplate.h"
#include "Mass/EntityView.h"
#include "Mass/Commands.h"
#include "Mass/DebuggerBreakpoints.h"
#include "Mass/ExecutionContext.h"
#include "MassLODFragments.h"
#include "MassLODTrait.h"
#include "MassRepresentationProcessor.h"
#include "MassSpawnerSubsystem.h"
#include "MassDistanceLODProcessor.h"
#include "MassRepresentationTypes.h"
#include "Net/UnrealNetwork.h"
#include "Misc/Crc.h"
#include "Misc/ScopeLock.h"
#include "CoreGlobals.h"
#include "Logging/MessageLog.h"
#include "UObject/ObjectKey.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(InstancedActorsData)


#define DO_COLLISION_INDEX_DEBUG (1 && WITH_INSTANCEDACTORS_DEBUG)

#if DO_COLLISION_INDEX_DEBUG
#include "InstancedActorsDebug.h"
#include "VisualLogger/VisualLogger.h"
#include "MassEntitySubsystem.h"
#define VLOG_COLLISIONINDEX UE_VLOG
#define CVLOG_COLLISIONINDEX UE_CVLOG

#else
#define VLOG_COLLISIONINDEX(...)
#define CVLOG_COLLISIONINDEX(...)
#endif // DO_COLLISION_INDEX_DEBUG

DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("Registered ISMs"), STAT_RegisteredISMs, STATGROUP_InstancedActorsRendering);
DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("Total Instance Count"), STAT_TotalInstanceCount, STATGROUP_InstancedActorsRendering);

namespace UE::InstancedActors
{
	namespace CVars
	{
		bool bCookCompressedInstances = false;
		FAutoConsoleVariableRef CVarCookCompressedInstances(
			TEXT("IA.CookCompressedInstances"),
			bCookCompressedInstances,
			TEXT("Enables instances transform compression on cook for all AInstancedActorsManager's"),
			ECVF_Cheat);

		float CompressedLocationError = 0.0f;
		FAutoConsoleVariableRef CVarCompressedLocationError(
			TEXT("IA.CompressedLocationError"),
			CompressedLocationError,
			TEXT("The maximum acceptable error for compressed locations"),
			ECVF_Cheat);

		float CompressedRotationError = 1.0f;
		FAutoConsoleVariableRef CVarCompressedRotationError(
			TEXT("IA.CompressedRotationError"),
			CompressedRotationError,
			TEXT("The allowed error in degrees for a rotation"),
			ECVF_Cheat);

		float CompressedScaleError = 0.2f;
		FAutoConsoleVariableRef CVarCompressedScaleError(
			TEXT("IA.CompressedScaleError"),
			CompressedScaleError,
			TEXT("The maximum acceptable error for compressed locations"),
			ECVF_Cheat);

		bool bEnableFarDistanceRendering = true;
		FAutoConsoleVariableRef CVarEnableFarDistanceRendering(
			TEXT("IA.EnableFarDistanceRendering"),
			bEnableFarDistanceRendering,
			TEXT("Enable far distance rendering for non distance culled resources from IA.ForceLowLODStartDrawDistance upto IA.MaxDrawDistance"),
			ECVF_Default);

		int LowLODMaxTriangleCountForFarDistanceRendering = 12;
		FAutoConsoleVariableRef CVarLowLODMaxTriangleCountForFarDistanceRendering(
			TEXT("IA.LowLODMaxTriangleCountForDistanceRendering"),
			LowLODMaxTriangleCountForFarDistanceRendering,
			TEXT("Maximum amount of triangles in the lowest LOD to disable distance culling"),
			ECVF_Default);

		float ForcedLowLODStartDrawDistance = 35000.0f;
		FAutoConsoleVariableRef CVarForcedLowLODStartDrawDistance(
			TEXT("IA.ForceLowLODStartDrawDistance"),
			ForcedLowLODStartDrawDistance,
			TEXT("Distance from where forced low LODs are rendered"),
			ECVF_Default);

		float MaxDrawDistance = 150000.0f;
		FAutoConsoleVariableRef CVarMaxDrawDistance(
			TEXT("IA.MaxDrawDistance"),
			MaxDrawDistance,
			TEXT("Maximum distance up to where instances will be rendered"),
			ECVF_Cheat);

		bool ForceMaxDrawDistance = false;
		FAutoConsoleVariableRef CVarForceMaxDrawDistance(
			TEXT("IA.ForceMaxDrawDistance"),
			ForceMaxDrawDistance,
			TEXT("Always use IA.MaxDrawDistance as the max draw distance. Ignores any resource overrides. Useful for beauty shots."),
			ECVF_Cheat);

		bool bRecycleInvalidInstances = false;
		FAutoConsoleVariableRef CVarRecycleInvalidInstances(
			TEXT("IA.RecycleInvalidInstances"),
			bRecycleInvalidInstances,
			TEXT("When removing instances, IAM's simply invalidate the given instance to ensure indexing of the remaining instances is unaffected. ")
			TEXT("With RecycleInvalidInstances enabled, subsequent instancing will then 'reuse' these invalidated instance indices, avoiding the need ")
			TEXT("to add an additional instance to the manager. Useful prior to shipping when instance instance indices don't need to be maintained for ")
			TEXT("persistence compatibility."),
			ECVF_Default);

		/* @todo needs implementation
		bool bAddGuidFragment = false;
		FAutoConsoleVariableRef CVarAddGuidFragment(
			TEXT("IA.AddGuidFragment"),
			bAddGuidFragment,
			TEXT("Whether newly created entities will get a FMassGuidFragment. Affects only newly created templates."),
			ECVF_Cheat);*/

		bool bForceSyncLoadVisualizations = false;
		FAutoConsoleVariableRef CVarForceSyncLoadVisualizations(
			TEXT("IA.ForceSyncLoadVisualizations"),
			bForceSyncLoadVisualizations,
			TEXT("If enabled, forces all calls to UInstancedActorsData::AddVisualizationAsync to immediately sync load required assets and ")
			TEXT("initialize the visualization, instead of requesting async loads and deferring initialization."),
			ECVF_Default);

		bool bUpdateNextTickTimeFragments = true;
		FAutoConsoleVariableRef CVarUpdateNextTickTimeFragments(
			TEXT("IA.UpdateNextTickTimeFragments"),
			bUpdateNextTickTimeFragments,
			TEXT("If enabled (default) forces LOD updated for newly re-spawned entities (i.e. spawned by IAD that has been reloaded)"),
			ECVF_Default);		

		bool bEnableReleasingEntityTemplatesAndExemplarActors = true;
		FAutoConsoleVariableRef CVarEnableReleasingEntityTemplatesAndExemplarActors(
			TEXT("IA.EnableReleasingEntityTemplatesAndExemplarActors"),
			bEnableReleasingEntityTemplatesAndExemplarActors,
			TEXT("If enabled (default) instanced actors will release created entity templates and exemplar actors from central systems. Allows resources that are no longer in use to be garbage collected."),
			ECVF_Default);

		bool bCanHydrateLogicEnabled = true;
		FAutoConsoleVariableRef CVarCanHydrateLogicEnabled(
			TEXT("IA.EnableCanHydrateLogic"),
			bCanHydrateLogicEnabled,
			TEXT("Toggles special handling of instanced marked as non-hydrating via settings (MaxActorDistance ==0)"),
			ECVF_Default);

		bool bFlagSharedFragmentInsteadOfNullify = true;
		FAutoConsoleVariableRef CVarFlagSharedFragmentInsteadOfNullify(
			TEXT("IA.FlagSharedFragmentInsteadOfNullify"),
			bFlagSharedFragmentInsteadOfNullify,
			TEXT("Enables using the bInstancedActorsDataDespawnedEntities to mark the IAD shared fragment as deinitialized instead of nullifying the IAD reference."),
			ECVF_Cheat);

		bool bReleaseEntityTemplateWhenRemovingVisualization = true;
		FAutoConsoleVariableRef CVarReleaseEntityTemplateWhenRemovingVisualization(
			TEXT("IA.ReleaseEntityTemplateWhenRemovingVisualization"),
			bReleaseEntityTemplateWhenRemovingVisualization,
			TEXT("If enabled (default) instanced actors will release created entity templates when a visualization is removed. This ensures recreating the entities using the newly created visualization"),
			ECVF_Default);

		bool bDeferRuntimeRemoveInstancesEntityDestruction = true;
		FAutoConsoleVariableRef CVarbDeferRuntimeRemoveInstancesEntityDestruction(
			TEXT("IA.DeferRuntimeRemoveInstancesEntityDestruction"),
			bDeferRuntimeRemoveInstancesEntityDestruction,
			TEXT("If enabled, instanced actors entity destruction is deferred instead of being synchronous when removing the instance at runtime."),
			ECVF_Default);

		bool bDeferDespawnEntityDestructionWhenLocked = true;
		FAutoConsoleVariableRef CVarDeferDespawnEntityDestructionWhenLocked(
			TEXT("IA.DeferDespawnEntityDestructionWhenLocked"),
			bDeferDespawnEntityDestructionWhenLocked,
			TEXT("If enabled, UInstancedActorsData::DespawnEntities defers entity and resource teardown into a Mass command")
			TEXT(" when Mass cannot mutate synchronously (requires deferred commands), and CreateEntityTemplate refreshes")
			TEXT(" the shared fragment and template defaults for the current life.")
			TEXT(" Pending entity batches still defer despawn and a despawned shared fragment still triggers the")
			TEXT(" CreateEntityTemplate refresh regardless of this setting."),
			ECVF_Default);
	} // CVars


	//-----------------------------------------------------------------------------
	// FExemplarActorData
	//-----------------------------------------------------------------------------
	FExemplarActorData::~FExemplarActorData()
	{
		if (CVars::bEnableReleasingEntityTemplatesAndExemplarActors)
		{
			AActor* ExemplarActor = Actor.Get();
			check(ExemplarActor);
	
			InstancedActorsSubsystem->UnregisterExemplarActorClass(ExemplarActor->GetClass());

			ExemplarActor->Destroy();
		}
	}

	// Keep deferred resources visible to GC without relying on a live IAD
	struct FDeferredDespawnResources : FGCObject
	{
		enum class ETemplateReleasePolicy : uint8
		{
			None,
			BaseAndFinalized
		};

		struct FOwnerlessEntityConfig : FMassEntityConfig
		{
			FOwnerlessEntityConfig() = default;
			explicit FOwnerlessEntityConfig(const FMassEntityConfig& Config) : FMassEntityConfig(Config) { ConfigOwner = nullptr; }
		};

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			Collector.AddPropertyReferences(FMassEntityConfig::StaticStruct(), &EntityConfig);
			for (FInstancedActorsVisualizationInfo& Visualization : Visualizations)
			{
				Collector.AddPropertyReferences(FInstancedActorsVisualizationInfo::StaticStruct(), &Visualization);
			}
		}

		virtual FString GetReferencerName() const override { return TEXT("InstancedActors.DeferredDespawnResources"); }

		void Destroy(FMassEntityManager& EntityManager)
		{
			// DespawnEntities checked destroy breakpoints when it pushed this batch, as queued removals do
			TArray<FMassArchetypeEntityCollection> EntityCollectionsToDestroy;
			UE::Mass::Utils::CreateEntityCollections(EntityManager, Entities, FMassArchetypeEntityCollection::FoldDuplicates, EntityCollectionsToDestroy);
			EntityManager.BatchDestroyEntityChunks(EntityCollectionsToDestroy);
			OnEntityBatchDestroyed();
		}

		void OnEntityBatchDestroyed()
		{
			check(NumPendingEntityBatches > 0);
			if (--NumPendingEntityBatches != 0)
			{
				return;
			}
			UWorld* World = WeakWorld.Get();
			if (!World)
			{
				return;
			}
			if (UInstancedActorsRepresentationSubsystem* RepresentationSubsystem = World->GetSubsystem<UInstancedActorsRepresentationSubsystem>())
			{
				for (FInstancedActorsVisualizationInfo& Visualization : Visualizations)
				{
					if (Visualization.MassStaticMeshDescHandle.IsValid())
					{
						RepresentationSubsystem->RemoveVisualDesc(Visualization.MassStaticMeshDescHandle);
					}
					for (UInstancedStaticMeshComponent* Component : Visualization.ISMComponents)
					{
						if (IsValid(Component))
						{
							if (AInstancedActorsManager* Manager = WeakManager.Get(); Manager)
							{
								Manager->UnregisterInstanceDatasComponent(*Component);
							}
							Component->DestroyComponent();
							DEC_DWORD_STAT(STAT_RegisteredISMs);
						}
					}
				}
			}
			if (TemplateReleasePolicy != ETemplateReleasePolicy::None && FinalizedTemplateID.IsValid())
			{
				if (UMassSpawnerSubsystem* Spawner = World->GetSubsystem<UMassSpawnerSubsystem>())
				{
					EntityConfig.DestroyEntityTemplate(*World);
					Spawner->GetMutableTemplateRegistryInstance().DestroyTemplate(FinalizedTemplateID);
				}
			}
		}

		int32 NumPendingEntityBatches = 0;
		TArray<FMassEntityHandle> Entities;
		TArray<FInstancedActorsVisualizationInfo> Visualizations;
		FOwnerlessEntityConfig EntityConfig;
		FMassEntityTemplateID FinalizedTemplateID;
		TWeakObjectPtr<UWorld> WeakWorld;
		TWeakObjectPtr<AInstancedActorsManager> WeakManager;
		ETemplateReleasePolicy TemplateReleasePolicy = ETemplateReleasePolicy::None;
	};

	struct FDeferredRemoveEntitiesCommand : FMassCommandDestroyEntities
	{
		using Super = FMassCommandDestroyEntities;

		void Add(TArray<FMassEntityHandle>&& Entities, const TSharedPtr<FDeferredDespawnResources>& Resources)
		{
			Super::Add(MoveTemp(Entities));
			PendingResources.Add(Resources);
		}

#if WITH_MASSENTITY_DEBUG
		// PushCommand passes both Add arguments, so the inherited single argument check would never match
		static bool CheckBreakpoints(TConstArrayView<FMassEntityHandle> Entities, const TSharedPtr<FDeferredDespawnResources>&)
		{
			return UE::Mass::Debug::FBreakpoint::CheckDestroyEntityBreakpoints(Entities);
		}
#endif // WITH_MASSENTITY_DEBUG

		virtual void Run(FMassEntityManager& EntityManager) override
		{
			Super::Run(EntityManager);
			// Keep every batch pending until destruction and its removal observers return
			for (const TSharedPtr<FDeferredDespawnResources>& Resources : PendingResources)
			{
				Resources->OnEntityBatchDestroyed();
			}
		}

		virtual void Reset() override
		{
			PendingResources.Reset();
			Super::Reset();
		}

		virtual SIZE_T GetAllocatedSize() const override
		{
			return Super::GetAllocatedSize() + PendingResources.GetAllocatedSize();
		}

		TArray<TSharedPtr<FDeferredDespawnResources>> PendingResources;
	};

	namespace Private
	{
		// only UInstancedActorsVisualizationTrait adds the fragments UInstancedActorsInitializerProcessor queries and binds the trait to its instance data
		bool IsSupportedVisualizationTraitClass(const UClass* TraitClass)
		{
			return TraitClass != nullptr && TraitClass->IsChildOf<UInstancedActorsVisualizationTrait>();
		}

		// once per world and class, since every instance data of the world reads the same setting
		void ReportUnsupportedVisualizationTraitClass(const UWorld& World, const UClass* TraitClass)
		{
			check(IsInGameThread());
			static TSet<TPair<FObjectKey, FObjectKey>> Reported;
			bool bAlreadyReported = false;
			Reported.Add({ FObjectKey(&World), FObjectKey(TraitClass) }, &bAlreadyReported);
			if (bAlreadyReported)
			{
				return;
			}

			const FString Message = FString::Printf(TEXT("Instanced Actors setting StationaryVisualizationTraitClass is %s, which is not UInstancedActorsVisualizationTrait or a subclass of it."
				" Instanced actors in %s spawn no entities and are not displayed. Fix the setting in Project Settings > Instanced Actors or in the Game Feature action overriding it.")
				, *GetNameSafe(TraitClass), *World.GetName());
			UE_LOGF(LogInstancedActors, Error, "%ls", *Message);
			FMessageLog("PIE").SuppressLoggingToOutputLog(true).Error(FText::FromString(Message));
		}
	} // namespace Private
}

//-----------------------------------------------------------------------------
// UInstancedActorsData
//-----------------------------------------------------------------------------
void UInstancedActorsData::Initialize()
{
	AInstancedActorsManager& Manager = GetManagerChecked();

	// Restore the requested class before reapplying settings
	if (bInjectedInstanceData)
	{
		ActorClass = GetInjectedSourceActorClass();
	}

	// Get the settings setup nice and early.
	UInstancedActorsSubsystem& InstancedActorSubsystem = Manager.GetInstancedActorSubsystemChecked();
	SharedSettings = InstancedActorSubsystem.GetOrCompileSettingsForActorClass(ActorClass);
	const FInstancedActorsSettings* Settings = GetSettingsPtr<const FInstancedActorsSettings>();

	// Allow settings to override the actor class.
	const bool bOverrideActorClass = Settings && Settings->bOverride_ActorClass && Settings->ActorClass;
	if (bOverrideActorClass)
	{
		ActorClass = Settings->ActorClass;
	}
	if (bInjectedInstanceData || bOverrideActorClass)
	{
		// Injected data has no cooked class bounds
		CachedLocalBounds = AInstancedActorsManager::CalculateBounds(ActorClass);
		ensure(CachedLocalBounds.IsValid);
	}

	// Density scaling applies to cooked populations, not explicit injected additions
	// Note: This must only ever be performed if !bHasEverBegunPlay to ensure we don't double scale
	// NumValidInstances in BeginPlay + EndPlay + BeginPlay scenarios
	if (!bInjectedInstanceData && Settings && Settings->bOverride_ScaleEntityCount && !bHasEverInitialized)
	{
		/**
		 * The "Missing Chance" section below is to make sure we end up with roughly the right
		 * number of instances even if we have small numbers of instances on each IAD.
		 * For example, 90% of 1 instance will always be one or zero instances. With the code
		 * below we make sure that 90% of the time it's 1 and 10% of the time it's 0. Averaged
		 * out across all IAMs that should mean we end up with 90%.
		 */
		const float ScaledNumValidInstances = static_cast<float>(NumValidInstances) * FMath::Clamp(Settings->ScaleEntityCount, 0.0, 1.0);
		NumValidInstances = FMath::FloorToInt(ScaledNumValidInstances);
		const float MissingChance = ScaledNumValidInstances - static_cast<float>(NumValidInstances);
		if (MissingChance > UE_KINDA_SMALL_NUMBER)
		{
			// We do need this to be deterministic thus the construct below.
			const FVector ManagerLocation = Manager.GetActorLocation();
			const FIntVector IntLocation(ManagerLocation);
			const int32 NamedSeed = FCrc::StrCrc32(*ActorClass->GetName());
			const int32 RandomSeed = FCrc::TypeCrc32(IntLocation, NamedSeed);
			FRandomStream RandomStream(RandomSeed);
			if (MissingChance > RandomStream.GetFraction() && NumValidInstances < MAX_uint16)
			{
				++NumValidInstances;
			}
		}
	}
	
	CombinedTags = AdditionalTags.GetTags();

	// Allow settings to combine its tags with AdditionalTags
	// @todo: resolve ambiguity with how the "overrides" should work with GameplayTags. The override flag is used both to solve inheritance-based
	// priority overriding of values, and to denote that a logical override will apply to IAD behavior. However, the end-result use case of
	// GameplayTags for IADs is to merge the settings-based tags with those that may have been baked into the IAD (i.e., AdditionalTags).
	// We may need to add a "merge" functionality to settings that would work for GameplayTags
	if (Settings && Settings->bOverride_GameplayTags)
	{
		CombinedTags.AppendTags(Settings->GameplayTags);
	}

	// Get or create exemplar actor to derive entities from
	check(!ExemplarActorData.IsValid());
	ExemplarActorData = InstancedActorSubsystem.GetOrCreateExemplarActor(ActorClass);
	const AActor* const ExemplarActor = ExemplarActorData->Actor.Get();
	check(ExemplarActor);

	// Add default visualization at index 0
	//FInstancedActorsVisualizationDesc DefaultVisualiation = FInstancedActorsVisualizationDesc::FromActor(ExemplarActor, &UE::InstancedActors::VisualizationDescrFromActorAdditionalSteps);
	FInstancedActorsVisualizationDesc DefaultVisualiation = InstancedActorSubsystem.CreateVisualDescriptionFromActor(*ExemplarActor);
	const uint8 VisualizationIndex = AddVisualization(DefaultVisualiation);
	check(VisualizationIndex == 0);

	bCanHydrate = (UE::InstancedActors::CVars::bCanHydrateLogicEnabled == false) || (Settings == nullptr) || Settings->MaxActorDistance > 0;

	// Create entity template
	CreateEntityTemplate(*ExemplarActor);

	bHasEverInitialized = true;
	LifecycleState = ELifecycleState::Initialized;

	OnInitialize();
}

void UInstancedActorsData::Deinitialize()
{
	if (bInjectedInstanceData && !GetManagerChecked().HasAuthority() && LifecycleState == ELifecycleState::Uninitialized)
	{
		return;
	}
	LifecycleState = ELifecycleState::Uninitialized;
	if (FInstancedActorsDataSharedFragment* SharedFragment = SharedInstancedActorDataStruct.GetPtr<FInstancedActorsDataSharedFragment>())
	{
		const UInstancedActorsData* FragmentOwner = SharedFragment->InstanceData.Get();
		if (ensureMsgf(!FragmentOwner || FragmentOwner == this, TEXT("%s: shared fragment belongs to %s during deinitialization"), *GetPathName(), *GetPathNameSafe(FragmentOwner)))
		{
			if (UE::InstancedActors::CVars::bFlagSharedFragmentInsteadOfNullify)
			{
				SharedFragment->bInstancedActorsDataDespawnedEntities = true;
			}
			else
			{
				SharedFragment->InstanceData = nullptr;
			}
		}
	}

	if (bHasEverInitialized && UE::InstancedActors::CVars::bEnableReleasingEntityTemplatesAndExemplarActors)
	{
		// Deferred despawn has already detached this IAD's template
		if (EntityTemplateID.IsValid())
		{
			ReleaseEntityTemplate();
		}

		ExemplarActorData.Reset();
	}

	if (!bInjectedInstanceData || GetManagerChecked().HasAuthority())
	{
		CachedSetReplicatedActorRequests.Empty();
	}

	OnDeinitialize();
}

FSharedStruct UInstancedActorsData::RefreshSharedFragmentForCurrentLife(FMassEntityManager& EntityManager)
{
	FInstancedActorsDataSharedFragment ManagerSharedFragment;
	ManagerSharedFragment.InstanceData = this;
	FSharedStruct SubsystemFragment = EntityManager.GetOrCreateSharedFragment(ManagerSharedFragment);

	if (FInstancedActorsDataSharedFragment* AsShared = SubsystemFragment.GetPtr<FInstancedActorsDataSharedFragment>())
	{
		// Stream-out then back in can leave the same path object with a different pointer; the old instance should be garbage by now.
		if (AsShared->bInstancedActorsDataDespawnedEntities || AsShared->InstanceData != this)
		{
			ensure(AsShared->bInstancedActorsDataDespawnedEntities || !AsShared->InstanceData.IsValid());
			AsShared->InstanceData = this;
		}

		AsShared->bInstancedActorsDataDespawnedEntities = false;
		// Reset bulk LOD: the shared fragment can outlive the original InstanceData while preserving the "runtime" value, which would otherwise mess up newly spawned entities.
		AsShared->BulkLOD = EInstancedActorsBulkLOD::MAX;
		AsShared->NumEntitySlotsCoveredByBulkLOD = 0;
	}

	return SubsystemFragment;
}

void UInstancedActorsData::StampDefaultRepresentation(FMassRepresentationFragment& RepresentationFragment) const
{
	RepresentationFragment.StaticMeshDescHandle = GetDefaultVisualizationChecked().MassStaticMeshDescHandle;

	if (RepresentationFragment.LowResTemplateActorIndex == INDEX_NONE)
	{
		// With no distinct low-res actor, reuse the high-res one so the visualization actor isn't removed when switching from EMassLOD::High down to EMassLOD::Medium.
		RepresentationFragment.LowResTemplateActorIndex = RepresentationFragment.HighResTemplateActorIndex;
	}
}

void UInstancedActorsData::CreateEntityTemplate(const AActor& ExemplarActor)
{
	UWorld* World = GetWorld();
	check(World);

	FMassEntityManager& MassEntityManager = GetMassEntityManagerChecked();

	// Received sources can restart before a previous life's Mass destruction command runs
	EntityConfig = bInjectedInstanceData && !GetManagerChecked().HasAuthority() ? FMassEntityConfig() : FMassEntityConfig(*this);
	EntityConfig.SetOwner(*this);

	const TSubclassOf<UMassStationaryDistanceVisualizationTrait> VisualizationTraitClass
		= GET_INSTANCEDACTORS_CONFIG_VALUE(GetStationaryVisualizationTraitClass());
	if (!UE::InstancedActors::Private::IsSupportedVisualizationTraitClass(VisualizationTraitClass))
	{
		// no template: SpawnEntities skips this instance data's entities
		UE::InstancedActors::Private::ReportUnsupportedVisualizationTraitClass(*World, VisualizationTraitClass);
		EntityTemplateID = FMassEntityTemplateID();
		// neither BuildTemplate nor the refresh below runs for refused data, and GetBulkLOD expects initialized data to have its shared fragment
		SetSharedInstancedActorDataStruct(RefreshSharedFragmentForCurrentLife(MassEntityManager));
		return;
	}

	UMassDistanceLODCollectorTrait* LODCollectorTrait = NewObject<UMassDistanceLODCollectorTrait>(this);
	EntityConfig.AddTrait(*LODCollectorTrait);

	UInstancedActorsVisualizationTrait* VisualizationTrait = NewObject<UInstancedActorsVisualizationTrait>(this, VisualizationTraitClass);
	VisualizationTrait->InitializeFromInstanceData(*this);
	EntityConfig.AddTrait(*VisualizationTrait);

	// Allow UInstancedActorsComponent's to extend entity config
	ExemplarActor.ForEachComponent<UInstancedActorsComponent>(/*bIncludeFromChildActors*/ false
		, [this, &MassEntityManager](const UInstancedActorsComponent* InstancedActorComponent)
		{
			InstancedActorComponent->ModifyMassEntityConfig(MassEntityManager, this, EntityConfig);
		});

	const FMassEntityTemplate& BaseEntityTemplate = EntityConfig.GetOrCreateEntityTemplate(*World);

	FMassEntityTemplateData ModifiedTemplate(BaseEntityTemplate);

	// Cooked and authority sources can reuse a retained base template after deferred despawn
	// Refresh its per life state before extension hooks can override it
	// Pending removal batches defer despawn even with the CVar off, and leave the shared fragment flagged
	const FInstancedActorsDataSharedFragment* CachedSharedFragment = SharedInstancedActorDataStruct.GetPtr<FInstancedActorsDataSharedFragment>();
	const bool bHasDespawnedSharedFragment = CachedSharedFragment && CachedSharedFragment->bInstancedActorsDataDespawnedEntities;
	if (UE::InstancedActors::CVars::bDeferDespawnEntityDestructionWhenLocked || bHasDespawnedSharedFragment)
	{
		SetSharedInstancedActorDataStruct(RefreshSharedFragmentForCurrentLife(MassEntityManager));

		if (FInstancedActorsFragment* InstancedActorFragment = ModifiedTemplate.GetMutableFragment<FInstancedActorsFragment>())
		{
			InstancedActorFragment->InstanceData = this;
		}
		else
		{
			ensureMsgf(false, TEXT("%s: expected an FInstancedActorsFragment in the entity template"), *GetDebugName());
		}

		if (FMassRepresentationFragment* RepresentationFragment = ModifiedTemplate.GetMutableFragment<FMassRepresentationFragment>())
		{
			StampDefaultRepresentation(*RepresentationFragment);
		}
		else
		{
			ensureMsgf(false, TEXT("%s: expected an FMassRepresentationFragment in the entity template"), *GetDebugName());
		}
	}

	ModifyEntityTemplate(ModifiedTemplate, ExemplarActor);
	
	// Allow UInstancedActorsComponent's to extend entity template
	ExemplarActor.ForEachComponent<UInstancedActorsComponent>(/*bIncludeFromChildActors*/ false
		, [this, &MassEntityManager, &ModifiedTemplate](const UInstancedActorsComponent* InstancedActorComponent)
		{
			InstancedActorComponent->ModifyMassEntityTemplate(MassEntityManager, this, ModifiedTemplate);
			return true;
		});

	UMassSpawnerSubsystem* MassSpawnerSubsystem = UWorld::GetSubsystem<UMassSpawnerSubsystem>(GetWorld());
	FMassEntityTemplateRegistry& TemplateRegistry = MassSpawnerSubsystem->GetMutableTemplateRegistryInstance();
	// Register the finalized template under a distinct ID so it doesn't collide with the trait-only base template EntityConfig registered above
	const FMassEntityTemplateID FinalizedTemplateID = FMassEntityTemplateIDFactory::MakeFlavor(BaseEntityTemplate.GetTemplateID(), 1);
	const TSharedRef<FMassEntityTemplate>& FinalizedTemplate = TemplateRegistry.FindOrAddTemplate(FinalizedTemplateID, MoveTemp(ModifiedTemplate));
	EntityTemplateID = FinalizedTemplate->GetTemplateID();
}

void UInstancedActorsData::ModifyEntityTemplate(FMassEntityTemplateData& ModifiedTemplate, const AActor&)
{
	// NOTE: Removes some tags that are added by default by the traits that we add to the original template,
	// but are toggled by the UInstancedActorsStationaryLODBatchProcessor and shouldn't be active when the Mass entities are created.
	ModifiedTemplate.GetMutableTags().Remove(UE::InstancedActors::GetDetailedLODTags());
}

void UInstancedActorsData::ReleaseEntityTemplate()
{
	if (!EntityTemplateID.IsValid())
	{
		return;
	}
	UWorld* World = GetWorld();
	check(World);

	EntityConfig.DestroyEntityTemplate(*World);

	UMassSpawnerSubsystem* MassSpawnerSubsystem = UWorld::GetSubsystem<UMassSpawnerSubsystem>(World);
	FMassEntityTemplateRegistry& TemplateRegistry = MassSpawnerSubsystem->GetMutableTemplateRegistryInstance();
	TemplateRegistry.DestroyTemplate(EntityTemplateID);
	EntityTemplateID = FMassEntityTemplateID();
}

void UInstancedActorsData::SpawnEntities()
{
	LifecycleState = ELifecycleState::SpawnStarted;
	if (bInjectedInstanceData)
	{
		INC_DWORD_STAT_BY(STAT_TotalInstanceCount, NumInstances);
	}
	if (NumValidInstances <= 0)
	{
		// Removal modifiers or offline instance removal may have simply invalidated all InstanceTransforms
		// entries. Free up now-superfluous invalid instance transforms memory (and satisfy IsEmpty check in EndPlay)
		InstanceTransforms.Empty();

		return;
	}

	if (!EntityTemplateID.IsValid()
		&& !UE::InstancedActors::Private::IsSupportedVisualizationTraitClass(GET_INSTANCEDACTORS_CONFIG_VALUE(GetStationaryVisualizationTraitClass())))
	{
		// CreateEntityTemplate reported the class; InstanceTransforms stay the local-space source data, which DespawnEntities keeps,
		// so persistence and a later spawn still see every instance
		return;
	}

	if (!ensureMsgf(EntityTemplateID.IsValid(), TEXT("No entity template generated for %s, skipping entity creation for these entities"), *ActorClass->GetPathName()))
	{
		return;
	}

	UWorld* World = GetWorld();
	check(World);

	UMassSpawnerSubsystem* MassSpawnerSubsystem = World->GetSubsystem<UMassSpawnerSubsystem>();
	check(MassSpawnerSubsystem);

	Entities.Reset();
	Entities.SetNum(InstanceTransforms.Num());

	FInstancedActorsMassSpawnData SpawnData;
	SpawnData.InstanceData = this;
	SpawnData.InstanceTransforms = InstanceTransforms;
	SpawnData.NumEntities = NumValidInstances;

	// Spawn entities
	UE_LOGF(LogInstancedActors, Verbose, "\t%ls spawning %u entities", *GetDebugName(/*bCompact*/ true), NumValidInstances);
	FConstStructView SpawnDataView = FConstStructView::Make(SpawnData);
	TArray<FMassEntityHandle> SpawnedEntities;
	MassSpawnerSubsystem->SpawnEntities(EntityTemplateID, NumValidInstances, SpawnDataView, UInstancedActorsInitializerProcessor::StaticClass(), SpawnedEntities);
	if (SpawnedEntities.IsEmpty())
	{
		// the template did not resolve - a module unload legitimately drops templates of unloading element types;
		// InstanceTransforms stays so a later spawn can recover the data
		UE_LOGF(LogInstancedActors, Warning, "%hs: %ls template %ls did not resolve; %d instances left unspawned"
			, __FUNCTION__, *GetDebugName(/*bCompact*/ true), *EntityTemplateID.ToString(), NumValidInstances);
		Entities.Reset();
		return;
	}
	// a partial batch means entity storage ran out of capacity
	checkf(SpawnedEntities.Num() == NumValidInstances, TEXT("%s: expected %d spawned entities, got %d")
		, *GetDebugName(), NumValidInstances, SpawnedEntities.Num());

	checkSlow(Algo::CountIf(Entities, [](const auto& EntityHandle)
		{ return EntityHandle.IsValid(); }) == NumValidInstances);

	// Now we've seeded Mass entity locations, we can free up now-superfluous InstanceTransforms
	InstanceTransforms.Empty();

	RequestImmediateInstanceDataTick();

	ApplyCachedReplicatedActors();

	OnSpawnEntities();
}

void UInstancedActorsData::SpawnInjectedInstanceBatch(UMassSpawnerSubsystem& Spawner, int32 NumInstanceSlots, TConstArrayView<int32> InstanceIndices)
{
	LifecycleState = ELifecycleState::SpawnStarted;
	const int32 PreviousNumInstances = NumInstances;
	NumInstances += NumInstanceSlots;
	NumValidInstances += InstanceIndices.Num();
	if (!InstanceIndices.IsEmpty())
	{
		FInstancedActorsDataSharedFragment& Shared = SharedInstancedActorDataStruct.Get();
		// A late replicated range can fill holes already passed by bulk LOD work
		Shared.NumEntitySlotsCoveredByBulkLOD = FMath::Min(Shared.NumEntitySlotsCoveredByBulkLOD, InstanceIndices[0]);
	}
	for (int32 InstanceIndex : InstanceIndices)
	{
		if (PendingReplicatedInjectedSpawns.IsValidIndex(InstanceIndex))
		{
			// Consume before creation callbacks, which can remove or despawn this batch
			PendingReplicatedInjectedSpawns[InstanceIndex] = false;
		}
	}
	GetManagerChecked().UpdateInstanceStats(NumInstanceSlots, GetBulkLOD(), /*Increment=*/true);
	INC_DWORD_STAT_BY(STAT_TotalInstanceCount, NumInstanceSlots);
	RequestImmediateInstanceDataTick();

	FInstancedActorsMassSpawnData SpawnData;
	SpawnData.InstanceData = this;
	SpawnData.InstanceTransforms = MakeArrayView(InjectedLocalTransforms).Left(NumInstances);
	SpawnData.FirstInstanceIndex = InstanceIndices.IsEmpty() ? PreviousNumInstances : InstanceIndices[0];
	SpawnData.NumEntities = InstanceIndices.Num();
	SpawnData.InstanceIndices = InstanceIndices;
	SpawnEntityRange(Spawner, SpawnData);

	// Creation callbacks can despawn this source, which has then already notified OnDespawnEntities
	if (LifecycleState == ELifecycleState::SpawnStarted)
	{
		OnInjectedInstanceBatchSpawned();
	}
}

void UInstancedActorsData::SpawnEntityRange(UMassSpawnerSubsystem& Spawner, const FInstancedActorsMassSpawnData& SpawnData)
{
	// Preserve absolute instance indices and leave holes for unspawned slots
	Entities.SetNum(SpawnData.InstanceTransforms.Num());

	TArray<FMassEntityHandle> SpawnedEntities;
	if (SpawnData.NumEntities > 0)
	{
		Spawner.SpawnEntities(EntityTemplateID, SpawnData.NumEntities, FConstStructView::Make(SpawnData), UInstancedActorsInitializerProcessor::StaticClass(), SpawnedEntities);
	}
	// SpawnPendingInjectedInstances checked HasReadyInjectedInstanceTemplate just before and nothing since can release the template,
	// so a short batch means entity storage ran out of capacity, as in SpawnEntities
	checkf(SpawnedEntities.Num() == SpawnData.NumEntities, TEXT("%s: expected %d spawned entities, got %d")
		, *GetDebugName(), SpawnData.NumEntities, SpawnedEntities.Num());
}

void UInstancedActorsData::RequestImmediateInstanceDataTick()
{
	if (UE::InstancedActors::CVars::bUpdateNextTickTimeFragments)
	{
		FInstancedActorsDataSharedFragment* AsShared = SharedInstancedActorDataStruct.GetPtr<FInstancedActorsDataSharedFragment>();
		// New entities need an update even if this source was scheduled later
		if (ensure(AsShared) && AsShared->LastTickTime > 0.0)
		{
			UInstancedActorsSubsystem* InstancedActorSubsystem = UE::InstancedActors::Utils::GetInstancedActorsSubsystem(*GetWorld());
			check(InstancedActorSubsystem);
			InstancedActorSubsystem->UpdateAndResetTickTime(SharedInstancedActorDataStruct);
		}
	}
}

void UInstancedActorsData::DespawnEntities()
{
	if (LifecycleState != ELifecycleState::SpawnStarted && InstanceVisualizations.IsEmpty())
	{
		return;
	}
	const bool bHadStartedSpawning = LifecycleState == ELifecycleState::SpawnStarted;
	if (bHadStartedSpawning)
	{
		LifecycleState = ELifecycleState::Initialized;
	}
	UWorld* World = GetWorld();
	check(World);

	FMassEntityManager& MassEntityManager = GetMassEntityManagerChecked();

	UInstancedActorsRepresentationSubsystem* RepresentationSubsystem = World->GetSubsystem<UInstancedActorsRepresentationSubsystem>();
	check(RepresentationSubsystem);

	AInstancedActorsManager& Manager = GetManagerChecked();
	const FVector WorldToLocalTranslation = -Manager.GetActorLocation();
	const FTransform ManagerTransform = Manager.GetActorTransform();
	const bool bApplyManagerTranslationOnly = (Manager.GetActorQuat().IsIdentity() && Manager.GetActorScale().Equals(FVector::OneVector));

	// Save current entity transforms for a possible respawn, keeping destroyed slots empty
	// Injected replication still holds the original transforms, movement support would need to update those too
	// Unconsumed transforms are already local, so skip reconstruction and conversion when spawning failed
	// Detached sources never respawn, OnDestroyedFromReplication has already zeroed their NumValidInstances
	const bool bReconstructInstanceTransforms = InstanceTransforms.IsEmpty() && !bDetachedFromReplication;
	if (bReconstructInstanceTransforms)
	{
		checkf(NumInstances >= Entities.Num(), TEXT("%s has somehow gained more entities that it's source InstanceTransforms"), *GetDebugName());
		InstanceTransforms.SetNumZeroed(NumInstances);
		NumValidInstances = 0;
	}

	FMassEntityQuery InstancedActorLocationQuery(MassEntityManager.AsShared());
	InstancedActorLocationQuery.AddRequirement<FInstancedActorsFragment>(EMassFragmentAccess::ReadOnly);
	InstancedActorLocationQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);

	TArray<FMassArchetypeEntityCollection> EntityCollectionsToDestroy;
	UE::Mass::Utils::CreateEntityCollections(MassEntityManager, Entities, FMassArchetypeEntityCollection::NoDuplicates, EntityCollectionsToDestroy);

	// Use Mass mutation permission rather than treating observer locks as blocking immediate destruction
	const bool bHasPendingEntityBatches = DeferredDespawnResources && DeferredDespawnResources->NumPendingEntityBatches > 0;
	const bool bDeferDestruction = bHasPendingEntityBatches
		|| (UE::InstancedActors::CVars::bDeferDespawnEntityDestructionWhenLocked && !MassEntityManager.CanMutateSynchronously());
	FMassExecutionContext ExecutionContext(MassEntityManager);
	if (bReconstructInstanceTransforms)
	{
		for (FMassArchetypeEntityCollection& Collection : EntityCollectionsToDestroy)
		{
			InstancedActorLocationQuery.ForEachEntityChunk(Collection, ExecutionContext, [this, &WorldToLocalTranslation, &ManagerTransform](FMassExecutionContext& Context)
				{
					TConstArrayView<FInstancedActorsFragment> InstancedActorFragments = Context.GetFragmentView<FInstancedActorsFragment>();
					TConstArrayView<FTransformFragment> TransformsList = Context.GetFragmentView<FTransformFragment>();
					check(TransformsList.GetTypeSize() == sizeof(FTransform));

					// Re-build InstanceTransforms, being careful to put transforms back into the right index it was created from
					for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
					{
						FInstancedActorsInstanceIndex InstanceIndex = InstancedActorFragments[EntityIt].InstanceIndex;
						InstanceTransforms[InstanceIndex.GetIndex()] = TransformsList[EntityIt].GetTransform();

						checkf(UE::InstancedActors::Utils::IsValidInstanceTransform(InstanceTransforms[InstanceIndex.GetIndex()]), TEXT("Found Mass entity with unexpected Scale 0 'invalid' transform"));

						++NumValidInstances;
					}
				});
		}
	}

	// Include queued removals before releasing their visualization resources
	// The subsystem's dirty list does not keep this IAD alive
	TArray<FMassEntityHandle> EntitiesToDestroy = MoveTemp(Entities);
	// Entries past this point are queued removals whose actors must stay unlinked
	const int32 NumLiveEntities = EntitiesToDestroy.Num();
	PopAllEntitiesPendingDestruction(EntitiesToDestroy);
	if (bInjectedInstanceData && !Manager.HasAuthority())
	{
		UMassActorSubsystem* ActorSubsystem = World->GetSubsystem<UMassActorSubsystem>();
		for (int32 EntityIdx = 0; EntityIdx < EntitiesToDestroy.Num(); ++EntityIdx)
		{
			const FMassEntityHandle Entity = EntitiesToDestroy[EntityIdx];
			FMassEntityView View = FMassEntityView::TryMakeView(MassEntityManager, Entity);
			FMassActorFragment* ActorFragment = View.IsValid() ? View.GetFragmentDataPtr<FMassActorFragment>() : nullptr;
			if (ActorFragment && !ActorFragment->IsOwnedByMass())
			{
				AActor* ReplicatedActor = ActorFragment->GetMutable();
				const FInstancedActorsFragment* InstancedActorFragment = View.GetFragmentDataPtr<FInstancedActorsFragment>();
				if (ReplicatedActor && InstancedActorFragment && EntityIdx < NumLiveEntities)
				{
					// OnRep_InstanceHandle won't fire again, so relink once this instance respawns
					CacheSetReplicatedActorRequest(InstancedActorFragment->InstanceIndex, *ReplicatedActor);
				}
				if (ReplicatedActor && ActorSubsystem && ActorSubsystem->GetEntityHandleFromActor(ReplicatedActor) == Entity)
				{
					ActorSubsystem->RemoveHandleForActor(ReplicatedActor);
				}
				ActorFragment->ResetNoHandleMapUpdate();
			}
		}
	}
	if (bDeferDestruction)
	{
		TSharedRef<UE::InstancedActors::FDeferredDespawnResources> Resources = DeferredDespawnResources ? DeferredDespawnResources.ToSharedRef() : MakeShared<UE::InstancedActors::FDeferredDespawnResources>();
		DeferredDespawnResources.Reset();
		Resources->EntityConfig = UE::InstancedActors::FDeferredDespawnResources::FOwnerlessEntityConfig(EntityConfig);
		// Cleanup waits for this batch and removals already owned by other command buffers
		++Resources->NumPendingEntityBatches;
		Resources->Entities = MoveTemp(EntitiesToDestroy);
		Resources->Visualizations = MoveTemp(InstanceVisualizations);
		Resources->FinalizedTemplateID = EntityTemplateID;
		Resources->WeakWorld = World;
		Resources->WeakManager = &Manager;
		const bool bReceivedInjectedSource = bInjectedInstanceData && !Manager.HasAuthority();
		// Cooked and authority sources can reuse their deterministic base template before this cleanup runs
		// Received sources use a fresh template identity for each life
		if (UE::InstancedActors::CVars::bEnableReleasingEntityTemplatesAndExemplarActors || UE::InstancedActors::CVars::bReleaseEntityTemplateWhenRemovingVisualization)
		{
			if (bReceivedInjectedSource)
			{
				Resources->TemplateReleasePolicy = UE::InstancedActors::FDeferredDespawnResources::ETemplateReleasePolicy::BaseAndFinalized;
			}
			else
			{
				// Invalidate cached defaults before the deterministic ID can be reused
				// Existing entities own their fragment values and retain their visualizations above
				World->GetSubsystem<UMassSpawnerSubsystem>()->GetMutableTemplateRegistryInstance().DestroyTemplate(EntityTemplateID);
				Resources->FinalizedTemplateID = FMassEntityTemplateID();
			}
		}
		for (FInstancedActorsVisualizationInfo& Visualization : Resources->Visualizations)
		{
			if (Visualization.AssetLoadHandle.IsValid())
			{
				// Prevent an old completion from updating a restarted life's visualizations
				Visualization.AssetLoadHandle->CancelHandle();
				Visualization.AssetLoadHandle.Reset();
			}
		}
		InstanceVisualizations.Reset();
		InstanceVisualizationAllocationFlags.Reset();
		EntityConfig = FMassEntityConfig(*this);
		EntityTemplateID = FMassEntityTemplateID();
		// Break when the batch is pushed, as queued removals do, so the stack shows who despawned
		MASS_BREAKPOINT(UE::Mass::Debug::FBreakpoint::CheckDestroyEntityBreakpoints(Resources->Entities));
		MassEntityManager.Defer().PushCommand<FMassDeferredDestroyCommand>([Resources](FMassEntityManager& EntityManager)
			{
				Resources->Destroy(EntityManager);
			});
	}
	else
	{
		DeferredDespawnResources.Reset();
		MassEntityManager.BatchDestroyEntities(EntitiesToDestroy);
		RemoveAllVisualizations();
	}

	Entities.Reset();

	// Skipped together with the reconstruction: the checkSlow is a post-reconstruction invariant (on the skip path
	// NumValidInstances keeps the pre-spawn value, which a sub-1 ScaleEntityCount on first init legitimately holds
	// below the valid-transform count), and unconsumed transforms are already local.
	// Detached sources skip it too, with NumValidInstances zeroed and no transforms to convert
	if (bReconstructInstanceTransforms)
	{
		checkSlow(NumValidInstances == Algo::CountIf(InstanceTransforms, [](const FTransform& InstanceTransform)
			{ return UE::InstancedActors::Utils::IsValidInstanceTransform(InstanceTransform); }));

		// Convert gathered transforms back to local space
		if (bApplyManagerTranslationOnly)
		{
			for (FTransform& InstanceTransform : InstanceTransforms)
			{
				if (UE::InstancedActors::Utils::IsValidInstanceTransform(InstanceTransform))
				{
					InstanceTransform.AddToTranslation(WorldToLocalTranslation);
				}
			}
		}
		else
		{
			for (FTransform& InstanceTransform : InstanceTransforms)
			{
				if (UE::InstancedActors::Utils::IsValidInstanceTransform(InstanceTransform))
				{
					InstanceTransform.SetToRelativeTransform(ManagerTransform);
				}
			}
		}
	}

	// Retire the bookkeeping in shared fragment storage retained by Mass

	FInstancedActorsDataSharedFragment ManagerFragment;
	ManagerFragment.InstanceData = this;
	FSharedStruct SharedFragmentInstance = MassEntityManager.GetOrCreateSharedFragment(ManagerFragment);

	FInstancedActorsDataSharedFragment* AsSharedManagerFragment = SharedFragmentInstance.GetPtr<FInstancedActorsDataSharedFragment>();
	if (ensure(AsSharedManagerFragment) && AsSharedManagerFragment->InstanceData == this)
	{
		// Decrement the stats before resetting
		if (bHadStartedSpawning)
		{
			Manager.UpdateInstanceStats(NumInstances, AsSharedManagerFragment->BulkLOD, /*Increment=*/false);
		}
		AsSharedManagerFragment->BulkLOD = EInstancedActorsBulkLOD::MAX;
		AsSharedManagerFragment->NumEntitySlotsCoveredByBulkLOD = 0;

		if (bDeferDestruction)
		{
			// IA processors must skip retired entities until the command flushes
			AsSharedManagerFragment->bInstancedActorsDataDespawnedEntities = true;
		}
	}

	if (bHadStartedSpawning)
	{
		DEC_DWORD_STAT_BY(STAT_TotalInstanceCount, NumInstances);
	}

	// Injected membership and pending spawns survive a local restart
	if (!bInjectedInstanceData)
	{
		InstanceDeltas.Reset(/*bMarkDirty*/ false);
	}

	if (bHadStartedSpawning)
	{
		OnDespawnEntities();
	}
}

void UInstancedActorsData::DespawnEntities(bool /*bIsSwitchingSubsystems*/)
{
	DespawnEntities();
}

AInstancedActorsManager* UInstancedActorsData::GetManager() const
{
	if (UObject* Outer = GetOuter())
	{
		check(Outer->IsA<AInstancedActorsManager>());
		return static_cast<AInstancedActorsManager*>(Outer);
	}
	return nullptr;
}

AInstancedActorsManager& UInstancedActorsData::GetManagerChecked() const
{
	AInstancedActorsManager* Manager = GetManager();
	check(Manager);
	return *Manager;
}

UInstancedActorsData* UInstancedActorsData::GetInstanceDataForEntity(const FMassEntityManager& EntityManager, const FMassEntityHandle EntityHandle)
{
	FMassEntityView EntityView(EntityManager, EntityHandle);
	if (EntityView.IsSet())
	{
		if (FInstancedActorsFragment* InstancedActorFragment = EntityView.GetFragmentDataPtr<FInstancedActorsFragment>())
		{
			return InstancedActorFragment->InstanceData.Get();
		}
	}

	return nullptr;
}

bool UInstancedActorsData::HasSpawnedEntities() const
{
	return !Entities.IsEmpty();
}
int32 UInstancedActorsData::GetNumInstances() const
{
	// Count entity slots after spawning or working transforms before spawning, not pending injected records
	// @see SpawnEntities
	return HasSpawnedEntities() ? Entities.Num() : InstanceTransforms.Num();
}

int32 UInstancedActorsData::GetNumFreeInstances() const
{
	return GetNumInstances() - NumValidInstances;
}

bool UInstancedActorsData::IsValidInstance(const FInstancedActorsInstanceHandle& InstanceHandle) const
{
	if (HasSpawnedEntities())
	{
		return InstanceHandle.InstancedActorData == this && Entities.IsValidIndex(InstanceHandle.GetIndex()) && Entities[InstanceHandle.GetIndex()].IsValid();
	}
	else
	{
		return InstanceHandle.InstancedActorData == this && InstanceTransforms.IsValidIndex(InstanceHandle.GetIndex()) && UE::InstancedActors::Utils::IsValidInstanceTransform(InstanceTransforms[InstanceHandle.GetIndex()]);
	}
}

#if WITH_EDITOR
void UInstancedActorsData::SetEditorPreviewVisualization(const FInstancedActorsVisualizationDesc& Info)
{
	EditorPreviewVisualization = Info;
}

void UInstancedActorsData::RepopulateEditorInstancePreviews()
{
	// Display each ISM at the same relative transform as the original static mesh component.
	const bool bHasValidPreviewDescriptors = EditorPreviewVisualization.ISMComponentDescriptors.Num() == EditorPreviewISMComponents.Num();
	if (!bHasValidPreviewDescriptors)
	{
		UE_LOGF(LogInstancedActors, Warning, "UInstancedActorsData '%ls' num preview components mismatch with saved component descriptors. Falling back to identity relative transform.", *GetDebugName(/*bCompact*/ false))
	}

	// Batch re-add ISMC instances, taking into account each ISM's relative transform.
	for (int32 ISMCIndex = 0; ISMCIndex < EditorPreviewISMComponents.Num(); ++ISMCIndex)
	{
		TObjectPtr<UInstancedStaticMeshComponent> ISMComponent = EditorPreviewISMComponents[ISMCIndex];

		if (ISMComponent == nullptr)
		{
			ensureMsgf(false, TEXT("UInstancedActorsData has a null EditorPreviewISMComponents element: %s"), *GetDebugName(/*bCompact*/ false));
			continue;
		}

		ISMComponent->ClearInstances();
		if (bHasValidPreviewDescriptors)
		{
			TArray<FTransform> RelativeInstanceTransforms;
			RelativeInstanceTransforms.Reserve(InstanceTransforms.Num());
			const FTransform& LocalTransform = EditorPreviewVisualization.ISMComponentDescriptors[ISMCIndex].LocalTransform;
			for (const FTransform& InstanceTransform : InstanceTransforms)
			{
				RelativeInstanceTransforms.Add(LocalTransform * InstanceTransform);
			}
			ISMComponent->AddInstances(RelativeInstanceTransforms, false, false, false);
		}
		else
		{
			ISMComponent->AddInstances(InstanceTransforms, false, false, false);
		}
	}
}

FInstancedActorsInstanceHandle UInstancedActorsData::AddInstance(const FTransform& Transform, const bool bWorldSpace)
{
	checkf(GetManagerChecked().HasActorBegunPlay() == false, TEXT("UInstancedActorsData doesn't yet support runtime addition of instances"));

	const bool bIsValidInstanceTransform = UE::InstancedActors::Utils::IsValidInstanceTransform(Transform);
	if (!ensureMsgf(bIsValidInstanceTransform, TEXT("Transform must have a non-zero scale. Instanced Actors use Scale = 0 to denote invalid instances")))
	{
		return FInstancedActorsInstanceHandle();
	}

	// Do we have a free / invalid index to reuse?
	int32 NewInstanceIndex = UE::InstancedActors::CVars::bRecycleInvalidInstances ? InstanceTransforms.IndexOfByPredicate([](const FTransform& InstanceTransform)
		{ return !UE::InstancedActors::Utils::IsValidInstanceTransform(InstanceTransform); })
		: INDEX_NONE;

	// If available, a relative transform is applied to each ISM that matches the original actor's SM's relative transform. 
	// This way, the editor preview looks the same as the actor's static mesh layout. The relative transform info is cached
	// once at the creation of the instance data. For editor-time, manually created InstancedActorsManagers it may get out of
	// sync if the actor BP is modified. Converting back to actors and then instanced actors is a way to force refresh.
	const bool bHasValidPreviewDescriptors = EditorPreviewVisualization.ISMComponentDescriptors.Num() == EditorPreviewISMComponents.Num();
	if (!bHasValidPreviewDescriptors)
	{
		UE_LOGF(LogInstancedActors, Warning, "UInstancedActorsData '%ls' num preview components mismatch with saved component descriptors. Falling back to identity relative transform.", *GetDebugName(/*bCompact*/ false))
	}
	
	if (NewInstanceIndex != INDEX_NONE)
	{
		InstanceTransforms[NewInstanceIndex] = Transform;

		for (int32 ISMCIndex = 0; ISMCIndex < EditorPreviewISMComponents.Num(); ++ISMCIndex)
		{
			TObjectPtr<UInstancedStaticMeshComponent> ISMComponent = EditorPreviewISMComponents[ISMCIndex];

			if (ISMComponent == nullptr)
			{
				ensureMsgf(false, TEXT("UInstancedActorsData has a null EditorPreviewISMComponents element: %s"), *GetDebugName(/*bCompact*/ false));
				continue;
			}

			const FTransform& LocalTransform = bHasValidPreviewDescriptors ? EditorPreviewVisualization.ISMComponentDescriptors[ISMCIndex].LocalTransform : FTransform::Identity;
			ISMComponent->UpdateInstanceTransform(NewInstanceIndex, LocalTransform * Transform, bWorldSpace, /*bMarkRenderStateDirty*/ true, /*bTeleport*/ true);
		}
	}
	// Add a new instance
	else if (!ensureMsgf(InstanceTransforms.Num() < FInstancedActorsInstanceIndex::INSTANCED_INDEX_MAX, TEXT("Instance Actors do not support more than 65534 instances per cell. Make the cells smaller or lower the density of actors.")))
	{
		return FInstancedActorsInstanceHandle();
	}
	else
	{
		NewInstanceIndex = InstanceTransforms.Add(Transform);
		// keeps NumInstances in step with the slots, since DespawnEntities sizes InstanceTransforms from it
		++NumInstances;

		for (int32 ISMCIndex = 0; ISMCIndex < EditorPreviewISMComponents.Num(); ++ISMCIndex)
		{
			TObjectPtr<UInstancedStaticMeshComponent> ISMComponent = EditorPreviewISMComponents[ISMCIndex];

			if (ISMComponent == nullptr)
			{
				ensureMsgf(false, TEXT("UInstancedActorsData has a null EditorPreviewISMComponents element: %s"), *GetDebugName(/*bCompact*/ false));
				continue;
			}

			const FTransform& LocalTransform = bHasValidPreviewDescriptors ? EditorPreviewVisualization.ISMComponentDescriptors[ISMCIndex].LocalTransform : FTransform::Identity;
			ISMComponent->AddInstance(LocalTransform * Transform, bWorldSpace);
		}
	}

	++NumValidInstances;
	check(NumValidInstances <= InstanceTransforms.Num());

	if (bWorldSpace)
	{
		const FTransform& ManagerTransform = GetManagerChecked().GetActorTransform();
		InstanceTransforms[NewInstanceIndex].SetToRelativeTransform(ManagerTransform);
	}

	ensure(CachedLocalBounds.IsValid);
	Bounds += CachedLocalBounds.TransformBy(InstanceTransforms[NewInstanceIndex]);

	return FInstancedActorsInstanceHandle(*this, FInstancedActorsInstanceIndex(NewInstanceIndex));
}

bool UInstancedActorsData::RemoveInstance(const FInstancedActorsInstanceHandle& InstanceToRemove)
{
	if (ensureMsgf(IsValidInstance(InstanceToRemove), TEXT("Attempting to remove invalid instance (%s) from %s"), *InstanceToRemove.GetDebugName(), *GetDebugName()))
	{
		// Invalidate instance data by setting scale 0
		UE::InstancedActors::Utils::InvalidateInstanceTransform(InstanceTransforms[InstanceToRemove.GetIndex()]);
		--NumValidInstances;
		check(NumValidInstances >= 0);

		// Hide now-free Preview ISMC instances by setting transform with 0 scale
		const static FTransform ScaleZeroTransform(FQuat::Identity, FVector::ZeroVector, FVector::ZeroVector);
		for (UInstancedStaticMeshComponent* EditorPreviewISMComponent : EditorPreviewISMComponents)
		{
			if (EditorPreviewISMComponent == nullptr)
			{
				ensureMsgf(false, TEXT("UInstancedActorsData has a null EditorPreviewISMComponents element: %s"), *GetDebugName(/*bCompact*/ false));
				continue;
			}

			EditorPreviewISMComponent->UpdateInstanceTransform(InstanceToRemove.GetIndex(), ScaleZeroTransform, /*bWorldSpace*/ false, /*bMarkRenderStateDirty*/ true, /*bTeleport*/ true);
		}

		RecalculateBounds();

		return true;
	}

	return false;
}

bool UInstancedActorsData::SetInstanceTransform(const FInstancedActorsInstanceHandle& InstanceHandle, const FTransform& Transform, const bool bWorldSpace)
{
	checkf(GetManagerChecked().HasActorBegunPlay() == false, TEXT("UInstancedActorsData doesn't yet support runtime transformation of instances"));

	const bool bIsValidInstanceTransform = UE::InstancedActors::Utils::IsValidInstanceTransform(Transform);
	if (!ensureMsgf(bIsValidInstanceTransform, TEXT("Transform must have a non-zero scale. Instanced Actors use Scale = 0 to denote invalid instances")))
	{
		return false;
	}

	// Display each ISM at the same relative transform as the original static mesh component.
	const bool bHasValidPreviewDescriptors = EditorPreviewVisualization.ISMComponentDescriptors.Num() == EditorPreviewISMComponents.Num();
	if (!bHasValidPreviewDescriptors)
	{
		// Component descriptors are saved along with the preview ISMs when the InstancedActorsManager created this InstancedActorsData.
		// Recreate the IAD to ensure that ISM components and ISM component descriptors in EditorPreviewVisualization are in sync.
		UE_LOGF(LogInstancedActors, Warning, "UInstancedActorsData '%ls' num preview components mismatch with saved component descriptors. Falling back to identity relative transform.", *GetDebugName(/*bCompact*/ false))
	}

	for (int32 ISMCIndex = 0; ISMCIndex < EditorPreviewISMComponents.Num(); ++ISMCIndex)
	{
		TObjectPtr<UInstancedStaticMeshComponent> ISMComponent = EditorPreviewISMComponents[ISMCIndex];

		if (ISMComponent == nullptr)
		{
			ensureMsgf(false, TEXT("UInstancedActorsData has a null EditorPreviewISMComponents element: %s"), *GetDebugName(/*bCompact*/ false));
			continue;
		}

		const FTransform& LocalTransform = bHasValidPreviewDescriptors ? EditorPreviewVisualization.ISMComponentDescriptors[ISMCIndex].LocalTransform : FTransform::Identity;
		ISMComponent->UpdateInstanceTransform(InstanceHandle.GetIndex(), LocalTransform * Transform, bWorldSpace, /*bMarkRenderStateDirty*/ true, /*bTeleport*/ true);
	}

	InstanceTransforms[InstanceHandle.GetIndex()] = Transform;
	if (bWorldSpace)
	{
		const FTransform& ManagerTransform = GetManagerChecked().GetActorTransform();
		InstanceTransforms[InstanceHandle.GetIndex()].SetToRelativeTransform(ManagerTransform);
	}

	RecalculateBounds();

	return true;
}

void UInstancedActorsData::ForEachEditorPreviewISMC(TFunctionRef<bool(UInstancedStaticMeshComponent& /*ISMComponent*/)> InFunction) const
{
	// Iterate ISMComponents
	for (UInstancedStaticMeshComponent* EditorPreviewISMComponent : EditorPreviewISMComponents)
	{
		if (IsValid(EditorPreviewISMComponent))
		{
			const bool bContinue = InFunction(*EditorPreviewISMComponent);
			if (!bContinue)
			{
				break;
			}
		}
	}
}
#endif // WITH_EDITOR

FInstancedActorsInstanceIndex UInstancedActorsData::GetInstanceIndexForEntity(const FMassEntityHandle EntityHandle) const
{
	FMassEntityManager& EntityManager = GetMassEntityManagerChecked();
	if (ensure(EntityManager.IsEntityValid(EntityHandle)))
	{
		const FInstancedActorsFragment* InstancedActorFragment = EntityManager.GetFragmentDataPtr<FInstancedActorsFragment>(EntityHandle);
		if (ensure(InstancedActorFragment != nullptr))
		{
			return InstancedActorFragment->InstanceIndex;
		}
	}

	return FInstancedActorsInstanceIndex();
}

FMassEntityHandle UInstancedActorsData::GetEntity(FInstancedActorsInstanceIndex InstanceIndex) const
{
	if (Entities.IsValidIndex(InstanceIndex.GetIndex()))
	{
		return Entities[InstanceIndex.GetIndex()];
	}
	return FMassEntityHandle();
}

void UInstancedActorsData::SetSharedInstancedActorDataStruct(FSharedStruct InSharedStruct)
{
	checkf(InSharedStruct.GetPtr<FInstancedActorsDataSharedFragment>(), TEXT("We expect only FInstancedActorsDataSharedFragment-base types here"));
	checkf(SharedInstancedActorDataStruct.IsValid() == false 
		|| InSharedStruct.GetMemory() == SharedInstancedActorDataStruct.GetMemory()
		, TEXT("We don't expect to override this value"));

	SharedInstancedActorDataStruct = TStructView<FInstancedActorsDataSharedFragment>(InSharedStruct.GetMemory());
}

FString UInstancedActorsData::GetDebugName(bool bCompact) const
{
	if (bCompact)
	{
		return FString::Printf(TEXT("%u %s (%p)"), ID, *GetNameSafe(ActorClass.Get()), this);
	}
	else
	{
		return FString::Printf(TEXT("%s : %u (%s)"), *GetManagerChecked().GetPathName(), ID, *GetNameSafe(ActorClass.Get()));
	}
}

void UInstancedActorsData::DeferEntitiesPendingDestruction(FMassExecutionContext& Context)
{
	check(IsInGameThread());
	TArray<FMassEntityHandle> PendingEntities;
	PopAllEntitiesPendingDestruction(PendingEntities);
	if (PendingEntities.IsEmpty())
	{
		return;
	}

	FMassEntityManager& EntityManager = Context.GetEntityManagerChecked();
	for (const FMassEntityHandle Entity : PendingEntities)
	{
		if (EntityManager.IsEntityValid(Entity))
		{
			if (FMassRepresentationFragment* Representation = EntityManager.GetFragmentDataPtr<FMassRepresentationFragment>(Entity))
			{
				Representation->bIsPendingDestruction = true;
			}
		}
	}

	if (!DeferredDespawnResources)
	{
		DeferredDespawnResources = MakeShared<UE::InstancedActors::FDeferredDespawnResources>();
	}
	++DeferredDespawnResources->NumPendingEntityBatches;
	Context.Defer().PushCommand<UE::InstancedActors::FDeferredRemoveEntitiesCommand>(MoveTemp(PendingEntities), DeferredDespawnResources);
}

void UInstancedActorsData::PopAllEntitiesPendingDestruction(TArray<FMassEntityHandle>& InOutEntities)
{
    FScopeLock Lock(&PendingDestructionCS);
    InOutEntities.Append(MoveTemp(EntitiesPendingDestruction));
}

void UInstancedActorsData::PostDuplicate(EDuplicateMode::Type DuplicateMode)
{
	Super::PostDuplicate(DuplicateMode);

#if WITH_EDITORONLY_DATA
	if (DuplicateMode == EDuplicateMode::PIE)
	{
		// Destroy editor preview ISMCs in PIE
		for (UInstancedStaticMeshComponent* EditorPreviewISMComponent : EditorPreviewISMComponents)
		{
			if (IsValid(EditorPreviewISMComponent))
			{
				EditorPreviewISMComponent->DestroyComponent();
			}
		}
		EditorPreviewISMComponents.Empty();
	}
#endif
}

FBox UInstancedActorsData::CalculateBoundsForTransforms(TConstArrayView<FTransform> Transforms) const
{
	ensure(CachedLocalBounds.IsValid);
	FBox Result(ForceInit);
	for (const FTransform& Transform : Transforms)
	{
		if (UE::InstancedActors::Utils::IsValidInstanceTransform(Transform))
		{
			Result += CachedLocalBounds.TransformBy(Transform);
		}
	}
	return Result;
}

void UInstancedActorsData::PostLoad()
{
	Super::PostLoad();

	SetupLoadedInstances();
}

void UInstancedActorsData::SetupLoadedInstances()
{
	if (bHasSetupLoadedInstances)
	{
		return;
	}
	
	bHasSetupLoadedInstances = true;
	
	NumInstances = InstanceTransforms.Num();

	// Cache asset bounds
	if (!CachedLocalBounds.IsValid)
	{
		CachedLocalBounds = AInstancedActorsManager::CalculateBounds(ActorClass);
	}
	ensure(CachedLocalBounds.IsValid);
	
	if (!Bounds.IsValid)
	{
		// Update bounds for InstanceData saved prior to addition of Bounds property
		if (NumValidInstances > 0)
		{
			RecalculateBounds();
		}
		else
		{
			// Note: UInstancedActorsData::Bounds mustn't be 0 sized by default, otherwise the first AddInstance
			//       would stretch the bounds from origin - instead we want the first AddInstance to init the bounds.
			Bounds = FBox(FVector::ZeroVector, FVector::ZeroVector);
		}
	}
	ensure(Bounds.IsValid);

#if WITH_EDITORONLY_DATA
	UWorld* World = GetWorld();
	if (World && World->IsGameWorld())
	{
		// Destroy editor preview ISMCs in game worlds
		for (UInstancedStaticMeshComponent* EditorPreviewISMComponent : EditorPreviewISMComponents)
		{
			if (IsValid(EditorPreviewISMComponent))
			{
				EditorPreviewISMComponent->DestroyComponent();
			}
		}
		EditorPreviewISMComponents.Empty();
	}
#endif

	//check(CompressedInstanceTransforms.IsEmpty());

	// Prepare instance delta list for replication and persistence
	InstanceDeltas.Initialize(*this);

	AdditionalTags.CalcHash();
}

void UInstancedActorsData::UpdateCullDistance()
{
	// NOTE: Computations are done in float but should be moved to FVector::FReal
	//		 Kept in floats because SetCullDistances, SetCachedMaxDrawDistance and ComputeBoundsDrawDistance still all use float based values and these are used to compute & set the values

	MaxDrawDistance = FLT_MAX;
	LowLODDrawDistance = FLT_MAX;

	double SettingsMaxInstanceDistance = FInstancedActorsSettings::DefaultMaxInstanceDistance;
	float LODDistanceScale = 1.0f;
	double GlobalMaxInstanceDistanceScale = 1.0;

	const FInstancedActorsSettings* Settings = GetSettingsPtr<const FInstancedActorsSettings>();
	if (Settings)
	{
		Settings->ComputeLODDistanceData(SettingsMaxInstanceDistance, GlobalMaxInstanceDistanceScale, LODDistanceScale);
	}

	for (FInstancedActorsVisualizationInfo& Visualization : InstanceVisualizations)
	{
		for (UInstancedStaticMeshComponent* ISMComponent : Visualization.ISMComponents)
		{
			if (ISMComponent->GetStaticMesh() == nullptr)
			{
				continue;
			}

			// Compute the fixed distance culled max draw distance - can't be tweaked
			// (@TODO: compute average scale of all instances?)
			const FStaticMeshRenderData* RenderData = ISMComponent->GetStaticMesh()->GetRenderData();
			if (RenderData == nullptr || RenderData->LODResources.Num() == 0)
			{
				continue;
			}

			const FVector AverageScale = FVector::OneVector;
			const FBoxSphereBounds ScaledBounds = RenderData->Bounds.TransformBy(FTransform(FRotator::ZeroRotator, FVector::ZeroVector, AverageScale));
			//const float DistanceCulledMaxDrawDistance = AFortWorldSettings::CalculateInterpolatedCullDistance(WorldSettings, ScaledBounds.SphereRadius);

			// Does the static mesh qualify for far distance rendering?
			// NOTE: currently using max triangle count of lowest LOD until all the Settings objects are setup correctly
			const int32 FarDistanceMaxTriangleCount = UE::InstancedActors::CVars::LowLODMaxTriangleCountForFarDistanceRendering;
			const int32 MaxLODIndex = RenderData->LODResources.Num() - 1;
			int32 LowLODTriangleCount = 0;
			for (int32 SectionIndex = 0; SectionIndex < RenderData->LODResources[MaxLODIndex].Sections.Num(); ++SectionIndex)
			{
				LowLODTriangleCount += RenderData->LODResources[MaxLODIndex].Sections[SectionIndex].NumTriangles;
			}

			bool bScreenSizeDistanceCulled = LowLODTriangleCount > FarDistanceMaxTriangleCount || !UE::InstancedActors::CVars::bEnableFarDistanceRendering;
			if (Settings && Settings->bOverride_bDisableAutoDistanceCulling)
			{
				bScreenSizeDistanceCulled = !Settings->bDisableAutoDistanceCulling;
			}

			// Set the correct max draw distance depending if the component is distance culled or not
			float ISMMaxDrawDistance = /*bScreenSizeDistanceCulled ? DistanceCulledMaxDrawDistance : */UE::InstancedActors::CVars::MaxDrawDistance;

			// Clamp to per instance max draw distance as well setup by the settings
			if (Settings && Settings->bOverride_MaxInstanceDistances)
			{
				ISMMaxDrawDistance = SettingsMaxInstanceDistance > 0 ? SettingsMaxInstanceDistance : UE::InstancedActors::CVars::MaxDrawDistance;
			}

			ISMMaxDrawDistance *= GlobalMaxInstanceDistanceScale;

			// Force max draw distance to the global setting, ignoring setting overrides, if requested.
			ISMMaxDrawDistance = UE::InstancedActors::CVars::ForceMaxDrawDistance ? UE::InstancedActors::CVars::MaxDrawDistance : ISMMaxDrawDistance;

			// Store the culling distances values on the ISM component itself
			const float EndCullDistance = ISMMaxDrawDistance;
			const float StartCullDistance = EndCullDistance;
			ISMComponent->SetCullDistances(StartCullDistance, EndCullDistance);
			// Culling from cache max draw distance use distance to center (would need to adjust for radius as well then?)
			// This performs coarse CPU side culling first on whole ISM - but since we deactivate the ISM when beyong the max draw distance
			// this isn't really necessary and 'fixes' the wrong culling behavior
			// @todo consider whether to call the below.
			// ISMComponent->SetCachedMaxDrawDistance(MaxDrawDistance);

			ISMComponent->SetLODDistanceScale(LODDistanceScale);

			// Generate a projection matrix: ComputeBoundsDrawDistance only uses (0, 0) and (1, 1) of this matrix.
			// (these values are the same when used during computation of the screen sizes in UStaticMesh bAutoComputeLODScreenSize
			const float HalfFOV = UE_PI * 0.25f;
			const float ScreenWidth = 1920.0f;
			const float ScreenHeight = 1080.0f;
			const FPerspectiveMatrix ProjMatrix(HalfFOV, ScreenWidth, ScreenHeight, 1.0f);

			const float SphereRadius = ScaledBounds.SphereRadius;
			const float LowLODScreenSize = RenderData->ScreenSize[MaxLODIndex].GetValue();
			float ISMLowLODDrawDistance = ComputeBoundsDrawDistance(LowLODScreenSize, SphereRadius, ProjMatrix);

			// And clamp to global forced low LOD distance as well
			ISMLowLODDrawDistance = FMath::Min(ISMLowLODDrawDistance, UE::InstancedActors::CVars::ForcedLowLODStartDrawDistance);

			// Apply the override if set on the settings object
			if (Settings && Settings->bOverride_ForceLowRepresentationLODDistance)
			{
				// Take value as is or apply min to make sure we are not pushing LODs further than the auto computed value?
				ISMLowLODDrawDistance = FMath::Min(ISMLowLODDrawDistance, Settings->ForceLowRepresentationLODDistance);
			}

			// Clamp for ISM
			// Clamp to ISMMaxDrawDistance to make sure we are not pushing the low LOD further than the final draw distance
			ISMLowLODDrawDistance = FMath::Min(ISMLowLODDrawDistance, ISMMaxDrawDistance);

			// Update shared actor data distances
			MaxDrawDistance = FMath::Min(MaxDrawDistance, ISMMaxDrawDistance);
			LowLODDrawDistance = FMath::Min(LowLODDrawDistance, ISMLowLODDrawDistance);
		}
	}
}

FMassEntityManager& UInstancedActorsData::GetMassEntityManagerChecked() const
{
	return GetManagerChecked().GetMassEntityManagerChecked();
}

void UInstancedActorsData::OnCreatedFromReplication()
{
	bInjectedInstanceData = true;
	SetFlags(RF_Transient);
	InstanceDeltas.Initialize(*this);
	GetManagerChecked().AddReplicatedSubObject(this);
}

void UInstancedActorsData::OnDestroyedFromReplication()
{
	// Iris can detach injected sources while keeping their startup manager
	if (bDetachedFromReplication)
	{
		return;
	}
	bDetachedFromReplication = true;
	AInstancedActorsManager& Manager = GetManagerChecked();
	Manager.RemoveReplicatedSubObject(this);
	Manager.UnregisterReplicatedInjectedInstanceData(*this);
	// DespawnEntities skips the rebuild that would recount live instances, and none remain
	NumValidInstances = 0;
	DespawnEntities();
	Deinitialize();
	if (!CachedSetReplicatedActorRequests.IsEmpty())
	{
		const UWorld* World = Manager.GetWorld();
		const bool bManagerTearingDown = Manager.IsActorBeingDestroyed() || !Manager.HasActorBegunPlay() || (World && World->bIsTearingDown);
		if (!bManagerTearingDown)
		{
			const int32 NumLiveActorLinks = Algo::CountIf(CachedSetReplicatedActorRequests, [](const FSetReplicatedActorRequests& Request)
			{
				const AActor* Actor = Request.Actor.Get();
				return Actor && !Actor->IsActorBeingDestroyed();
			});
			if (NumLiveActorLinks > 0)
			{
				static bool bLoggedDroppedActorLinks = false;
				if (!bLoggedDroppedActorLinks)
				{
					bLoggedDroppedActorLinks = true;
					UE_LOGF(LogInstancedActors, Warning, "%ls detached from replication while dropping %d live replicated actor link(s) on active manager %ls; hydrated actors will not relink if this source is recreated under Iris",
						*GetPathName(), NumLiveActorLinks, *Manager.GetPathName());
				}
			}
		}
	}
	CachedSetReplicatedActorRequests.Reset();
}

void UInstancedActorsData::OnRep_InjectedSource()
{
	if (!bInjectedInstanceData || GetManagerChecked().HasAuthority() || !InjectedSource.SourceActorClass)
	{
		return;
	}

	if (!ActorClass)
	{
		ActorClass = InjectedSource.SourceActorClass;
	}
	ID = InjectedSource.InstanceDataID;
	AdditionalTags = InjectedSource.AdditionalTags;
	AdditionalTags.CalcHash();
	// Both notifications queue manager insertion, record import and entity spawning
	GetManagerChecked().RequestMaterializeReplicatedInjectedInstanceData(*this);
}

void UInstancedActorsData::OnRep_ReplicatedInjectedTransforms()
{
	bReplicatedInjectedTransformsNeedImport = true;
	bLoggedInvalidReplicatedInjectedTransforms = false;
	if (bInjectedInstanceData && InjectedSource.SourceActorClass)
	{
		GetManagerChecked().RequestMaterializeReplicatedInjectedInstanceData(*this);
	}
}

FInstancedActorsInstanceIndex UInstancedActorsData::AppendInjectedLocalTransforms(TArray<FTransform>&& LocalTransforms)
{
	AInstancedActorsManager& Manager = GetManagerChecked();
	constexpr int32 MaxInjectedInstances = int32(FInstancedActorsInstanceIndex::INSTANCED_INDEX_MAX) + 1;
	if (LocalTransforms.Num() > MaxInjectedInstances - InjectedLocalTransforms.Num())
	{
		UE_LOGF(LogInstancedActors, Warning, "%ls cannot append %d injected instances to %ls, it already retains %d of the maximum %d records", *Manager.GetPathName(), LocalTransforms.Num(), *GetPathName(), InjectedLocalTransforms.Num(), MaxInjectedInstances);
		return FInstancedActorsInstanceIndex();
	}

	const int32 FirstInstanceIndex = InjectedLocalTransforms.Num();
	ReplicatedInjectedTransforms.Append(FirstInstanceIndex, LocalTransforms);
	InjectedLocalTransforms.Append(MoveTemp(LocalTransforms));
	return FInstancedActorsInstanceIndex(FirstInstanceIndex);
}

bool UInstancedActorsData::IsInjectedInstanceLive(FInstancedActorsInstanceIndex InstanceIndex) const
{
	return bInjectedInstanceData && InjectedLocalTransforms.IsValidIndex(InstanceIndex.GetIndex()) && UE::InstancedActors::Utils::IsValidInstanceTransform(InjectedLocalTransforms[InstanceIndex.GetIndex()]);
}

void UInstancedActorsData::ImportReplicatedInjectedTransforms()
{
	if (!bReplicatedInjectedTransformsNeedImport)
	{
		return;
	}
	const auto LogInvalidChunk = [this](int32 First, const TCHAR* Reason)
	{
		if (!bLoggedInvalidReplicatedInjectedTransforms)
		{
			bLoggedInvalidReplicatedInjectedTransforms = true;
			UE_LOGF(LogInstancedActors, Warning, "%ls cannot import injected transforms at index %d: %ls, import remains pending", *GetPathName(), First, Reason);
		}
	};
	constexpr int32 ChunkSize = FInstancedActorsInjectedTransformList::MaxTransformsPerChunk;
	constexpr int32 MaxInstances = int32(FInstancedActorsInstanceIndex::INSTANCED_INDEX_MAX) + 1;
	TArray<const FInstancedActorsInjectedTransformChunk*> ChunksByRange;
	ChunksByRange.SetNumZeroed(ImportedInjectedLiveMasks.Num());
	for (const FInstancedActorsInjectedTransformChunk& Chunk : ReplicatedInjectedTransforms.GetChunks())
	{
		const int32 First = Chunk.FirstInstanceIndex.GetIndex();
		if (!ensure(First < MaxInstances && First % ChunkSize == 0 && Chunk.LiveMask != 0 && FMath::CountBits(Chunk.LiveMask) == Chunk.LocalTransforms.Num()))
		{
			LogInvalidChunk(First, TEXT("invalid chunk range, live mask or transform count"));
			return;
		}
		const int32 End = First + FMath::FloorLog2(Chunk.LiveMask) + 1;
		if (!ensure(End <= MaxInstances && End <= First + ChunkSize))
		{
			LogInvalidChunk(First, TEXT("live mask exceeds the chunk range or instance index limit"));
			return;
		}
		const int32 Range = First / ChunkSize;
		if (Range >= ChunksByRange.Num())
		{
			ChunksByRange.SetNumZeroed(Range + 1);
		}
		if (!ensure(ChunksByRange[Range] == nullptr))
		{
			LogInvalidChunk(First, TEXT("duplicate chunk range"));
			return;
		}
		ChunksByRange[Range] = &Chunk;
	}
	ImportedInjectedLiveMasks.SetNumZeroed(ChunksByRange.Num());
	TArray<FInstancedActorsInstanceIndex> RemovedInstances;
	for (int32 Range = 0; Range < ChunksByRange.Num(); ++Range)
	{
		const FInstancedActorsInjectedTransformChunk* Chunk = ChunksByRange[Range];
		const uint32 LiveMask = Chunk ? Chunk->LiveMask : 0;
		const uint32 PreviousMask = ImportedInjectedLiveMasks[Range];
		if (LiveMask == PreviousMask)
		{
			continue;
		}
		const int32 First = Range * ChunkSize;
		if (LiveMask != 0)
		{
			const int32 End = First + FMath::FloorLog2(LiveMask) + 1;
			const int32 PreviousNum = InjectedLocalTransforms.Num();
			if (End > PreviousNum)
			{
				InjectedLocalTransforms.SetNum(End);
				PendingReplicatedInjectedSpawns.SetNum(End, false);
				for (int32 Index = PreviousNum; Index < End; ++Index)
				{
					UE::InstancedActors::Utils::InvalidateInstanceTransform(InjectedLocalTransforms[Index]);
				}
			}
		}
		int32 TransformIndex = 0;
		for (int32 BitIndex = 0; BitIndex < ChunkSize; ++BitIndex)
		{
			const uint32 Bit = uint32(1) << BitIndex;
			const int32 Index = First + BitIndex;
			if (LiveMask & Bit)
			{
				if (!(PreviousMask & Bit))
				{
					InjectedLocalTransforms[Index] = Chunk->LocalTransforms[TransformIndex].ToTransform();
					PendingReplicatedInjectedSpawns[Index] = true;
				}
				++TransformIndex;
			}
			else if (PreviousMask & Bit)
			{
				UE::InstancedActors::Utils::InvalidateInstanceTransform(InjectedLocalTransforms[Index]);
				PendingReplicatedInjectedSpawns[Index] = false;
				RemovedInstances.Emplace(Index);
			}
		}
		ImportedInjectedLiveMasks[Range] = LiveMask;
	}
	CachedSetReplicatedActorRequests.RemoveAll([&RemovedInstances](const FSetReplicatedActorRequests& Request)
	{
		return Algo::BinarySearchBy(RemovedInstances, Request.InstanceIndex.GetIndex(), [](FInstancedActorsInstanceIndex Index) { return Index.GetIndex(); }) != INDEX_NONE;
	});
	RemovedInstances.RemoveAll([this](FInstancedActorsInstanceIndex Index) { return Index.GetIndex() >= NumInstances; });
	// All receive bookkeeping is committed before destruction callbacks can reenter
	bReplicatedInjectedTransformsNeedImport = false;
	RuntimeRemoveInstances(RemovedInstances);
}

bool UInstancedActorsData::AreAllReplicatedInjectedTransformsImported() const
{
	return !bReplicatedInjectedTransformsNeedImport && !PendingReplicatedInjectedSpawns.Contains(true);
}

void UInstancedActorsData::ApplyCachedReplicatedActors()
{
	const TArray<FSetReplicatedActorRequests> Requests = MoveTemp(CachedSetReplicatedActorRequests);
	for (const FSetReplicatedActorRequests& Request : Requests)
	{
		if (AActor* Actor = Request.Actor.Get())
		{
			SetReplicatedActor(Request.InstanceIndex, *Actor);
		}
	}
}

void UInstancedActorsData::ApplyReplicatedStateAfterBatchSpawn(TConstArrayView<int32> InstanceIndices)
{
	TArray<int32> DeltaIndices;
	const TArray<FInstancedActorsDelta>& Deltas = InstanceDeltas.GetInstanceDeltas();
	for (int32 Index = 0; Index < Deltas.Num(); ++Index)
	{
		const int32 InstanceIndex = Deltas[Index].GetInstanceIndex().GetIndex();
		if (Algo::BinarySearch(InstanceIndices, InstanceIndex) != INDEX_NONE)
		{
			DeltaIndices.Add(Index);
		}
	}
	ApplyInstanceDeltas(DeltaIndices);
	ApplyCachedReplicatedActors();
}

void UInstancedActorsData::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	FDoRepLifetimeParams RepParams;
	RepParams.bIsPushBased = true;

	DOREPLIFETIME_WITH_PARAMS_FAST(UInstancedActorsData, InstanceDeltas, RepParams);
	DOREPLIFETIME_WITH_PARAMS_FAST(UInstancedActorsData, ReplicatedInjectedTransforms, RepParams);

	RepParams.Condition = COND_InitialOnly;
	DOREPLIFETIME_WITH_PARAMS_FAST(UInstancedActorsData, InjectedSource, RepParams);
}

void UInstancedActorsData::RegisterReplicationFragments(UE::Net::FFragmentRegistrationContext& Context, UE::Net::EFragmentRegistrationFlags RegistrationFlags)
{
	UE::Net::FReplicationFragmentUtil::CreateAndRegisterFragmentsForObject(this, Context, RegistrationFlags);
}

void UInstancedActorsData::SetInstanceCurrentLifecyclePhase(FInstancedActorsInstanceIndex InstanceIndex, uint8 InCurrentLifecyclePhaseIndex)
{
	AInstancedActorsManager& Manager = GetManagerChecked();
	check(Manager.HasAuthority());

	Manager.FlushNetDormancy();

	// mz@todo IA: move this section back
	// Replicate to clients
	// Note: Lifecycle persistence saves / restores directly from / to fragments rather than the delta list in
	//		 LifecycleComponent::SerializeInstancePersistenceData
	InstanceDeltas.SetCurrentLifecyclePhaseIndex(InstanceIndex, InCurrentLifecyclePhaseIndex);
}

void UInstancedActorsData::RemoveInstanceLifecyclePhaseDelta(FInstancedActorsInstanceIndex InstanceIndex)
{
	AInstancedActorsManager& Manager = GetManagerChecked();
	check(Manager.HasAuthority());

	Manager.FlushNetDormancy();

	// mz@todo IA: move this section back
	// Replicate to clients
	// Note: Lifecycle persistence saves / restores directly from / to fragments rather than the delta list in
	//		 LifecycleComponent::SerializeInstancePersistenceData
	InstanceDeltas.RemoveLifecyclePhaseDelta(InstanceIndex);
}

void UInstancedActorsData::RemoveInstanceLifecyclePhaseTimeElapsedDelta(FInstancedActorsInstanceIndex InstanceIndex)
{
	AInstancedActorsManager& Manager = GetManagerChecked();
	check(Manager.HasAuthority());

#if WITH_SERVER_CODE

	// Clean up non-replicated delta record
	InstanceDeltas.RemoveLifecyclePhaseTimeElapsedDelta(InstanceIndex);

#endif // WITH_SERVER_CODE
}

void UInstancedActorsData::LogDeferredInstanceDeltas()
{
	if (!UE_LOG_ACTIVE(LogInstancedActors, Verbose) || InstanceDeltas.GetInstanceDeltas().IsEmpty())
	{
		return;
	}
	const AInstancedActorsManager& Manager = GetManagerChecked();
	if (!Manager.HasActorBegunPlay())
	{
		return;
	}
	if (!Manager.HasRegistrationRequest() || !Manager.GetMassEntityManager().IsValid() || !IsValid(Manager.GetInstancedActorSubsystem()))
	{
		UE_LOGF(LogInstancedActors, Verbose, "%ls: retaining instance deltas before activation (requested=%d, handleValid=%d, subsystemValid=%d, MassValid=%d), source preparation may still be pending", *GetDebugName(), Manager.HasRegistrationRequest(), Manager.GetManagerHandle().IsValid(), IsValid(Manager.GetInstancedActorSubsystem()), Manager.GetMassEntityManager().IsValid());
	}
}

void UInstancedActorsData::ApplyInstanceDeltas()
{
	const TArray<FInstancedActorsDelta>& Deltas = InstanceDeltas.GetInstanceDeltas();

#if WITH_INSTANCEDACTORS_DEBUG
	UE_LOGF(LogInstancedActors, Verbose, "Applying %d instance deltas (D: %u, L: %u, LT: %u) to %ls", Deltas.Num(), InstanceDeltas.GetNumDestroyedInstanceDeltas(), InstanceDeltas.GetNumLifecyclePhaseDeltas(), InstanceDeltas.GetNumLifecyclePhaseTimeElapsedDeltas(), *GetDebugName());
#endif

	if (!HasSpawnedEntities())
	{
		LogDeferredInstanceDeltas();
		// We may have received persistence deltas before deferred entity spawning has executed. In this case, we'll early out here and
		// apply these later in AInstancedActorsManager::InitializeModifyAndSpawnEntities
		return;
	}

	FMassEntityManager& EntityManager = GetMassEntityManagerChecked();

	TArray<FInstancedActorsInstanceIndex> EntitiesToRemove;

	for (const FInstancedActorsDelta& Delta : Deltas)
	{
		if (!bInjectedInstanceData || Entities.IsValidIndex(Delta.GetInstanceIndex().GetIndex()))
		{
			ApplyInstanceDelta(EntityManager, Delta, EntitiesToRemove);
		}
	}

	RuntimeRemoveInstances(MakeArrayView(EntitiesToRemove));
}

void UInstancedActorsData::ApplyInstanceDeltas(TConstArrayView<int32> InstanceDeltaIndices)
{
#if WITH_INSTANCEDACTORS_DEBUG
	UE_LOGF(LogInstancedActors, Verbose, "Applying %d instance deltas to %ls", InstanceDeltaIndices.Num(), *GetDebugName());
#endif

	if (!HasSpawnedEntities())
	{
		LogDeferredInstanceDeltas();
		// Replication can arrive while the manager is still preparing
		// The fast array retains the current state for InitializeModifyAndSpawnEntities to apply once entities exist
		return;
	}

	FMassEntityManager& EntityManager = GetMassEntityManagerChecked();

	TArray<FInstancedActorsInstanceIndex> EntitiesToRemove;

	const TArray<FInstancedActorsDelta>& Deltas = InstanceDeltas.GetInstanceDeltas();

	for (int32 InstanceDeltaIndex : InstanceDeltaIndices)
    {
        if (!ensureMsgf(Deltas.IsValidIndex(InstanceDeltaIndex), TEXT("Invalid InstanceDelta index %d (Num=%d) in ApplyInstanceDeltas"), InstanceDeltaIndex, Deltas.Num()))
        {
            continue;
        }

        const FInstancedActorsDelta& Delta = Deltas[InstanceDeltaIndex];
        if (!bInjectedInstanceData || Entities.IsValidIndex(Delta.GetInstanceIndex().GetIndex()))
        {
        	ApplyInstanceDelta(EntityManager, Delta, EntitiesToRemove);
        }
    }

    RuntimeRemoveInstances(MakeArrayView(EntitiesToRemove));
}

void UInstancedActorsData::RollbackInstanceDeltas(TConstArrayView<int32> InstanceDeltaIndices)
{
#if WITH_INSTANCEDACTORS_DEBUG
	UE_LOGF(LogInstancedActors, Verbose, "Rolling back %d instance deltas on %ls", InstanceDeltaIndices.Num(), *GetDebugName());
#endif

	if (!HasSpawnedEntities())
	{
		LogDeferredInstanceDeltas();
		// Nothing has been applied yet, so the removed delta will be absent from the initial full application
		return;
	}

	FMassEntityManager& EntityManager = GetMassEntityManagerChecked();
	const TArray<FInstancedActorsDelta>& Deltas = InstanceDeltas.GetInstanceDeltas();
	for (int32 InstanceDeltaIndex : InstanceDeltaIndices)
	{
		const FInstancedActorsDelta& Delta = Deltas[InstanceDeltaIndex];

		if (!bInjectedInstanceData || Entities.IsValidIndex(Delta.GetInstanceIndex().GetIndex()))
		{
			RollbackInstanceDelta(EntityManager, Delta);
		}
	}
}

void UInstancedActorsData::ApplyInstanceDelta(FMassEntityManager& EntityManager, const FInstancedActorsDelta& InstanceDelta, TArray<FInstancedActorsInstanceIndex>& OutEntitiesToRemove)
{
	const int32 InstanceIndex = InstanceDelta.GetInstanceIndex().GetIndex();

	// Callers defer deltas for pending injected records until their entity slots exist
	if (!ensureMsgf(Entities.IsValidIndex(InstanceIndex), TEXT("Unexpected delta for unknown instance index %d. Have instances been removed and compacted since shipping?"), InstanceIndex))
	{
		return;
	}

	const FMassEntityHandle Entity = Entities[InstanceIndex];

	if (EntityManager.IsEntityValid(Entity))
	{
		if (InstanceDelta.IsDestroyed())
		{
			OutEntitiesToRemove.Add(FInstancedActorsInstanceIndex(InstanceIndex));
		}
	}
}

void UInstancedActorsData::RollbackInstanceDelta(FMassEntityManager& EntityManager, const FInstancedActorsDelta& InstanceDelta)
{
	// mz@todo IA: move this section back
	// Client only usage for now. If this needs to run on server at some point,
	// make sure to also update server-only LifecyclePhaseTimeFragment
	check(!GetManagerChecked().IsNetMode(NM_DedicatedServer));

	const int32 InstanceIndex = InstanceDelta.GetInstanceIndex().GetIndex();

	check(Entities.IsValidIndex(InstanceIndex));
	const FMassEntityHandle Entity = Entities[InstanceIndex];

	if (EntityManager.IsEntityValid(Entity))
	{
		ensureMsgf(!InstanceDelta.IsDestroyed(), TEXT("Attempting to rollback instance destruction. Instance destruction is currently a lossy operation and can't be reverted"));
	}
}

void UInstancedActorsData::RuntimeRemoveInstances(TConstArrayView<FInstancedActorsInstanceIndex> InstancesToRemove)
{
	// A stale component handle can still reach a detached source, which has nothing left to remove
	if (InstancesToRemove.IsEmpty() || bDetachedFromReplication)
	{
		return;
	}

	if (!CachedSetReplicatedActorRequests.IsEmpty())
	{
		TArray<FInstancedActorsInstanceIndex, TInlineAllocator<16>> SortedInstancesToRemove(InstancesToRemove);
		SortedInstancesToRemove.Sort([](FInstancedActorsInstanceIndex LHS, FInstancedActorsInstanceIndex RHS) { return LHS.GetIndex() < RHS.GetIndex(); });
		CachedSetReplicatedActorRequests.RemoveAll([&SortedInstancesToRemove](const FSetReplicatedActorRequests& Request)
		{
			return Algo::BinarySearchBy(SortedInstancesToRemove, Request.InstanceIndex.GetIndex(), [](FInstancedActorsInstanceIndex Index) { return Index.GetIndex(); }) != INDEX_NONE;
		});
	}

	AInstancedActorsManager& Manager = GetManagerChecked();
	checkSlow(Manager.GetWorld()->IsGameWorld());

	TArray<FInstancedActorsInstanceIndex> LocalInstancesToRemove;
	if (bInjectedInstanceData && Manager.HasAuthority())
	{
		LocalInstancesToRemove.Append(InstancesToRemove.GetData(), InstancesToRemove.Num());
		Manager.FlushNetDormancy();

		// Remove accepted live state before callbacks, including records whose spawning is deferred
		ReplicatedInjectedTransforms.Remove(LocalInstancesToRemove);
		for (FInstancedActorsInstanceIndex InstanceToRemove : LocalInstancesToRemove)
		{
			if (InjectedLocalTransforms.IsValidIndex(InstanceToRemove.GetIndex()))
			{
				UE::InstancedActors::Utils::InvalidateInstanceTransform(InjectedLocalTransforms[InstanceToRemove.GetIndex()]);
				InstanceDeltas.RemoveInstanceDeltas(InstanceToRemove);
			}
		}

		// Pending instances will be skipped when their batch spawns
		LocalInstancesToRemove.RemoveAll([this](FInstancedActorsInstanceIndex InstanceToRemove)
		{
			return !InjectedLocalTransforms.IsValidIndex(InstanceToRemove.GetIndex()) || InstanceToRemove.GetIndex() >= NumInstances;
		});
		InstancesToRemove = MakeArrayView(LocalInstancesToRemove);
		if (InstancesToRemove.IsEmpty())
		{
			return;
		}
	}

	FMassEntityManager& MassEntityManager = GetMassEntityManagerChecked();

	// Block OnInstancedActorDestroyed whilst destroying entities and their actors
	bRemovingInstances = true;

	// Destroy spawned entities if we've spawned them already
	if (HasSpawnedEntities())
	{
		// Get transient entity handles for stable instance IDs
		TArray<FMassEntityHandle> EntitiesToDestroy;
		EntitiesToDestroy.Reserve(InstancesToRemove.Num());
		for (FInstancedActorsInstanceIndex InstanceToRemove : InstancesToRemove)
		{
			if (ensure(Entities.IsValidIndex(InstanceToRemove.GetIndex())))
			{
				FMassEntityHandle& EntityToRemove = Entities[InstanceToRemove.GetIndex()];
				if (EntityToRemove.IsSet())
				{
					EntitiesToDestroy.Add(EntityToRemove);
					EntityToRemove.Reset();
					--NumValidInstances;
				}
			}
		}

		// Destroy entities. This will also trigger actor destruction for any spawned actors
		// for these entities.
		DestroyInstanceEntities(MassEntityManager, MoveTemp(EntitiesToDestroy));
	}
	// Pre-empt entity spawning and simply invalidate InstanceTransform entries, preventing them from spawning later
	else
	{
		uint16 InstancedRemoved = 0;
		for (FInstancedActorsInstanceIndex InstanceToRemove : InstancesToRemove)
		{
			if (ensure(InstanceTransforms.IsValidIndex(InstanceToRemove.GetIndex())))
			{
				FTransform& InstanceTransform = InstanceTransforms[InstanceToRemove.GetIndex()];
				if (UE::InstancedActors::Utils::IsValidInstanceTransform(InstanceTransform))
				{
					UE::InstancedActors::Utils::InvalidateInstanceTransform(InstanceTransform);
					++InstancedRemoved;
				}
			}
		}
		
		NumValidInstances = FMath::Clamp(NumValidInstances - InstancedRemoved, 0u, NumValidInstances);
	}

	bRemovingInstances = false;
}

void UInstancedActorsData::RuntimeRemoveAllInstances()
{
	CachedSetReplicatedActorRequests.Reset();

	AInstancedActorsManager& Manager = GetManagerChecked();
	checkSlow(Manager.GetWorld()->IsGameWorld());

	if (bInjectedInstanceData && Manager.HasAuthority())
	{
		Manager.FlushNetDormancy();
		ReplicatedInjectedTransforms.RemoveAll();
		if (!InstanceDeltas.GetInstanceDeltas().IsEmpty())
		{
			InstanceDeltas.Reset();
		}
		// Keep the lifetime slot count so old handles can never refer to a later injection
		for (FTransform& Transform : InjectedLocalTransforms)
		{
			UE::InstancedActors::Utils::InvalidateInstanceTransform(Transform);
		}
		if (NumInstances == 0)
		{
			return;
		}
	}

	FMassEntityManager& MassEntityManager = GetMassEntityManagerChecked();

	// Block OnInstancedActorDestroyed whilst destroying entities and their actors
	bRemovingInstances = true;

	// Destroy spawned entities if we've spawned them already
	if (HasSpawnedEntities())
	{
		TArray<FMassEntityHandle> EntitiesToDestroy = MoveTemp(Entities);
		Entities.SetNum(NumInstances);
		NumValidInstances = 0;

		DestroyInstanceEntities(MassEntityManager, MoveTemp(EntitiesToDestroy));
	}
	// Pre-empt entity spawning and simply invalidate InstanceTransform entries, preventing them from spawning later
	else
	{
		for (FTransform& InstanceTransform : InstanceTransforms)
		{
			UE::InstancedActors::Utils::InvalidateInstanceTransform(InstanceTransform);
		}
		NumValidInstances = 0;
	}

	bRemovingInstances = false;
}

void UInstancedActorsData::EjectInstanceActor(FInstancedActorsInstanceIndex InstanceToEject, AActor& ActorToEject)
{
	UE_LOGF(LogInstancedActors, Verbose, "Ejecting instanced actor: %ls", *ActorToEject.GetPathName());

	// On both client and server: 'Unlink' ActorToEject from Mass by removing the entities reference to it so we
	// don't destroy the actor when removing the mass entity below.
	AActor* UnlinkedActor = UnlinkActor(InstanceToEject);
	ensure(UnlinkedActor == &ActorToEject);

	// Mark InstanceToEject as 'destroyed' so this manager doesn't try to spawn it in the future.
	// This will also destroy the instance's Mass entity. As we've unlinked ActorToEject above,
	// it will be ignored / left spawned as-is, despite the entity destruction.
	// Note: On clients this just removes the instance for client 'prediction' of the destruction
	// which we want.
	DestroyInstance(InstanceToEject);
}

void UInstancedActorsData::CacheSetReplicatedActorRequest(FInstancedActorsInstanceIndex Instance, AActor& ReplicatedActor)
{
	CachedSetReplicatedActorRequests.RemoveAll([Instance](const FSetReplicatedActorRequests& Request) { return Request.InstanceIndex == Instance; });
	CachedSetReplicatedActorRequests.Emplace(Instance, &ReplicatedActor);
}

void UInstancedActorsData::SetReplicatedActor(FInstancedActorsInstanceIndex Instance, AActor& ReplicatedActor)
{
	checkf(!ReplicatedActor.HasAuthority(), TEXT("SetReplicatedActor must only be called on clients where we explictly connect actor to entities via UInstancedActorsComponent::OnRep_InstanceHandle"));

	if (!HasSpawnedEntities() || (bInjectedInstanceData && (!Entities.IsValidIndex(Instance.GetIndex()) || !Entities[Instance.GetIndex()].IsSet())))
	{
		CacheSetReplicatedActorRequest(Instance, ReplicatedActor);
		return;
	}

	if (!ensure(Entities.IsValidIndex(Instance.GetIndex())))
	{
		return;
	}

	const FMassEntityHandle& EntityHandle = Entities[Instance.GetIndex()];
	if (!EntityHandle.IsValid())
	{
		return;
	}

	FMassEntityManager& EntityManager = GetMassEntityManagerChecked();
	if (!ensure(EntityManager.IsEntityValid(EntityHandle)))
	{
		return;
	}

	FMassActorFragment* ActorFragment = EntityManager.GetFragmentDataPtr<FMassActorFragment>(EntityHandle);
	if (!ensure(ActorFragment))
	{
		return;
	}

	// If an instance's actor is despawned and respawned in quick succession, due to out of order replication we may receive the new actor
	// before we've received the EndPlay for the previous one. In this case we call ResetAndUpdateHandleMap here early for the
	// previous actor, as in ClearReplicatedActor
	if (ActorFragment->IsValid() && ActorFragment->Get() != &ReplicatedActor)
	{
		ActorFragment->ResetAndUpdateHandleMap();

		check(!ActorFragment->IsValid());
	}

	// Set the new actor reference
	if (ActorFragment->Get() != &ReplicatedActor)
	{
		ActorFragment->SetAndUpdateHandleMap(EntityHandle, &ReplicatedActor, /*bIsOwnedByMass*/ false);
	}

	// Mark Instance's representation explicitly dirty to ensure it's ISMC is removed in favor of the new ReplicatedActor, even if it is in
	// a non-detailed bulk LOD
	if (UInstancedActorsSubsystem* InstancedActorSubsystem = GetManagerChecked().GetInstancedActorSubsystem())
	{
		FInstancedActorsInstanceHandle InstanceHandle(*this, Instance);
		InstancedActorSubsystem->MarkInstanceRepresentationDirty(InstanceHandle);
	}
}

void UInstancedActorsData::ClearReplicatedActor(FInstancedActorsInstanceIndex Instance, AActor& ExpectedActor)
{
	checkf(!GetManagerChecked().HasAuthority(), TEXT("ClearReplicatedActor must only be called on clients where we explictly disconnect actors from entities via UInstancedActorsComponent::EndPlay"));

	CachedSetReplicatedActorRequests.RemoveAll([Instance, &ExpectedActor](const FSetReplicatedActorRequests& Request) { return Request.InstanceIndex == Instance && Request.Actor.Get() == &ExpectedActor; });

	// Don't perform entity ensures here to allow for replicated actor destruction to occur after entity destruction
	if (!Entities.IsValidIndex(Instance.GetIndex()))
	{
		return;
	}

	const FMassEntityHandle& EntityHandle = Entities[Instance.GetIndex()];
	if (!EntityHandle.IsValid())
	{
		return;
	}

	FMassEntityManager& EntityManager = GetMassEntityManagerChecked();
	if (!EntityManager.IsEntityValid(EntityHandle))
	{
		return;
	}

	// If the entity is still valid though, we should still have an actor fragment
	FMassActorFragment* ActorFragment = EntityManager.GetFragmentDataPtr<FMassActorFragment>(EntityHandle);
	if (!ensure(ActorFragment))
	{
		return;
	}

	// Note: Due to out of order replication, we may have already received a new replicated actor before the EndPlay -> ClearReplicatedActor
	// for ExpectedActor so we can't ensure here for ActorFragment->Get == ExpectedActor as it may legitimately be set to another actor.
	// In this case, we will have already called ResetAndUpdateHandleMap in SetReplicatedActor when receiving the new ReplicatedActor and
	// seeing that
	if (LIKELY(ActorFragment->Get(FMassActorFragment::EActorAccess::IncludeUnreachable) == &ExpectedActor))
	{
		ActorFragment->ResetAndUpdateHandleMap();
	}
#if WITH_INSTANCEDACTORS_DEBUG
	else
	{
		// Ensure ExpectedActor really was previously removed from Mass
		UWorld* World = GetManagerChecked().GetWorld();
		check(World);
		UMassActorSubsystem* MassActorSubsystem = World->GetSubsystem<UMassActorSubsystem>();
		if (ensure(MassActorSubsystem))
		{
			FMassEntityHandle ExpectedActorEntityHandle = MassActorSubsystem->GetEntityHandleFromActor(&ExpectedActor);
			ensure(!ExpectedActorEntityHandle.IsValid());
		}
	}
#endif

	// Mark Instance's representation explicitly dirty to ensure an ISMC is instanced to replace ExpectedActor's removal, even if it is in
	// a non-detailed bulk LOD
	if (UInstancedActorsSubsystem* InstancedActorSubsystem = GetManagerChecked().GetInstancedActorSubsystem())
	{
		FInstancedActorsInstanceHandle InstanceHandle(*this, Instance);
		InstancedActorSubsystem->MarkInstanceRepresentationDirty(InstanceHandle);
	}
}

AActor* UInstancedActorsData::UnlinkActor(FInstancedActorsInstanceIndex InstanceToUnlink)
{
	// Get InstanceToUnlink's actor from Mass (if any)
	if (!ensure(Entities.IsValidIndex(InstanceToUnlink.GetIndex())))
	{
		return nullptr;
	}

	const FMassEntityHandle& EntityHandle = Entities[InstanceToUnlink.GetIndex()];
	if (!ensure(EntityHandle.IsValid()))
	{
		return nullptr;
	}

	FMassEntityManager& EntityManager = GetMassEntityManagerChecked();
	FMassEntityView EntityView = FMassEntityView::TryMakeView(EntityManager, EntityHandle);
	if (!ensure(EntityView.IsValid()))
	{
		return nullptr;
	}

	FMassActorFragment* ActorFragment = EntityView.GetFragmentDataPtr<FMassActorFragment>();
	if (!ensure(ActorFragment))
	{
		return nullptr;
	}

	AActor* Actor = ActorFragment->GetMutable();
	if (!IsValid(Actor))
	{
		return nullptr;
	}

	// Disconnect Actor from Mass
	ActorFragment->ResetAndUpdateHandleMap();

	// Cleanup any previous delegate subscriptions
	const FMassRepresentationParameters& RepresentationParams = EntityView.GetConstSharedFragmentData<FMassRepresentationParameters>();
	UInstancedActorsRepresentationActorManagement* RepresentationActorManagement = Cast<UInstancedActorsRepresentationActorManagement>(RepresentationParams.GetCachedRepresentationActorManagement());
	if (ensure(RepresentationActorManagement))
	{
		check(Actor);
		RepresentationActorManagement->OnActorUnlinked(*Actor);
	}

	return Actor;
}

uint8 UInstancedActorsData::AllocateVisualization()
{
	// Reuse free or create new InstanceVisualizations entry
	int32 AllocatedVisualizationIndex = InstanceVisualizationAllocationFlags.FindAndSetFirstZeroBit();
	if (AllocatedVisualizationIndex == INDEX_NONE)
	{
		AllocatedVisualizationIndex = InstanceVisualizations.AddDefaulted();
		InstanceVisualizationAllocationFlags.Add(true);

		checkf(AllocatedVisualizationIndex < TNumericLimits<uint8>::Max(), TEXT("No more than UINT8_MAX - 1 InstanceVisualizations can be defined for a single UInstancedActorsData as uint8 is used to index InstanceVisualizations and UINT8_MAX is reserved for invalid index"));
	}

	check(AllocatedVisualizationIndex != INDEX_NONE);
	check(InstanceVisualizations.IsValidIndex(AllocatedVisualizationIndex));
	check(InstanceVisualizations.Num() == InstanceVisualizationAllocationFlags.Num());
	check(InstanceVisualizationAllocationFlags[AllocatedVisualizationIndex] == true);

	return static_cast<uint8>(AllocatedVisualizationIndex);
}

void UInstancedActorsData::InitializeVisualization(uint8 AllocatedVisualizationIndex, const FInstancedActorsVisualizationDesc& VisualizationDesc)
{
	check(InstanceVisualizations.IsValidIndex(AllocatedVisualizationIndex));
	check(InstanceVisualizationAllocationFlags.IsValidIndex(AllocatedVisualizationIndex));
	check(InstanceVisualizationAllocationFlags[AllocatedVisualizationIndex] == true);
	FInstancedActorsVisualizationInfo& NewVisualization = InstanceVisualizations[AllocatedVisualizationIndex];

	// Copy descriptor
	NewVisualization.VisualizationDesc = VisualizationDesc;

	// Create ISMC's for descriptor
	AInstancedActorsManager& Manager = GetManagerChecked();
	Manager.CreateISMComponents(NewVisualization.VisualizationDesc, SharedSettings, NewVisualization.ISMComponents);
	Manager.RegisterInstanceDatasComponents(*this, NewVisualization.ISMComponents);

	// Register ISMC's with Mass & update their culling settings
	if (NewVisualization.ISMComponents.Num() >= 1)
	{
		INC_DWORD_STAT_BY(STAT_RegisteredISMs, NewVisualization.ISMComponents.Num());

		// Note these visual settings should not ultimately be used, as we are pre-creating our own
		// ISMCs in CreateISMComponents, using FISMComponentDescriptor's. We still complete
		// this description as best we can regardless to ensure Mass can't get confused, just in case.
		FStaticMeshInstanceVisualizationDesc MassVisualizationDesc = VisualizationDesc.ToMassVisualizationDesc();

		UWorld* World = Manager.GetWorld();
		check(World);
		UInstancedActorsRepresentationSubsystem* RepresentationSubsystem = World->GetSubsystem<UInstancedActorsRepresentationSubsystem>();
		check(RepresentationSubsystem);

		NewVisualization.MassStaticMeshDescHandle = RepresentationSubsystem->AddVisualDescWithISMComponents(MassVisualizationDesc, NewVisualization.ISMComponents);

		ensureMsgf(NewVisualization.MassStaticMeshDescHandle.IsValid(), TEXT("Couldn't register instance visual description for %s InstanceVisualizations[%d]"), *GetDebugName(), InstanceVisualizations.Num() - 1);

		UpdateCullDistance();
	}
}

void UInstancedActorsData::DestroyInstanceEntities(FMassEntityManager& EntityManager, TArray<FMassEntityHandle>&& EntitiesToDestroy)
{
	if (UE::InstancedActors::CVars::bDeferRuntimeRemoveInstancesEntityDestruction)
	{
		if (!EntitiesToDestroy.IsEmpty() && HasSpawnedEntities())
		{
			FScopeLock Lock(&PendingDestructionCS);
			EntitiesPendingDestruction.Append(MoveTemp(EntitiesToDestroy));
		}
		if (UInstancedActorsSubsystem* IASubsystem = GetManagerChecked().GetInstancedActorSubsystem())
		{
			IASubsystem->MarkIADDirtyWithEntitiesPendingDestruction(*this);
		}
	}
	else
	{
		TArray<FMassArchetypeEntityCollection> EntityCollectionsToDestroy;
		UE::Mass::Utils::CreateEntityCollections(EntityManager, EntitiesToDestroy, FMassArchetypeEntityCollection::NoDuplicates, EntityCollectionsToDestroy);
		EntityManager.BatchDestroyEntityChunks(EntityCollectionsToDestroy);
	}
}

uint8 UInstancedActorsData::AddVisualization(FInstancedActorsVisualizationDesc& InOutVisualizationDesc)
{
	// Reuse free or create new InstanceVisualizations entry
	uint8 NewVisualizationIndex = AllocateVisualization();

	if (ExemplarActorData.IsValid() && ExemplarActorData->Actor)
	{
		GetManagerChecked().GetInstancedActorSubsystemChecked().ModifyVisualDescriptionForActor(TNotNull<AActor*>(ExemplarActorData->Actor.Get()), InOutVisualizationDesc);
	}

	// Init new visualization
	InitializeVisualization(NewVisualizationIndex, InOutVisualizationDesc);

	return NewVisualizationIndex;
}

uint8 UInstancedActorsData::AddVisualizationAsync(const FInstancedActorsSoftVisualizationDesc& SoftVisualizationDesc)
{
	// See if we have any assets to load
	TArray<FSoftObjectPath> VisualizationAssetsToLoad;
	SoftVisualizationDesc.GetAssetsToLoad(VisualizationAssetsToLoad);

	// Immediately load assets if forced or no assets to async load anyway
	if (UE::InstancedActors::CVars::bForceSyncLoadVisualizations || VisualizationAssetsToLoad.IsEmpty())
	{
		// Nothing needing to load. Resolve hard visualization description and add immediately.
		FInstancedActorsVisualizationDesc VisualizationDesc(SoftVisualizationDesc);
		const uint8 NewVisualizationIndex = AddVisualization(VisualizationDesc);
		return NewVisualizationIndex;
	}
	// Async load VisualizationAssetsToLoad
	else
	{
		// 'Reserve' free or create new InstanceVisualizations entry so we can return the visualization index we're going to async load into
		uint8 ReservedVisualizationIndex = AllocateVisualization();

		check(InstanceVisualizations.IsValidIndex(ReservedVisualizationIndex));
		FInstancedActorsVisualizationInfo& ReservedVisualization = InstanceVisualizations[ReservedVisualizationIndex];

		TWeakObjectPtr<UInstancedActorsSubsystem> WeakInstancedActorsSubsystem = GetManagerChecked().GetInstancedActorSubsystem();

		// Async load assets and complete initialization when load completes
		ReservedVisualization.AssetLoadHandle = UAssetManager::Get().GetStreamableManager().RequestAsyncLoad(VisualizationAssetsToLoad, FStreamableDelegate::CreateWeakLambda(this, [this, SoftVisualizationDesc, ReservedVisualizationIndex, WeakInstancedActorsSubsystem]()
			{
				// Check visualization is still allocated
				if (!ensure(InstanceVisualizations.IsValidIndex(ReservedVisualizationIndex)))
				{
					return;
				}
				check(InstanceVisualizationAllocationFlags.IsValidIndex(ReservedVisualizationIndex));
				if (!ensure(InstanceVisualizationAllocationFlags[ReservedVisualizationIndex] == true))
				{
					return;
				}
				FInstancedActorsVisualizationInfo& Visualization = InstanceVisualizations[ReservedVisualizationIndex];

				// Resolve hard visualization description
				FInstancedActorsVisualizationDesc VisualizationDesc(SoftVisualizationDesc);

				if (WeakInstancedActorsSubsystem.IsValid() && ExemplarActorData.IsValid() && ExemplarActorData->Actor)
				{
					WeakInstancedActorsSubsystem->ModifyVisualDescriptionForActor(TNotNull<AActor*>(ExemplarActorData->Actor.Get()), VisualizationDesc);
				}

				// Init reserved visualization
				InitializeVisualization(ReservedVisualizationIndex, VisualizationDesc);

				Visualization.AssetLoadHandle.Reset(); 
			}));

		return ReservedVisualizationIndex;
	}
}

void UInstancedActorsData::ForEachVisualization(TFunctionRef<bool(uint8 /*VisualizationIndex*/, const FInstancedActorsVisualizationInfo& /*Visualization*/)> InFunction, const bool bSkipAsyncLoadingVisualizations) const
{
	// Iterate allocated visualizations
	for (TConstSetBitIterator<> AllocatedVisualizationsIt(InstanceVisualizationAllocationFlags); AllocatedVisualizationsIt; ++AllocatedVisualizationsIt)
	{
		uint8 VisualizationIndex = static_cast<uint8>(AllocatedVisualizationsIt.GetIndex());

		check(InstanceVisualizations.IsValidIndex(VisualizationIndex));
		const FInstancedActorsVisualizationInfo& Visualization = InstanceVisualizations[VisualizationIndex];

		if (bSkipAsyncLoadingVisualizations && UNLIKELY(Visualization.IsAsyncLoading()))
		{
			continue;
		}

		const bool bContinue = InFunction(VisualizationIndex, Visualization);
		if (!bContinue)
		{
			break;
		}
	}
}

void UInstancedActorsData::SwitchInstanceVisualization(FInstancedActorsInstanceIndex InstanceToSwitch, uint8 NewVisualizationIndex)
{
	if (!ensure(InstanceVisualizations.IsValidIndex(NewVisualizationIndex)) || !ensure(Entities.IsValidIndex(InstanceToSwitch.GetIndex())))
	{
		return;
	}

	FMassEntityManager& MassEntityManager = GetMassEntityManagerChecked();
	const FMassEntityHandle& EntityHandle = Entities[InstanceToSwitch.GetIndex()];
	if (!ensure(MassEntityManager.IsEntityValid(EntityHandle)))
	{
		return;
	}

	const FInstancedActorsVisualizationInfo& NewVisualization = InstanceVisualizations[NewVisualizationIndex];

	FInstancedActorsMeshSwitchFragment MeshSwitchFragment;
	MeshSwitchFragment.NewStaticMeshDescHandle = NewVisualization.MassStaticMeshDescHandle;

	MassEntityManager.Defer().PushCommand<FMassCommandAddFragmentInstances>(EntityHandle, MeshSwitchFragment);
}

void UInstancedActorsData::RemoveVisualization(uint8 VisualizationIndex)
{
	if (!ensure(InstanceVisualizations.IsValidIndex(VisualizationIndex)))
	{
		return;
	}

	check(InstanceVisualizationAllocationFlags.IsValidIndex(VisualizationIndex));
	const bool bIsAllocated = InstanceVisualizationAllocationFlags[VisualizationIndex];
	if (!ensure(bIsAllocated))
	{
		return;
	}

	FInstancedActorsVisualizationInfo& RemovedVisualization = InstanceVisualizations[VisualizationIndex];

	// Cancel async loading
	if (RemovedVisualization.AssetLoadHandle.IsValid())
	{
		RemovedVisualization.AssetLoadHandle->CancelHandle();
		RemovedVisualization.AssetLoadHandle.Reset();
	}

	// Deregister ISMCs from Mass and destroy
	if (RemovedVisualization.MassStaticMeshDescHandle.IsValid())
	{
		AInstancedActorsManager& Manager = GetManagerChecked();
		UWorld* World = Manager.GetWorld();
		check(World);
		UInstancedActorsRepresentationSubsystem* RepresentationSubsystem = World->GetSubsystem<UInstancedActorsRepresentationSubsystem>();
		check(RepresentationSubsystem);
		RepresentationSubsystem->RemoveVisualDesc(RemovedVisualization.MassStaticMeshDescHandle);

		for (UInstancedStaticMeshComponent* ISMComponent : RemovedVisualization.ISMComponents)
		{
			if (IsValid(ISMComponent))
			{
				Manager.UnregisterInstanceDatasComponent(*ISMComponent);
				ISMComponent->DestroyComponent();
				DEC_DWORD_STAT(STAT_RegisteredISMs);
			}
		}
	}

	// Reset RemovedVisualization and set it's allocation flag to false, allowing for reuse in subsequent AddVisualization calls
	RemovedVisualization = FInstancedActorsVisualizationInfo();
	check(InstanceVisualizationAllocationFlags.IsValidIndex(VisualizationIndex));
	InstanceVisualizationAllocationFlags[VisualizationIndex] = false;	

	// Templates cache StaticMeshDescHandle, so removing a visualization can leave stale defaults
	// Releasing the template remains a workaround to rebuild those defaults on the next spawn
	// This does not repair live entities that still reference the removed visualization
	// @todo Initialize visualization handles after entity creation instead of caching them in templates
	if (UE::InstancedActors::CVars::bReleaseEntityTemplateWhenRemovingVisualization)
	{
		ReleaseEntityTemplate();
	}
}

void UInstancedActorsData::RemoveAllVisualizations()
{
	for (uint8 VisualizationIndex = 0; VisualizationIndex < InstanceVisualizations.Num(); ++VisualizationIndex)
	{
		RemoveVisualization(VisualizationIndex);
	}
	check(!InstanceVisualizationAllocationFlags.Contains(true));

	InstanceVisualizations.Reset();
	InstanceVisualizationAllocationFlags.Reset();
}

void UInstancedActorsData::DestroyInstance(FInstancedActorsInstanceIndex InstanceToDestroy)
{
	AInstancedActorsManager& Manager = GetManagerChecked();
	if (bInjectedInstanceData && Manager.HasAuthority())
	{
		RuntimeRemoveInstances(MakeArrayView(&InstanceToDestroy, 1));
		return;
	}

	if (Manager.HasAuthority())
	{
		Manager.FlushNetDormancy();

		// Replicate instance destruction to client via InstanceDeltas
		const bool bNewlyDestroyed = InstanceDeltas.SetInstanceDestroyed(InstanceToDestroy);
		ensure(bNewlyDestroyed);

		RuntimeRemoveInstances(MakeArrayView(&InstanceToDestroy, 1));
		Manager.RequestPersistentDataSave();
	}
	else
	{
		// On clients, we 'predict' deletion of the Mass entity to make sure an ISMC
		// instance isn't added once this actor completes destruction.
		RuntimeRemoveInstances(MakeArrayView(&InstanceToDestroy, 1));
	}
}

void UInstancedActorsData::OnInstancedActorDestroyed(AActor& DestroyedActor, const FMassEntityHandle EntityHandle)
{
	// Noop if actor destruction is coming from RemoveDestroyedInstanceEntities which already
	// handles entity destruction
	if (bRemovingInstances)
	{
		return;
	}

	FInstancedActorsInstanceIndex DestroyedInstanceIndex = GetInstanceIndexForEntity(EntityHandle);
	if (ensureMsgf(DestroyedInstanceIndex.IsValid(), TEXT("Somehow OnInstancedActorDestroyed was received for an actor which we assume was spawned by InstancedActors but %s isn't tracking this entity"), *GetDebugName()))
	{
		// Before destroying the entity, thus insta-destroying the associated actor, we release Mass' reference
		// to the actor here to prevent this from happening, rather allowing the actor to destroy itself as
		// it is reporting to do so, allowing death FX etc to be played first.
		// Note that at this point it's possible for retrieved actor to be nullptr if the related actor is already considered destroyed. 
		AActor* UnlinkedActor = UnlinkActor(DestroyedInstanceIndex);
		ensureMsgf(UnlinkedActor == &DestroyedActor || UnlinkedActor == nullptr
			, TEXT("%hs: Unexpected Unlink result. Actor being destroyed: %s, actor unlinked %s")
			, __FUNCTION__, *DestroyedActor.GetName(), *UnlinkedActor->GetName());

		// If we got this far, destruction must have been caused by player, mark the instance for destruction.
		// Note: This happens on both client & server.
		//
		// The server removes the instance and replicates its destruction, persisting it only for cooked data
		//
		// On clients, we immediately remove the instance locally to 'predict' the replicated destruction from server.
		// Local destruction of the Mass entity ensures we don't revert to ISMC representation after the actor completes
		// destruction.
		DestroyInstance(DestroyedInstanceIndex);
	}
}

bool UInstancedActorsData::OnInstancedActorMoved(AActor& MovedActor, const FMassEntityHandle EntityHandle)
{
	const FInstancedActorsSettings& Settings = GetSettings<const FInstancedActorsSettings>();

	// Eject on moved?
	if (Settings.bEjectOnActorMoved)
	{
		FMassEntityManager& EntityManager = GetMassEntityManagerChecked();
		if (ensure(EntityManager.IsEntityValid(EntityHandle)))
		{
			FMassEntityView EntityView(EntityManager, EntityHandle);
			const FTransformFragment* TransformFragment = EntityView.GetFragmentDataPtr<FTransformFragment>();
			if (ensure(TransformFragment != nullptr))
			{
				const float SquareDistanceMoved = FVector::DistSquared(TransformFragment->GetTransform().GetLocation(), MovedActor.GetActorLocation());
				if (SquareDistanceMoved > FMath::Square(Settings.ActorEjectionMovementThreshold))
				{
					const FInstancedActorsFragment* InstancedActorFragment = EntityView.GetFragmentDataPtr<FInstancedActorsFragment>();
					if (ensure(InstancedActorFragment != nullptr))
					{
						EjectInstanceActor(InstancedActorFragment->InstanceIndex, MovedActor);

						// Actor was ejected
						return true;
					}
				}
			}
		}
	}

	// Actor wasn't ejected
	return false;
}

void UInstancedActorsData::OnPersistentDataRestored()
{
	if (bInjectedInstanceData)
	{
		return;
	}

	// AInstancedActorsManager::SerializeInstancePersistenceData will have restored the InstanceDeltas list and replicated that
	// for application on clients in OnRep_InstanceDeltas, here we then apply the restored delta changes on the server.
	ApplyInstanceDeltas();
}

void UInstancedActorsData::OnRep_InstanceDeltas(TConstArrayView<int32> UpdatedInstanceDeltaIndices)
{
	ApplyInstanceDeltas(UpdatedInstanceDeltaIndices);
}

void UInstancedActorsData::OnRep_PreRemoveInstanceDeltas(TConstArrayView<int32> RemovedInstanceDeltaIndices)
{
	RollbackInstanceDeltas(RemovedInstanceDeltaIndices);
}

int32 UInstancedActorsData::GetEntityIndexFromCollisionIndex(const UInstancedStaticMeshComponent& ISMComponent, const int32 CollisionIndex) const
{
	if (!IsInGameThread() && !IsInParallelGameThread())
	{
		return INDEX_NONE;
	}

	const UInstancedActorsRepresentationSubsystem* RepresentationSubsystem = UWorld::GetSubsystem<UInstancedActorsRepresentationSubsystem>(GetWorld());
	if (!ensure(RepresentationSubsystem))
	{
		return INDEX_NONE;
	}

	// Held for the whole function: the cache is rebuilt in place below and RelevantIdMap aliases it until the final read
	FScopeLock CacheLock(&CollisionIndexCacheCS);

#if DO_COLLISION_INDEX_DEBUG
	VLOG_COLLISIONINDEX(this, LogInstancedActors, Verbose, TEXT("%s collision index to entity, looking for %d"), *GetNameSafe(ActorClass), CollisionIndex);
#endif // DO_COLLISION_INDEX_DEBUG

	TArray<int32>* RelevantIdMap = nullptr;

	for (const FInstancedActorsVisualizationInfo& IAVisualization : InstanceVisualizations)
	{
		const int32 ISMComponentIndex = IAVisualization.ISMComponents.Find(const_cast<UInstancedStaticMeshComponent*>(&ISMComponent));
		if (ISMComponentIndex != INDEX_NONE)
		{
			// We can't use GetISMCSharedDataForDescriptionIndex() with the MassStaticMeshDescHandle, since it corresponds to a given FStaticMeshInstanceVisualizationDesc, not its owned ISMC data
			const FMassISMCSharedData* RelevantISMCData = RepresentationSubsystem->GetISMCSharedDataForInstancedStaticMesh(&ISMComponent);

			ensureMsgf(RelevantISMCData && RelevantISMCData->GetISMComponent() == &ISMComponent, TEXT("We never expect to hit this ensure. Failing the test indicates serious mis-setup."));

			// verify its CollisionIndexToEntityIndexMap is up to date by comparing CachedTouchCounter to the one stored in FMassISMCSharedData
			//	if not, recache
			if (RelevantISMCData && (RelevantISMCData->GetComponentInstanceIdTouchCounter() != IAVisualization.CachedTouchCounter))
			{
				QUICK_SCOPE_CYCLE_COUNTER(IA_EntityIndexCaching);
				const FMassISMCSharedData::FEntityToPrimitiveIdMap& IdMap = RelevantISMCData->GetEntityPrimitiveToIdMap();

#if DO_COLLISION_INDEX_DEBUG
				VLOG_COLLISIONINDEX(this, LogInstancedActors, Verbose, TEXT("\tRecaching map. Stored touch %d, current %d"), IAVisualization.CachedTouchCounter, RelevantISMCData->GetComponentInstanceIdTouchCounter());
				CVLOG_COLLISIONINDEX(ISMComponent.GetNumInstances() != IdMap.Num(), this, LogInstancedActors, Error, TEXT("\t\tMismatch with num ISM instances: %d"), ISMComponent.GetNumInstances());

				VLOG_COLLISIONINDEX(this, LogInstancedActors, Verbose, TEXT("\t\tISM map:"));
				for (auto Pair : IdMap)
				{
					VLOG_COLLISIONINDEX(this, LogInstancedActors, Verbose, TEXT("\t\t\t%s -> %d"), *Pair.Key.DebugGetDescription(), ISMComponent.GetInstanceIndexForId(Pair.Value));
				}
#endif // DO_COLLISION_INDEX_DEBUG

				{
					IAVisualization.CollisionIndexToEntityIndexMap.Reset();
					int32 MaxIndex = INDEX_NONE;

					IAVisualization.CollisionIndexToEntityIndexMap.Init(INDEX_NONE, ISMComponent.GetNumInstances());

					for (int32 EntityIndex = 0; EntityIndex < Entities.Num(); ++EntityIndex)
					{
						if (Entities[EntityIndex].IsValid() == false)
						{
							continue;
						}
						const FMassEntityHandle EntityHandle = Entities[EntityIndex];

						if (const FPrimitiveInstanceId* PrimitiveInstanceId = IdMap.Find(EntityHandle))
						{
							const int32 InstanceIndex = ISMComponent.GetInstanceIndexForId(*PrimitiveInstanceId);
							check(InstanceIndex >= 0);
							MaxIndex = FMath::Max(MaxIndex, InstanceIndex);
							if (IAVisualization.CollisionIndexToEntityIndexMap.Num() <= InstanceIndex)
							{
								const int32 FirstNewIndex = IAVisualization.CollisionIndexToEntityIndexMap.Num();
								IAVisualization.CollisionIndexToEntityIndexMap.AddUninitialized(InstanceIndex - IAVisualization.CollisionIndexToEntityIndexMap.Num() + 1);
								// skipping the last one since we're going to set it in a moment anyway
								for (int32 NewElementIndex = FirstNewIndex; NewElementIndex < IAVisualization.CollisionIndexToEntityIndexMap.Num() - 1; ++NewElementIndex)
								{
									IAVisualization.CollisionIndexToEntityIndexMap[NewElementIndex] = INDEX_NONE;
								}
							}
							IAVisualization.CollisionIndexToEntityIndexMap[InstanceIndex] = EntityIndex;
						}
					}

					// we're pruning the array since with time there might be a big discrepancy between the original and
					// current number of instances (1000s vs 10s) and the memory wasted to always keep the large arrays
					// can quickly sum up to megabytes.
					IAVisualization.CollisionIndexToEntityIndexMap.SetNum(MaxIndex + 1);
					IAVisualization.CachedTouchCounter = RelevantISMCData->GetComponentInstanceIdTouchCounter();
				}

#if DO_COLLISION_INDEX_DEBUG
				if (FVisualLogger::IsRecording())
				{
					VLOG_COLLISIONINDEX(this, LogInstancedActors, Verbose, TEXT("\t\tResulting mapping:"));
					for (int32 InstanceIndex = 0; InstanceIndex < IAVisualization.CollisionIndexToEntityIndexMap.Num(); ++InstanceIndex)
					{
						VLOG_COLLISIONINDEX(this, LogInstancedActors, Verbose, TEXT("\t\t\tcollision index: %d -> entity index: %d"), InstanceIndex, IAVisualization.CollisionIndexToEntityIndexMap[InstanceIndex]);
					}
				}
#endif // DO_COLLISION_INDEX_DEBUG
			}

			RelevantIdMap = &IAVisualization.CollisionIndexToEntityIndexMap;
			break;
		}
	}

	// there's a valid case when CollisionIndex is not a valid index, namely when it would be one of the last empty
	// entries in the IAVisualization.CollisionIndexToEntityIndexMap created above - the SetNum call would cut out those
	// invalid trailing indices.
	// Regardless of the case, the CollisionIndex end up being associated with INDEX_NONE in some not-so-rare edge cases,
	// where physics hit result is being used just after actor/instance destruction (often as a result of handling of the
	// very same hit event).
	if (!ensure(RelevantIdMap) || (RelevantIdMap->IsValidIndex(CollisionIndex) == false))
	{
		return INDEX_NONE;
	}
	const int32 EntityIndex = (*RelevantIdMap)[CollisionIndex];

	VLOG_COLLISIONINDEX(this, LogInstancedActors, Verbose, TEXT("Found EntityIndex  %d"), EntityIndex);

	return EntityIndex;
}
