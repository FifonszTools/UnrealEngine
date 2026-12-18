// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CompositeExecutionPhase.h"
#include "Entity.h"
#include "ExecutionManager.h"
#include "Subsystems/WorldSubsystem.h"
#include "Templates/Function.h"
#include "TickEvents.h"
#include "UpdateConnector.h"

#include "ExecutionEngine.generated.h"

#define UE_API ENTITY_API

class UWorldExecutionSubsystem;

USTRUCT()
struct FWorldExecutionPhase : public FTickFunction
{
	GENERATED_BODY()

	UE_API FWorldExecutionPhase();

protected:
	UE_API virtual void ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent) override;

	UE_API virtual FString DiagnosticMessage() override;
	UE_API virtual FName DiagnosticContext(bool bDetailed) override;

	friend class UWorldExecutionSubsystem;

public:

	/**
	 * Sets up the tick function and creates the continuable execution phase.
	 *
	 * @param Level The level whose tick the phase tick function registers with
	 * @param InTickGroup The tick group the phase tick function runs in
	 * @param InPhaseName The tick function phase name, used for diagnostics and the continuation node
	 * @param ChainAfterPhase The phase this one's continuation runs after, or nullptr for the chain head
	 * @param ExecutionPhaseName The graph phase name; defaults to InPhaseName when empty
	 */
	UE_API void Initialize(ULevel* Level, ETickingGroup InTickGroup, const FString& InPhaseName, IExecutionPhase* ChainAfterPhase, const FString& ExecutionPhaseName = FString());

	/**
	 * Destroys the execution phase and unregisters the tick function.
	 */
	UE_API void Deinitialize(FExecutionManager* Manager);

	FString PhaseName;
	// The tick window: a continuable phase chained after the previous tick's, or the stand alone chain head
	IContinuableExecutionPhase* ExecutionPhase = nullptr;
};

// It is unsafe to copy FTickFunctions and any subclasses of FTickFunction should specify the type trait WithCopy = false
template<>
struct TStructOpsTypeTraits<FWorldExecutionPhase> : public TStructOpsTypeTraitsBase2<FWorldExecutionPhase>
{
	enum
	{
		WithCopy = false
	};
};

UCLASS(MinimalAPI)
class UWorldExecutionSubsystem :  public UWorldSubsystem
{
	GENERATED_BODY()

public:
	UE_API virtual ~UWorldExecutionSubsystem();

	UE_API virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	UE_API virtual void Deinitialize() override;
	UE_API virtual void BeginDestroy() override;
	UE_API virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;

	TNonNullPtr<verse::tick_events> GetTickEvents() const
	{
		return TNonNullPtr(TickEvents.Get());
	}

	static UE_API void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

	IExecutionPhase* GetPrePhysics() const
	{
		return PrePhysics.ExecutionPhase;
	}
	// Tick function backing the PrePhysics phase, for external systems to order their ticks after it
	FTickFunction* GetPrePhysicsTickFunction()
	{
		return &PrePhysics;
	}
	IExecutionPhase* GetTransformComputation() const
	{
		return TransformComputation;
	}
	ICompositeExecutionPhase* GetPrePhysicsTransformUpdated() const
	{
		return PrePhysicsTransformUpdated;
	}
	IExecutionPhase* GetPhysicsTransformUpdate() const
	{
		return PhysicsTransformUpdate;
	}
	IExecutionPhase* GetStartPhysics() const
	{
		return StartPhysics.ExecutionPhase;
	}
	IExecutionPhase* GetDuringPhysics() const
	{
		return DuringPhysics.ExecutionPhase;
	}
	IExecutionPhase* GetEndPhysics() const
	{
		return EndPhysics.ExecutionPhase;
	}
	IExecutionPhase* GetPostPhysics() const
	{
		return PostPhysics.ExecutionPhase;
	}
	FStandAloneCompositeExecutionPhase* GetEndFrame() const
	{
		return EndFrame;
	}

	/**
	 * Phase-or-global resolvers: the named execution window of the given world,
	 * or the global execution manager when the world, its execution subsystem, or the phase is unavailable.
	 * Composite windows resolve to their Main sub phase.
	 */
	static UE_API IExecutionRegistrar& GetPrePhysicsTransformUpdatedOrGlobal(const UWorld* World);
	static UE_API IExecutionRegistrar& GetPhysicsTransformUpdateOrGlobal(const UWorld* World);
	static UE_API IExecutionRegistrar& GetTransformComputationOrGlobal(const UWorld* World);
	static UE_API IExecutionRegistrar& GetEndFrameOrGlobal(const UWorld* World);

	/**
	 * The same resolvers for a caller that holds the execution subsystem, which may be null.
	 * component::GetExecutionSubsystem also looks at the entity's parents and outer,
	 * so a component finds its world's windows while it initializes, before its entity has a world.
	 */
	static IExecutionRegistrar& GetPrePhysicsTransformUpdatedOrGlobal(const UWorldExecutionSubsystem* Subsystem)
	{
		if (ICompositeExecutionPhase* Phase = Subsystem ? Subsystem->GetPrePhysicsTransformUpdated() : nullptr)
		{
			return Phase->GetMainPhase();
		}
		return FExecutionManager::Get();
	}
	static IExecutionRegistrar& GetTransformComputationOrGlobal(const UWorldExecutionSubsystem* Subsystem)
	{
		if (IExecutionRegistrar* Phase = Subsystem ? Subsystem->GetTransformComputation() : nullptr)
		{
			return *Phase;
		}
		return FExecutionManager::Get();
	}

	/**
	 * Runs any pending transform propagation and physics-body transform pushes immediately,
	 * so a physics query issued between a gameplay move and the end of the PrePhysics tick sees the moved bodies.
	 * Signal-gated: a no-op when nothing changed since the last run.
	 * Runs the graphs without delivering the frame's deferred signals, so a node registered this frame keeps its signal for the next Execute;
	 * the pushes handed over through AddPendingPhysicsTransformPush stand in for those nodes until they are placed.
	 * Transactional: inside a Verse transaction (server AutoRTFM builds) the flush runs closed, so a failing
	 * context rolls its pushes back together with the moves that caused them.
	 * SceneGraph.FlushPhysicsTransformsOnQuery=0 makes it a no-op, restoring the pre-flush query behavior.
	 */
	static UE_API void FlushPhysicsTransforms(const UWorld* World);

	/**
	 * Hands FlushPhysicsTransforms a push to run for as long as Connector's node awaits placement.
	 * A push writes one mesh's transform onto its physics body; the flush is the on-demand run, triggered by a query,
	 * that pushes every mesh moved this frame: through the graphs for placed nodes, through these pushes for the rest.
	 * A mesh added mid-frame registers its push node for the next Execute's drain, and a flush before that cannot
	 * reach the node through the PhysicsTransformUpdate graph: the push covers that gap, so a query sees a mesh
	 * added and moved in the same frame at its moved pose. Dropped once the node is placed, or by
	 * RemovePendingPhysicsTransformPush; a second hand-over for the same connector replaces the first.
	 * A no-op when World has no execution subsystem, or its subsystem is deinitialized.
	 *
	 * @param World The world whose flushes run the push
	 * @param Connector The push node, registered in the PhysicsTransformUpdate graph
	 * @param Push The push to run; bind it weakly, it may outlive its owner until removed
	 */
	static UE_API void AddPendingPhysicsTransformPush(const UWorld* World, const FUpdateConnector& Connector, TFunction<void()>&& Push);

	/** Drops the push handed over for Connector, if it is still pending; call it before unregistering the node. */
	static UE_API void RemovePendingPhysicsTransformPush(const UWorld* World, const FUpdateConnector& Connector);

protected:

	friend class verse::tick_events;

	TObjectPtr<verse::tick_events> TickEvents;

	UPROPERTY()
	TObjectPtr<UExecutionSubsystem>	ExecutionSystem;

	FWorldExecutionPhase PrePhysics;
	/**
	 * Stand-alone graph computing the transform hierarchy.
	 * Linked at the entry of the PrePhysicsTransformUpdated and EndFrame windows.
	 */
	FStandAloneExecutionPhase* TransformComputation = nullptr;
	/**
	 * Links running TransformComputation in the PrePhysicsTransformUpdated and EndFrame Pre sub phases.
	 * Released before the phase and the windows they anchor to.
	 */
	FUpdateConnector TransformComputationPrePhysicsLink;
	FUpdateConnector TransformComputationEndFrameLink;
	/**
	 * Window at the end of the PrePhysics tick: consumers of the finalized transforms run in its Main sub phase,
	 * right before the physics simulation.
	 * Its Pre sub phase hosts the graphs that must run ahead of them.
	 */
	FCompositeExecutionPhase* PrePhysicsTransformUpdated = nullptr;
	/**
	 * Stand-alone graph pushing the finalized transforms onto physics bodies.
	 * Linked into the PrePhysicsTransformUpdated Pre sub phase after TransformComputation,
	 * and continued on demand by physics queries.
	 */
	FStandAloneExecutionPhase* PhysicsTransformUpdate = nullptr;
	/**
	 * Link running PhysicsTransformUpdate in the PrePhysicsTransformUpdated Pre sub phase.
	 * Released before the TransformComputation link it is ordered after, the phase, and the window it anchors to.
	 */
	FUpdateConnector PhysicsTransformUpdateLink;
	/**
	 * Pushes standing in for PhysicsTransformUpdate nodes until they are placed; see AddPendingPhysicsTransformPush.
	 * Keyed by the push node's handle, weak so the entry may outlive the node without tripping the connected-at-destruction ensure.
	 * Pruned of placed nodes on every flush and at the end of every frame, so it holds at most the meshes added since
	 * the last Execute, whether or not a query ran and whether or not the on-query flush is enabled.
	 */
	TMap<FUpdateConnectorWeak, TFunction<void()>> PendingPhysicsTransformPushes;

	/** Drops the pending pushes whose node the graph has taken over, or whose connector went stale; clears everything once the subsystem has no manager. */
	void PrunePlacedPhysicsTransformPushes();
	/** Prunes, then runs the pushes whose node still awaits placement. */
	void RunPendingPhysicsTransformPushes();
	FWorldExecutionPhase StartPhysics;
	FWorldExecutionPhase DuringPhysics;
	FWorldExecutionPhase EndPhysics;
	FWorldExecutionPhase PostPhysics;
	/**
	 * Stand-alone window continued at the end of the world tick through EndFrameDelegateHandle.
	 * Its Pre sub phase hosts the TransformComputation entry link.
	 */
	FStandAloneCompositeExecutionPhase* EndFrame = nullptr;
	FDelegateHandle EndFrameDelegateHandle;

	/** Removes the end frame delegate from whichever world delegate it was bound to. */
	void UnregisterEndFrameDelegate();

	/** Releases the delegate, the links and every phase Initialize created; a no-op once they are gone. */
	void ReleasePhases(FExecutionManager& Manager);
};

#undef UE_API
