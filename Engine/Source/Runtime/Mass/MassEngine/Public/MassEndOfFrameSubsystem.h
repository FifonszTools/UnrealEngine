// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/EngineBaseTypes.h"
#include "Mass/ModuleUnloadTypes.h"
#include "Mass/ProcessingQueue.h"
#include "Mass/ProcessingTypes.h"
#include "MassSubsystemBase.h"
#include "UObject/NameTypes.h"

#include "MassEndOfFrameSubsystem.generated.h"

struct FMassEntityManager;
struct FPropertyChangedEvent;
class UMassEntitySettings;

/**
 * The two stages of the Mass end-of-frame pass, declared by the render-state and navigation processors through UMassProcessor::ProcessingPhaseName.
 * UMassEndOfFrameSubsystem runs them from the world's end-of-frame point, so presentation is current for every drawn frame.
 * Two stages because the Setup stage defers the derived render-state fragments through the command buffer, which is flushed at the end of each stage.
 * The create and update passes consume them in the Apply stage.
 * The names are stages, not processing phases.
 * A stage is skipped unless one of its processors has work (UMassProcessor::HasPendingWork), and runs whole when one has.
 */
namespace UE::MassEngine::EndOfFrameStageNames
{
	/** Render-state setup and ISM instantiation: the passes that add the derived render-state fragments. */
	inline const FName Setup = FName(TEXT("MassEndOfFrameSetup"));

	/**
	 * Render-state creation, signal-driven updates, transform application and ISM instance updates: the passes that reach the scene.
	 * The navigation element registration and updates run here too, on the transforms the Setup stage published.
	 */
	inline const FName Apply = FName(TEXT("MassEndOfFrameApply"));
} // UE::MassEngine::EndOfFrameStageNames

/**
 * Runs the world's Mass end-of-frame pass.
 * Its processors are the ones declaring UE::MassEngine::EndOfFrameStageNames::Setup or Apply through UMassProcessor::ProcessingPhaseName.
 * They are the presentation processors and the two navigation element processors.
 * The pass runs at the world's end-of-frame point, FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates, at every end-of-frame update whatever the tick mode.
 * A driver ordered after the frame's end-of-frame writes (the SceneGraph EndFrame window) takes that point over through ReleaseEndOfFramePoint and runs the pass itself.
 * Paused and TimeOnly worlds present too.
 * A ticked world that reached no end-of-frame point, a headless game or a window that stopped drawing, runs the pass at the engine's end of frame instead.
 * That fallback (FCoreDelegates::OnEndFrame) keeps the signal consumers of an undrawn world draining.
 * A host that ends no engine frame (a commandlet ticking its world) gets the pass at every other tick's end.
 * That late pass needs GFrameCounter to advance between the ticks, as CommandletHelpers::TickEngine does.
 * A host ticking without that advance gets no fallback, and the last tick of an odd count stays unpresented either way.
 * Each stage is one FProcessingQueue execution that blocks the game thread, Setup then Apply.
 * A stage without work is skipped (see StageHasWork).
 * The commands deferred since the previous pass are flushed ahead of the stages, work or not.
 * The observers of those commands run from whichever stack reached the pass.
 * That stack is a send of end-of-frame updates (renderer, editor tick, garbage collector), the world's tick end, the engine end of frame or the RebuildStages drain.
 * The flush at the end of Setup lands its derived fragments before Apply reads them.
 * The pass is not a processing phase: no coordinator boundary, no deferred phase request and no dynamic processor operation runs with it.
 * The world's phase coordinator belongs to UMassSimulationSubsystem, in a plugin module MassEngine cannot depend on.
 * The stages are hosted here until MassEngine owns a coordinator of its own.
 * The stages are built at PostInitialize, so the world presents from its first draw, and released at Deinitialize.
 * A module unload drops the stage processors its packages defined.
 * A processor declaring a stage that registers after the stages were built joins it on the settings' broadcast
 * (UE::Mass::Settings::Private::FProcessorsAddedAccess),
 * or at the next pass when the broadcast arrives inside a world tick, a stage, entity processing or a command flush.
 * Joining on the broadcast initializes the stage processor inside the ledger's load-participant callback,
 * so its initialization must not block on another thread.
 * Lives in every world that hosts the Mass core (UMassSubsystemBase::DoesCoreSupportWorldType).
 * In editor builds an editor preview world therefore presents from its draws too.
 * The processors get a DeltaTime of the world seconds since the world's previous pass, 0 for the first pass and for a repeat pass in the same frame.
 */
UCLASS(MinimalAPI)
class UMassEndOfFrameSubsystem : public UMassSubsystemBase
{
	GENERATED_BODY()

public:
	/**
	 * Runs the pass now, as the end-of-frame point does, and returns whether it ran.
	 * Skipped before the stages are built, inside a world tick (a scene capture from an actor tick) and while the entity manager processes or flushes commands.
	 * The frame's own end-of-frame point, or a fallback (the engine end of frame, the next tick's end), then runs it.
	 * Game thread.
	 */
	MASSENGINE_API bool SendEndOfFrameUpdates();

	/**
	 * Hands the world's end-of-frame point to a driver that calls SendEndOfFrameUpdates itself, from a point ordered after the writes the pass reads.
	 * The subsystem then stops listening to FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates and keeps its fallbacks.
	 * A no-op once released.
	 * Game thread.
	 */
	MASSENGINE_API void ReleaseEndOfFramePoint();

protected:
	//~USubsystem interface
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void PostInitialize() override;
	virtual void Deinitialize() override;
	//~End of USubsystem interface

	//~UWorldSubsystem interface
	virtual bool DoesSupportWorldType(EWorldType::Type WorldType) const override;
	//~End of UWorldSubsystem interface

	//~UObject interface
	virtual void BeginDestroy() override;
	//~End of UObject interface

	/**
	 * Instantiates the stage processors against the world's entity manager and queues them.
	 * A world initialized ahead of engine init (the editor's startup world) waits for the processor list through UMassEntitySettings::GetOnInitialized.
	 */
	void BuildStages();
	void ReleaseStages();
	void BuildStage(FMassRuntimePipeline& Pipeline, UE::Mass::FProcessingQueue& Queue, FName StageName);
	void RunStage(const FMassRuntimePipeline& Pipeline, UE::Mass::FProcessingQueue& Queue, float DeltaTime);
	/** Whether a processor of the stage has work (UMassProcessor::HasPendingWork), since a stage runs whole or not at all. */
	bool StageHasWork(const FMassRuntimePipeline& Pipeline) const;

	void BindDelegates();
	void UnbindDelegates();
	void OnWorldPreSendAllEndOfFrameUpdates(UWorld* World);
	/** Marks the tick, and runs the pass of a tick in an earlier engine frame that nothing presented. */
	void OnWorldTickEnd(UWorld* World, ELevelTick TickType, float DeltaSeconds);
	/** The fallback entry point: runs the pass of a world ticked since its last pass. */
	MASSENGINE_API void OnEngineEndFrame();
	/** Drops the stage processors the unloaded packages defined, as FPhaseCoordinator does for its phases. */
	void OnModulePackagesUnloaded(const UE::Mass::FModuleUnloadManifest& Manifest);
	/**
	 * FProcessorsAddedAccess::GetOnProcessorsAdded handler: holds the added CDOs declaring a stage,
	 * and applies them at once when the stages can change.
	 * A stage processor subscribing to signals at initialization then receives the signals raised before the next pass.
	 * Runs inside the ledger's load-participant callback, holding its callback lock; see the class doc.
	 */
	void OnProcessorsAdded(TConstArrayView<UMassProcessor*> AddedCDOs);
	/** Adds a runtime copy of each held CDO to its stage, keeping the stage's other processor instances. Never while a stage executes. */
	void ApplyPendingStageProcessors();
#if WITH_EDITOR
	/** An editor edit of the Mass processor list rebuilds the stages. */
	void RebuildStages(const FPropertyChangedEvent& PropertyChangedEvent);
#endif // WITH_EDITOR

	/** The stage processors, rooted here and referenced by the queues. */
	UPROPERTY(Transient)
	FMassRuntimePipeline SetupPipeline;
	UPROPERTY(Transient)
	FMassRuntimePipeline ApplyPipeline;

	UE::Mass::FProcessingQueue SetupQueue;
	UE::Mass::FProcessingQueue ApplyQueue;

	TSharedPtr<FMassEntityManager> EntityManager;
	FDelegateHandle EndOfFrameHandle;
	FDelegateHandle TickEndHandle;
	FDelegateHandle EngineEndFrameHandle;
	/** Set while a world initialized ahead of engine init (the editor's startup world) waits for the processor list. */
	FDelegateHandle SettingsInitializedHandle;
	UE::Mass::FModuleUnloadParticipantHandle UnloadParticipantHandle;
#if WITH_EDITOR
	FDelegateHandle SettingsChangeHandle;
#endif // WITH_EDITOR
	FDelegateHandle ProcessorsAddedHandle;
	/**
	 * The settings CDO every settings delegate here is bound on; kept past the unbind for ReleaseStages.
	 * Weak: a world purged without cleanup unbinds from BeginDestroy, during the exit purge possibly after the settings CDO.
	 */
	TWeakObjectPtr<UMassEntitySettings> SubscribedSettings;

	/** Late-loaded stage processor CDOs waiting for the stages to accept them; held weakly, and the unload sweep drops dying ones. */
	TArray<TWeakObjectPtr<UMassProcessor>> PendingStageProcessors;

	/** The settings' processors-added serial when the stages were built: broadcasts at or below it are already in the stages. */
	uint32 ProcessorsAddedSerialAtBuild = 0;

	/** The GFrameCounter of the last pass, so a repeat pass in the same frame hands out a zero DeltaTime. */
	uint64 LastPassFrame = MAX_uint64;
	/** Set at the world's tick end, cleared by a pass, and read by the fallback entry points, which run the pass while it holds. */
	bool bTickedSinceLastPass = false;
	/** The engine frame of the last world tick, so a second tick in the same frame runs no late pass mid-frame. */
	uint64 LastTickEngineFrame = 0;
	/** The world seconds of the last pass, the base of the next DeltaTime. */
	double LastPassTimeSeconds = 0.0;
	bool bStagesBuilt = false;
	/** Set while a stage executes, so the unload sweep can assert that it edits no pipeline in flight. */
	bool bStageExecuting = false;

	friend struct FMassEndOfFrameSubsystemTestAccess;
};
