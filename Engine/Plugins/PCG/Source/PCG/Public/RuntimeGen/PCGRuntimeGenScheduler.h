// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "PCGCommon.h"
#include "PCGGraphExecutionStateInterface.h"
#include "Grid/PCGGridDescriptor.h"
#include "RuntimeGen/PCGRuntimeGenContext.h"

#include "Templates/UniquePtr.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakInterfacePtr.h"
#include "UObject/WeakObjectPtr.h"

#include "PCGRuntimeGenScheduler.generated.h"

class APCGPartitionActor;
class APCGWorldActor;
class FPCGTrackingManager;
#if WITH_EDITOR || !UE_BUILD_SHIPPING
class FAutoConsoleVariableSink;
#endif
class FPCGGenSourceManager;
class IPCGBaseSubsystem;
class IPCGGenSourceBase;
class ULevel;
class ULevelStreaming;
class UPCGComponent;
class UPCGGraph;
class UPCGGraphInterface;
class UPCGRuntimeGenExecutionSource;
class UPCGSchedulingPolicyBase;
class UPCGSubsystem;
class UWorld;
class UWorldPartitionSubsystem;
enum class ELevelStreamingState : uint8;
enum class ELevelStreamingTargetState : uint8;
enum class EPCGGraphParameterEvent;
namespace PCGRuntimeGenChangeDetection { struct FDetector; }
namespace PCGRuntimeGenSchedulerHelpers { struct FStatsOverlay; }

namespace PCGRuntimeGenSchedulerHelpers
{
	extern PCG_API TAutoConsoleVariable<float> CVarRuntimeGenerationRadiusMultiplier;
}

/** Status of recorded runtime generation work. */
enum class EPCGRuntimeGenerationStatus : int
{
	/** No outstanding work or generation blocked on streaming. */
	Idle,
	/** World streaming is blocking generation, with no other recorded work outstanding. */
	WaitingForStreaming,
	/** Generation, cleanup, or discovery is outstanding. */
	Busy,
	/** Generation is paused and previously generated sources have been cleaned up. */
	Paused
};

/** Used to inform what virtual textures to prime and on what grids they need to be present. */
USTRUCT(BlueprintType)
struct FPCGVirtualTexturePrimingInfo
{
	GENERATED_BODY()

	/** Virtual texture asset to be primed. */
	UPROPERTY(EditAnywhere, Category = "")
	TSoftObjectPtr<class URuntimeVirtualTexture> VirtualTexture;

	/** Largest grid on which this virtual texture is sampled. */
	UPROPERTY(EditAnywhere, Category = "")
	EPCGHiGenGrid Grid = EPCGHiGenGrid::Grid32;

	/** Desired world size (cm) of a texel in the primed virtual texture. Determines what mip level will be primed. */
	UPROPERTY(EditAnywhere, Category = "", meta = (ClampMin=0.1))
	float WorldTexelSize = 100.0f;
};

/**
 * The Runtime Generation Scheduler system handles the scheduling of PCG Components marked as GenerateAtRuntime.
 * It searches the level for Partitioned and Non-Partitioned execution sources in range of the currently active
 * UPCGGenSources in the level, and schedules them efficiently based on their UPCGSchedulingPolicy.
 *
 * APCGPartitionActors can be created/destroyed on demand or provided by a dynamically growing pool of actors. If
 * enabled, the pool will double in capacity anytime the number of available PAs reaches zero.
 * 
 * Execution sources and partition actors created by the Runtime Generation Scheduler should be managed exclusively by the
 * runtime gen scheduling system.
 */
class FPCGRuntimeGenScheduler
{
	friend class UPCGSubsystem;

public:
	FPCGRuntimeGenScheduler(UWorld* InWorld, FPCGTrackingManager* InTrackingManager);
	~FPCGRuntimeGenScheduler();

	FPCGRuntimeGenScheduler(const FPCGRuntimeGenScheduler&) = delete;
	FPCGRuntimeGenScheduler(FPCGRuntimeGenScheduler&& other) = delete;
	FPCGRuntimeGenScheduler& operator=(const FPCGRuntimeGenScheduler& other) = delete;
	FPCGRuntimeGenScheduler& operator=(FPCGRuntimeGenScheduler&& other) = delete; 

	/** InPCGWorldActor can be null. The world then runs on the default generation sources, and only schedules the sources that keep nothing on partition actors. */
	void Tick(APCGWorldActor* InPCGWorldActor, double InDeltaTime, double InEndTime);

	void OnOriginalExecutionSourceRegistered(IPCGGraphExecutionSource* InOriginalSource);
	void OnOriginalExecutionSourceUnregistered(IPCGGraphExecutionSource* InOriginalSource);
	void OnOriginalExecutionSourceReplaced(const IPCGGraphExecutionSource* InOldSource, IPCGGraphExecutionSource* InNewSource);

	/** Destroy all runtime gen partition actors (both generated and pooled). Executed in next tick. */
	void FlushAllGeneratedActors() { bActorFlushRequested = true; }

	/** Collect no generation sources so runtime output is cleaned up. Balance each request with ResumeGeneration(). */
	void PauseGeneration();

	/** Release a pause request and rescan generation sources when the final request is released. */
	void ResumeGeneration();

	/** Whether any generation pause requests remain outstanding. */
	PCG_API bool IsGenerationPaused() const;

	/** Queries the status of the runtime generation scheduler. */
	PCG_API EPCGRuntimeGenerationStatus GetStatus() const;

	/** Whether this source has queued generation or a deferred refresh. Returns false when runtime generation is paused or disabled.
	 * Call on the game thread. Does not predict future eligibility. */
	PCG_API bool IsGenerationPending(IPCGGraphExecutionSource* InExecutionSource) const;

	/** Puts a local component of InOriginalComponent on the runtime partition actor of a grid cell, which comes from the pool or is created. */
	IPCGGraphExecutionSource* CreateLocalSourceOnPartitionActor(UPCGComponent* InOriginalComponent, const FPCGGridDescriptor& GridDescriptor, const FIntVector& GridCoords);

	/** Removes the local component of InOriginalComponent from the partition actor it is on, along with what it generated. */
	void DestroyLocalSourceOnPartitionActor(UPCGComponent* InOriginalComponent, IPCGGraphExecutionSource* InLocalSource);

	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	UE_DEPRECATED(6.0, "Actor componentless runtime generation is no longer supported. This always returns nullptr.")
	PCG_API UPCGRuntimeGenExecutionSource* GetOriginalRuntimeGenExecutionSource(UPCGComponent* InOriginalComponent) const;
	PRAGMA_ENABLE_DEPRECATION_WARNINGS

#if WITH_EDITOR
	void OnObjectsReplaced(const TMap<UObject*, UObject*>& InOldToNewInstances);
#endif

protected:
	// Grid size, grid coords, original source, local source
	struct FGridGenerationKey
	{
		FGridGenerationKey(uint32 InGridSize, const FIntVector& InGridCoords, IPCGGraphExecutionSource* InOriginalSource)
			: FGridGenerationKey(InGridSize, InGridCoords, InOriginalSource, /*InLocalSource=*/nullptr)
		{
		}

		FGridGenerationKey(uint32 InGridSize, const FIntVector& InGridCoords, IPCGGraphExecutionSource* InOriginalSource, IPCGGraphExecutionSource* InLocalSource);

		bool operator==(const FGridGenerationKey& Other) const
		{
			return GridSize == Other.GridSize
				&& GridCoords == Other.GridCoords
				&& GridOffset == Other.GridOffset
				&& bUse2DGrid == Other.bUse2DGrid
				&& OriginalSource == Other.OriginalSource;
		}

		bool IsValid() const { return !!OriginalSource.ResolveObjectPtr(); }

		bool Use2DGrid() const { return bUse2DGrid; }
		uint32 GetGridSize() const { return GridSize; }
		FIntVector GetGridCoords() const { return GridCoords; }

		IPCGGraphExecutionSource* GetOriginalSource() const { return Cast<IPCGGraphExecutionSource>(OriginalSource.ResolveObjectPtr()); }
		IPCGGraphExecutionSource* GetOriginalSourceEvenIfGarbage() const { return Cast<IPCGGraphExecutionSource>(OriginalSource.ResolveObjectPtrEvenIfGarbage()); }
		void SetOriginalSource(UObject* InOriginalSource) { OriginalSource = InOriginalSource; }

		IPCGGraphExecutionSource* GetCachedLocalSource() const { return CachedLocalSource.Get(); }
		void SetCachedLocalSource(IPCGGraphExecutionSource* InLocalSource) const
		{
			CachedLocalSource = InLocalSource;

			if (InLocalSource)
			{
				CachedBounds = InLocalSource->GetExecutionState().GetBounds();
			}
		}

		const TOptional<FBox>& GetCachedBounds() const { return CachedBounds; }

		FPCGGridDescriptor GetGridDescriptor() const;

		bool IsPendingRegeneration() const { return bPendingRegeneration; }
		void SetPendingRegeneration(bool bInPendingRegeneration) const { bPendingRegeneration = bInPendingRegeneration; }

	private:
		bool bUse2DGrid = false;
		uint32 GridSize = 0;
		FIntVector GridCoords = FIntVector(0);
		FVector GridOffset = FVector::ZeroVector;
		TObjectKey<UObject> OriginalSource;

		// Optional/opportunistic cached local execution source if one has been created.
		mutable TWeakInterfacePtr<IPCGGraphExecutionSource> CachedLocalSource;

		mutable TOptional<FBox> CachedBounds;

		/** True while a refreshed local source waits to be generated again. It is still cleaned up if it leaves range first. */
		mutable bool bPendingRegeneration = false;

		friend uint32 GetTypeHash(const FGridGenerationKey& In)
		{
			return HashCombine(GetTypeHash(In.GridCoords), GetTypeHash(In.GridSize), GetTypeHash(In.bUse2DGrid), GetTypeHash(In.OriginalSource), GetTypeHash(In.GridOffset));
		}
	};

	/** Returns true if the scheduler should tick this frame. */
	bool ShouldTick(double InDeltaTime);

	// Add constructor, get moves for the sets
	struct FTickQueueSourcesForGenerationInputs
	{
		const TSet<IPCGGenSourceBase*>* GenSources = nullptr;
		const APCGWorldActor* PCGWorldActor = nullptr;
		TSet<IPCGGraphExecutionSource*> AllPartitionedExecutionSources;
		TSet<IPCGGraphExecutionSource*> AllNonPartitionedExecutionSources;
		TSet<FGridGenerationKey>* GeneratedSources = nullptr;
	};

	/** Queue nearby execution sources for generation. */
	void TickQueueSourcesForGeneration(const FTickQueueSourcesForGenerationInputs& Inputs, TMap<FGridGenerationKey, double>& OutSourcesToGenerate);

	/** Perform immediate cleanup on execution sources that become out of range. */
	void TickCleanup(const TSet<IPCGGenSourceBase*>& GenSources, const APCGWorldActor* InPCGWorldActor, double InEndTime);

	/** Schedule generation on execution sources in priority order. */
	void TickScheduleGeneration(TMap<FGridGenerationKey, double>& InOutSourcesToGenerate);

	/** Request any required virtual textures to be primed within the necessary generation radius. */
	void TickRequestVirtualTexturePriming(const TSet<IPCGGenSourceBase*>& InGenSources);

	/** Detects changes in RuntimeGen CVars to keep the PA pool in a valid state. */
	void TickCVars(const APCGWorldActor* InPCGWorldActor);

	/** Cleanup all local execution sources in the GeneratedSources set. */
	void CleanupLocalSources(const APCGWorldActor* InPCGWorldActor);

	/** Cleanup a execution source and remove it from the GeneratedSources set. */
	void CleanupSource(const FGridGenerationKey& GenerationKey, IPCGGraphExecutionSource* InGeneratedSource);

	/** Remove execution sources from the GeneratedSources set that have been marked for delayed refresh. Fully cleanup any that would be leaked otherwise. */
	void CleanupDelayedRefreshSources();

	/** Refresh a generated execution source. bRemovePartitionActors will also perform a full cleanup of PAs and local sources. */
	void RefreshExecutionSource(IPCGGraphExecutionSource* InExecutionSource, bool bRemovePartitionActors = false);
	
	/** Grabs an empty RuntimeGen PA from the PartitionActorPool and initializes it at the given GridSize and GridCoords. If no PAs are available in the pool,
	* the pool capacity will double and new PAs will be created.
	*/
	APCGPartitionActor* GetPartitionActorFromPool(const FPCGGridDescriptor& GridDescriptor, const FIntVector& GridCoords);

	/** Adds Count new RuntimeGen PAs to the Runtime PA pool. */
	void AddPartitionActorPoolCount(int32 Count);

	/** Destroy all pooled partition actors and rebuild with the NewPoolSize. */
	void ResetPartitionActorPoolToSize(uint32 NewPoolSize);

	/** Add UObject references for GC */
	void AddReferencedObjects(FReferenceCollector& Collector);

private:
	/** Called on world streaming events. */
	void OnLevelStreamingStateChanged(UWorld* InWorld, const ULevelStreaming* InLevelStreaming, ULevel* InLevelIfLoaded, ELevelStreamingState InPreviousState, ELevelStreamingState InNewState);

	/** Called before network replay scrub. Unregisters all runtime-gen execution sources and suspends ticking. */
	void OnNetworkReplayScrub(UWorld* InWorld);

	/** Called after network replay scrub completes. Resumes ticking so sources can re-register naturally. */
	void OnNetworkReplayScrubComplete(UWorld* InWorld);

	/** Called when any graph execution source finishes generation. */
	void OnSourceGenerationDone(IPCGBaseSubsystem* InSubsystem, IPCGGraphExecutionSource* InSource, EPCGGenerationStatus InStatus);

	/** Cleanup a local execution source along with its partition actor if it exists. */
	void CleanupLocalSource(APCGPartitionActor* InPartitionActor, IPCGGraphExecutionSource* InLocalSource);

	/** Cleanup the remaining execution sources that are not part of the GeneratedSources */
	void CleanupRemainingSources(IPCGGraphExecutionSource* InOriginalSource);

	/** Cache VT priming infos found in graph params of the given component. */
	void CacheVirtualTexturePrimingInfos(UPCGComponent* InOriginalComponent);

	/** Update RGS context information. */
	void RefreshContext();

	/** Resolved runtime Data Layer instance names. */
	struct FResolvedTargetDataLayers
	{
		/** Instance names (e.g. ExternalDataLayer_<guid>) of the resolved Data Layers. */
		TArray<FName> InstanceNames;

		/** True only if every non-null WorldPartitionTargetDataLayers entry resolved to a live instance.
		 * When false, generation of cells that depend on world streaming is held back until the missing Data Layers are present.
		 */
		bool bAllResolved = true;
	};

	/** Resolve the runtime Data Layers a scheduling policy depends on. Cache is invalidated when world partition / data layer state changes. Not thread safe. */
	const FResolvedTargetDataLayers& GetOrResolveTargetDataLayers(const UPCGSchedulingPolicyBase* InPolicy);

	/** Whether the change detection is enabled which avoids scanning grids when not necessary. */
	bool IsChangeDetectionEnabled() const;

#if WITH_EDITOR
	void RegisterGraphParameterChangedEvent(const UPCGComponent* InOriginalComponent);
	void UnregisterGraphParameterChangedEvent(const UPCGComponent* InOriginalComponent);
	void OnGraphParametersChanged(UPCGGraphInterface* InGraph, EPCGGraphParameterEvent InChangeType, FName InChangedPropertyName);
#endif

#if WITH_EDITOR || !UE_BUILD_SHIPPING
	/** Called once per frame whenever any console variable changes value. Checks registered sources for matching CVars. */
	void OnCVarSinkFired();
#endif // WITH_EDITOR || !UE_BUILD_SHIPPING

private:
	/** Tracks the generated execution sources managed by the RuntimeGenScheduler. For local execution sources, this generation key will hold the original execution source.
	* For non-partitioned execution sources, the generation key should have unbounded grid size and (0, 0, 0) grid coordinates.
	*/
	TSet<FGridGenerationKey> GeneratedSources;

	/** Tracks the execution sources which should be removed from the GeneratedSources set on the next tick. This helps us defer removal in case we get multiple
	* refreshes in a single tick. For example, a shallow refresh followed by a deep refresh would require the generated execution sources to persist, otherwise we
	* will leak Partition Actors.
	*/
	TSet<FGridGenerationKey> GeneratedSourcesToRemove;

	/** Mapping of execution source + coordinates to priorities - needed to compute max priority over all gen sources. */
	TMap<FGridGenerationKey, double> SourcesToGenerate;

	// Local to member functions but hoisted for efficiency.
	TSet<IPCGGenSourceBase*> GenSources;

	/** Pool of RuntimeGen PartitionActors used for hierarchical generation. */
	TArray<TObjectPtr<APCGPartitionActor>> PartitionActorPool;

	/** PartitionActorPoolSize represents the current maximum capacity of the PartitionActorPool. */
	int32 PartitionActorPoolSize = 0;

	FPCGTrackingManager* TrackingManager = nullptr;
	FPCGGenSourceManager* GenSourceManager = nullptr;
	UPCGSubsystem* Subsystem = nullptr;
	const UWorldPartitionSubsystem* WorldPartitionSubsystem = nullptr;

	bool bRuntimeGenerationWasEnabledLastFrame = true;
	bool bPoolingWasEnabledLastFrame = true;
	uint32 BasePoolSizeLastFrame = 0;

#if WITH_EDITOR || !UE_BUILD_SHIPPING
	/** Fires OnCVarSinkFired once per frame when any CVar changes, grouping all changes in that frame. */
	TUniquePtr<FAutoConsoleVariableSink> CVarRefreshSink;

	/** Last observed string value per CVar name watched by any registered source. Used to detect value changes. */
	TMap<FString, FString> WatchedCVarLastValues;
#endif // WITH_EDITOR || !UE_BUILD_SHIPPING

#if WITH_EDITOR
	bool bTreatEditorViewportAsGenSourcePreviousFrame = false;
#endif

	/** Requests to flush all actors are deferred so they can be handled at a known time during tick. */
	bool bActorFlushRequested = false;

	/** True while a network replay scrub is in progress. Prevents ticking until scrub completes. */
	bool bSuspendedForReplayScrub = false;

	/** Outstanding pause requests. Refcounted because independent callers can each hold one. */
	int32 GenerationPauseCount = 0;

	/** Setting up a PA calls APCGPartitionActor::AddGraphInstance which later calls RefreshComponent, which can create
	* an infinite refresh loop. To break this loop we write the OC pointer to this variable, and if Refresh gets called for
	* this OC we early out. Basically we don't respond to refresh calls for a execution source we are midway through setting up.
	*/
	const IPCGGraphExecutionSource* OriginalSourceBeingRegistered = nullptr;

	int32 FramesUntilGeneration = 0;

	/** Startup and accepted refreshes require discovery before empty queues can imply idle. */
	bool bGenerationScanPending = true;

	/** Preserve the last discovery pass's streaming result while scheduler ticks are throttled. */
	bool bAnyGenerationBlockedByStreaming = false;

	// Local to TickQueueSourcesForGeneration, cached here for efficiency.
	struct FStreamingCompleteQueryKey
	{
		FVector Location = FVector::ZeroVector;
		float GridSize = 0.0f;

		// Collision safety: TargetGridsHash is a 64-bit hash of the policy's WorldPartitionTargetGrids. A collision would return a false cache hit for a
		// different grid set, but with the expected cardinality (a handful of policies x a handful of grid names) 64-bit collisions are astronomically unlikely.
		uint64 TargetGridsHash = 0;

		// 64-bit hash of the policy's WorldPartitionTargetDataLayers.
		uint64 TargetDataLayersHash = 0;

		bool operator==(const FStreamingCompleteQueryKey& Other) const = default;

		friend uint32 GetTypeHash(const FStreamingCompleteQueryKey& Key)
		{
			// Bucket-selection hash only needs to spread well; collapse the 64-bit grid/data-layer hashes down.
			// Correctness comes from operator==, which retains the full 64 bits.
			const uint32 GridsHash32 = uint32(Key.TargetGridsHash) ^ uint32(Key.TargetGridsHash >> 32);
			const uint32 DataLayersHash32 = uint32(Key.TargetDataLayersHash) ^ uint32(Key.TargetDataLayersHash >> 32);
			return HashCombine(HashCombine(HashCombine(GetTypeHash(Key.Location), GetTypeHash(Key.GridSize)), GridsHash32), DataLayersHash32);
		}
	};
	TMap<FStreamingCompleteQueryKey, bool> CachedStreamingQueryResults;

	/** Resolved runtime Data Layers per scheduling policy. Rebuilt when world partition / data layer state changes. */
	TMap<TObjectKey<const UPCGSchedulingPolicyBase>, FResolvedTargetDataLayers> ResolvedTargetDataLayers;

	/** Last observed AWorldDataLayers::GetDataLayersStateEpoch(). When it changes (a data layer activates/deactivates, an EDL injects), the streaming query cache and resolved data layers are invalidated. */
	int32 LastDataLayersStateEpoch = INDEX_NONE;

	/** We should hold back generation until the non-spatial cell is done streaming, which happens once when the level loads. */
	bool bNonSpatialCellFinishedStreaming = false;

	/** Used to detect when world state (generation sources, cvars etc) have changed enough to warrant rescanning generation cells. */
	TUniquePtr<PCGRuntimeGenChangeDetection::FDetector> ChangeDetector;

	/** Triggers scanning components for cleanup. If change detection is enabled, cleanup scans are only performed when needed rather than every frame. */
	bool bCleanupScanRequired = false;

	/** Meta-information about current context. */
	FPCGRuntimeGenContext Context;

	/** Whether Context needs to be refreshed. */
	bool bContextDirty = true;

#if WITH_EDITOR
	struct FGraphParameterChangedBinding
	{
		TWeakObjectPtr<UPCGGraph> Graph;
		FDelegateHandle Handle;
	};

	TMap<TObjectKey<UPCGComponent>, FGraphParameterChangedBinding> GraphParamChangedEventHandles;
#endif

	/** Maps original component to a cache of VT priming infos. */
	TMap<TObjectKey<UPCGComponent>, TArray<FPCGVirtualTexturePrimingInfo>> CachedPrimingInfos;

	double TimeToNextTick = 0.0;

	friend struct PCGRuntimeGenSchedulerHelpers::FStatsOverlay;
};
