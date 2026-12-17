// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceSubsystem.h"
#include "VerseNativeCVars.h"
#include "VersePredictsContext.h"

#include "CadenceLog.h"
#include "Cadence/CadencePhysicsPacing.h"
#include "Cadence/CadenceResimBudget.h"
#include "CadenceMemory.h"
#include "Algo/Sort.h"
#include "Algo/Unique.h"
#include "Cadence/CadenceAccumulator.h"
#include "Cadence/CadenceClientManager.h"
#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceSubStepInput.h"
#include "Cadence/CadenceInputWeigh.h"
#include "Cadence/CadenceNetAnalytics.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceVisualDebugger.h"
#include "Cadence/CadenceVisualDebuggerPrivate.h"
/** Cadence supplies frame numbers, bounds buffer, and drives replay. */
#include "CadencePlayerInput.h"
#include "Components/PrimitiveComponent.h"
#include "EnhancedInputComponent.h"
#include "PhysicsEngine/BodyInstance.h"
/** Engine's sub-frame advance functions. */
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/NetConnection.h"
#include "Engine/NetDriver.h"
#include "Engine/ChildConnection.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "GameFramework/WorldSettings.h"
#include "RewindData.h"
#include "Chaos/AsyncInitBodyHelper.h"
#include "Chaos/ChaosMarshallingManager.h"
#include "Chaos/Framework/PhysicsSolverBase.h"
#include "Chaos/ParticleHandle.h"
#include "PBDRigidsSolver.h"
#include "Chaos/PhysicsResimulationManager.h"
/** Need complete FSingleParticlePhysicsProxy type for IPhysicsProxyBase* conversion in DetachTrackedProxiesFromForwardProducer. */
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
/** CSV stats published once per outer frame. */
#include "ProfilingDebugging/CsvProfiler.h"
/** Restore UWorld::bInTick around a replayed frame (bitfield, not compatible with TGuardValue). */
#include "Misc/ScopeExit.h"
#include "Cadence/CadenceReplicatedMovementHandler.h"
#include "Misc/AppTime.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
/** The stock network physics tick offset, the variable frame's cross-machine clock. */
#include "Physics/NetworkPhysicsComponent.h"
#include "PhysicsEngine/PhysicsSettings.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CadenceSubsystem)

DEFINE_LOG_CATEGORY(LogCadence);

/** cadence.Debug.Reports storage for a resim report, reused from one resim to the next so a resim does not allocate: every tracked object's head state before and after the resim, each object's index in the after list and the report's head corrections. */
struct FCadenceResimReportScratch
{
	TArray<FCadenceTrackedState> HeadStatesBefore;
	TArray<FCadenceTrackedState> HeadStatesAfter;
	TMap<TWeakObjectPtr<UObject>, int32> AfterIndexByObject;
	TArray<FCadenceHeadCorrection> HeadCorrections;

	SIZE_T GetAllocatedSize() const
	{
		return HeadStatesBefore.GetAllocatedSize() + HeadStatesAfter.GetAllocatedSize() + AfterIndexByObject.GetAllocatedSize() + HeadCorrections.GetAllocatedSize();
	}
};

static bool ShouldStopForPredictsCircuitBreaker(const UWorld* World)
{
	return World
		&& Verse::CVarPredictsEnabled.GetValueOnAnyThread()
		&& verse::FPredictsContextDelegates::IsClientCircuitBreakerTripped.IsBound()
		&& verse::FPredictsContextDelegates::IsClientCircuitBreakerTripped.Execute(World);
}

namespace UE::Cadence
{
	TOptional<int32> GetTickOffset(const UWorld* World)
	{
		if (World == nullptr)
		{
			return TOptional<int32>();
		}

		/** Servers are frame authority; keyed on world (not process) to isolate PIE servers and clients. */
		if (World->GetNetMode() != NM_Client)
		{
			return TOptional<int32>(0);
		}

		/** Offset is readable regardless of cadence.Enable; use GetSubsystem, not GetActiveFor. */
		const UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>();
		if (Cadence == nullptr || !Cadence->IsClientTickOffsetAssigned())
		{
			/** Return unset, not 0: callers must distinguish "not yet known" from "equal to local frame". */
			return TOptional<int32>();
		}

		return TOptional<int32>(Cadence->GetClientTickOffset());
	}
}

namespace
{
	bool GCadenceCVarHooksInstalled = false;

	/** Bumped by the cadence.Enable / cadence.FixedDeltaTime hooks; every world re-evaluates at the top of its next frame. */
	uint32 GCadenceEngagementGeneration = 0;

	/** How long a client with cadence.Enable 1 waits for the server's config before concluding the server does not run Cadence. */
	constexpr double CadenceServerConfigTimeoutSeconds = 5.0;

	int32 GCadenceEnable = 0;
	FAutoConsoleVariableRef CVarCadenceEnable(
		TEXT("cadence.Enable"),
		GCadenceEnable,
		TEXT("Main switch for the Cadence fixed-tick networked-physics system.\n")
		TEXT("0 = disabled (engine runs the stock single World->Tick); 1 = enabled."),
		ECVF_Default);

	int32 GCadenceFrameModel = 1;
	FAutoConsoleVariableRef CVarCadenceFrameModel(
		TEXT("cadence.FrameModel"),
		GCadenceFrameModel,
		TEXT("How Cadence advances the game thread while enabled. Set the same value on the server and every client.\n")
		TEXT("0 = fixed sub-ticks, one per physics step, with the solver stepped synchronously by Cadence.\n")
		TEXT("1 = variable frame: one stock World->Tick per engine frame over async fixed-step physics; prediction, capture\n")
		TEXT("and resimulation run per frame and are stamped with the physics frame through the stock network physics tick offset."),
		ECVF_Default);

	int32 GCadenceVariableFrameResimAlways = 1;
	FAutoConsoleVariableRef CVarCadenceVariableFrameResimAlways(
		TEXT("cadence.VariableFrame.ResimAlways"),
		GCadenceVariableFrameResimAlways,
		TEXT("Variable frame: 1 = every authoritative state a client receives rewinds and replays from its frame; 0 = only one past\n")
		TEXT("the state cache thresholds, which per-frame prediction also trips on the sub-frame time offset of the compare."),
		ECVF_Default);

	float GCadenceFixedDeltaTime = 1.0f / 30.0f;
	FAutoConsoleVariableRef CVarCadenceFixedDeltaTime(
		TEXT("cadence.FixedDeltaTime"),
		GCadenceFixedDeltaTime,
		TEXT("Fixed simulation step (seconds) the Cadence accumulator submits per inner World->Tick.\n")
		TEXT("Cadence pushes this onto the solver as its fixed step when it engages, so it does not depend\n")
		TEXT("on the 'Tick Physics Async' project setting. Changing it at runtime re-pushes; if anything\n")
		TEXT("else moves the solver's step, Cadence adopts that instead."),
		ECVF_Default);

	int32 GCadenceMaxSubsteps = 8;
	FAutoConsoleVariableRef CVarCadenceMaxSubsteps(
		TEXT("cadence.MaxSubstepsPerOuterFrame"),
		GCadenceMaxSubsteps,
		TEXT("Maximum fixed sub-ticks run per outer engine frame. Excess wall-clock backlog is\n")
		TEXT("discarded when the clamp is hit (spiral-of-death guard)."),
		ECVF_Default);

	int32 GCadenceDebugLogSubticks = 0;
	FAutoConsoleVariableRef CVarCadenceDebugLogSubticks(
		TEXT("cadence.Debug.LogSubticks"),
		GCadenceDebugLogSubticks,
		TEXT("When non-zero, logs the per-outer-frame Cadence sub-tick count, outer dt, fixed dt,\n")
		TEXT("and remaining unspent time (with a (clamped) marker when the substep clamp is hit),\n")
		TEXT("and the effective time dilation."),
		ECVF_Default);

	int32 GCadenceAllowSplitScreen = 0;
	FAutoConsoleVariableRef CVarCadenceAllowSplitScreen(
		TEXT("cadence.AllowSplitScreen"),
		GCadenceAllowSplitScreen,
		TEXT("Server: 0 gives a client connection that carries splitscreen players no Cadence client manager, so its client runs the stock tick, until the connection closes. 1 lets splitscreen connections run Cadence."),
		ECVF_Default);

	int32 GCadenceDebugLogClientManager = 0;
	FAutoConsoleVariableRef CVarCadenceDebugLogClientManager(
		TEXT("cadence.Debug.LogClientManager"),
		GCadenceDebugLogClientManager,
		TEXT("When non-zero, logs ACadenceClientManager spawn/destroy/register events (per-connection lifecycle)."),
		ECVF_Default);

	int32 GCadenceDebugLogPhysicsStep = 0;
	FAutoConsoleVariableRef CVarCadenceDebugLogPhysicsStep(
		TEXT("cadence.Debug.LogPhysicsStep"),
		GCadenceDebugLogPhysicsStep,
		TEXT("When non-zero, dumps the resolved/validated Cadence physics-lockstep config when Cadence enables."),
		ECVF_Default);

	int32 GCadenceCoupledPhysics = 0;
	FAutoConsoleVariableRef CVarCadenceCoupledPhysics(
		TEXT("cadence.CoupledPhysics"),
		GCadenceCoupledPhysics,
		TEXT("1 = under the fixed tick model (cadence.FrameModel 0) Cadence drives the physics resimulation from the game\n")
		TEXT("thread, interleaved with the game-thread resim, so game-thread writes reach each resimulated physics step and\n")
		TEXT("a game-thread-only divergence steps physics too. 0 = physics resimulates on its own. The variable frame model\n")
		TEXT("always runs with 0."),
		ECVF_Default);

	int32 GCadenceDebugLogPhysicsResim = 0;
	FAutoConsoleVariableRef CVarCadenceDebugLogPhysicsResim(
		TEXT("cadence.Debug.LogPhysicsResim"),
		GCadenceDebugLogPhysicsResim,
		TEXT("When non-zero, logs Cadence GT-driven PHYSICS resim activity (physics resim from/through step, frames replayed); needs the fixed tick model with cadence.CoupledPhysics 1."),
		ECVF_Default);

	static FString DescribeResimPlayers(TConstArrayView<FCadenceResimPlayer> ResimPlayers)
	{
		int32 NumFullRecord = 0;
		int32 NumControllerRecord = 0;
		int32 NumRemote = 0;
		for (const FCadenceResimPlayer& ResimPlayer : ResimPlayers)
		{
			NumFullRecord += (ResimPlayer.Mode == ECadenceResimInput::LocalFullRecord) ? 1 : 0;
			NumControllerRecord += (ResimPlayer.Mode == ECadenceResimInput::LocalControllerRecord) ? 1 : 0;
			NumRemote += (ResimPlayer.Mode == ECadenceResimInput::RemoteSinks) ? 1 : 0;
		}
		return FString::Printf(TEXT("%d player(s) (%d local full record, %d local controller record, %d remote sinks)"),
			ResimPlayers.Num(), NumFullRecord, NumControllerRecord, NumRemote);
	}

	int32 GCadenceDebugForceResimInterval = 0;
	FAutoConsoleVariableRef CVarCadenceDebugForceResimInterval(
		TEXT("cadence.Debug.ForceResimInterval"),
		GCadenceDebugForceResimInterval,
		TEXT("Client only. When non-zero, forces a physics resim every N Cadence frames even though nothing diverged, rewinding cadence.Debug.ForceResimDepth frames; needs the fixed tick model with cadence.CoupledPhysics 1.\n")
		TEXT("For testing input re-fire and replayed forces on bodies that never mispredict; leave it set and play normally."),
		ECVF_Cheat);

	int32 GCadenceDebugForceResimDepth = 8;
	FAutoConsoleVariableRef CVarCadenceDebugForceResimDepth(
		TEXT("cadence.Debug.ForceResimDepth"),
		GCadenceDebugForceResimDepth,
		TEXT("How many Cadence frames a cadence.Debug.ForceResimInterval resim rewinds; needs the fixed tick model with cadence.CoupledPhysics 1. Clamped to the rewind history by the solver."),
		ECVF_Cheat);

	float GHistoryMaxResimDepthTime = 1.0f;
	FAutoConsoleVariableRef CVarHistoryMaxResimDepthTime(
		TEXT("cadence.History.MaxResimDepthTime"),
		GHistoryMaxResimDepthTime,
		TEXT("Seconds of history every Cadence ring covers, the deepest a correction can rewind to; latched when a world engages."),
		ECVF_Default);

	int32 GVariableFrameCacheFractionsPerFixedStep = 4;
	FAutoConsoleVariableRef CVarVariableFrameCacheFractionsPerFixedStep(
		TEXT("cadence.VariableFrame.CacheFractionsPerFixedStep"),
		GVariableFrameCacheFractionsPerFixedStep,
		TEXT("Variable frame: state captures per physics step. A source keeps the step depth times this many captures, spaced by the depth over that count, so its memory is fixed at any frame rate; the fixed tick captures every step."),
		ECVF_Default);

	int32 GHistoryMaxFrameRate = 240;
	FAutoConsoleVariableRef CVarHistoryMaxFrameRate(
		TEXT("cadence.History.MaxFrameRate"),
		GHistoryMaxFrameRate,
		TEXT("The frame rate the variable frame's per-frame records are sized to cover the depth at; above it the depth shortens."),
		ECVF_Default);

	int32 GHistoryMaxStateCaptures = 128;
	FAutoConsoleVariableRef CVarHistoryMaxStateCaptures(
		TEXT("cadence.History.MaxStateCaptures"),
		GHistoryMaxStateCaptures,
		TEXT("The most state captures a source keeps, whatever the depth asks for: the variable frame spreads its captures out to keep covering cadence.History.MaxResimDepthTime, the fixed tick (one capture per step) shortens its state history to this many steps. Clamped to UE::Cadence::HistoryFrames."),
		ECVF_Default);

	int32 GCadenceClientPrediction = 1;
	/** One variable for both halves: a state the cache takes from the stock path has to be corrected by a resim, and a resim needs the states. */
	FAutoConsoleVariableRef CVarCadenceClientPrediction(
		TEXT("cadence.ClientPrediction"),
		GCadenceClientPrediction,
		TEXT("Client: 1 = Cadence is the network prediction system (and Cadence is enabled). The state the server sends\n")
		TEXT("for a tracked object goes into the Cadence state cache in place of the stock apply, and a misprediction is\n")
		TEXT("corrected on the game thread: the object is put back on the server's state and the frames after it are\n")
		TEXT("resimulated with each frame's recorded input, which needs cadence.Input.Enable on.\n")
		TEXT("0 = Cadence only paces the frame: every received state takes the stock path and nothing is rewound."),
		ECVF_Default);

	int32 GStampFractionBits = 8;
	FAutoConsoleVariableRef CVarStampFractionBits(
		TEXT("cadence.VariableFrame.StampFractionBits"),
		GStampFractionBits,
		TEXT("Variable frame: bits of a step's fraction in every stamp, 6 to 12, latched when a world engages (set it before play; server and\n")
		TEXT("clients must agree). 8 (default) rounds an instant to 1/256 of a step, about 0.08 cm of a 600 cm/s move at 30 Hz physics;\n")
		TEXT("6 to 1/64, 10 to 1/1024. Each bit halves how long a world's stamps fit in an int32: at 30 Hz about 13 days with 6, 3 days with 8, 20 hours with 10,\n")
		TEXT("5 hours with 12. A server world logs a warning at 90 percent of that and, at the end of it, an error and stops running Cadence, so its clients run the stock path."),
		ECVF_Default);

	int32 GDebugStampRangeBits = 31;
	FAutoConsoleVariableRef CVarDebugStampRangeBits(
		TEXT("cadence.Debug.StampRangeBits"),
		GDebugStampRangeBits,
		TEXT("Debug: the width in bits of the range a server world's stamps are measured against before it stops running Cadence, from cadence.VariableFrame.StampFractionBits plus 8 to 31.\n")
		TEXT("31 (default) is what replication carries; lower only to test the stop."),
		ECVF_Default);

	/** cadence.VariableFrame.StampFractionBits as latched by the last engaging world. */
	int32 GCadenceStampFractionBits = 6;

	/** Worlds running the driver in this process: the stamp precision may change only while none does. */
	int32 GCadenceRunningWorlds = 0;

	float GSkipResimWithinCm = 5.0f;
	FAutoConsoleVariableRef CVarSkipResimWithinCm(
		TEXT("cadence.Resim.SkipWithinCm"),
		GSkipResimWithinCm,
		TEXT("Client. > 0: a resim whose every target holds server state at the rewind slot first rewinds and aligns it to the slot's instant;\n")
		TEXT("if every aligned state lies within this many cm (and .SkipWithinDeg, .SkipWithinScale) of the prediction it replaced, and every authoritative opaque\n")
		TEXT("state matched, the client goes back to its head prediction and resims nothing. Default 5, the stock cadence.StateCache.PosThresholdCm,\n")
		TEXT("so the aligned state is held to the same divergence as the raw compare. 0: never. Judged by the variable frame today; the fixed tick resims every divergence."),
		ECVF_Default);

	float GSkipResimWithinDeg = 3.0f;
	FAutoConsoleVariableRef CVarSkipResimWithinDeg(
		TEXT("cadence.Resim.SkipWithinDeg"),
		GSkipResimWithinDeg,
		TEXT("Client: the rotation tolerance, in degrees, that goes with cadence.Resim.SkipWithinCm; default 3, the stock cadence.StateCache.RotThresholdDeg."),
		ECVF_Default);

	float GSkipResimWithinScale = 0.01f;
	FAutoConsoleVariableRef CVarSkipResimWithinScale(
		TEXT("cadence.Resim.SkipWithinScale"),
		GSkipResimWithinScale,
		TEXT("Client: the scale tolerance, the largest difference on one axis, that goes with cadence.Resim.SkipWithinCm; default 0.01, the stock cadence.StateCache.ScaleThreshold. A difference of ratios, not a distance, so the slow client's tolerance scale leaves it alone."),
		ECVF_Default);

	float GSkipWithinMovedFraction = 0.3f;
	FAutoConsoleVariableRef CVarSkipWithinMovedFraction(
		TEXT("cadence.Resim.SkipWithinMovedFraction"),
		GSkipWithinMovedFraction,
		TEXT("Variable frame, client: the skip judge's position tolerance shrinks with how little the server's summary moved per step since its previous landing, to this fraction of that move,\n")
		TEXT("never under cadence.Resim.SkipSettledWithinCm nor over cadence.Resim.SkipWithinCm: a state coming to rest gets no later landing to correct what a skip leaves.\n")
		TEXT("Default 0.3; 0 judges every landing with cadence.Resim.SkipWithinCm."),
		ECVF_Default);

	float GSkipSettledWithinCm = 0.5f;
	FAutoConsoleVariableRef CVarSkipSettledWithinCm(
		TEXT("cadence.Resim.SkipSettledWithinCm"),
		GSkipSettledWithinCm,
		TEXT("Variable frame, client: the least position tolerance cadence.Resim.SkipWithinMovedFraction shrinks the skip judge's to, for a server summary that has all but stopped. Default 0.5."),
		ECVF_Default);

	float GSkipVarFractionTolerance = 0.1f;
	FAutoConsoleVariableRef CVarSkipVarFractionTolerance(
		TEXT("cadence.Resim.SkipVarFractionTolerance"),
		GSkipVarFractionTolerance,
		TEXT("Variable frame, client: how far a <predicts> var the server landed may differ from the prediction, once the alignment step integrated it to the slot's instant, and still skip the resim:\n")
		TEXT("this fraction of what the server moved the var by per step since its previous landing, on top of the var type's own tolerance. A var the server did not move is compared exactly. Default 0.1; 0 judges every float as it landed, before alignment, so a float the server moves resims."),
		ECVF_Default);

	int32 GCadenceResimGuardFromPerformanceCollapse = 1;
	FAutoConsoleVariableRef CVarResimGuardFromPerformanceCollapse(
		TEXT("cadence.Resim.GuardFromPerformanceCollapse"),
		GCadenceResimGuardFromPerformanceCollapse,
		TEXT("Client: after a game-thread resim that took more real time than the frame it ran in (or one physics step, whichever is longer), no resim runs until that excess has passed;\n")
		TEXT("a divergence it defers re-queues at its object's newest server state, so the wait does not deepen the resim that serves it. 1 (default) on, 0 off. The game-thread counterpart of p.Resim.GuardFromPerformanceCollapse."),
		ECVF_Default);

	int32 GCadenceResimForceSkip = 0;
	FAutoConsoleVariableRef CVarResimForceSkip(
		TEXT("cadence.Resim.ForceSkip"),
		GCadenceResimForceSkip,
		TEXT("Client, debug: 1 defers every game-thread resim as the guard does, to measure what the resims are worth; the restores of the live slot still run."),
		ECVF_Cheat);

	int32 GCadenceDebugResimSleepMs = 0;
	FAutoConsoleVariableRef CVarDebugResimSleepMs(
		TEXT("cadence.Debug.ResimSleepMs"),
		GCadenceDebugResimSleepMs,
		TEXT("Debug: milliseconds each resimulated game-thread frame sleeps, to exercise cadence.Resim.GuardFromPerformanceCollapse. Default 0."),
		ECVF_Cheat);

	int32 GCadenceResimCoalescingEnable = 1;
	FAutoConsoleVariableRef CVarResimCoalescingEnable(
		TEXT("cadence.Resim.Coalescing.Enable"),
		GCadenceResimCoalescingEnable,
		TEXT("Client, variable frame: a game-thread resim that would run past its budget (what the frame has left of cadence.Perf.FrameBudgetMs, else the frame's own time times BudgetMultiplier) resims groups of recorded frames as one step with their summed dt:\n")
		TEXT("after AccurateHeadFrames plain frames (0 allowed) each step is sized from the running average of a step's cost against what is left of the budget, no group holds more than MaxGroupFrames frames nor more than MaxStepMs of summed dt (0 = no cap), none crosses an input edge (a press or a release starts a step), none crosses a capture where a state landed (the frame that ends in one is a step of its own, run in parts at the server's instants, and the group ends before it), and a group resolves each player's levels once over its span as the server resolves a frame.\n")
		TEXT("A step writes an interpolated prediction into every capture it passes over, for the objects it resimulated (the transform and velocities by recorded time, the opaque state as cadence.Resim.Coalescing.InterpolatedOpaque says), so a state landing there is judged against it and a resim it asks for starts from that capture. A handler that counts its runs instead of integrating the delta mispredicts under a coalesced step until the next payload corrects it. 0 off: the budget sizes the guard alone and a resim neither folds nor waits. 1 (default) on."),
		ECVF_Default);

	float GCadenceResimCoalescingBudgetMultiplier = 1.0f;
	FAutoConsoleVariableRef CVarResimCoalescingBudgetMultiplier(
		TEXT("cadence.Resim.Coalescing.BudgetMultiplier"),
		GCadenceResimCoalescingBudgetMultiplier,
		TEXT("Without a frame budget (cadence.Perf.FrameBudgetMs 0): multiplier on the frame's own time (or one physics step, whichever is longer) that sets a resim's budget. Default 1.0."),
		ECVF_Default);

	float GCadenceResimCoalescingMaxStepMs = 0.0f;
	FAutoConsoleVariableRef CVarResimCoalescingMaxStepMs(
		TEXT("cadence.Resim.Coalescing.MaxStepMs"),
		GCadenceResimCoalescingMaxStepMs,
		TEXT("The most recorded time one coalesced step may stand for, in milliseconds: a group folds whole frames until the next would pass it, so a slower client folds fewer frames per group; the budget does not move it; it applies beside MaxGroupFrames, the lower winning. 0 (default) = no time cap: the groups are capped by frames."),
		ECVF_Default);

	int32 GCadenceResimCoalescingMaxGroupFrames = 3;
	FAutoConsoleVariableRef CVarResimCoalescingMaxGroupFrames(
		TEXT("cadence.Resim.Coalescing.MaxGroupFrames"),
		GCadenceResimCoalescingMaxGroupFrames,
		TEXT("The most recorded frames one coalesced step may stand for, whatever their length: a group is sized at the fewest frames that fit its budget, so a resim a little over folds two frames a step and one further over folds this many and no more; what still does not fit runs over its budget. The budget does not move it; forced groups (ForceGroupFrames) keep the shape asked for. 0 = no frame cap. Default 3."),
		ECVF_Default);

	int32 GCadenceResimCoalescingAccurateHeadFrames = 1;
	FAutoConsoleVariableRef CVarResimCoalescingAccurateHeadFrames(
		TEXT("cadence.Resim.Coalescing.AccurateHeadFrames"),
		GCadenceResimCoalescingAccurateHeadFrames,
		TEXT("Frames at the start of a resim that always resim one by one, before the groups begin; 0 lets the first step be a group, sized from the running average of earlier steps' cost (CostAverageWeight). Default 1."),
		ECVF_Default);

	int32 GCadenceResimCoalescingStage2MaxEdgeFrames = 2;
	FAutoConsoleVariableRef CVarResimCoalescingStage2MaxEdgeFrames(
		TEXT("cadence.Resim.Coalescing.Stage2MaxEdgeFrames"),
		GCadenceResimCoalescingStage2MaxEdgeFrames,
		TEXT("Client, variable frame, stage 2: the most frames with an edge of the local player (a press, a release, a threshold crossing) one group folds over, its own first frame counted; the next such frame starts a step. Default 2: a press and its release, or a release and the next press, which the span's re-fire raises in the order they happened. More transitions of one action in a span cannot be raised in order, each event firing once. 0 = no limit."),
		ECVF_Default);

	float GCadenceResimCoalescingCostAverageWeight = 0.3f;
	FAutoConsoleVariableRef CVarResimCoalescingCostAverageWeight(
		TEXT("cadence.Resim.Coalescing.CostAverageWeight"),
		GCadenceResimCoalescingCostAverageWeight,
		TEXT("The weight of the newest step in the running average of a resim step's wall time (0..1; 1 = the last step alone), the cost the groups are sized at and a resim's fit is priced at, so a resim needs no accurate head to sample it. Default 0.3."),
		ECVF_Default);

	int32 GCadenceResimCoalescingForceGroupFrames = 0;
	FAutoConsoleVariableRef CVarResimCoalescingForceGroupFrames(
		TEXT("cadence.Resim.Coalescing.ForceGroupFrames"),
		GCadenceResimCoalescingForceGroupFrames,
		TEXT("Client, variable frame, tests and diagnosis, with Enable on: N > 1 folds N recorded frames into every resimulated step and a negative value folds the whole resim into one step, accurate head and budget ignored (a landed state, an input edge and the time cap still cut a group unless ForceIgnoreCuts removes them), so a coalesced pass over the desync specs compares with the plain one (CADENCE_COALESCE_PASS=N in the test environment). Default 0, off."),
		ECVF_Default);

	int32 GCadenceResimCoalescingForceIgnoreCuts = 0;
	FAutoConsoleVariableRef CVarResimCoalescingForceIgnoreCuts(
		TEXT("cadence.Resim.Coalescing.ForceIgnoreCuts"),
		GCadenceResimCoalescingForceIgnoreCuts,
		TEXT("Client, variable frame, diagnosis, forced groups only (ForceGroupFrames): a bitmask of the cuts a forced group ignores, so its shape is exactly the one asked for: 1 landed states, 2 timeout corrections, 4 the local player's input edges, 16 the time cap MaxStepMs (8 is unused: a remote player's edges never cut). The forced shapes may desync; the budget-sized groups never read this. Default 0, every cut stands."),
		ECVF_Default);

	int32 GCadenceResimCoalescingStage = 0;
	FAutoConsoleVariableRef CVarResimCoalescingStage(
		TEXT("cadence.Resim.Coalescing.Stage"),
		GCadenceResimCoalescingStage,
		TEXT("Client, variable frame: how far a coalesced resim trades accuracy for steps. Stage 1: the local player's presses, releases and threshold crossings start a step. Stage 2: the groups fold over the local player's edges (presses and the dt-weighted mean level before the step, the release the span ends on after it). 0 (default) picks the stage per resim: 1, and 2 when the steps the local player's edges ask for do not fit its allowance. 1 or 2 pins it, and 1 never escalates to 2. A remote player's edges never start a step at either stage, and a state that lands inside a folded group is judged at its own capture, against the prediction interpolated there."),
		ECVF_Default);

	float GCadencePerfFrameBudgetMs = 33.0f;
	FAutoConsoleVariableRef CVarPerfFrameBudgetMs(
		TEXT("cadence.Perf.FrameBudgetMs"),
		GCadencePerfFrameBudgetMs,
		TEXT("Client, variable frame: the game-thread frame budget in milliseconds of wall time, whatever the physics rate; a resim gets what the frame has left of it. 0 = no frame budget: a resim budgets against the frame's own time (cadence.Resim.Coalescing.BudgetMultiplier) and a ResimSpread slice allowance has no cap. Default 33."),
		ECVF_Default);

	float GCadencePerfBudgetReserveMs = 1.0f;
	FAutoConsoleVariableRef CVarPerfBudgetReserveMs(
		TEXT("cadence.Perf.BudgetReserveMs"),
		GCadencePerfBudgetReserveMs,
		TEXT("Client: milliseconds kept back from the frame budget's resim allowance (cadence.Perf.FrameBudgetMs): the frame's tail after a resim (recapture, stats) and the noise of a one-sample cost estimate. Default 1."),
		ECVF_Default);

	float GCadencePerfResimFloorMs = 2.0f;
	FAutoConsoleVariableRef CVarPerfResimFloorMs(
		TEXT("cadence.Perf.ResimFloorMs"),
		GCadencePerfResimFloorMs,
		TEXT("Client: the least a resim may spend once the frame has used its budget: the accurate head still runs and the rest coalesces at the time cap. Default 2."),
		ECVF_Default);

	int32 GCadencePerfMaxBudgetDeferFrames = 4;
	FAutoConsoleVariableRef CVarPerfMaxBudgetDeferFrames(
		TEXT("cadence.Perf.MaxBudgetDeferFrames"),
		GCadencePerfMaxBudgetDeferFrames,
		TEXT("Client: frames in a row a resim may wait because it could not fit its budget even at the time cap (each wait re-queues it at the newest server state, so it never deepens); the next frame runs it through. Default 4."),
		ECVF_Default);

	int32 GCadenceResimSpreadEnable = 1;
	FAutoConsoleVariableRef CVarResimSpreadEnable(
		TEXT("cadence.Resim.ResimSpread.Enable"),
		GCadenceResimSpreadEnable,
		TEXT("Client, variable frame: 1 = a game-thread resim that does not fit its slice allowance runs as a ResimSpread, in slices, one per engine frame: a slice resimulates part of the span and recaptures it, the head goes back on its prediction, the next frame's slice resumes from the last recaptured capture, and the correction shows when a slice reaches the head.\n")
		TEXT("The resim stays exact while the slices allowed (MaxMs, MaxFrames) hold it and coalesces past that (cadence.Resim.Coalescing.*), shared out over those slices: a budget that pays for nothing folds it as far as cadence.Resim.Coalescing.MaxGroupFrames lets a step, leaves the rest to the last slice and never runs it in one frame. Every game-thread resim's wall allowance is then SliceFrameFraction of the frame's own time without the resim, never above cadence.Perf.FrameBudgetMs, and it alone shapes the slices. A slice always runs one step, and it makes up its share of the frames past the wall allowance; what is left falls to the later slices, the last of which runs it to the head.\n")
		TEXT("MaxFrames is never passed, and MaxMs only by the MinFrames frames a ResimSpread always has: the slice of the last frame they allow runs to the head in its tick, past its allowance if it must, as a resim does with this off. A tick that gains nothing on the head is allowed once, and the slice after it is the last. A slice also runs to the head when the frame's capture does not hold every tracked source, which a slice that ended short of it could not put back.\n")
		TEXT("cadence.Perf.MaxBudgetDeferFrames, cadence.Perf.BudgetReserveMs and cadence.Resim.GuardFromPerformanceCollapse are not used. 0 = off, every resim in one frame as before. Default 1."),
		ECVF_Default);

	float GCadenceResimSpreadMaxMs = 100.0f;
	FAutoConsoleVariableRef CVarResimSpreadMaxMs(
		TEXT("cadence.Resim.ResimSpread.MaxMs"),
		GCadenceResimSpreadMaxMs,
		TEXT("Client: the most wall time a ResimSpread may take from the start of its first slice to the frame that reaches the head, in milliseconds; the slices allowed are this over the frame's own time (3 at 30 fps, 6 at 60 fps), and the slice that starts within one frame of it is the last and runs to the head, so a frame rate that falls during a ResimSpread still ends it in time. Only the frames MinFrames gives a ResimSpread take it past this. 0 = no time limit. Default 100."),
		ECVF_Default);

	int32 GCadenceResimSpreadMaxFrames = 0;
	FAutoConsoleVariableRef CVarResimSpreadMaxFrames(
		TEXT("cadence.Resim.ResimSpread.MaxFrames"),
		GCadenceResimSpreadMaxFrames,
		TEXT("Client: the most engine frames a ResimSpread may take, whatever the frame time, a frame that held its slice counted. 0 (default) = no frame clamp. With MaxMs also set the lower wins; with MaxMs 0 the frame count alone limits. The slices allowed never number more than fit in half the history depth."),
		ECVF_Default);

	int32 GCadenceResimSpreadMinFrames = 3;
	FAutoConsoleVariableRef CVarResimSpreadMinFrames(
		TEXT("cadence.Resim.ResimSpread.MinFrames"),
		GCadenceResimSpreadMinFrames,
		TEXT("Client: the engine frames a ResimSpread always has, whatever MaxMs leaves at the frame's own time: a client under 30 fps, or one whose frame rate falls during the flight, still spreads its resim over this many frames, past MaxMs if it must. At a frame rate where MaxMs gives more frames than this it changes nothing. MaxFrames and half the history depth still cap it. 0 or 1 = no minimum. Default 3."),
		ECVF_Default);

	float GCadenceResimSpreadSliceFrameFraction = 0.5f;
	FAutoConsoleVariableRef CVarResimSpreadSliceFrameFraction(
		TEXT("cadence.Resim.ResimSpread.SliceFrameFraction"),
		GCadenceResimSpreadSliceFrameFraction,
		TEXT("Client: the share of the frame's own time, measured without any resim, that one slice may add to it. Default 0.5: a 33 ms frame allows 16.5 ms of resim."),
		ECVF_Default);

	int32 GCadenceResimSpreadForceSlices = 0;
	FAutoConsoleVariableRef CVarResimSpreadForceSlices(
		TEXT("cadence.Resim.ResimSpread.ForceSlices"),
		GCadenceResimSpreadForceSlices,
		TEXT("Client, tests and diagnosis, with Enable on: N > 1 runs every game-thread resim of 3 frames or more in N slices of equal frame counts, budgets ignored, so a ResimSpread pass over the desync specs compares with the plain one (CADENCE_RESIMSPREAD_PASS=N in the test environment). Default 0, off."),
		ECVF_Default);

	int32 GCadenceResimSpreadOnlyWhenCheaper = 1;
	FAutoConsoleVariableRef CVarResimSpreadOnlyWhenCheaper(
		TEXT("cadence.Resim.ResimSpread.OnlyWhenCheaper"),
		GCadenceResimSpreadOnlyWhenCheaper,
		TEXT("Client, with Enable on: 1 (default) = a resim runs in slices only while a slice, with the rewind and the head restore it adds, costs its frame less than the same resim run in one frame and coalesced to the slice allowance, or as much (SameCostTolerance) while the slices coalesce less; ")
		TEXT("else it runs in one frame, and a ResimSpread in flight runs its last slice. 0 = every resim that does not fit its slice allowance runs in slices. Not used with ForceSlices."),
		ECVF_Default);

	float GCadenceResimSpreadSameCostTolerance = 0.1f;
	FAutoConsoleVariableRef CVarResimSpreadSameCostTolerance(
		TEXT("cadence.Resim.ResimSpread.SameCostTolerance"),
		GCadenceResimSpreadSameCostTolerance,
		TEXT("Client, with OnlyWhenCheaper: how much more than the one-frame resim a slice may cost its frame and still count as costing the same, as a fraction; at the same cost the slices are taken when they coalesce less. Default 0.1."),
		ECVF_Default);

	float GCadenceDebugResimVirtualStepMs = 0.0f;
	FAutoConsoleVariableRef CVarDebugResimVirtualStepMs(
		TEXT("cadence.Debug.ResimVirtualStepMs"),
		GCadenceDebugResimVirtualStepMs,
		TEXT("Tests, with cadence.Resim.ResimSpread.Enable: > 0 makes the wall budget count every resimulated step as this many milliseconds and read no clock, so slice counts are exact. Default 0, the real clock."),
		ECVF_Cheat);

	float GCadenceDebugResimVirtualSliceOverheadMs = 0.0f;
	FAutoConsoleVariableRef CVarDebugResimVirtualSliceOverheadMs(
		TEXT("cadence.Debug.ResimVirtualSliceOverheadMs"),
		GCadenceDebugResimVirtualSliceOverheadMs,
		TEXT("Tests, with cadence.Debug.ResimVirtualStepMs: the milliseconds every slice counts for its rewind and head restore. Default 0."),
		ECVF_Cheat);

	float GCadenceDebugResimVirtualHeadRestoreMs = 0.0f;
	FAutoConsoleVariableRef CVarDebugResimVirtualHeadRestoreMs(
		TEXT("cadence.Debug.ResimVirtualHeadRestoreMs"),
		GCadenceDebugResimVirtualHeadRestoreMs,
		TEXT("Tests, with cadence.Debug.ResimVirtualStepMs: the part of cadence.Debug.ResimVirtualSliceOverheadMs that is the head restore, which a resim run in one frame does not pay (cadence.Resim.ResimSpread.OnlyWhenCheaper). Default 0."),
		ECVF_Cheat);

	int32 GCadenceDebugResimBurnUs = 0;
	FAutoConsoleVariableRef CVarDebugResimBurnUs(
		TEXT("cadence.Debug.ResimBurnUs"),
		GCadenceDebugResimBurnUs,
		TEXT("Perf runs: microseconds every resimulated step spins, a cost finer than cadence.Debug.ResimSleepMs. Default 0."),
		ECVF_Cheat);

	int32 GCadenceDebugBaseFrameFromDelta = 0;
	FAutoConsoleVariableRef CVarDebugBaseFrameFromDelta(
		TEXT("cadence.Debug.BaseFrameFromDelta"),
		GCadenceDebugBaseFrameFromDelta,
		TEXT("Tests: 1 = the frame's own time behind a slice's allowance is the frame delta as it is, with no resim time taken out of it, for a test fixture whose delta is simulated and holds no resim. Default 0."),
		ECVF_Cheat);

	int32 GStepWithPhysicsClock = 1;
	FAutoConsoleVariableRef CVarStepWithPhysicsClock(
		TEXT("cadence.VariableFrame.StepWithPhysicsClock"),
		GStepWithPhysicsClock,
		TEXT("Variable frame. 1 (default): a client's predicted handlers and every frame's replay record step by the time the physics clock advances,\n")
		TEXT("dilation included (network time dilation on a client, catch-up on a server), so the state keeps to the instant its stamp names. 0: the\n")
		TEXT("world delta, which dilation leaves alone, so a client's state drifts from its stamp while its clock is dilated."),
		ECVF_Default);

	int32 GSubStepDrainToStamp = 1;
	FAutoConsoleVariableRef CVarSubStepDrainToStamp(
		TEXT("cadence.VariableFrame.SubStepDrainToStamp"),
		GSubStepDrainToStamp,
		TEXT("Server, sub-step input. 1 (default): a frame raises the input stamped before the stamp its state will carry, so a client that fires\n")
		TEXT("input from a restored state's stamp on raises none the state already holds. 0: the frame raises input up to its end before that end\n")
		TEXT("is rounded down to a stamp, as before, so input in the stamp's last 1/256 step is in the state and is fired again on top of it."),
		ECVF_Default);

	int32 GCadenceDebugLogGTResim = 0;
	FAutoConsoleVariableRef CVarCadenceDebugLogGTResim(
		TEXT("cadence.Debug.LogGTResim"),
		GCadenceDebugLogGTResim,
		TEXT("When non-zero, logs each Cadence game-thread resim: the actor, the frame it was rewound to, and the\n")
		TEXT("replayed frame span."),
		ECVF_Default);

	int32 GCadenceDebugBudgetLog = 0;
	FAutoConsoleVariableRef CVarDebugBudgetLog(
		TEXT("cadence.Debug.BudgetLog"),
		GCadenceDebugBudgetLog,
		TEXT("Client: a CADENCEBUDGET line in the log per frame with this frame's resims (depth in frames, steps, folded frames and the groups), the allowance, the waits, the guard and the forced skips (cadence.Resim.ForceSkip, cooldownHeld), the slices of a ResimSpread (how many, their allowance and cost, the resume frame, what was held or picked up on the way), and the predicts circuit breaker (budget, spent, remaining, bucket).\n")
		TEXT("1 = frames with a resim event or a breaker change; 2 = every frame; 0 (default) = off."),
		ECVF_Default);

	int32 GCadenceDebugOnScreen = 0;
	FAutoConsoleVariableRef CVarCadenceDebugOnScreen(
		TEXT("cadence.Debug.OnScreen"),
		GCadenceDebugOnScreen,
		TEXT("When non-zero, draws one on-screen line per driven world: sim frame, server frame, sub-tick count,\n")
		TEXT("dilation, tick offset, resims/second, last resim depth, GT-replay frames, and the cumulative clamp\n")
		TEXT("count with the simulated time it discarded. One row per world, so a dedicated server plus two clients\n")
		TEXT("in one process each get their own."),
		ECVF_Default);

	float GCadenceInputSubscriptionIdGraceSeconds = 1.0f;
	FAutoConsoleVariableRef CVarCadenceInputSubscriptionIdGraceSeconds(
		TEXT("cadence.Input.SubscriptionIdGraceSeconds"),
		GCadenceInputSubscriptionIdGraceSeconds,
		TEXT("Server: seconds a new input subscription is named by object reference in the S->C fan-out before its\n")
		TEXT("replication ID is used, so an observer that has not received the subscription yet can still resolve it."),
		ECVF_Default);

	int32 GCadenceDebugFanOutHoldbackFrames = 0;
	FAutoConsoleVariableRef CVarCadenceDebugFanOutHoldbackFrames(
		TEXT("cadence.Debug.FanOutHoldbackFrames"),
		GCadenceDebugFanOutHoldbackFrames,
		TEXT("SERVER dev override: withhold the newest N frames from every S->C input fan-out window, which is what a\n")
		TEXT("N-frame fan-out delay looks like to a client (the input heartbeat is held back by the same N). Forces sim\n")
		TEXT("proxies onto the held-forward path on demand instead of only under real jitter; ReplicationWindow - 1 is the\n")
		TEXT("lost-release repro. Set it at or above cadence.Input.ReplicationWindow\n")
		TEXT("to starve proxies entirely. 0 = off. Pairs with cadence.Debug.DropInputPercent on the client side."),
		ECVF_Cheat);

	FAutoConsoleCommand GCadenceDumpStateCommand(
		TEXT("cadence.Debug.DumpState"),
		TEXT("Log the Cadence driver state for EVERY world in this process: engagement, sim/server frame, tick offset, "
			"last frame's accumulator, resim rate + totals, the clamp toll, and the per-connection SpawnedManagers "
			"registry. Every world, not just the local one, because the failures worth dumping are the ones where the "
			"server's view and a client's view disagree - and in single-process PIE both are right here."),
		FConsoleCommandDelegate::CreateLambda([]()
		{
			if (GEngine == nullptr)
			{
				return;
			}
			int32 NumDumped = 0;
			for (const FWorldContext& Context : GEngine->GetWorldContexts())
			{
				if (const UWorld* World = Context.World())
				{
					if (const UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>())
					{
						Cadence->DumpState();
						++NumDumped;
					}
				}
			}
			if (NumDumped == 0)
			{
				UE_LOGF(LogCadence, Display, "cadence.Debug.DumpState: no world has a Cadence subsystem (gameplay worlds only).");
			}
		}));

	static_assert(UCadencePlayerInput::DefaultMaxRecordedFrames >= UE::Cadence::HistoryFrames, "The recorder's default depth must cover Cadence's history depth");

	/** Lowest fixed step we will honor, to guard against divide-by-zero / absurd substep counts. */
	constexpr double CadenceMinFixedDeltaTime = 1.0 / 1000.0;

	/** CadenceWorldTag in CadenceLog.h: client-manager logs need per-world context in PIE. */


	/** Validate what Cadence cannot set for itself; the fixed step is not checked here because Cadence pushes cadence.FixedDeltaTime onto the solver rather than inheriting one. */
	bool ValidateCadencePhysicsConfig(const UWorld* World, double FixedDeltaTime, bool bVariableFrame, TArray<FString>& OutFailures)
	{
		const UPhysicsSettings* PhysicsSettings = UPhysicsSettings::Get();
		if (PhysicsSettings == nullptr)
		{
			OutFailures.Add(TEXT("UPhysicsSettings is unavailable"));
			return false;
		}

		/** The tick-offset handshake, and with it input stamping and state correction, runs only with physics prediction on. */
		if (!PhysicsSettings->PhysicsPrediction.bEnablePhysicsPrediction)
		{
			OutFailures.Add(TEXT("PhysicsPrediction.bEnablePhysicsPrediction must be on; without it no tick offset is assigned, so no input is frame-stamped and no state is corrected"));
		}

		/** Vetoes the fixed step no matter what the solver's dt is, and Cadence has nothing to override it with. */
		if (Chaos::ForceDisableAsyncPhysics != 0)
		{
			OutFailures.Add(TEXT("p.ForceDisableAsyncPhysics must be 0; it disables the fixed timestep the sub-tick loop and the resim both need"));
		}

		/** Cadence stamps frames in solver steps, which are server steps only at a ratio of 1. */
		const int32 FrameRatio = UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();
		if (FrameRatio != 1)
		{
			OutFailures.Add(FString::Printf(TEXT("The network physics frame ratio must be 1 (is %d); Cadence stamps state and input in solver steps, which no longer match the server's"), FrameRatio));
		}

		const double MaxPhysicsDt = PhysicsSettings->MaxPhysicsDeltaTime;
		if (bVariableFrame)
		{
			/** The physics frame is the variable frame's only cross-machine clock, so the solver must step its own fixed dt. */
			if (!PhysicsSettings->bTickPhysicsAsync)
			{
				OutFailures.Add(TEXT("bTickPhysicsAsync must be on: the variable frame stamps state and input with the async fixed physics step"));
			}
		}
		/** FChaosScene::SetUpForFrame clamps the delta it hands the solver to this, which would shorten every Cadence sub-tick. */
		else if (MaxPhysicsDt > 0.0 && (MaxPhysicsDt + 1.e-4) < FixedDeltaTime)
		{
			OutFailures.Add(FString::Printf(TEXT("MaxPhysicsDeltaTime (%.5f) must be >= cadence.FixedDeltaTime (%.5f)"), MaxPhysicsDt, FixedDeltaTime));
		}

		/** The engine stands the driver down under PIE fixed-FPS, so engaging would leave World->Tick stepping a solver Cadence has taken. */
		const FWorldContext* WorldContext = (GEngine != nullptr && World != nullptr) ? GEngine->GetWorldContextFromWorld(World) : nullptr;
		if (WorldContext != nullptr && WorldContext->PIEFixedTickSeconds > 0.f)
		{
			OutFailures.Add(FString::Printf(TEXT("PIE fixed-FPS (ServerFixedFPS/ClientFixedFPS, PIEFixedTickSeconds=%.4f) must be unset; it is a fixed-tick accumulator of its own and cannot be nested with Cadence's"), WorldContext->PIEFixedTickSeconds));
		}

		return OutFailures.Num() == 0;
	}

	Chaos::FPhysicsSolver* CadenceResolveSolver(const UWorld* World)
	{
		FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
		return PhysScene ? PhysScene->GetSolver() : nullptr;
	}

	/** What a resim run as a ResimSpread adds to its report: the slices it took, the engine frames from the first to the last, and the slices' wall seconds summed and at most. */
	struct FCadenceResimSpreadTotals
	{
		int32 Slices = 1;
		int32 Frames = 1;
		double SumSliceSeconds = 0.0;
		double MaxSliceSeconds = 0.0;
	};

	/** Scratch as this resim needs it: created when reports are on, freed when they are off. */
	FCadenceResimReportScratch* UpdateResimReportScratch(TUniquePtr<FCadenceResimReportScratch>& Scratch, bool bReport)
	{
		if (!bReport)
		{
			Scratch.Reset();
		}
		else if (!Scratch.IsValid())
		{
			Scratch = MakeUnique<FCadenceResimReportScratch>();
		}
		return Scratch.Get();
	}

	/** One cadence.Debug.Reports resim report for a client's game-thread replay, on its own or interleaved with a Cadence-driven physics resim; CpuSeconds runs from StartCycles, or is the slices' sum when ResimSpreadTotals is given; Scratch's HeadStatesBefore, read before the rewind, gives how far the replay moved each tracked object, the rest of Scratch is storage reused from one report to the next, and RewindErrorCm is the aligned error at the rewind slot when the drive measured it. */
	void ReportResim(const UWorld* World, uint64 RewindFrame, uint64 HeadFrame, int32 ResimulatedFrames, int32 NumTargets, uint64 StartCycles, UCadenceStateCacheSubsystem* StateCache, FCadenceResimReportScratch& Scratch, bool bSkipped, double RewindErrorCm = -1.0, const FCadenceResimSpreadTotals* ResimSpreadTotals = nullptr)
	{
		if (!UE::Cadence::Reports::IsEnabled())
		{
			return;
		}
		FCadenceResimReport Report;
		Report.World = World;
		Report.RewindFrame = RewindFrame;
		Report.HeadFrame = HeadFrame;
		Report.ResimulatedFrames = ResimulatedFrames;
		Report.NumTargets = NumTargets;
		Report.bSkipped = bSkipped;
		Report.RewindErrorCm = RewindErrorCm;
		Report.CpuSeconds = (ResimSpreadTotals != nullptr) ? ResimSpreadTotals->SumSliceSeconds : FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles);
		Report.Slices = (ResimSpreadTotals != nullptr) ? ResimSpreadTotals->Slices : 1;
		Report.ResimSpreadFrames = (ResimSpreadTotals != nullptr) ? ResimSpreadTotals->Frames : 1;
		Report.MaxSliceCpuSeconds = (ResimSpreadTotals != nullptr) ? ResimSpreadTotals->MaxSliceSeconds : Report.CpuSeconds;
		Report.HeadCorrections = MoveTemp(Scratch.HeadCorrections);
		Report.HeadCorrections.Reset();
		if (StateCache != nullptr)
		{
			StateCache->ReadTrackedStates(Scratch.HeadStatesAfter);
			Scratch.AfterIndexByObject.Reset();
			for (int32 AfterIndex = 0; AfterIndex < Scratch.HeadStatesAfter.Num(); ++AfterIndex)
			{
				Scratch.AfterIndexByObject.FindOrAdd(Scratch.HeadStatesAfter[AfterIndex].Object, AfterIndex);
			}
			for (const FCadenceTrackedState& Before : Scratch.HeadStatesBefore)
			{
				const int32* AfterIndex = Scratch.AfterIndexByObject.Find(Before.Object);
				if (AfterIndex == nullptr)
				{
					continue;
				}
				const FCadenceTrackedState& After = Scratch.HeadStatesAfter[*AfterIndex];
				FCadenceHeadCorrection& Correction = Report.HeadCorrections.AddDefaulted_GetRef();
				Correction.Object = Before.Object.Get();
				Correction.PosCm = FVector::Dist(Before.State.X, After.State.X);
				Correction.RotDeg = FMath::RadiansToDegrees(Before.State.R.AngularDistance(After.State.R));
				const FVector Heading = (Before.State.V.SizeSquared() > 1.0) ? Before.State.V.GetSafeNormal() : Before.State.R.GetForwardVector();
				Correction.AlongHeadingCm = FVector::DotProduct(After.State.X - Before.State.X, Heading);
				Report.MinAlongHeadingCm = FMath::Min(Report.MinAlongHeadingCm, Correction.AlongHeadingCm);
				if (Correction.PosCm > Report.MaxHeadCorrectionCm)
				{
					Report.MaxHeadCorrectionCm = Correction.PosCm;
					Report.MaxHeadCorrectionObject = Correction.Object;
				}
			}
		}
		UE::Cadence::Reports::BroadcastResim(Report);
		Scratch.HeadCorrections = MoveTemp(Report.HeadCorrections);
	}

	/** Fills FrameInfo's Results fields from World's solver, read after the frame's tick with the clock's CarrySeconds past its last dispatched step of StepSeconds; FrameInfo's PhysicsStepsDispatched is set. */
	void FillFrameInfoResultsState(FCadenceVDFrameInfo& FrameInfo, const UWorld* World, double CarrySeconds, double StepSeconds)
	{
		const Chaos::FPhysicsSolver* Solver = CadenceResolveSolver(World);
		if (Solver == nullptr)
		{
			return;
		}

		const bool bInterpolated = Solver->IsUsingAsyncResults() && Chaos::UseAsyncInterpolation != 0;
		FrameInfo.SetResultsState(
			static_cast<double>(Solver->GetPhysicsResultsTime_External()),
			CarrySeconds,
			StepSeconds,
			bInterpolated,
			Solver->GetAsyncInterpolationMultiplier());
	}

	/** Every rigid body whose pending game-thread writes, still in the forward producer, include a force or torque. */
	void ForEachRigidWithPendingForce(Chaos::FPhysicsSolver& Solver, TFunctionRef<void(Chaos::FPBDRigidParticle&)> Visit)
	{
		Chaos::FChaosMarshallingManager& Marshalling = Solver.GetMarshallingManager();
		UE_CHAOS_ASYNC_INITBODY_READSCOPELOCK(Marshalling.GetMarshallingManagerLock());

		Chaos::FPushPhysicsData* Producer = Marshalling.GetProducerData_External();
		if (Producer == nullptr)
		{
			return;
		}

		Producer->DirtyProxiesDataBuffer.ForEachProxy([&Visit](int32 /*DataIdx*/, Chaos::FDirtyProxy& Dirty)
		{
			if (Dirty.Proxy == nullptr || Dirty.Proxy->GetType() != EPhysicsProxyType::SingleParticleProxy)
			{
				return;
			}

			Chaos::FGeometryParticle* Particle = static_cast<Chaos::FSingleParticlePhysicsProxy*>(Dirty.Proxy)->GetParticle_LowLevel();
			Chaos::FPBDRigidParticle* Rigid = (Particle != nullptr && Particle->IsDirty(Chaos::EChaosPropertyFlags::Dynamics)) ? Particle->CastToRigidParticle() : nullptr;
			if (Rigid != nullptr)
			{
				Visit(*Rigid);
			}
		});
	}

	void ForEachBodyWithPendingForce(Chaos::FPhysicsSolver& Solver, TFunctionRef<void(const Chaos::FGeometryParticle&)> Visit)
	{
		ForEachRigidWithPendingForce(Solver, [&Visit](Chaos::FPBDRigidParticle& Rigid) { Visit(Rigid); });
	}
}

UE::Cadence::FCadenceHistoryBudget UE::Cadence::FCadenceHistoryBudget::Compute(double InStepSeconds, bool bVariableFrame)
{
	return Compute(InStepSeconds, bVariableFrame, static_cast<double>(GHistoryMaxResimDepthTime));
}

UE::Cadence::FCadenceHistoryBudget UE::Cadence::FCadenceHistoryBudget::Compute(double InStepSeconds, bool bVariableFrame, double InDepthSeconds)
{
	FCadenceHistoryBudget Budget;
	Budget.DepthSeconds = FMath::Max(0.1, InDepthSeconds);
	Budget.StepSeconds = (InStepSeconds > 0.0) ? InStepSeconds : (1.0 / 30.0);
	Budget.MaxFrameRate = bVariableFrame ? FMath::Clamp(GHistoryMaxFrameRate, 30, 1000) : FMath::Max(1, FMath::RoundToInt32(1.0 / Budget.StepSeconds));
	/** One record more than the depth needs: a ring reaches back its capacity less the live slot. */
	auto Records = [](double Seconds, double RecordSeconds)
	{
		return FMath::Clamp(FMath::CeilToInt32(Seconds / RecordSeconds) + 1, 8, HistoryFrames);
	};
	Budget.StepRecords = Records(Budget.DepthSeconds, Budget.StepSeconds);
	/** The fixed tick captures every step; the variable frame at most CaptureFractionsPerStep times per step, spaced by the depth over the slots, so the slots cover the depth at any frame rate. */
	Budget.CaptureFractionsPerStep = bVariableFrame ? FMath::Clamp(GVariableFrameCacheFractionsPerFixedStep, 1, 16) : 1;
	/** The captures a source keeps are capped on their own, below the ring ceiling: the variable frame spreads them to keep the depth, the fixed tick shortens its state history to the cap. */
	Budget.MaxStateCaptures = FMath::Clamp(GHistoryMaxStateCaptures, 8, HistoryFrames);
	Budget.StateSlots = FMath::Min(Budget.StepRecords * Budget.CaptureFractionsPerStep, Budget.MaxStateCaptures);
	Budget.CaptureSpacingSeconds = bVariableFrame ? Budget.DepthSeconds / static_cast<double>(Budget.StateSlots) : 0.0;
	Budget.FrameRecords = bVariableFrame ? Records(Budget.DepthSeconds, 1.0 / static_cast<double>(Budget.MaxFrameRate)) : Budget.StepRecords;
	Budget.RemoteInputRecords = FMath::Min(2 * Budget.StepRecords, HistoryFrames);
	Budget.MaxInputFrameLead = Budget.RemoteInputRecords / 2;
	return Budget;
}

void UCadenceSubsystem::ApplySolverStepMode(UWorld* World)
{
	if (SavedThreadingMode.IsSet())
	{
		return;
	}

	Chaos::FPhysicsSolver* Solver = CadenceResolveSolver(World);
	if (Solver == nullptr)
	{
		/** Not a warning: a world engages before its physics scene exists, and the first sub-tick declares again once there is a solver to declare to. */
		UE_CADENCE_LOG(Verbose, "Step mode: no solver for this world yet, deferring the synchronous fixed-step declaration");
		return;
	}

	SavedThreadingMode = Solver->GetThreadingMode();
	SavedStepMode = Solver->GetStepMode();
	SavedFixedDeltaTime = (double)Solver->GetFixedDeltaTime();
	const bool bWasUsingAsyncResults = Solver->IsUsingAsyncResults();

	Solver->SetThreadingMode_External(Chaos::EThreadingModeTemp::SingleThread);

	/** Cadence owns the rate (the server's on a client, cadence.FixedDeltaTime elsewhere) whatever the project settings asked for; FixedSync, so each whole step is stepped and synced in its sub-tick. */
	RequestedFixedDeltaTime = GetDesiredFixedDeltaTime();
	AppliedFixedDeltaTime = RequestedFixedDeltaTime;
	Solver->SetStepMode(Chaos::EPhysicsSolverStepMode::FixedSync, AppliedFixedDeltaTime);

	UE_CADENCE_LOG(Log, "Step mode: solver stepping is Cadence's - fixed dt %.8f (was %.8f, async results %d), single-threaded, synchronous.",
		AppliedFixedDeltaTime, SavedFixedDeltaTime, bWasUsingAsyncResults ? 1 : 0);

	WarnIfRewindHistoryExceedsRings(Solver);
}

void UCadenceSubsystem::WarnIfRewindHistoryExceedsRings(Chaos::FPhysicsSolver* Solver) const
{
	const Chaos::FRewindData* RewindData = Solver ? Solver->GetRewindData() : nullptr;
	if (RewindData == nullptr)
	{
		return;
	}

	/** The state captures count as frames only where every step is one; spaced captures cover the depth the frame records do. */
	const int32 StateFrames = (HistoryBudget.CaptureSpacingSeconds > 0.0) ? HistoryBudget.FrameRecords : HistoryBudget.StateSlots;
	const int32 RingFrames = FMath::Min3(HistoryBudget.FrameRecords, HistoryBudget.RemoteInputRecords, StateFrames);
	if (RewindData->Capacity() > RingFrames)
	{
		UE_CADENCE_LOG(Warning, "The solver keeps %d frames of rewind history but Cadence's state and input rings hold %d: a physics resim older than %d frames cannot rewind the game thread or re-fire input with it. Lower PhysicsPrediction.MaxSupportedLatencyPrediction or accept physics-only resims that deep.",
			RewindData->Capacity(), RingFrames, RingFrames);
	}

	const int32 ResimReachFrames = FMath::Min(RewindData->Capacity(), RingFrames);
	const int32 RecordedFrames = UCadencePlayerInput::GetMaxRecordedFrames();
	if (RecordedFrames < ResimReachFrames)
	{
		UE_CADENCE_LOG(Warning, "CadenceInput.MaxRecordedFrames is %d, shallower than the %d frames a resim can reach back: a deeper resim cannot replay local input. Raise it to at least %d.",
			RecordedFrames, ResimReachFrames, ResimReachFrames);
	}
}

void UCadenceSubsystem::RestoreSolverStepMode(UWorld* World)
{
	if (!SavedThreadingMode.IsSet())
	{
		return;
	}

	if (Chaos::FPhysicsSolver* Solver = CadenceResolveSolver(World))
	{
		Solver->SetThreadingMode_External(SavedThreadingMode.GetValue());

		Solver->SetStepMode(SavedStepMode, SavedFixedDeltaTime);
	}

	SavedThreadingMode.Reset();
	SavedStepMode = Chaos::EPhysicsSolverStepMode::VariableSync;
	SavedFixedDeltaTime = -1.0;
	AppliedFixedDeltaTime = 0.0;
	RequestedFixedDeltaTime = 0.0;
}

double UCadenceSubsystem::ReconcileSolverFixedDeltaTime(Chaos::FPhysicsSolver* Solver)
{
	const double DesiredFixedDeltaTime = GetDesiredFixedDeltaTime();
	const double SolverFixedDeltaTime = (double)Solver->GetFixedDeltaTime();

	/** Any other mode banks time or steps the raw delta, which a sub-tick that must step and sync once cannot survive. */
	if (Solver->GetStepMode() != Chaos::EPhysicsSolverStepMode::FixedSync)
	{
		const double KeptFixedDeltaTime = SolverFixedDeltaTime > 0.0 ? SolverFixedDeltaTime : AppliedFixedDeltaTime;
		UE_CADENCE_LOG(Warning, "Solver's step mode was switched by something other than Cadence; switching it back to synchronous fixed dt %.8f.",
			KeptFixedDeltaTime);

		Solver->SetStepMode(Chaos::EPhysicsSolverStepMode::FixedSync, KeptFixedDeltaTime);
	}

	/** The desired step moved (cadence.FixedDeltaTime, or the server's on a client), so Cadence is the one changing the rate. */
	if (DesiredFixedDeltaTime != RequestedFixedDeltaTime)
	{
		UE_CADENCE_LOG(Log, "Fixed step changed by %ls: %.8f -> %.8f (pushed to the solver).",
			(GetWorld() != nullptr && GetWorld()->GetNetMode() == NM_Client) ? TEXT("the server's config") : TEXT("cadence.FixedDeltaTime"),
			AppliedFixedDeltaTime, DesiredFixedDeltaTime);

		RequestedFixedDeltaTime = DesiredFixedDeltaTime;
		AppliedFixedDeltaTime = DesiredFixedDeltaTime;
		Solver->SetFixedDeltaTime(AppliedFixedDeltaTime);
		RelatchHistoryBudget(AppliedFixedDeltaTime);
	}
	else if (SolverFixedDeltaTime != AppliedFixedDeltaTime)
	{
		const bool bClientWorld = GetWorld() != nullptr && GetWorld()->GetNetMode() == NM_Client;
		if (SolverFixedDeltaTime >= CadenceMinFixedDeltaTime && !bClientWorld)
		{
			/** Something outside Cadence moved the solver's step; follow it rather than fight over it, so the 1 sub-tick : 1 step pairing holds at the new rate (a client never adopts: the server's step wins). */
			UE_CADENCE_LOG(Log, "Fixed step changed on the solver by something other than Cadence: %.8f -> %.8f (adopted).",
				AppliedFixedDeltaTime, SolverFixedDeltaTime);

			AppliedFixedDeltaTime = SolverFixedDeltaTime;
			RelatchHistoryBudget(AppliedFixedDeltaTime);
		}
		else
		{
			/** Not a step Cadence can drive (a negative dt is the solver's "no fixed step", or a client's step differing from the server's), so put ours back. */
			UE_CADENCE_LOG(Warning, "Solver's fixed step became %.8f, which Cadence cannot drive here; restoring %.8f.",
				SolverFixedDeltaTime, AppliedFixedDeltaTime);

			Solver->SetFixedDeltaTime(AppliedFixedDeltaTime);
		}
	}

	return AppliedFixedDeltaTime;
}

void UCadenceSubsystem::RelatchHistoryBudget(double StepSeconds)
{
	HistoryBudget = UE::Cadence::FCadenceHistoryBudget::Compute(StepSeconds, EngagedFrameModel == ECadenceFrameModel::VariableFrame, BudgetDepthSeconds());
	ObservedInputFrames.Reset();
	UE_CADENCE_LOG(Log, "Cadence history latched again for the %.1f Hz step: %d step records, %d remote input records, input lead %lld steps, %d state slots; the rings start over at the new size.",
		1.0 / HistoryBudget.StepSeconds, HistoryBudget.StepRecords, HistoryBudget.RemoteInputRecords, static_cast<long long>(HistoryBudget.MaxInputFrameLead), HistoryBudget.StateSlots);
	/** A rewind history Cadence sized holds the old step's frames at an explicit size the solver never re-derives: the next frame starts it over. */
	bRewindCaptureFresh = false;
	WarnIfStateCapturesCapped();
	HistoryBudgetChanged.Broadcast();
}

void UCadenceSubsystem::WarnIfStateCapturesCapped() const
{
	/** Spaced captures keep the depth however few they are; captures of every step cannot, so a fixed tick short of the depth says so. */
	if (HistoryBudget.CaptureSpacingSeconds > 0.0 || HistoryBudget.StateSlots >= HistoryBudget.StepRecords)
	{
		return;
	}
	UE_CADENCE_LOG(Warning, "cadence.History.MaxStateCaptures (%d) is below the %d steps cadence.History.MaxResimDepthTime asks for: the fixed tick captures every step, so its state history covers %.2f s of the %.2f s depth.",
		HistoryBudget.MaxStateCaptures, HistoryBudget.StepRecords, UE::Cadence::FCadenceHistoryBudget::SecondsCovered(HistoryBudget.StateSlots, HistoryBudget.StepSeconds), HistoryBudget.DepthSeconds);
}

double UCadenceSubsystem::BudgetDepthSeconds() const
{
	/** A client sizes from the depth the server announced, so the stamps the server accepts always fit its rings; the server and a standalone world from the cvar. */
	return (ServerHistoryDepthSeconds > 0.0) ? ServerHistoryDepthSeconds : static_cast<double>(GHistoryMaxResimDepthTime);
}

UCadenceSubsystem* UCadenceSubsystem::GetActiveFor(const UWorld* World)
{
	/** Hot path: one subsystem lookup, query only - validation and installation happen in TryEngage/Disengage. */
	UCadenceSubsystem* Subsystem = World ? World->GetSubsystem<UCadenceSubsystem>() : nullptr;
	return (Subsystem != nullptr && Subsystem->bRunning) ? Subsystem : nullptr;
}

bool UCadenceSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	/** Gameplay worlds only (Game and PIE), not editor/preview/inactive. */
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

uint64 UCadenceSubsystem::GetCadenceFrameNumber(const UWorld* World)
{
	if (World == nullptr)
	{
		return 0;
	}
	const UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>();
	return Cadence ? Cadence->GetCadenceFrameNumber() : 0;
}

uint64 UCadenceSubsystem::GetCadenceServerFrameNumber(const UWorld* World)
{
	/** Under the variable frame the cross-machine frame is the physics one, which a client can only name once stock netphys assigned its offset. */
	if (const UCadenceSubsystem* VariableCadence = GetActiveFor(World); VariableCadence != nullptr && VariableCadence->EngagedFrameModel == ECadenceFrameModel::VariableFrame)
	{
		double StepSeconds = 0.0;
		const uint64 Stamp = VariableCadence->ReadPhysicsStateFrame(StepSeconds, /*bRequireAssignedOffset*/ true);
		int64 Step = 0;
		double Fraction = 0.0;
		DecodeStamp(static_cast<int64>(Stamp), Step, Fraction);
		return (Step > 0) ? static_cast<uint64>(Step) : 0;
	}

	const uint64 LocalFrame = GetCadenceFrameNumber(World);

	/** No net-mode test: GetTickOffset handles it; unset offset means handshake incomplete, report 0 not LocalFrame+0. */
	const TOptional<int32> Offset = UE::Cadence::GetTickOffset(World);
	if (!Offset.IsSet())
	{
		return 0;
	}

	/** Offset is int32 and can be negative. */
	const int64 ServerFrame = static_cast<int64>(LocalFrame) + static_cast<int64>(Offset.GetValue());
	return (ServerFrame > 0) ? static_cast<uint64>(ServerFrame) : 0;
}

double UCadenceSubsystem::GetFixedStepSeconds() const
{
	return (bRunning && FrameFixedDeltaTime > 0.0) ? FrameFixedDeltaTime : GetDesiredFixedDeltaTime();
}

TOptional<double> UCadenceSubsystem::DecodeVariableFrameStampSeconds(uint64 Stamp, double StepSeconds, int32 FractionBits)
{
	if (Stamp == 0 || StepSeconds <= 0.0)
	{
		return TOptional<double>();
	}

	const int64 Scale = int64(1) << FractionBits;
	const int64 Step = static_cast<int64>(Stamp) >> FractionBits;
	const double Fraction = static_cast<double>(static_cast<int64>(Stamp) & (Scale - 1)) / static_cast<double>(Scale);
	if (Step <= 0)
	{
		return TOptional<double>();
	}
	return (static_cast<double>(Step) + Fraction) * StepSeconds;
}

TOptional<double> UCadenceSubsystem::GetServerSimulationTimeSeconds(const UWorld* World)
{
	const UCadenceSubsystem* Cadence = GetActiveFor(World);
	if (Cadence == nullptr)
	{
		return TOptional<double>();
	}

	if (Cadence->EngagedFrameModel == ECadenceFrameModel::VariableFrame)
	{
		double StepSeconds = 0.0;
		const uint64 Stamp = Cadence->ReadPhysicsStateFrame(StepSeconds, /*bRequireAssignedOffset*/ true);
		return DecodeVariableFrameStampSeconds(Stamp, StepSeconds, GetStampFractionBits());
	}

	const TOptional<int32> Offset = UE::Cadence::GetTickOffset(World);
	if (!Offset.IsSet())
	{
		return TOptional<double>();
	}

	const double StepSeconds = Cadence->GetFixedStepSeconds();
	const int64 ServerFrame = static_cast<int64>(Cadence->GetCadenceFrameNumber()) + static_cast<int64>(Offset.GetValue());
	if (StepSeconds <= 0.0 || ServerFrame < 0)
	{
		return TOptional<double>();
	}
	return static_cast<double>(ServerFrame) * StepSeconds;
}

TOptional<double> UCadenceSubsystem::DecodeServerFrameTimeSeconds(const UWorld* World, uint64 ServerFrame)
{
	if (World == nullptr || ServerFrame == 0)
	{
		return TOptional<double>();
	}

	const UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>();
	if (Cadence == nullptr || !IsServerRunning(World))
	{
		return TOptional<double>();
	}

	const bool bVariableFrame = Cadence->bRunning
		? (Cadence->EngagedFrameModel == ECadenceFrameModel::VariableFrame)
		: (Cadence->bServerConfigReceived ? (Cadence->ServerFixedDeltaTime == VariableFrameAnnouncedStep) : (GCadenceFrameModel != 0));
	if (bVariableFrame)
	{
		double StepSeconds = GetPhysicsStepSeconds(World);
		if (StepSeconds <= 0.0)
		{
			if (const UPhysicsSettings* PhysicsSettings = UPhysicsSettings::Get())
			{
				StepSeconds = static_cast<double>(PhysicsSettings->AsyncFixedTimeStepSize);
			}
		}
		/** The server's stamps decode with the precision its config names: a client that is not running reads its own cvar elsewhere, which need not match. */
		const bool bServerNamesBits = Cadence->bServerConfigReceived && Cadence->ServerStampFractionBits != INDEX_NONE;
		return DecodeVariableFrameStampSeconds(ServerFrame, StepSeconds, bServerNamesBits ? FMath::Clamp(Cadence->ServerStampFractionBits, 6, 12) : GetStampFractionBits());
	}

	const double StepSeconds = Cadence->GetFixedStepSeconds();
	if (StepSeconds <= 0.0)
	{
		return TOptional<double>();
	}
	// Fixed sub-tick payloads stamp GetSimulationFrame() + 1; the state was written inside GetSimulationFrame().
	return static_cast<double>(ServerFrame - 1) * StepSeconds;
}

void UCadenceSubsystem::SetCurrentDilation(float InDilation)
{
	CurrentDilation = FMath::Clamp(InDilation, MinDilation, MaxDilation);
}

bool UCadenceSubsystem::IsVariableFrame(const UWorld* World)
{
	const UCadenceSubsystem* Cadence = GetActiveFor(World);
	return Cadence != nullptr && Cadence->EngagedFrameModel == ECadenceFrameModel::VariableFrame;
}

bool UCadenceSubsystem::IsVariableFrameResimAlways()
{
	return GCadenceVariableFrameResimAlways != 0;
}

bool UCadenceSubsystem::IsVariableFrameResimAlways(const UWorld* World)
{
	/** The slow-client relaxation scales the skip tolerances (cadence.Perf.SlowSkipScale) and keeps the aligned per-state check: a raw compare up to a frame apart would make a scaled tolerance meaningless. */
	return GetActiveFor(World) != nullptr && GCadenceVariableFrameResimAlways != 0;
}

bool UCadenceSubsystem::ReadPhysicsClock(const UWorld* World, int32& OutDispatchedSteps, double& OutCarrySeconds, double& OutStepSeconds) const
{
	Chaos::FPhysicsSolver* Solver = CadenceResolveSolver(World);
	if (Solver == nullptr)
	{
		return false;
	}

	/** The internal step is the one the next dispatch produces, so it counts the steps dispatched so far; the carry is the game-thread time past the last of them, the solver's own accumulator: a step it charged and dropped wraps it once, a discontinuity of one step that any floor would turn into a lasting lead over the solver. */
	OutDispatchedSteps = Solver->GetMarshallingManager().GetInternalStep_External();
	OutCarrySeconds = static_cast<double>(Solver->GetAccumulatedTime());
	OutStepSeconds = static_cast<double>(Solver->GetAsyncDeltaTime());
	return OutStepSeconds > 0.0;
}

TOptional<int32> UCadenceSubsystem::GetNetworkPhysicsOffset(const UWorld* World)
{
	if (World == nullptr)
	{
		return TOptional<int32>();
	}

	if (World->GetNetMode() != NM_Client)
	{
		return TOptional<int32>(0);
	}

	/** Assigned is the controller's word; the value is the scene's, which is what stamps this client's input. */
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		const APlayerController* PC = It->Get();
		if (PC != nullptr && PC->IsLocalController())
		{
			return PC->GetNetworkPhysicsTickOffsetAssigned()
				? TOptional<int32>(UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_External(World))
				: TOptional<int32>();
		}
	}

	return TOptional<int32>();
}

uint64 UCadenceSubsystem::GetPhysicsStateFrame() const
{
	double StepSeconds = 0.0;
	return ReadPhysicsStateFrame(StepSeconds, /*bRequireAssignedOffset*/ false);
}

uint64 UCadenceSubsystem::ReadPhysicsStateFrame(double& OutStepSeconds, bool bRequireAssignedOffset) const
{
	const UWorld* World = GetWorld();
	int32 DispatchedSteps = 0;
	double CarrySeconds = 0.0;
	if (!ReadPhysicsClock(World, DispatchedSteps, CarrySeconds, OutStepSeconds))
	{
		return 0;
	}

	/** The state sits at the game-thread instant: the last dispatched step plus the carry into the next, which the stamp keeps as a fraction. */
	const TOptional<int32> Offset = GetNetworkPhysicsOffset(World);
	if (bRequireAssignedOffset && !Offset.IsSet())
	{
		return 0;
	}
	const int64 Step = static_cast<int64>(DispatchedSteps) + Offset.Get(0);
	if (Step <= 0)
	{
		return 0;
	}
	return static_cast<uint64>(EncodeStamp(Step, CarrySeconds / OutStepSeconds));
}

/** The delta the scene advances by inside the tick: the frame delta as UWorld::Tick dilates and clamps it, under the scene's network time scale; the physics settings' own clamp sits far above a frame under physics prediction. */
static double CadenceFrameDeltaForPhysics(const UWorld* World, float OuterDt)
{
	AWorldSettings* Settings = World->GetWorldSettings();
	double Delta = (Settings != nullptr) ? Settings->FixupDeltaSeconds(OuterDt * Settings->GetEffectiveTimeDilation(), OuterDt) : static_cast<double>(OuterDt);
	if (const FPhysScene* PhysScene = World->GetPhysicsScene())
	{
		Delta *= PhysScene->GetNetworkDeltaTimeScale();
	}
	return Delta;
}

int64 UCadenceSubsystem::PredictForwardFrameEndStamp(int32 DispatchedSteps, double CarrySeconds, double StepSeconds, double FrameDelta, int32 StepCap) const
{
	if (DispatchedSteps <= 0 || StepSeconds <= 0.0)
	{
		return INDEX_NONE;
	}

	/** Under a dispatch cap the end is where the handlers' capped delta puts it: the steps past the cap never run, and a frame whose steps were all dropped ends where it started, not at the accumulator's wrapped fraction. */
	const double EndPosition = UE::Cadence::Pacing::CappedEndPosition(CarrySeconds, FrameDelta, StepSeconds, StepCap);
	const double EndWhole = FMath::FloorToDouble(EndPosition);
	return EncodeStamp(static_cast<int64>(DispatchedSteps) + static_cast<int64>(EndWhole), EndPosition - EndWhole);
}

float UCadenceSubsystem::GetForwardFrameDeltaSeconds() const
{
	/** Read when asked, inside the tick: a dilation acknowledged in this frame's net dispatch has reached the scene by then, where a value taken before the tick missed it. */
	if (ForwardFrameOuterDt <= 0.0f || GStepWithPhysicsClock == 0)
	{
		return 0.0f;
	}
	/** Under the dispatch cap the handlers integrate what the physics clock advances, so their state stays with the frame-end stamp; 0 when the cap let no step run. */
	return static_cast<float>(UE::Cadence::Pacing::ForwardDeltaUnderCap(CadenceFrameDeltaForPhysics(GetWorld(), ForwardFrameOuterDt), ForwardFrameStartCarry, ForwardFrameStepSeconds, ForwardFrameStepCap));
}

bool UCadenceSubsystem::HasForwardFrameDelta() const
{
	return ForwardFrameOuterDt > 0.0f && GStepWithPhysicsClock != 0;
}

int32 UCadenceSubsystem::GetStampFractionBits()
{
	return GCadenceRunningWorlds > 0 ? GCadenceStampFractionBits : FMath::Clamp(GStampFractionBits, 6, 12);
}

int64 UCadenceSubsystem::EncodeStamp(int64 Step, double Fraction)
{
	const int32 Bits = GetStampFractionBits();
	const int64 Scale = int64(1) << Bits;
	const int64 Frac = FMath::Clamp(static_cast<int64>(FMath::FloorToInt64(Fraction * static_cast<double>(Scale))), int64(0), Scale - 1);
	return (Step << Bits) | Frac;
}

void UCadenceSubsystem::DecodeStamp(int64 Encoded, int64& OutStep, double& OutFraction)
{
	const int32 Bits = GetStampFractionBits();
	const int64 Scale = int64(1) << Bits;
	OutStep = Encoded >> Bits;
	OutFraction = static_cast<double>(Encoded & (Scale - 1)) / static_cast<double>(Scale);
}

double UCadenceSubsystem::GetPhysicsStepSeconds(const UWorld* World)
{
	const Chaos::FPhysicsSolver* Solver = CadenceResolveSolver(World);
	return (Solver != nullptr && Solver->IsUsingFixedDt()) ? static_cast<double>(Solver->GetAsyncDeltaTime()) : 0.0;
}

bool UCadenceSubsystem::MapLocalFrameToServerInputFrame(uint64 LocalFrame, uint64& OutServerFrame) const
{
	const UWorld* World = GetWorld();
	if (EngagedFrameModel != ECadenceFrameModel::VariableFrame || World == nullptr || World->GetNetMode() != NM_Client)
	{
		return false;
	}

	/** A slot's recorded stamp first, since a replay renumbers the frame counter; the live frame has no slot yet and uses this frame's clock. */
	int64 Stamp = INDEX_NONE;
	const UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(World);
	const FCadenceFrameMeta* Meta = Cache ? Cache->FindFrameMeta(LocalFrame) : nullptr;
	if (Meta != nullptr && Meta->ServerStamp != INDEX_NONE)
	{
		Stamp = Meta->ServerStamp;
	}
	else if (LocalFrame == CadenceFrameNumber)
	{
		Stamp = CurrentFrameServerStamp;
	}
	if (Stamp <= 0)
	{
		return false;
	}
	OutServerFrame = static_cast<uint64>(Stamp);
	return true;
}

bool UCadenceSubsystem::MapLocalFrameToStepFraction(uint64 LocalFrame, float& OutFraction) const
{
	const UWorld* World = GetWorld();
	if (EngagedFrameModel != ECadenceFrameModel::VariableFrame || World == nullptr || World->GetNetMode() != NM_Client)
	{
		return false;
	}

	/** As MapLocalFrameToServerInputFrame: the slot's recorded carry first, the live frame's own clock otherwise. */
	const UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(World);
	const FCadenceFrameMeta* Meta = Cache ? Cache->FindFrameMeta(LocalFrame) : nullptr;
	double Carry = 0.0;
	if (Meta != nullptr && Meta->ServerStamp != INDEX_NONE)
	{
		Carry = Meta->CarrySeconds;
	}
	else if (LocalFrame == CadenceFrameNumber)
	{
		Carry = CurrentFrameCarrySeconds;
	}
	else
	{
		return false;
	}
	const double StepSeconds = CurrentFrameStepSeconds > 0.0 ? CurrentFrameStepSeconds : GetPhysicsStepSeconds(World);
	if (StepSeconds <= 0.0)
	{
		return false;
	}
	OutFraction = static_cast<float>(FMath::Clamp(Carry / StepSeconds, 0.0, 1.0));
	return true;
}

bool UCadenceSubsystem::MapServerInputFrameToLocal(uint64 ServerFrame, uint64& OutLocalFrame) const
{
	const UWorld* World = GetWorld();
	if (EngagedFrameModel != ECadenceFrameModel::VariableFrame || World == nullptr || World->GetNetMode() != NM_Client)
	{
		return false;
	}

	/** The earliest slot stamped at or past the step: the frame whose input the step carried. */
	const UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(World);
	return Cache != nullptr && Cache->MapServerFrameToLocal(EncodeStamp(static_cast<int64>(ServerFrame), 0.0), OutLocalFrame);
}

int32 UCadenceSubsystem::GetReplicatedStateFrame(const UObject* Replicated) const
{
	if (EngagedFrameModel == ECadenceFrameModel::VariableFrame)
	{
		/** Inside the forward tick a write lands on the state the frame ends on: the clock read at the frame start plus what the scene advances by, read now so a time scale set earlier in this tick counts. */
		if (ForwardFrameStartSteps > 0)
		{
			const int64 EndStamp = PredictForwardFrameEndStamp(ForwardFrameStartSteps, ForwardFrameStartCarry, ForwardFrameStepSeconds, CadenceFrameDeltaForPhysics(GetWorld(), ForwardFrameOuterDt), ForwardFrameStepCap);
			if (EndStamp != INDEX_NONE)
			{
				return static_cast<int32>(EndStamp);
			}
		}
		return static_cast<int32>(GetPhysicsStateFrame());
	}

	/** A write in frame N, or a gather after it, is the state frame N+1 starts from: the frame the client's cache and FRewindData number it with. */
	return static_cast<int32>(CadenceFrameNumber + 1);
}

uint64 UCadenceSubsystem::ResolveRecorderFrameKey(const UWorld* World)
{
	if (const UCadenceSubsystem* Cadence = GetActiveFor(World))
	{
		return Cadence->CadenceFrameNumber;
	}
	return UE::WorldTickDriver::GetSimulationFrame(World);
}

uint64 UCadenceSubsystem::GetLocalInputFrameKey(const UWorld* World)
{
	return ResolveRecorderFrameKey(World);
}

void UCadenceSubsystem::ExecutePredictedStep(UWorld* World, float DeltaTime, const FCadenceActiveResim* Resim)
{
	{
		/** ON_SCOPE_EXIT for bInTick (bitfield, no ref binding); an early return must not leave the world marked mid-tick. */
		const uint8 PreviousInTick = World->bInTick;
		World->bInTick = 1;
		ON_SCOPE_EXIT{ World->bInTick = PreviousInTick; };

		/** TickGroup affects kinematic deferral; TG_PrePhysics keeps the step's updates immediate. */
		TGuardValue<TEnumAsByte<ETickingGroup>> TickGroupGuard(World->TickGroup, TG_PrePhysics);
		/** The instant a part that ends before its step does ends at, for a source that poses itself from recorded poses. */
		TGuardValue<double> PartEndInstantGuard(ResimulatedPartEndInstant, (Resim != nullptr && Resim->PartEndAlpha < 1.0) ? Resim->PartEndInstant : -1.0);

		/** A replayed frame's input re-fires first, where the forward frame's input preceded everything; a later part of a step run in parts raises the levels alone. */
		if (Resim != nullptr)
		{
			const ECadenceSpanInputPhase FirstPhase = Resim->bEndEventsAfterStep ? ECadenceSpanInputPhase::BeforeStep : ECadenceSpanInputPhase::All;
			const ECadenceSpanInputPhase LaterPhase = Resim->bEndEventsAfterStep ? ECadenceSpanInputPhase::LevelsOnlyBeforeEnd : ECadenceSpanInputPhase::LevelsOnly;
			TGuardValue<ECadenceSpanInputPhase> PhaseGuard(ResimInputPhase, (Resim->FramePart > 0) ? LaterPhase : FirstPhase);
			RefireResimInput(*Resim);
		}

		PredictedStep.Broadcast(DeltaTime);

		/** A step that folded over the local player's edges: the release its span ends on is raised now, after the step integrated the level held before it and its grouped component moves landed, as the next frame's input would find them; after its last part when it is split. */
		if (Resim != nullptr && Resim->bEndEventsAfterStep && !Resim->bHasLaterPart)
		{
			World->ProcessPendingGroupMoves();
			TGuardValue<ECadenceSpanInputPhase> PhaseGuard(ResimInputPhase, ECadenceSpanInputPhase::AfterStep);
			RefireResimInput(*Resim);
		}
	}

	/** Grouped component moves land in this step, not a later one. */
	World->ProcessPendingGroupMoves();
}

void UCadenceSubsystem::RefireRecordedInput(UWorld* World, uint64 FirstFrame, uint64 LastFrame, const TSet<const UObject*>& ResimObjects, TConstArrayView<double> FrameWeights) const
{
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		APlayerController* PC = It->Get();
		if (PC == nullptr || !PC->IsLocalController())
		{
			continue;
		}
		UCadencePlayerInput* Recorder = Cast<UCadencePlayerInput>(PC->PlayerInput);
		if (Recorder == nullptr)
		{
			/** Without UCadencePlayerInput a recorder outside Cadence may hold the frames, such as the Verse input CadenceSceneGraph records. */
			if (UCadenceInputSubsystem* InputBuffer = World->GetSubsystem<UCadenceInputSubsystem>(); InputBuffer != nullptr && InputBuffer->OnResimLocalInput.IsBound())
			{
				const APawn* Pawn = PC->GetPawn();
				const bool bPawnResimulated = Pawn != nullptr && ResimObjects.Contains(Pawn);
				InputBuffer->OnResimLocalInput.Broadcast(*PC, FirstFrame, LastFrame, bPawnResimulated ? ECadenceResimInput::LocalFullRecord : ECadenceResimInput::LocalControllerRecord);
			}
			continue;
		}

		const APlayerState* PS = PC->PlayerState;
		auto Filter = [PC, PS, &ResimObjects](const FCadenceInputEventRecord& Record)
		{
			/** The controller's and player state's own bindings and those of a replayed object; UI and other stack components never re-fire. */
			const UInputComponent* Component = Record.InputComponent.Get();
			const AActor* Owner = Component ? Component->GetOwner() : nullptr;
			return Owner != nullptr && (Owner == PC || Owner == PS || ResimObjects.Contains(Owner));
		};
		if (LastFrame > FirstFrame || CadenceIsLevelsPhase(ResimInputPhase))
		{
			/** A coalesced step: each binding fires once over the folded frames, a level as the frames' dt-weighted mean, as the server resolves a frame over its span; a later part of a step run in parts resolves the levels alone, of one frame too. */
			Recorder->ResimulateFrames(FirstFrame, LastFrame, FrameWeights, Filter, [](const UInputAction* Action) { return UCadenceInputSubsystem::IsCumulativeInputAction(Action); }, ResimInputPhase);
		}
		else if (ResimInputPhase != ECadenceSpanInputPhase::AfterStep)
		{
			Recorder->ResimulateFrame(FirstFrame, Filter);
		}
	}
}

double UCadenceSubsystem::MaxAlignmentGapSeconds(const FCadenceFrameMeta& SlotMeta, const FCadenceFrameMeta* MetaBefore, double StepSeconds) const
{
	/** The server's instant lies in the frame before the slot, which can be as long as the world clamp lets a frame run (a hitch), plus two steps for stamps that disagree. */
	return 2.0 * StepSeconds + FMath::Max3(SlotMeta.FrameDt, (MetaBefore != nullptr) ? MetaBefore->FrameDt : 0.0, LastVariableFrameDt);
}

void UCadenceSubsystem::RunAlignmentStep(UWorld* World, UCadenceStateCacheSubsystem& StateCache, uint64 RewindFrame, TConstArrayView<UObject*> MovedObjects)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Cadence_ResimAlignmentStep);
	UE::Cadence::FCadencePerfScope AlignmentStepScope(&PerfCounters, UE::Cadence::EPerfPhase::AlignmentStep);
	const FCadenceFrameMeta* Meta = StateCache.FindFrameMeta(RewindFrame);
	if (Meta == nullptr || Meta->AuthoritativeStamp == INDEX_NONE)
	{
		return;
	}

	int32 DispatchedSteps = 0;
	double CarrySeconds = 0.0;
	double StepSeconds = 0.0;
	if (!ReadPhysicsClock(World, DispatchedSteps, CarrySeconds, StepSeconds))
	{
		return;
	}

	/** The live slot (head + 1) has no record yet: its clock is the current one. */
	int64 SlotStamp = Meta->ServerStamp;
	double SlotCarrySeconds = Meta->CarrySeconds;
	if (SlotStamp == INDEX_NONE)
	{
		const TOptional<int32> Offset = GetNetworkPhysicsOffset(World);
		if (!Offset.IsSet())
		{
			return;
		}
		SlotStamp = static_cast<int64>(DispatchedSteps) + Offset.GetValue();
		SlotCarrySeconds = CarrySeconds;
	}

	/** Each source aligns from the instant of the server state it holds: two server frames can land in one slot, the transform a frame ahead of the predicts payload. */
	TArray<UObject*> SlotObjects;
	TArray<int64> SourceStamps;
	TArray<bool> AlignsNothing;
	StateCache.GetAuthoritativeObjectsAtFrame(RewindFrame, SlotObjects, &SourceStamps, &AlignsNothing);
	/** Only what the rewind moved can be aligned: a source left where it was holds its live state, not the slot; an timeout-corrected state was written at the slot's instant, so a slot whose only server state is timed out has nothing to align (an timeout-corrected opaque state beside a real summary leaves that summary to align). The groups below do not depend on the order. */
	TSet<const UObject*, DefaultKeyFuncs<const UObject*>, TInlineSetAllocator<64>> Moved;
	Moved.Append(MovedObjects);
	for (int32 Index = SlotObjects.Num() - 1; Index >= 0; --Index)
	{
		if (!Moved.Contains(SlotObjects[Index]) || AlignsNothing[Index])
		{
			SlotObjects.RemoveAtSwap(Index, EAllowShrinking::No);
			SourceStamps.RemoveAtSwap(Index, EAllowShrinking::No);
		}
	}
	if (SlotObjects.IsEmpty())
	{
		return;
	}
	ON_SCOPE_EXIT{ AlignmentStepObjects.Reset(); };

	/** Only the server's part of a slot needs the gap: the client-predicted part already sits at the slot's instant. */
	StateCache.SavePredictedOpaqueForAlignment(RewindFrame, MovedObjects);
	ON_SCOPE_EXIT{ StateCache.RestorePredictedOpaqueAfterAlignment(); };

	/** The tail of the frame before the slot: that is where the server's instant lies. */
	TGuardValue<uint64> FrameGuard(CadenceFrameNumber, (RewindFrame > 0) ? RewindFrame - 1 : 0);
	TGuardValue<bool> ResimulatingGuard(bResimulatingFrame, true);
	TGuardValue<bool> AlignmentGuard(bAlignmentStepActive, true);
	/** The slot's stamp is where the step ends; the driver reports it as the simulation frame while the step runs. */
	TGuardValue<int64> ResimulatedStampGuard(ResimulatedFrameStamp, (StepSeconds > 0.0) ? EncodeStamp(SlotStamp, SlotCarrySeconds / StepSeconds) : static_cast<int64>(INDEX_NONE));

	const double HeadTimeSeconds = World->TimeSeconds;
	const double HeadUnpausedTimeSeconds = World->UnpausedTimeSeconds;
	const double HeadRealTimeSeconds = World->RealTimeSeconds;
	const float HeadDeltaTimeSeconds = World->DeltaTimeSeconds;
	ON_SCOPE_EXIT
	{
		World->TimeSeconds = HeadTimeSeconds;
		World->UnpausedTimeSeconds = HeadUnpausedTimeSeconds;
		World->RealTimeSeconds = HeadRealTimeSeconds;
		World->DeltaTimeSeconds = HeadDeltaTimeSeconds;
	};
	if (Meta->FrameDt > 0.0 || Meta->TimeSeconds > 0.0)
	{
		World->TimeSeconds = Meta->TimeSeconds - Meta->FrameDt;
		World->UnpausedTimeSeconds = Meta->UnpausedTimeSeconds - Meta->FrameDt;
		World->RealTimeSeconds = Meta->RealTimeSeconds - Meta->FrameDt;
	}

	/** Bounded by what one slot can span: more means the stamps disagree, and no step is better than a wrong one. */
	const FCadenceFrameMeta* MetaBefore = (RewindFrame > 0) ? StateCache.FindFrameMeta(RewindFrame - 1) : nullptr;
	const double MaxAlignmentDt = MaxAlignmentGapSeconds(*Meta, MetaBefore, StepSeconds);

	/**
	 * The alignment step's clock on its CVD frame info, when the frame open on the track is this alignment step's (not a replay's, which can run
	 * the alignment step inside its own frame): it starts at the slot's server instant and steps to the slot's. Each distinct source stamp
	 * below steps on its own; the info carries the slot's stamp and, as its handler delta, the last step's dt.
	 */
	FCadenceVDFrameInfo* TrackFrameInfo = UE::Cadence::VD::GetOpenFrameInfo(*World);
	if (TrackFrameInfo != nullptr && TrackFrameInfo->ResimKind != FCadenceVDFrameInfo::ResimKindAlignmentStep)
	{
		TrackFrameInfo = nullptr;
	}
	if (TrackFrameInfo != nullptr)
	{
		int64 SlotServerStep = 0;
		double SlotServerFraction = 0.0;
		DecodeStamp(Meta->AuthoritativeStamp, SlotServerStep, SlotServerFraction);
		TrackFrameInfo->CarrySeconds = SlotServerFraction * StepSeconds;
		TrackFrameInfo->StepSeconds = StepSeconds;
		TrackFrameInfo->FrameDt = HeadDeltaTimeSeconds;
		TrackFrameInfo->TimeSeconds = World->TimeSeconds;
		if (SlotStamp > 0)
		{
			TrackFrameInfo->RewindSlotStamp = EncodeStamp(SlotStamp, SlotCarrySeconds / StepSeconds);
		}
	}
	/** The stamp groups that step, with each one's gap to the slot: a group whose gap is nothing or more than a slot can span does not step, and its objects stay in the slot held at their own state, so a handler running for their entity's transform cannot integrate them by its gap. */
	TArray<TPair<int64, double>, TInlineAllocator<4>> SteppingGroups;
	TArray<int64, TInlineAllocator<4>> SkippedStamps;
	for (int32 Index = 0; Index < SlotObjects.Num(); ++Index)
	{
		/** A slot entry noted without its own stamp takes the frame's. */
		const int64 Stamp = (SourceStamps[Index] != INDEX_NONE) ? SourceStamps[Index] : Meta->AuthoritativeStamp;
		if (SkippedStamps.Contains(Stamp) || SteppingGroups.ContainsByPredicate([Stamp](const TPair<int64, double>& Group) { return Group.Key == Stamp; }))
		{
			continue;
		}
		/** The server's instant: its step and the fraction of the next step its game thread had run. */
		int64 ServerStep = 0;
		double ServerFraction = 0.0;
		DecodeStamp(Stamp, ServerStep, ServerFraction);
		const double AlignmentDt = static_cast<double>(SlotStamp - ServerStep) * StepSeconds + SlotCarrySeconds - ServerFraction * StepSeconds;
		if (AlignmentDt <= UE_DOUBLE_SMALL_NUMBER || AlignmentDt > MaxAlignmentDt)
		{
			UE_CLOGF(AlignmentDt > MaxAlignmentDt, LogCadence, Verbose, "Alignment step skipped at lf=%llu: %.4f s exceeds %.4f s (slot stamp %lld, server %lld)",
				(unsigned long long)RewindFrame, AlignmentDt, MaxAlignmentDt, (long long)SlotStamp, (long long)ServerStep);
			SkippedStamps.Add(Stamp);
			continue;
		}
		SteppingGroups.Emplace(Stamp, AlignmentDt);
	}
	/** Oldest first: the widest gap steps first. */
	SteppingGroups.Sort([](const TPair<int64, double>& A, const TPair<int64, double>& B) { return A.Value > B.Value; });

	/** Each group steps from its own instant to the slot's, the older ones in segments: a group steps up to the next group's instant with the states of the later groups, and of the groups that do not step, held, joins it, and the last segment takes every stepping object to the slot. A handler runs in each segment that holds its object or its entity's transform, so one integrating both gives each its own gap. */
	TArray<FCadenceLiveState> Held;
	TArray<UObject*, TInlineAllocator<8>> Later;
	for (int32 GroupIndex = 0; GroupIndex < SteppingGroups.Num(); ++GroupIndex)
	{
		const int64 Stamp = SteppingGroups[GroupIndex].Key;
		{
			LLM_SCOPE_BYTAG(Cadence_Simulation);
			for (int32 Other = 0; Other < SlotObjects.Num(); ++Other)
			{
				const int64 OtherStamp = (SourceStamps[Other] != INDEX_NONE) ? SourceStamps[Other] : Meta->AuthoritativeStamp;
				if (OtherStamp == Stamp)
				{
					AlignmentStepObjects.Add(SlotObjects[Other]);
				}
			}
		}
		const bool bLast = GroupIndex == SteppingGroups.Num() - 1;
		const double SegmentDt = bLast ? SteppingGroups[GroupIndex].Value : SteppingGroups[GroupIndex].Value - SteppingGroups[GroupIndex + 1].Value;
		if (SegmentDt <= UE_DOUBLE_SMALL_NUMBER)
		{
			continue;
		}
		/** The objects the segment is not for, the later groups' and those of the groups that do not step: read before it and put back after it. */
		Held.Reset();
		Later.Reset();
		for (UObject* Object : SlotObjects)
		{
			if (!AlignmentStepObjects.Contains(Object))
			{
				Later.Add(Object);
			}
		}
		if (!Later.IsEmpty())
		{
			StateCache.SaveLiveStates(Later, Held);
		}
		World->DeltaTimeSeconds = static_cast<float>(SegmentDt);
		if (TrackFrameInfo != nullptr)
		{
			TrackFrameInfo->HandlerDeltaSeconds = static_cast<float>(SegmentDt);
		}
		ExecutePredictedStep(World, static_cast<float>(SegmentDt), nullptr);
		if (!Held.IsEmpty())
		{
			StateCache.RestoreLiveStates(Held);
		}

		if (GCadenceDebugLogGTResim != 0)
		{
			int64 ServerStep = 0;
			double ServerFraction = 0.0;
			DecodeStamp(Stamp, ServerStep, ServerFraction);
			UE_CADENCE_LOG(Log, "Alignment step at lf=%llu: segment %.4f s of %.4f s for %d object(s), %d held (slot stamp %lld, server %lld + %.3f, carry %.4f)",
				(unsigned long long)RewindFrame, SegmentDt, SteppingGroups[GroupIndex].Value, AlignmentStepObjects.Num(), Held.Num(), (long long)SlotStamp, (long long)ServerStep, ServerFraction, SlotCarrySeconds);
		}
	}
}

void UCadenceSubsystem::RunVariableFrame(UWorld* World, float OuterDt)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Cadence_RunVariableFrame);

	check(IsInGameThread());
	check(World != nullptr);
	FrameBeginCycles = FPlatformTime::Cycles64();
	/** The delta handed in is the length of the frame before this one: with that frame's resim taken out it is what a slice of a ResimSpread is given a fraction of. A fixed time step's delta is no measured time, so no measured resim comes out of it. */
	const bool bDeltaIsMeasured = GCadenceDebugBaseFrameFromDelta == 0 && !FAppTime::UseFixedTimeStep();
	const double ResimSecondsInDelta = bDeltaIsMeasured ? DriverStats.LastResimWallSeconds : 0.0;
	/** The frame rate cap's wait inside that delta: a frame that had one was no longer for its resim. */
	const double IdleSecondsInDelta = bDeltaIsMeasured ? FAppTime::GetIdleTime() : 0.0;
	DriverStats.BaseFrameSeconds = UE::Cadence::ResimBudget::UpdateBaseFrameSeconds(DriverStats.BaseFrameSeconds, static_cast<double>(OuterDt), ResimSecondsInDelta, IdleSecondsInDelta, 0.2);
	DriverStats.LastWorldTickSeconds = 0.0;
	DriverStats.LastResimWallSeconds = 0.0;
	DriverStats.LastSliceWallSeconds = 0.0;
	DriverStats.LastDeferAdvancedFrames = 0;
	DriverStats.LastDeferHeldTargets = 0;

	PerfCounters.BeginFrame();
	UE::Cadence::FCadencePerfScope FrameScope(&PerfCounters, UE::Cadence::EPerfPhase::Frame);

	/** Once per frame, before anything ticks: local players can join, leave or be replaced. */
	RefreshInputTickOrdering();

	if (World->IsPaused())
	{
		RunPausedFrame(World, OuterDt);
		return;
	}

	if (UCadenceStateCacheSubsystem* TrackingStateCache = UCadenceStateCacheSubsystem::GetActiveFor(World))
	{
		TrackingStateCache->SyncTrackedObjects();
	}

	const bool bIsClient = (World->GetNetMode() == NM_Client);

	/** The clock of the slot this frame starts from: nothing dispatched since the previous frame ended. */
	int32 DispatchedSteps = 0;
	double CarrySeconds = 0.0;
	double StepSeconds = 0.0;
	const bool bHasPhysicsClock = ReadPhysicsClock(World, DispatchedSteps, CarrySeconds, StepSeconds);
	/** The clock's step is the solver's: a budget latched for another step (the project's setting before the solver existed, or an override since) latches again. */
	if (bHasPhysicsClock && StepSeconds > 0.0 && !FMath::IsNearlyEqual(StepSeconds, HistoryBudget.StepSeconds, 1e-6))
	{
		RelatchHistoryBudget(StepSeconds);
	}
	const TOptional<int32> NetOffset = GetNetworkPhysicsOffset(World);
	/** A moved tick offset re-labels the held frames' clocks with it, as the fixed tick's offset mapping does, so the clocks stay one sequence under the current offset. */
	if (NetOffset.IsSet() && LastFrameNetOffset.IsSet() && NetOffset.GetValue() != LastFrameNetOffset.GetValue())
	{
		if (UCadenceStateCacheSubsystem* StampCache = UCadenceStateCacheSubsystem::GetActiveFor(World))
		{
			const int32 MoveSteps = NetOffset.GetValue() - LastFrameNetOffset.GetValue();
			StampCache->ShiftFrameStamps(static_cast<int64>(MoveSteps));
			++DriverStats.TotalOffsetMoves;
			DriverStats.MaxOffsetMoveSteps = FMath::Max(DriverStats.MaxOffsetMoveSteps, FMath::Abs(MoveSteps));
			/** A move past the send window is a gap the server holds the last level through, or late entries it may refuse. */
			static IConsoleVariable* WindowCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.ReplicationWindow"));
			const int32 WindowSteps = (WindowCVar != nullptr) ? WindowCVar->GetInt() : 0;
			const bool bPastWindow = WindowCVar != nullptr && FMath::Abs(MoveSteps) > WindowSteps;
			/** Warned once per engagement: a connection that keeps moving the offset would repeat it every move. */
			const bool bWarn = bPastWindow && !bWarnedOffsetMovePastWindow;
			bWarnedOffsetMovePastWindow |= bPastWindow;
			UE_CLOGF(bWarn, LogCadence, Warning, "Network physics tick offset moved %d -> %d at lf=%llu, past the %d-step send window: the held frame clocks follow it, the input of the gap does not.",
				LastFrameNetOffset.GetValue(), NetOffset.GetValue(), (unsigned long long)CadenceFrameNumber, WindowSteps);
			UE_CLOGF(!bWarn, LogCadence, Log, "Network physics tick offset moved %d -> %d at lf=%llu%ls: the held frame clocks follow it.", LastFrameNetOffset.GetValue(), NetOffset.GetValue(), (unsigned long long)CadenceFrameNumber,
				bPastWindow ? TEXT(", past the send window") : TEXT(""));
		}
	}
	/** Kept across frames without an offset, so the clocks shift by the whole move once one returns. */
	if (NetOffset.IsSet())
	{
		LastFrameNetOffset = NetOffset;
	}

	/** What the scene advances by inside this tick, dilation included: the input the frame reaches, the step a client's handlers integrate, and the frame-end stamp a server write gets. */
	const double FrameDeltaForPhysics = bHasPhysicsClock ? CadenceFrameDeltaForPhysics(World, OuterDt) : 0.0;
	/** Under the shipped pacing a frame's steps past the cap do not run; nothing below stamps, fires or spans past them. Sampled before the tick: a task that completes before the solver dispatches lets one more step run than predicted, a stamp one step early (counted as an undershoot); a stamp past the clock is the direction the cap prevents. */
	const int32 StepCap = bHasPhysicsClock ? UE::Cadence::Pacing::ReadDispatchStepCap(CadenceResolveSolver(World)) : static_cast<int32>(INDEX_NONE);
	if (bIsClient)
	{
		SlowClient.Update(*World, OuterDt, DriverStats.LastForwardFrameSeconds, CadenceFrameNumber);
		DriverStats.bSlowMode = SlowClient.bEngaged;
		DriverStats.TotalSlowModeFrames += SlowClient.bEngaged ? 1 : 0;
	}

	/** One slot per frame; the physics frame rides along as the slot's stamp rather than numbering it. */
	++CadenceFrameNumber;

	/** This frame on the world's CVD game-thread track, numbered with the stamp it starts from; closed before DriveGameThreadResim, whose replays open their own. */
	TOptional<UE::Cadence::VD::FScopedGameThreadFrame> GameThreadTrackFrame;
	if (UE::Cadence::VD::IsGameThreadTrackEnabled())
	{
		/** GetPhysicsStateFrame of the clock read above, except that a client with no network physics offset yet has no server-aligned stamp (as Meta.ServerStamp). */
		const int64 TrackStep = (bHasPhysicsClock && NetOffset.IsSet()) ? static_cast<int64>(DispatchedSteps) + static_cast<int64>(NetOffset.GetValue()) : static_cast<int64>(INDEX_NONE);
		const int64 TrackStamp = (TrackStep > 0) ? EncodeStamp(TrackStep, CarrySeconds / StepSeconds) : static_cast<int64>(INDEX_NONE);
		GameThreadTrackFrame.Emplace(*World, TrackStamp, UE::Cadence::VD::EGameThreadFrameKind::Forward);
		if (FCadenceVDFrameInfo* TrackFrameInfo = UE::Cadence::VD::GetOpenFrameInfo(*World))
		{
			TrackFrameInfo->CadenceFrameNumber = CadenceFrameNumber;
		}
	}

	UCadenceInputSubsystem* InputBuffer = World->GetSubsystem<UCadenceInputSubsystem>();
	EnsureInputRecordersConfigured(World);
	UpdateLocalInputReplicationClaims(World, InputBuffer);

	/** Cadence input under the variable frame keys its rings by the physics step a frame's input is stamped with, which the frame meta maps rather than a constant offset. */
	CurrentFrameServerStamp = (bHasPhysicsClock && NetOffset.IsSet()) ? static_cast<int64>(DispatchedSteps) + static_cast<int64>(NetOffset.GetValue()) : static_cast<int64>(INDEX_NONE);
	CurrentFrameCarrySeconds = bHasPhysicsClock ? CarrySeconds : 0.0;
	CurrentFrameStepSeconds = bHasPhysicsClock ? StepSeconds : 0.0;
	if (InputBuffer != nullptr && UCadenceInputSubsystem::IsInputEnabled())
	{
		if (!InputBuffer->MapLocalToServerFrameHook.IsBound())
		{
			InputBuffer->MapLocalToServerFrameHook.BindUObject(this, &UCadenceSubsystem::MapLocalFrameToServerInputFrame);
			InputBuffer->MapServerToLocalFrameHook.BindUObject(this, &UCadenceSubsystem::MapServerInputFrameToLocal);
		}
		/** Sub-step input (cadence.VariableFrame.SubStepInput): unused while it is off. */
		if (!InputBuffer->MapLocalFrameToStepFractionHook.IsBound())
		{
			InputBuffer->MapLocalFrameToStepFractionHook.BindUObject(this, &UCadenceSubsystem::MapLocalFrameToStepFraction);
		}

		if (!bIsClient)
		{
			const UE::Cadence::VD::FScopedGameThreadStage ServerInputStage(TEXT("ServerInput"));

			/** The server applies each step's input once, as its upcoming step reaches it, before the tick that dispatches the step. */
			int64 UpcomingStep = 0;
			double UpcomingFraction = 0.0;
			DecodeStamp(static_cast<int64>(GetPhysicsStateFrame()), UpcomingStep, UpcomingFraction);
			if (UpcomingStep > 0)
			{
				/** A frame that dispatched nothing leaves the step where it was and fires nothing; only a clock that went backwards re-syncs. */
				if (LastServerInputStep == INDEX_NONE || LastServerInputStep > UpcomingStep)
				{
					LastServerInputStep = UpcomingStep - 1;
				}
				/** Sub-step input: the frame may end in a later step, whose input is applied now so its early parts fire in this frame. */
				const bool bSubStep = CadenceIsSubStepInputEnabled() && StepSeconds > 0.0;
				int64 EndStep = UpcomingStep;
				double EndFraction = UpcomingFraction;
				int64 LastStepReached = UpcomingStep;
				if (bSubStep)
				{
					/** Under the dispatch cap the later steps do not run this frame: their input waits for the frame that runs them, and a frame whose steps were all dropped ends where it started. */
					/** The stamp's fraction, not the solver's raw carry: the client reconstructs this frame's span from the same stamp, so both sides count the frame's steps from the same position. */
					const double EndPosition = UE::Cadence::Pacing::CappedEndPosition(UpcomingFraction * StepSeconds, FrameDeltaForPhysics, StepSeconds, StepCap);
					const double EndWhole = FMath::FloorToDouble(EndPosition);
					EndStep = UpcomingStep + static_cast<int64>(EndWhole);
					EndFraction = EndPosition - EndWhole;
					LastStepReached = EndStep;
					/** A client fires input from a restored state's stamp on, so the frame drains to the stamp its state will carry: the end the clock's own carry gives, rounded down, which also names the steps this tick dispatches and makes the frames tile. */
					const int64 EndStamp = (GSubStepDrainToStamp != 0) ? PredictForwardFrameEndStamp(DispatchedSteps, CarrySeconds, StepSeconds, FrameDeltaForPhysics, StepCap) : static_cast<int64>(INDEX_NONE);
					if (EndStamp != INDEX_NONE)
					{
						DecodeStamp(EndStamp, EndStep, EndFraction);
					}
				}
				/** A step with nothing due before the frame's end is applied no sooner than the frame reaches it from its stamped start. */
				const int64 LastStepToApply = !bSubStep ? UpcomingStep : (EndFraction > 0.0) ? EndStep : FMath::Min(EndStep, LastStepReached);
				for (int64 Step = LastServerInputStep + 1; Step <= LastStepToApply; ++Step)
				{
					InputBuffer->FireServerInputForFrame(static_cast<uint64>(Step));
				}
				LastServerInputStep = FMath::Max(LastServerInputStep, LastStepToApply);

				/** Sub-step input: the parts due before this frame's end fire now, ahead of the frame's one predicted step. */
				if (bSubStep)
				{
					InputBuffer->FireDueSubStepInput(static_cast<double>(UpcomingStep) + UpcomingFraction, EndStep, EndFraction);
				}
			}
		}
		else if (CurrentFrameServerStamp != INDEX_NONE)
		{
			const bool bSubStep = CadenceIsSubStepInputEnabled() && StepSeconds > 0.0;
			if (bSubStep)
			{
				/** Sub-step input: other players' input fires onto their sim proxies every frame, over the span of step instants the frame covers, as the server applied it. */
				FCadenceStepSpan Span;
				Span.Start = static_cast<double>(CurrentFrameServerStamp) + CarrySeconds / StepSeconds;
				/** Under the cap the span ends where the handlers' capped delta ends, never before its start. */
				Span.End = static_cast<double>(CurrentFrameServerStamp) + UE::Cadence::Pacing::CappedEndPosition(CarrySeconds, FrameDeltaForPhysics, StepSeconds, StepCap);
				const UE::Cadence::VD::FScopedGameThreadStage SimProxyInputStage(TEXT("SimProxyInput"));
				FireForwardRemoteInput(*InputBuffer, CadenceFrameNumber, &Span);
			}
			else if (CurrentFrameServerStamp != LastSimProxyInputStamp)
			{
				/** Other players' input fires onto their sim proxies once per physics step, on its first frame; the handlers hold the level through the step's later frames. */
				const UE::Cadence::VD::FScopedGameThreadStage SimProxyInputStage(TEXT("SimProxyInput"));
				FireForwardRemoteInput(*InputBuffer, CadenceFrameNumber, nullptr);
			}
			LastSimProxyInputStamp = CurrentFrameServerStamp;
		}
	}
	else
	{
		/** Input that is off applies no step: the steps the clock passes meanwhile count as applied, so the frame it comes back on applies neither all of them nor one a second time. */
		int64 PassedStep = 0;
		double PassedFraction = 0.0;
		DecodeStamp(static_cast<int64>(GetPhysicsStateFrame()), PassedStep, PassedFraction);
		LastServerInputStep = (LastServerInputStep == INDEX_NONE || PassedStep <= 0) ? static_cast<int64>(INDEX_NONE) : FMath::Max(LastServerInputStep, PassedStep - 1);
	}

	DriverStats.SubTicks = 1;
	DriverStats.DiscardedSeconds = 0.0;
	DriverStats.PhysicsResims = 0;
	DriverStats.GameThreadResims = 0;
	DriverStats.SkippedGameThreadResims = 0;
	DriverStats.GTResimFrames = 0;
	DriverStats.bClamped = false;
	DriverStats.Dilation = 1.0f;

	/** Before the tick: under the variable frame this only releases a stale claim or FullResim declaration, since the stock physics-thread resim owns the bodies. */
	if (Chaos::FPhysicsSolver* Solver = CadenceResolveSolver(World))
	{
		SyncPhysicsResimOwnership(World, Solver);
	}

	ForwardFrameOuterDt = bHasPhysicsClock ? OuterDt : 0.0f;
	ForwardFrameStartSteps = (!bIsClient && bHasPhysicsClock) ? DispatchedSteps : 0;
	ForwardFrameStartCarry = CarrySeconds;
	ForwardFrameStepSeconds = StepSeconds;
	ForwardFrameStepCap = StepCap;

	/**
	 * The render offsets of earlier corrections age by this frame before the world ticks.
	 * What the tick places, a camera or a sound, then reads the offset the mesh is drawn with when the frame ends.
	 */
	if (UCadenceStateCacheSubsystem* DecayStateCache = bIsClient ? UCadenceStateCacheSubsystem::GetActiveFor(World) : nullptr)
	{
		DecayStateCache->DecayVisualOffsets(OuterDt);
	}

	{
		const UE::Cadence::VD::FScopedGameThreadStage WorldTickStage(TEXT("WorldTick"));
		UE::Cadence::FCadencePerfScope WorldTickScope(&PerfCounters, UE::Cadence::EPerfPhase::WorldTick);
		const uint64 WorldTickBegin = FPlatformTime::Cycles64();
		World->Tick(LEVELTICK_All, OuterDt);
		DriverStats.LastWorldTickSeconds = static_cast<double>(FPlatformTime::Cycles64() - WorldTickBegin) * FPlatformTime::GetSecondsPerCycle64();
	}
	/** A frame whose local input was never dispatched still owes the other players' listeners. */
	FireRemoteInputAfterLocal();
	if (ShouldStopForPredictsCircuitBreaker(World))
	{
		Disengage();
		return;
	}

	/** The frame's clock on its CVD frame info: the stamp's carry, and the steps World->Tick dispatched, read off the clock again. */
	if (FCadenceVDFrameInfo* TrackFrameInfo = UE::Cadence::VD::GetOpenFrameInfo(*World))
	{
		TrackFrameInfo->CarrySeconds = CarrySeconds;
		TrackFrameInfo->StepSeconds = StepSeconds;
		TrackFrameInfo->FrameDt = World->DeltaTimeSeconds;
		TrackFrameInfo->TimeSeconds = World->TimeSeconds;
		int32 DispatchedStepsAfterTick = 0;
		double CarrySecondsAfterTick = 0.0;
		double StepSecondsAfterTick = 0.0;
		if (bHasPhysicsClock && ReadPhysicsClock(World, DispatchedStepsAfterTick, CarrySecondsAfterTick, StepSecondsAfterTick))
		{
			TrackFrameInfo->PhysicsStepsDispatched = DispatchedStepsAfterTick - DispatchedSteps;
			FillFrameInfoResultsState(*TrackFrameInfo, World, CarrySecondsAfterTick, StepSecondsAfterTick);
		}
	}

	/** The end the writes were stamped with against the clock the tick reached: a scale the scene did not apply, or a clamp, shows here. */
	const int64 PredictedEnd = (ForwardFrameStartSteps > 0) ? PredictForwardFrameEndStamp(ForwardFrameStartSteps, ForwardFrameStartCarry, ForwardFrameStepSeconds, CadenceFrameDeltaForPhysics(World, OuterDt), StepCap) : static_cast<int64>(INDEX_NONE);
	UE_CLOGF(PredictedEnd != INDEX_NONE && PredictedEnd != static_cast<int64>(GetPhysicsStateFrame()) && GCadenceDebugLogGTResim != 0, LogCadence, Log,
		"[server] frame-end stamp predicted %lld, clock %llu", (long long)PredictedEnd, (unsigned long long)GetPhysicsStateFrame());
	/** Both sides, against the scale the scene ended the tick with: the steps the frame asked for beyond what ran, a predicted end past the clock (a cap the prediction missed), and the slip a dilation acknowledged inside the tick leaves. */
	if (bHasPhysicsClock)
	{
		int32 StepsAfter = 0;
		double CarryAfter = 0.0;
		double StepAfter = 0.0;
		if (ReadPhysicsClock(World, StepsAfter, CarryAfter, StepAfter))
		{
			const double FrameDeltaAfterTick = CadenceFrameDeltaForPhysics(World, OuterDt);
			const int32 RequestedSteps = UE::Cadence::Pacing::RequestedSteps(CarrySeconds, FrameDeltaAfterTick, StepSeconds);
			DriverStats.TotalDroppedStepsSeen += static_cast<uint64>(FMath::Max(0, RequestedSteps - (StepsAfter - DispatchedSteps)));
			const int64 PredictedEndAfterScale = PredictForwardFrameEndStamp(DispatchedSteps, CarrySeconds, StepSeconds, FrameDeltaAfterTick, StepCap);
			const int64 PredictedEndBeforeScale = PredictForwardFrameEndStamp(DispatchedSteps, CarrySeconds, StepSeconds, FrameDeltaForPhysics, StepCap);
			if (PredictedEndAfterScale != INDEX_NONE && PredictedEndBeforeScale != INDEX_NONE)
			{
				int64 PredictedEndStep = 0;
				double PredictedEndFraction = 0.0;
				DecodeStamp(PredictedEndAfterScale, PredictedEndStep, PredictedEndFraction);
				const int32 OvershootSteps = static_cast<int32>(PredictedEndStep - static_cast<int64>(StepsAfter));
				if (OvershootSteps > 0)
				{
					++DriverStats.TotalStampOvershootFrames;
					DriverStats.MaxStampOvershootSteps = FMath::Max(DriverStats.MaxStampOvershootSteps, OvershootSteps);
				}
				else if (OvershootSteps < 0)
				{
					++DriverStats.TotalStampUndershootFrames;
				}
				int64 StampedEndStep = 0;
				double StampedEndFraction = 0.0;
				DecodeStamp(PredictedEndBeforeScale, StampedEndStep, StampedEndFraction);
				if (StampedEndStep != PredictedEndStep)
				{
					++DriverStats.TotalStampDilationSlipFrames;
				}
			}
		}
	}
	/**
	 * The end stamps on the frame's CVD frame info, and the delta the predicted handlers stepped by, with their own expression
	 * (CadencePredictsTickSubsystem); GetForwardFrameDeltaSeconds is only readable until the outer delta is cleared below.
	 */
	if (FCadenceVDFrameInfo* TrackFrameInfo = UE::Cadence::VD::GetOpenFrameInfo(*World))
	{
		if (PredictedEnd != INDEX_NONE)
		{
			TrackFrameInfo->SetFrameEnd(PredictedEnd, static_cast<int64>(GetPhysicsStateFrame()));
		}
		TrackFrameInfo->HandlerDeltaSeconds = HasForwardFrameDelta() ? GetForwardFrameDeltaSeconds() : World->DeltaTimeSeconds;
	}
	/** After the tick the clock itself names the frame's end, so a read from OnForwardFrameComplete needs no prediction. */
	ForwardFrameStartSteps = 0;
	ForwardFrameOuterDt = 0.0f;

	/** Local input capture after the tick, where the recorder filled this frame's record; the ring keeps it for the send, the owner echo and the replay. */
	if (InputBuffer != nullptr && UCadenceInputSubsystem::IsInputEnabled())
	{
		const UE::Cadence::VD::FScopedGameThreadStage CaptureInputStage(TEXT("CaptureInput"));
		InputBuffer->CaptureAndSendLocalInput(CadenceFrameNumber);
	}

	float FrameDt = World->DeltaTimeSeconds;
	/** StepWithPhysicsClock: the frame's record covers what the physics clock advanced, dilation included, so a replay integrates the time the stamps count. */
	if (bHasPhysicsClock && GStepWithPhysicsClock != 0)
	{
		int32 DispatchedAfter = 0;
		double CarryAfter = 0.0;
		double StepAfter = 0.0;
		if (ReadPhysicsClock(World, DispatchedAfter, CarryAfter, StepAfter))
		{
			FrameDt = FMath::Max(0.0f, static_cast<float>(static_cast<double>(DispatchedAfter - DispatchedSteps) * StepAfter + (CarryAfter - CarrySeconds)));
		}
	}
	LastVariableFrameDt = FrameDt;

	/** The step saw each weighted level's mean; the sinks hold the frame's end before any state is captured. */
	if (!bIsClient && InputBuffer != nullptr && CadenceIsSubStepWeightLevelsEnabled())
	{
		InputBuffer->FireSubStepFrameEndLevels();
	}
	ForwardFrameComplete.Broadcast();
	/** How the frame before's slice of a ResimSpread ended stays readable up to here, for what listens to the forward frame. */
	DriverStats.LastSliceStop = ECadenceResimSliceStop::None;
	DriverStats.bLastSliceWasLast = false;

	/** Sub-step input: the instant this step left the state at, for the <predicts> payload gathered next frame. */
	if (!bIsClient)
	{
		LastServerPredictedStateStamp = static_cast<int64>(GetPhysicsStateFrame());
	}

	/** Client-only cache: the server never compares. */
	UCadenceStateCacheSubsystem* StateCache = bIsClient ? UCadenceStateCacheSubsystem::GetActiveFor(World) : nullptr;
	if (StateCache != nullptr)
	{
		const UE::Cadence::VD::FScopedGameThreadStage CaptureFrameStage(TEXT("CaptureFrame"));

		/** An object this frame's predicted code first wrote, or first got vars for, is captured from this frame on: a resim later in the frame then leaves it out instead of running its handlers on it untracked. */
		StateCache->SyncTrackedObjectsIfRequested();

		/** The state leaving this frame is the next frame's slot, captured at the instant the clock reached; this frame's clock record is what maps a server frame onto it and replays it. */
		double SlotInstantSeconds = World->TimeSeconds;
		int32 StepsAfterTick = 0;
		double CarryAfterTick = 0.0;
		double StepAfterTick = 0.0;
		if (bHasPhysicsClock && ReadPhysicsClock(World, StepsAfterTick, CarryAfterTick, StepAfterTick))
		{
			SlotInstantSeconds = static_cast<double>(StepsAfterTick) * StepAfterTick + CarryAfterTick;
		}
		StateCache->CaptureFrame(CadenceFrameNumber + 1, SlotInstantSeconds);

		FCadenceFrameMeta Meta;
		Meta.Frame = CadenceFrameNumber;
		Meta.ServerStamp = (bHasPhysicsClock && NetOffset.IsSet()) ? static_cast<int64>(DispatchedSteps) + NetOffset.GetValue() : static_cast<int64>(INDEX_NONE);
		Meta.CarrySeconds = CarrySeconds;
		Meta.FrameDt = FrameDt;
		Meta.TimeSeconds = World->TimeSeconds;
		Meta.UnpausedTimeSeconds = World->UnpausedTimeSeconds;
		Meta.RealTimeSeconds = World->RealTimeSeconds;
		StateCache->SetFrameMeta(CadenceFrameNumber, Meta);
	}

	/** On the world's CVD game-thread track, the tracked sources as this frame leaves them: after the client's capture, at the same point on the server. */
	if (UE::Cadence::VD::IsGameThreadTrackEnabled())
	{
		if (const UCadenceStateCacheSubsystem* TrackStateCache = UCadenceStateCacheSubsystem::GetActiveFor(World))
		{
			UE::Cadence::VD::TraceTrackedSourceParticles(*World, *TrackStateCache);
		}
	}

	/** The server announces the model once, and again when its sub-step input switch changes; a client on the other model refuses to engage. */
	if (!bIsClient && (AnnouncedFixedDeltaTime != VariableFrameAnnouncedStep || bAnnouncedSubStepInput != CadenceIsSubStepInputEnabled()))
	{
		FrameFixedDeltaTime = VariableFrameAnnouncedStep;
		BroadcastServerConfig();
	}

	if (StateCache != nullptr)
	{
		/** A change the server never confirmed, once overdue, is corrected at the head like a received state: queued here, driven below. Not while a ResimSpread is in flight, nor after one was dropped until a resim has begun on the corrections it put back: a head held on its old prediction would look to it like such a change, and the frame after judges the corrected head. */
		if (!ResimSpread.IsSet() && !bDroppedResimSpreadUnserved)
		{
			StateCache->CorrectTimedOutPredictions(CadenceFrameNumber);
		}

		/** No queued divergence may outlive the slots that could honour it. */
		StateCache->AgeOutPendingGTResims(StateCache->GetOldestRestorableFrame(CadenceFrameNumber + 1), CadenceFrameNumber + 1);

		GameThreadTrackFrame.Reset();
		DriveGameThreadResim(World);
	}

	FrameSettled.Broadcast();

	/** The game thread's own time for this frame, without the resim it ran. */
	DriverStats.LastForwardFrameSeconds = FMath::Max(static_cast<double>(FPlatformTime::Cycles64() - FrameBeginCycles) * FPlatformTime::GetSecondsPerCycle64() - DriverStats.LastResimWallSeconds, 0.0);
	PublishDriverStats(World, 1);
}

#if WITH_DEV_AUTOMATION_TESTS
const UE::Cadence::VD::FCadenceVDStats& UCadenceSubsystem::GetVisualDebuggerStatsForTest() const
{
	static const UE::Cadence::VD::FCadenceVDStats NoWorldStats;
	const UWorld* World = GetWorld();
	return World != nullptr ? UE::Cadence::VD::GetStatsForTest(*World) : NoWorldStats;
}
#endif

void UCadenceSubsystem::DumpState() const
{
	UWorld* World = GetWorld();
	const FCadenceDriverStats& S = DriverStats;

	UE_LOGF(LogCadence, Display, "=== Cadence state | %ls ===", *CadenceWorldTag(World));
	UE_LOGF(LogCadence, Display, "  running=%d  frame=%llu  serverFrame=%llu  offset=%d%ls",
		IsRunning(World) ? 1 : 0, (unsigned long long)CadenceFrameNumber,
		(unsigned long long)GetCadenceServerFrameNumber(World), CurrentTickOffset,
		bTickOffsetAssigned ? TEXT("") : TEXT(" (UNASSIGNED - handshake incomplete)"));
	UE_LOGF(LogCadence, Display, "  lastFrame: subTicks=%d unspent=%.2f ms dilation=%.3f%ls",
		S.SubTicks, S.UnspentTime * 1000.0, S.Dilation, S.bClamped ? TEXT(" CLAMPED") : TEXT(""));
	UE_LOGF(LogCadence, Display, "  resim: %.1f/s  skipped %.1f/s  lastDepth=%d  totalPhysics=%llu totalGameThread=%llu totalReplayedFrames=%llu headRestores=%llu totalSkipped=%llu",
		S.ResimsPerSecond, S.SkippedResimsPerSecond, S.LastResimSpanFrames, (unsigned long long)S.TotalPhysicsResims,
		(unsigned long long)S.TotalGameThreadResims, (unsigned long long)S.TotalGTResimFrames, (unsigned long long)S.TotalHeadGameThreadResims,
		(unsigned long long)S.TotalSkippedGameThreadResims);
	UE_LOGF(LogCadence, Display, "  clamp: %llu frame(s), %.1f ms of simulated time discarded",
		(unsigned long long)S.TotalClampedFrames, S.TotalDiscardedSeconds * 1000.0);
	UE_LOGF(LogCadence, Display, "  declaredFullResimBodies=%d", DeclaredFullResimObjects.Num());

	/** Log SpawnedManagers to surface spawn/reconcile failures behind tick-offset issues. */
	UE_LOGF(LogCadence, Display, "  SpawnedManagers (server, per parent connection): %d", SpawnedManagers.Num());
	for (const TPair<TObjectPtr<UNetConnection>, TObjectPtr<ACadenceClientManager>>& Pair : SpawnedManagers)
	{
		int32 ManagerOffset = 0;
		const bool bManagerOffsetAssigned = Pair.Value && Pair.Value->GetServerFrameOffset(ManagerOffset);
		UE_LOGF(LogCadence, Display, "    conn=%ls -> manager=%ls owner=%ls offset=%ls",
			*GetNameSafe(Pair.Key.Get()), *GetNameSafe(Pair.Value.Get()),
			Pair.Value ? *GetNameSafe(Pair.Value->GetOwner()) : TEXT("<none>"),
			bManagerOffsetAssigned ? *FString::FromInt(ManagerOffset) : TEXT("unassigned"));
	}
	UE_LOGF(LogCadence, Display, "  localPlayerManager=%ls  localManager=%ls",
		*GetNameSafe(LocalPlayerManager.Get()), *GetNameSafe(LocalManager.Get()));
}

namespace
{
	/** Puts FApp's delta time back on every exit: the sub-ticks and replays set it to the step, the rest of the engine frame needs the real one. */
	struct FCadenceScopedAppDeltaTime
	{
		FCadenceScopedAppDeltaTime()
			: SavedDeltaTime(FAppTime::GetDeltaTime())
		{
		}

		~FCadenceScopedAppDeltaTime()
		{
			FAppTime::SetDeltaTime(SavedDeltaTime);
		}

		double SavedDeltaTime;
	};
}

void UCadenceSubsystem::GetMemoryFootprint(UE::Cadence::FCadenceMemoryFootprint& OutFootprint) const
{
	uint64 ObservedBytes = ObservedInputFrames.GetAllocatedSize();
	for (const FCadenceObservedInputFrame& Frame : ObservedInputFrames)
	{
		ObservedBytes += Frame.Bodies.GetAllocatedSize();
	}
	OutFootprint.Add(TEXT("Driver.ObservedInputFrames"), ObservedBytes, ObservedInputFrames.Num());
	OutFootprint.Add(TEXT("Driver.Scratch"), SubTickTraceScratch.GetAllocatedSize() + (ResimReportScratch.IsValid() ? sizeof(FCadenceResimReportScratch) + ResimReportScratch->GetAllocatedSize() : 0) + AlignmentStepObjects.GetAllocatedSize() + DeclaredFullResimObjects.GetAllocatedSize() + InputOrderedTicks.GetAllocatedSize());

	const UWorld* World = GetWorld();
	if (const UCadenceStateCacheSubsystem* StateCache = World ? World->GetSubsystem<UCadenceStateCacheSubsystem>() : nullptr)
	{
		StateCache->GetMemoryFootprint(OutFootprint);
	}
	if (const UCadenceInputSubsystem* Input = World ? World->GetSubsystem<UCadenceInputSubsystem>() : nullptr)
	{
		Input->GetMemoryFootprint(OutFootprint);
	}
	if (World != nullptr)
	{
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			const APlayerController* PC = It->Get();
			if (const UCadencePlayerInput* Recorder = (PC != nullptr && PC->IsLocalController()) ? Cast<UCadencePlayerInput>(PC->PlayerInput) : nullptr)
			{
				Recorder->GetMemoryFootprint(OutFootprint);
			}
		}
	}
	OnMemoryFootprint.Broadcast(OutFootprint);
}

namespace
{
	/** Every world's Cadence subsystem, the worlds cadence.Debug.DumpState visits. */
	void ForEachCadenceWorld(TFunctionRef<void(UWorld&, UCadenceSubsystem&)> Visit)
	{
		if (GEngine == nullptr)
		{
			return;
		}
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			UWorld* World = Context.World();
			if (UCadenceSubsystem* Cadence = World ? World->GetSubsystem<UCadenceSubsystem>() : nullptr)
			{
				Visit(*World, *Cadence);
			}
		}
	}

#if !UE_BUILD_SHIPPING
	FAutoConsoleCommand GCadenceDumpMemoryCommand(
		TEXT("cadence.Debug.DumpMemory"),
		TEXT("Log the bytes Cadence owns in every world, by structure: state slots and their opaque bytes, frame metas, input rings, recorded input frames, Verse input records."),
		FConsoleCommandDelegate::CreateLambda([]()
		{
			ForEachCadenceWorld([](UWorld& World, UCadenceSubsystem& Cadence)
			{
				UE::Cadence::FCadenceMemoryFootprint Footprint;
				Cadence.GetMemoryFootprint(Footprint);
				UE_LOGF(LogCadence, Display, "=== Cadence memory | %ls === %llu bytes", *CadenceWorldTag(&World), (unsigned long long)Footprint.TotalBytes());
				for (const UE::Cadence::FCadenceMemoryFootprint::FEntry& Entry : Footprint.Entries)
				{
					UE_LOGF(LogCadence, Display, "  %-32ls %12llu bytes  count=%llu", *Entry.Name.ToString(), (unsigned long long)Entry.Bytes, (unsigned long long)Entry.Count);
				}
			});
		}));
#endif

#if CADENCE_PERF_COUNTERS
	FAutoConsoleCommand GCadenceDumpPerfCommand(
		TEXT("cadence.Debug.DumpPerf"),
		TEXT("Log the milliseconds and calls per frame of every Cadence phase in every world since the counters were last reset, then reset them."),
		FConsoleCommandDelegate::CreateLambda([]()
		{
			ForEachCadenceWorld([](UWorld& World, UCadenceSubsystem& Cadence)
			{
				UE::Cadence::FCadencePerfCounters& Counters = Cadence.GetPerfCountersMutable();
				const double Frames = static_cast<double>(FMath::Max<uint64>(1, Counters.NumFrames));
				UE_LOGF(LogCadence, Display, "=== Cadence perf | %ls === %llu frames", *CadenceWorldTag(&World), (unsigned long long)Counters.NumFrames);
				for (int32 Phase = 0; Phase < static_cast<int32>(UE::Cadence::EPerfPhase::Count); ++Phase)
				{
					const UE::Cadence::FCadencePerfCounters::FPhase& Total = Counters.Total[Phase];
					if (Total.Calls == 0)
					{
						continue;
					}
					const double Ms = UE::Cadence::FCadencePerfCounters::CyclesToMilliseconds(Total.Cycles);
					UE_LOGF(LogCadence, Display, "  %-14ls %9.4f ms/frame  %8.3f calls/frame  %9.5f ms/call",
						UE::Cadence::PerfPhaseName(static_cast<UE::Cadence::EPerfPhase>(Phase)), Ms / Frames, static_cast<double>(Total.Calls) / Frames, Ms / static_cast<double>(Total.Calls));
				}
				Counters.Reset();
			});
		}));
#endif
}

void UCadenceSubsystem::RunPausedFrame(UWorld* World, float OuterDt)
{
	DriverStats.SubTicks = 0;
	DriverStats.DiscardedSeconds = 0.0;
	DriverStats.PhysicsResims = 0;
	DriverStats.GameThreadResims = 0;
	DriverStats.SkippedGameThreadResims = 0;
	DriverStats.GTResimFrames = 0;
	DriverStats.bClamped = false;
	SlowClient.NotePaused();
	DriverStats.LastForwardFrameSeconds = 0.0;

	/** The stock paused tick keeps UI, paused-ticking actors and the net driver alive; nothing is simulated, so no frame advances and no time is banked for after the pause. */
	World->Tick(LEVELTICK_All, OuterDt);

	PublishDriverStats(World, 0);
}

void UCadenceSubsystem::RunFixedTicks(UWorld* World, float OuterDt)
{
	/** Attributes the game-thread half in Insights; physics has its own scopes. */
	TRACE_CPUPROFILER_EVENT_SCOPE(Cadence_RunFixedTicks);

	check(IsInGameThread());
	check(World != nullptr);
	FrameBeginCycles = FPlatformTime::Cycles64();
	DriverStats.LastWorldTickSeconds = 0.0;
	DriverStats.LastResimWallSeconds = 0.0;
	DriverStats.LastDeferAdvancedFrames = 0;
	DriverStats.LastDeferHeldTargets = 0;

	PerfCounters.BeginFrame();
	UE::Cadence::FCadencePerfScope FrameScope(&PerfCounters, UE::Cadence::EPerfPhase::Frame);

	/** Once per outer frame, before anything ticks: local players can join, leave or be replaced. */
	RefreshInputTickOrdering();

	if (World->IsPaused())
	{
		RunPausedFrame(World, OuterDt);
		return;
	}

	/** The real DeltaTime survives the sub-ticks and replays that set it to the step; stat unit and clocks read it. */
	const FCadenceScopedAppDeltaTime AppDeltaTimeScope;

	/** Before the FullResim declaration below, so a newly tracked object's bodies are declared before its first recorded step. */
	if (UCadenceStateCacheSubsystem* TrackingStateCache = UCadenceStateCacheSubsystem::GetActiveFor(World))
	{
		TrackingStateCache->SyncTrackedObjects();
	}

	/** Refined below to the solver's step when there is one. */
	double FixedDeltaTime = GetDesiredFixedDeltaTime();
	const int32 MaxSubsteps = FMath::Max(GCadenceMaxSubsteps, 1);

	/** UWorld::Tick multiplies its delta by the world's time dilation, so a sub-tick hands it FixedDeltaTime / Dilation and the step still gets exactly FixedDeltaTime; the dilation scales the accumulator budget instead. */
	const AWorldSettings* WorldSettings = World->GetWorldSettings();
	const float WorldDilation = WorldSettings ? FMath::Max(WorldSettings->GetEffectiveTimeDilation(), UE_KINDA_SMALL_NUMBER) : 1.0f;

	/** Capture solver and frame for post-loop self-check; index=INDEX_NONE if none, pointer check for mid-frame swaps. */
	Chaos::FPhysicsSolver* PreLoopSolver = nullptr;
	int32 PreLoopSolverFrame = INDEX_NONE;
	int32 PreLoopExternalTimestamp = 0;
	uint64 PreLoopCadenceFrame = 0;

	/** Dilation lives in substep count only, not per-step dt; sampled once so the whole outer frame uses one value. */
	const float EffectiveDilation = CurrentDilation;

	/** Keep the physics scene's network time scale at 1: Cadence's dilation lives in the sub-tick count only, never in the step. */
	if (FPhysScene* PhysScene = World->GetPhysicsScene())
	{
		PhysScene->SetNetworkDeltaTimeScale(1.0f);

		/** Sync resim ownership here before loop: stock PT resim runs inside World->Tick, not at frame end. */
		if (Chaos::FPhysicsSolver* Solver = PhysScene->GetSolver())
		{
			/** Declare here, not only at engage: a world can reach its first sub-tick before begin-play (a client still joining), and at engage its physics scene may not exist yet. Idempotent, and the mode switch settles outstanding steps before the baseline is sampled. */
			ApplySolverStepMode(World);

			/** Align Cadence frame with solver frame (1:1 pairing enforced by skipping first iteration increment). */
			CadenceFrameNumber = (uint64)Solver->GetCurrentFrame();

			PreLoopSolver = Solver;
			PreLoopSolverFrame = Solver->GetCurrentFrame();
			PreLoopExternalTimestamp = Solver->GetMarshallingManager().GetExternalTimestamp_External();
			PreLoopCadenceFrame = CadenceFrameNumber;

			/** After the mirror: a scheduled server rate change is keyed on the frame about to be simulated. */
			ApplyScheduledServerRate();

			/** One value drives both sides, so the 1 sub-tick : 1 step pairing is exact by construction rather than by two settings agreeing. */
			FixedDeltaTime = ReconcileSolverFixedDeltaTime(Solver);

			SyncPhysicsResimOwnership(World, Solver);
		}
	}

	FrameFixedDeltaTime = FixedDeltaTime;
	FrameWorldDilation = WorldDilation;
	const double WorldTickDeltaSeconds = FixedDeltaTime / (double)WorldDilation;

	/** Clients run the server's step: a changed one is announced before the first frame simulated at it. */
	if (World->GetNetMode() != NM_Client && FixedDeltaTime != AnnouncedFixedDeltaTime)
	{
		BroadcastServerConfig();
	}

	DriverStats.SubTicks = 0;
	DriverStats.DiscardedSeconds = 0.0;
	DriverStats.PhysicsResims = 0;
	DriverStats.GameThreadResims = 0;
	DriverStats.SkippedGameThreadResims = 0;
	DriverStats.GTResimFrames = 0;
	DriverStats.bClamped = false;
	DriverStats.Dilation = EffectiveDilation;

	/** CadenceComputeSubsteps is the foundational frame-number relationship: a pure function and unit-tested. */
	const FCadenceSubstepResult Substeps = CadenceComputeSubsteps(UnspentTime, (double)OuterDt, (double)EffectiveDilation * (double)WorldDilation, FixedDeltaTime, MaxSubsteps);

	const int32 NumSubticks = Substeps.NumSubticks;
	const bool bClamped = Substeps.bClamped;
	UnspentTime = Substeps.UnspentTime;

	if (bClamped)
	{
		DriverStats.bClamped = true;
		DriverStats.DiscardedSeconds = Substeps.DiscardedSeconds;
		DriverStats.TotalDiscardedSeconds += Substeps.DiscardedSeconds;
		++DriverStats.TotalClampedFrames;

		/** Warn when time is actually discarded (sustained overload, not transient clamp recovery); throttle to once/sec. */
		if (Substeps.DiscardedSeconds > 0.0)
		{
			const double NowSeconds = FPlatformTime::Seconds();
			if (NowSeconds - LastClampLogTime >= 1.0)
			{
				LastClampLogTime = NowSeconds;
				UE_CADENCE_LOG(Warning, "Sub-tick overload: the backlog exceeds a full cadence.MaxSubsteps=%d frame, so %.1f ms of simulated time was DISCARDED this frame (%.1f ms over %llu clamped frame(s) so far). The simulation is behind and those frames will never run.",
					MaxSubsteps, DriverStats.DiscardedSeconds * 1000.0, DriverStats.TotalDiscardedSeconds * 1000.0,
					(unsigned long long)DriverStats.TotalClampedFrames);
			}
		}
	}

	/** Only the world that claims the engine frame's GameTime add backs it out and re-advances it per sub-tick; every other driven world leaves FApp game time alone. */
	const double ClaimedGameTimeAdvance = UE::WorldTickDriver::ConsumeEngineFrameGameTimeAdvance();
	const bool bAdvanceGameTime = ClaimedGameTimeAdvance > 0.0;
	if (bAdvanceGameTime)
	{
		FAppTime::SetGameTime(FAppTime::GetGameTime() - ClaimedGameTimeAdvance);
	}

	/** Client-only state cache: server never compares (authoritative), capturing there is waste. */
	UCadenceStateCacheSubsystem* StateCache = (World->GetNetMode() == NM_Client)
		? UCadenceStateCacheSubsystem::GetActiveFor(World) : nullptr;

	/** Server-side cache: the registry of tracked non-physics objects, read here for the visual debugger's track. */
	UCadenceStateCacheSubsystem* ServerStateCache = (World->GetNetMode() != NM_Client)
		? UCadenceStateCacheSubsystem::GetActiveFor(World) : nullptr;

	/** Resolve input buffer once per outer frame, not per sub-tick; null if subsystem absent. */
	UCadenceInputSubsystem* InputBuffer = World->GetSubsystem<UCadenceInputSubsystem>();
	const bool bIsClient = (World->GetNetMode() == NM_Client);

	/** Configure input recorders before sub-ticks record into them. */
	EnsureInputRecordersConfigured(World);
	UpdateLocalInputReplicationClaims(World, InputBuffer);

	{
		LLM_SCOPE_BYTAG(Cadence_Simulation);
		SubTickTraceScratch.Reset(NumSubticks);
	}

	/**
	 * The render offsets of earlier corrections age by every frame, render-only ones included, before the world ticks.
	 * What a sub-tick places, a camera or a sound, then reads the offset the mesh is drawn with when the frame ends.
	 */
	if (UCadenceStateCacheSubsystem* DecayStateCache = UCadenceStateCacheSubsystem::GetActiveFor(World))
	{
		DecayStateCache->DecayVisualOffsets(OuterDt);
	}

	for (int32 SubTickIndex = 0; SubTickIndex < NumSubticks; ++SubTickIndex)
	{
		if (SubTickIndex > 0)
		{
			/** GFrameCounter MUST advance per sub-tick: QueueAllTicks skips every tick function already visited on the current counter, so a second UWorld::Tick on the same value silently drops them all. */
			UEngine::AdvanceEngineSubFrame(WorldTickDeltaSeconds, bAdvanceGameTime);
		}
		else
		{
			/** The first sub-tick needs the clock advance too: the claimed GameTime was backed out above. */
			UEngine::AdvanceEngineSubFrameTime(WorldTickDeltaSeconds, bAdvanceGameTime);
		}

		/** Skipped on the first sub-tick when a solver's frame was mirrored before the loop (frame N == physics step N); without a solver the head is the last simulated frame, so every sub-tick advances. */
		if (SubTickIndex > 0 || PreLoopSolver == nullptr)
		{
			++CadenceFrameNumber;
		}

		/**
		 * One CVD game-thread frame per sub-tick, which is one Cadence frame and one physics step, numbered with the server frame (this frame plus
		 * the Cadence tick offset) in the variable frame's encoding; none while a client's offset is unset. The predicted ticks run inside
		 * World->Tick here (FCadencePredictedTickBucket, TG_PrePhysics), and CVD stages do not nest, so the WorldTick stage holds the predicted step.
		 */
		TOptional<UE::Cadence::VD::FScopedGameThreadFrame> GameThreadTrackFrame;
		if (UE::Cadence::VD::IsGameThreadTrackEnabled())
		{
			const uint64 TrackServerFrame = GetCadenceServerFrameNumber(World);
			const int64 TrackStamp = (TrackServerFrame > 0) ? EncodeStamp(static_cast<int64>(TrackServerFrame), 0.0) : static_cast<int64>(INDEX_NONE);
			GameThreadTrackFrame.Emplace(*World, TrackStamp, UE::Cadence::VD::EGameThreadFrameKind::Forward);
			if (FCadenceVDFrameInfo* TrackFrameInfo = UE::Cadence::VD::GetOpenFrameInfo(*World))
			{
				TrackFrameInfo->CadenceFrameNumber = CadenceFrameNumber;
			}
		}

		if (InputBuffer)
		{
			if (!bIsClient)
			{
				/** Authority fires buffered replicated input before physics so server gameplay observes same input as client. */
				const UE::Cadence::VD::FScopedGameThreadStage ServerInputStage(TEXT("ServerInput"));
				InputBuffer->FireServerInputForFrame(CadenceFrameNumber);
			}
			else
			{
				/** Client fires other players' buffered input onto simulated proxies (proxy prediction). */
				const UE::Cadence::VD::FScopedGameThreadStage SimProxyInputStage(TEXT("SimProxyInput"));
				BeginInputDispatchCapture();
				InputBuffer->FireSimProxyInputForFrame(CadenceFrameNumber);
				EndInputDispatchCapture(CadenceFrameNumber);
			}
		}

		/** The physics clock before this sub-tick's World->Tick, for the steps its CVD frame info says the tick dispatched. */
		int32 TrackStepsBeforeTick = INDEX_NONE;
		double TrackCarrySeconds = 0.0;
		double TrackStepSeconds = 0.0;
		if (UE::Cadence::VD::GetOpenFrameInfo(*World) != nullptr && !ReadPhysicsClock(World, TrackStepsBeforeTick, TrackCarrySeconds, TrackStepSeconds))
		{
			TrackStepsBeforeTick = INDEX_NONE;
		}

		{
			const UE::Cadence::VD::FScopedGameThreadStage WorldTickStage(TEXT("WorldTick"));
			UE::Cadence::FCadencePerfScope WorldTickScope(&PerfCounters, UE::Cadence::EPerfPhase::WorldTick);
			World->Tick(LEVELTICK_All, (float)WorldTickDeltaSeconds);
		}
		if (ShouldStopForPredictsCircuitBreaker(World))
		{
			Disengage();
			return;
		}
		/** The step ran inline inside the physics tick group, so the result is already pulled; nothing to block on. */

		/** The sub-tick's clock on its CVD frame info. */
		if (FCadenceVDFrameInfo* TrackFrameInfo = UE::Cadence::VD::GetOpenFrameInfo(*World))
		{
			TrackFrameInfo->StepSeconds = FixedDeltaTime;
			TrackFrameInfo->FrameDt = World->DeltaTimeSeconds;
			TrackFrameInfo->HandlerDeltaSeconds = static_cast<float>(FixedDeltaTime);
			TrackFrameInfo->TimeSeconds = World->TimeSeconds;
			int32 TrackStepsAfterTick = 0;
			double CarrySecondsAfterTick = 0.0;
			double StepSecondsAfterTick = 0.0;
			if (TrackStepsBeforeTick != INDEX_NONE && ReadPhysicsClock(World, TrackStepsAfterTick, CarrySecondsAfterTick, StepSecondsAfterTick))
			{
				TrackFrameInfo->PhysicsStepsDispatched = TrackStepsAfterTick - TrackStepsBeforeTick;
				FillFrameInfoResultsState(*TrackFrameInfo, World, CarrySecondsAfterTick, StepSecondsAfterTick);
			}
		}

		/** Record what this sub-tick did to both counters, so a broken frame model can name the sub-tick rather than only the total. */
		if (PreLoopSolver != nullptr)
		{
			SubTickTraceScratch.Add(FCadenceSubTickTrace{ GFrameCounter, PreLoopSolver->GetCurrentFrame(),
				PreLoopSolver->GetMarshallingManager().GetExternalTimestamp_External() });
		}

		/** LOCAL input capture must happen AFTER World->Tick (recorder fires inside); not client-gated (listen-server needs its input in ring). */
		if (InputBuffer)
		{
			const UE::Cadence::VD::FScopedGameThreadStage CaptureInputStage(TEXT("CaptureInput"));
			InputBuffer->CaptureAndSendLocalInput(CadenceFrameNumber);
		}

		/** After World->Tick (physics result pulled, predicted ticks ran): the state the next frame starts from, so it is slot N+1, as FRewindData numbers frames. */
		if (StateCache)
		{
			const UE::Cadence::VD::FScopedGameThreadStage CaptureFrameStage(TEXT("CaptureFrame"));
			StateCache->CaptureFrame(CadenceFrameNumber + 1, static_cast<double>(CadenceFrameNumber + 1) * FixedDeltaTime);
		}

		/** On the world's CVD game-thread track, the tracked sources as this sub-tick leaves them, after the capture. */
		if (UE::Cadence::VD::IsGameThreadTrackEnabled())
		{
			if (const UCadenceStateCacheSubsystem* TrackStateCache = StateCache ? StateCache : ServerStateCache)
			{
				UE::Cadence::VD::TraceTrackedSourceParticles(*World, *TrackStateCache);
			}
		}
	}

	/** Render-only frame: the mirror named the next, unsimulated frame, but the head stays the last simulated one. */
	if (NumSubticks == 0 && PreLoopSolver != nullptr && PreLoopSolverFrame > 0)
	{
		CadenceFrameNumber = (uint64)(PreLoopSolverFrame - 1);
	}

	/** Log after loop: 1 CadenceFrame : 1 sub-tick : 1 physics step visible; [GFrame] is engine frame (advances on N==0). */
	if (GCadenceDebugLogSubticks != 0)
	{
		UE_CADENCE_LOG(Log, "CadenceFrame=%llu (Server=%llu) Subticks N=%d OuterDt=%.4f FixedDt=%.4f Unspent=%.4f%ls",
			CadenceFrameNumber, (CadenceFrameNumber + CurrentTickOffset), NumSubticks, OuterDt, FixedDeltaTime, UnspentTime, bClamped ? TEXT(" (clamped)") : TEXT(""));
		UE_CADENCE_LOG(Log, "CadenceFrame=%llu Dilation=%.4f N=%d (per-step dt fixed at %.4f)",
			CadenceFrameNumber, EffectiveDilation, NumSubticks, FixedDeltaTime);
	}

	/** Invariant: 1 sub-tick == 1 physics step == 1 Cadence frame; mismatch refuses resim and adjusts nothing. */
	bool bFrameModelIntact = true;
	if (PreLoopSolver != nullptr && NumSubticks > 0)
	{
		FPhysScene* PostLoopScene = World->GetPhysicsScene();
		Chaos::FPhysicsSolver* PostLoopSolver = PostLoopScene ? PostLoopScene->GetSolver() : nullptr;

		/** Same solver both sides or delta compares unrelated counters. */
		if (PostLoopSolver != nullptr && PostLoopSolver == PreLoopSolver)
		{
			const int32 SolverDelta = PostLoopSolver->GetCurrentFrame() - PreLoopSolverFrame;
			const int64 CadenceDelta = (int64)CadenceFrameNumber - (int64)PreLoopCadenceFrame;

			if (!bFrameModelCheckArmed)
			{
				/** Solver doesn't step during world startup (map load, connect, join); arm on first advance. */
				++FrameModelPreArmFrames;

				if (SolverDelta > 0)
				{
					bFrameModelCheckArmed = true;
					UE_CADENCE_LOG(Log, "Frame-model check armed: the solver began stepping this frame (%d step(s) for %d sub-tick(s)). %d earlier frame(s) ran before physics started and were not checked.",
						SolverDelta, NumSubticks, FrameModelPreArmFrames - 1);
				}
			}
			else
			{
				bFrameModelIntact = (SolverDelta == NumSubticks) && (CadenceDelta == (int64)NumSubticks - 1);

				if (!bFrameModelIntact)
				{
					UE_CADENCE_LOG(Error, "FRAME MODEL BROKEN: %d sub-tick(s) ran, but the solver advanced %d step(s) (expected %d) and the Cadence counter advanced %lld (expected %d). Refusing to resimulate this frame - frame numbers cannot be trusted to address physics history. Most likely the per-step dt disagrees with the solver's, or something outside Cadence advanced the solver.",
						NumSubticks, SolverDelta, NumSubticks, (long long)CadenceDelta, NumSubticks - 1);

					/** Per-sub-tick trace: the total cannot say WHICH sub-tick lost the step, and step (the marshalling timestamp) separates a step never dispatched from one dispatched but executed elsewhere. */
					FString Trace;
					int32 PreviousSolverFrame = PreLoopSolverFrame;
					int32 PreviousTimestamp = PreLoopExternalTimestamp;
					for (int32 TraceIndex = 0; TraceIndex < SubTickTraceScratch.Num(); ++TraceIndex)
					{
						const FCadenceSubTickTrace& Entry = SubTickTraceScratch[TraceIndex];
						Trace += FString::Printf(TEXT(" [%d] gframe=%llu solver=%d(%+d) pushed=%d(%+d)"),
							TraceIndex, (unsigned long long)Entry.GFrame,
							Entry.SolverFrameAfterTick, Entry.SolverFrameAfterTick - PreviousSolverFrame,
							Entry.ExternalTimestampAfterTick, Entry.ExternalTimestampAfterTick - PreviousTimestamp);
						PreviousSolverFrame = Entry.SolverFrameAfterTick;
						PreviousTimestamp = Entry.ExternalTimestampAfterTick;
					}
					UE_CADENCE_LOG(Error, "  sub-tick trace (preLoopSolver=%d, threadingMode=%d [2 == SingleThread], asyncResults=%d, paused=%d, asyncDt=%.8f, fixedDt=%.8f):%ls",
						PreLoopSolverFrame, (int32)PreLoopSolver->GetThreadingMode(),
						PreLoopSolver->IsUsingAsyncResults() ? 1 : 0, PreLoopSolver->IsPaused_External() ? 1 : 0,
						(double)PreLoopSolver->GetFixedDeltaTime(), FixedDeltaTime, *Trace);

					/** Ensure fires once per world (Error already logs every occurrence). */
					if (!bFrameModelEnsureFired)
					{
						bFrameModelEnsureFired = true;
						ensureMsgf(false, TEXT("Cadence frame model broken: subticks=%d solverDelta=%d cadenceDelta=%lld"),
							NumSubticks, SolverDelta, (long long)CadenceDelta);
					}
				}
			}
		}
	}

	/** A render-only frame received nothing (net receive happens only inside a sub-tick), so it has nothing to resimulate. */
	if (bFrameModelIntact && NumSubticks > 0)
	{
		/** No queued divergence may outlive the rings that could honour it; a change the server never confirmed, once overdue, joins the queue first. */
		if (UCadenceStateCacheSubsystem* ActiveStateCache = UCadenceStateCacheSubsystem::GetActiveFor(World))
		{
			ActiveStateCache->CorrectTimedOutPredictions(CadenceFrameNumber);
			ActiveStateCache->AgeOutPendingGTResims(ActiveStateCache->GetOldestRestorableFrame(CadenceFrameNumber + 1), CadenceFrameNumber + 1);
		}

		/** Cadence-owned CHAOS physics resim runs after forward sub-ticks (physics thread idle); correction lands next pull with ~1 sub-tick latency. */
		DrivePhysicsResim(World);
		if (ShouldStopForPredictsCircuitBreaker(World))
		{
			Disengage();
			return;
		}

		/** GT-native resim for tracked non-physics objects (separate layer, no solver/FRewindData). */
		DriveGameThreadResim(World);
	}

	FrameSettled.Broadcast();

	PublishDriverStats(World, NumSubticks);
}

void UCadenceSubsystem::EnsureInputRecordersConfigured(UWorld* World)
{
	check(IsInGameThread());
	if (World == nullptr)
	{
		return;
	}

	/** Trim recorder to oldest resimulable frame: bounds the trim contract UCadencePlayerInput documents. */
	const UCadenceStateCacheSubsystem* ResimulableCache = UCadenceStateCacheSubsystem::GetActiveFor(World);
	const uint64 OldestResimulable = ResimulableCache ? ResimulableCache->GetOldestRestorableFrame(CadenceFrameNumber + 1) : 0;

	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		APlayerController* PC = It->Get();
		if (PC == nullptr || !PC->IsLocalController())
		{
			continue;
		}

		UCadencePlayerInput* Recorder = Cast<UCadencePlayerInput>(PC->PlayerInput);
		if (Recorder == nullptr)
		{
			/** Player input not created yet (lazy init) or project uses different class; re-check every frame, not an error. */
			continue;
		}

		Recorder->SetRecordingActive(true);
		Recorder->SetPerfCounters(this, &PerfCounters);
		Recorder->TrimRecordedFramesBefore(OldestResimulable);
	}
}

void UCadenceSubsystem::SetInputRecordersResimulating(UWorld* World, bool bResimulating)
{
	check(IsInGameThread());
	if (World == nullptr)
	{
		return;
	}

	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		APlayerController* PC = It->Get();
		if (PC == nullptr || !PC->IsLocalController())
		{
			continue;
		}

		if (UCadencePlayerInput* Recorder = Cast<UCadencePlayerInput>(PC->PlayerInput))
		{
			if (bResimulating)
			{
				Recorder->BeginResimulation();
			}
			else
			{
				Recorder->EndResimulation();
			}
		}
	}
}

void UCadenceSubsystem::PublishDriverStats(UWorld* World, int32 NumSubticks)
{
	DriverStats.SubTicks = NumSubticks;
	DriverStats.UnspentTime = UnspentTime;

	/** Rolling one-second rate window counts both resim kinds: client redo-work is one event. */
	const double NowSeconds = FPlatformTime::Seconds();
	DriverStats.RateWindowResims += (uint64)DriverStats.PhysicsResims + (uint64)DriverStats.GameThreadResims;
	DriverStats.RateWindowSkippedResims += (uint64)DriverStats.SkippedGameThreadResims;
	DriverStats.RateWindowResimSeconds += DriverStats.LastResimWallSeconds;
	if (DriverStats.RateWindowStartTime == 0.0)
	{
		DriverStats.RateWindowStartTime = NowSeconds;
	}
	else if (const double Elapsed = NowSeconds - DriverStats.RateWindowStartTime; Elapsed >= 1.0)
	{
		DriverStats.ResimsPerSecond = (float)((double)DriverStats.RateWindowResims / Elapsed);
		DriverStats.SkippedResimsPerSecond = (float)((double)DriverStats.RateWindowSkippedResims / Elapsed);
		DriverStats.ResimShare = static_cast<float>(DriverStats.RateWindowResimSeconds / Elapsed);
		DriverStats.RateWindowStartTime = NowSeconds;
		DriverStats.RateWindowResims = 0;
		DriverStats.RateWindowSkippedResims = 0;
		DriverStats.RateWindowResimSeconds = 0.0;
	}

	/** CSV: Set (not Accumulate) per-frame values so captures can answer "what was the dilation on frame 4210". */
	CSV_CUSTOM_STAT(Cadence, SubTicks, DriverStats.SubTicks, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, UnspentMs, (float)(DriverStats.UnspentTime * 1000.0), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, Dilation, DriverStats.Dilation, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, TickOffset, (float)CurrentTickOffset, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, ResimsPerSecond, DriverStats.ResimsPerSecond, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, SkippedResimsPerSecond, DriverStats.SkippedResimsPerSecond, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, SkippedResims, DriverStats.SkippedGameThreadResims, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, ResimDepth, DriverStats.LastResimSpanFrames, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, GTResimFrames, DriverStats.GTResimFrames, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, DiscardedMs, (float)(DriverStats.DiscardedSeconds * 1000.0), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, StampOvershootFrames, (int32)DriverStats.TotalStampOvershootFrames, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, DroppedStepsSeen, (int32)DriverStats.TotalDroppedStepsSeen, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, ResimRejectedByGuard, (int32)DriverStats.TotalResimRejectedByGuard, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, ResimDeferredForBudget, (int32)DriverStats.TotalResimDeferredForBudget, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, CoalescedByBudgetFrames, (int32)DriverStats.TotalCoalescedByBudgetFrames, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, ResimBudgetOverruns, (int32)DriverStats.TotalResimBudgetOverruns, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, FrameBudgetMs, (float)(DriverStats.FrameBudgetSeconds * 1000.0), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, ResimBudgetMs, (float)(DriverStats.LastResimBudgetSeconds * 1000.0), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, GroupsCutAtBoundary, (int32)DriverStats.TotalGroupsCutAtBoundary, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, GroupsCutAtInputEdge, (int32)DriverStats.TotalGroupsCutAtInputEdge, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, GroupsCutAtTimeCap, (int32)DriverStats.TotalGroupsCutAtTimeCap, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, GroupsCutAtFrameCap, (int32)DriverStats.TotalGroupsCutAtFrameCap, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, GroupsForced, (int32)DriverStats.TotalGroupsForced, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, LocalEdgesFoldedOver, (int32)DriverStats.TotalLocalEdgesFoldedOver, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, ResimsFoldingEdges, (int32)DriverStats.TotalResimsFoldingEdges, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, CapturesInterpolated, (int32)DriverStats.TotalCapturesInterpolated, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, ResimStage, DriverStats.LastResimStage, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, ResimStageReason, DriverStats.LastStageReason, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, LandingLagFrames, (int32)DriverStats.LastLandingLagFrames, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, SlowMode, DriverStats.bSlowMode ? 1 : 0, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, ResimSlices, (int32)DriverStats.TotalResimSlices, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, ResimSpreads, (int32)DriverStats.TotalResimSpreads, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, ResimSpreadInFlight, DriverStats.bResimSpreadInFlight ? 1 : 0, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, SliceMs, (float)(DriverStats.LastSliceWallSeconds * 1000.0), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, ResimShare, DriverStats.ResimShare, ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, BaseFrameMs, (float)(DriverStats.BaseFrameSeconds * 1000.0), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(Cadence, ResimSpreadsPastLimit, (int32)DriverStats.TotalResimSpreadsPastLimit, ECsvCustomStatOp::Set);
	if (const UCadenceStateCacheSubsystem* HistoryStateCache = (World != nullptr && World->GetNetMode() == NM_Client) ? UCadenceStateCacheSubsystem::GetActiveFor(World) : nullptr)
	{
		CSV_CUSTOM_STAT(Cadence, HistoryHeldMs, (float)(HistoryStateCache->GetHistoryHeldSeconds() * 1000.0), ECsvCustomStatOp::Set);
	}

	const bool bClientWorld = World != nullptr && World->GetNetMode() == NM_Client;
	const bool bBudgetLog = bClientWorld && GCadenceDebugBudgetLog != 0;
	if (!bBudgetLog && (GCadenceDebugOnScreen == 0 || GEngine == nullptr))
	{
		return;
	}

	/** The breaker as it stands at the end of this frame. */
	verse::FClientCircuitBreakerState Breaker;
	const bool bBreaker = bClientWorld && Verse::CVarPredictsEnabled.GetValueOnAnyThread() && verse::FPredictsContextDelegates::GetClientCircuitBreakerState.IsBound() && verse::FPredictsContextDelegates::GetClientCircuitBreakerState.Execute(World, Breaker);
	if (bBudgetLog)
	{
		LogBudgetFrame(World, bBreaker ? &Breaker : nullptr);
	}
	if (GCadenceDebugOnScreen == 0 || GEngine == nullptr)
	{
		return;
	}

	/** One line per world keyed on stable PIE id so dedicated+2-clients each get own row (not overwritten). */
	const int32 MessageKey = 0x0CADE000 + UE::GetPlayInEditorID();
	const FCadenceDriverStats& S = DriverStats;
	GEngine->AddOnScreenDebugMessage(MessageKey, 1.1f, FColor::Cyan,
		FString::Printf(TEXT("[Cadence %s] f=%llu sf=%llu N=%d dil=%.2f%s off=%d%s | resim %.1f/s depth=%d steps=%d folded=%llu gtResim=%d slices=%d%s share=%.0f%% | allow=%.1fms bk=%.1f/%.1fms lvl=%.1f%s | tot pt=%llu gt=%llu clamp=%llu (%.0f ms lost)"),
			*CadenceWorldTag(World),
			(unsigned long long)CadenceFrameNumber,
			(unsigned long long)GetCadenceServerFrameNumber(World),
			S.SubTicks, S.Dilation, S.bClamped ? TEXT(" CLAMPED") : TEXT(""),
			CurrentTickOffset, bTickOffsetAssigned ? TEXT("") : TEXT("(unset)"),
			S.ResimsPerSecond, S.LastResimSpanFrames, S.LastResimGroupFrames.Num(), (unsigned long long)S.TotalCoalescedFrames, S.GTResimFrames,
			S.LastResimSlices, S.bResimSpreadInFlight ? TEXT("+") : TEXT(""), static_cast<double>(S.ResimShare) * 100.0,
			S.LastResimBudgetSeconds * 1000.0, bBreaker ? Breaker.SpentSeconds * 1000.0 : 0.0, bBreaker ? Breaker.BudgetSeconds * 1000.0 : 0.0, bBreaker ? Breaker.Level : 0.0, (bBreaker && Breaker.bTripped) ? TEXT(" TRIPPED") : TEXT(""),
			(unsigned long long)S.TotalPhysicsResims, (unsigned long long)S.TotalGameThreadResims,
			(unsigned long long)S.TotalClampedFrames, S.TotalDiscardedSeconds * 1000.0));
}

static const TCHAR* LexToString(ECadenceResimSliceStop Stop)
{
	switch (Stop)
	{
	case ECadenceResimSliceStop::ReachedHead: return TEXT("head");
	case ECadenceResimSliceStop::BudgetSpent: return TEXT("budget");
	case ECadenceResimSliceStop::ForcedFrames: return TEXT("forced");
	default: return TEXT("-");
	}
}

static const TCHAR* LexToString(ECadenceResimSpreadFinish Finish)
{
	switch (Finish)
	{
	case ECadenceResimSpreadFinish::LimitReached: return TEXT("limit");
	case ECadenceResimSpreadFinish::DeadlinePassed: return TEXT("deadline");
	case ECadenceResimSpreadFinish::NoGain: return TEXT("noGain");
	case ECadenceResimSpreadFinish::HeadNotRestorable: return TEXT("headNotRestorable");
	case ECadenceResimSpreadFinish::NotCheaper: return TEXT("notCheaper");
	default: return TEXT("plan");
	}
}

void UCadenceSubsystem::LogBudgetFrame(const UWorld* World, const verse::FClientCircuitBreakerState* Breaker)
{
	const FCadenceDriverStats& S = DriverStats;
	FCadenceBudgetLogTotals Now;
	Now.GameThreadResims = S.TotalGameThreadResims;
	Now.PhysicsResims = S.TotalPhysicsResims;
	Now.Skipped = S.TotalSkippedGameThreadResims;
	Now.Coalesced = S.TotalCoalescedFrames;
	Now.CoalescedByBudget = S.TotalCoalescedByBudgetFrames;
	Now.CutBoundary = S.TotalGroupsCutAtBoundary;
	Now.CutEdge = S.TotalGroupsCutAtInputEdge;
	Now.CutFrameCap = S.TotalGroupsCutAtFrameCap;
	Now.Interpolated = S.TotalCapturesInterpolated;
	Now.DeferredForBudget = S.TotalResimDeferredForBudget;
	Now.RejectedByGuard = S.TotalResimRejectedByGuard;
	Now.RejectedByCooldown = S.TotalResimRejectedByCooldown;
	Now.ServedBeforeAgeOut = S.TotalResimServedBeforeAgeOut;
	Now.Overruns = S.TotalResimBudgetOverruns;
	Now.Slices = S.TotalResimSlices;
	Now.Absorbed = S.TotalTargetsAbsorbed;
	Now.LeftForJudge = S.TotalTargetsHeld;
	Now.SpreadAborted = S.TotalResimSpreadAborted;
	Now.SpreadsPastLimit = S.TotalResimSpreadsPastLimit;
	Now.BreakerLevel = Breaker ? Breaker->Level : 0.0;
	Now.bBreakerTripped = Breaker ? Breaker->bTripped : false;
	/** A copy: the member is moved on before the line is written. */
	const FCadenceBudgetLogTotals Prev = BudgetLogPrev;
	auto Delta = [](uint64 A, uint64 B) -> unsigned long long { return static_cast<unsigned long long>(A >= B ? A - B : 0); };
	const unsigned long long Resims = Delta(Now.GameThreadResims, Prev.GameThreadResims);
	const unsigned long long PhysicsResims = Delta(Now.PhysicsResims, Prev.PhysicsResims);
	const unsigned long long Skipped = Delta(Now.Skipped, Prev.Skipped);
	const unsigned long long Waits = Delta(Now.DeferredForBudget, Prev.DeferredForBudget) + Delta(Now.RejectedByGuard, Prev.RejectedByGuard) + Delta(Now.RejectedByCooldown, Prev.RejectedByCooldown);
	const bool bBreakerChanged = Breaker != nullptr && (Breaker->bAbortedThisFrame || Now.bBreakerTripped != Prev.bBreakerTripped || !FMath::IsNearlyEqual(Now.BreakerLevel, Prev.BreakerLevel, 0.01));
	/** A slice of a ResimSpread and a ResimSpread dropped are events too: a flight shows as one line per frame. */
	const unsigned long long SliceEvents = Delta(Now.Slices, Prev.Slices) + Delta(Now.SpreadAborted, Prev.SpreadAborted) + Delta(Now.SpreadsPastLimit, Prev.SpreadsPastLimit);
	const bool bEvent = Resims > 0 || PhysicsResims > 0 || Skipped > 0 || Waits > 0 || SliceEvents > 0 || bBreakerChanged;
	BudgetLogPrev = Now;
	if (GCadenceDebugBudgetLog < 2 && !bEvent)
	{
		return;
	}
	/** The steps of the resim that reached the head this frame, or of the slice that ran in it. */
	const bool bStepsRan = Resims > 0 || Delta(Now.Slices, Prev.Slices) > 0;
	FString Groups;
	if (bStepsRan)
	{
		for (int32 Index = 0; Index < S.LastResimGroupFrames.Num(); ++Index)
		{
			Groups += FString::Printf(TEXT("%s%d"), Index > 0 ? TEXT(",") : TEXT(""), S.LastResimGroupFrames[Index]);
		}
	}
	/** One letter per step of the groups field, in order: what ended it (FCadenceDriverStats::LastResimGroupCuts). */
	FString Cuts;
	if (bStepsRan)
	{
		for (const TCHAR Cut : S.LastResimGroupCuts)
		{
			Cuts.AppendChar(Cut);
		}
	}
	const uint64 NowCycles = FPlatformTime::Cycles64();
	/** The guard timer arms after every resim; only with the guard on does it hold anything, so the field says 0 otherwise. */
	const double GuardLeftMs = (GCadenceResimGuardFromPerformanceCollapse != 0 && ResimGuardUntilCycles > NowCycles) ? static_cast<double>(ResimGuardUntilCycles - NowCycles) * FPlatformTime::GetSecondsPerCycle64() * 1000.0 : 0.0;
	/** The frames a ResimSpread in flight still has from its resume slot to the head. */
	const unsigned long long FramesLeft = (S.bResimSpreadInFlight && CadenceFrameNumber + 1 > S.ResimSpreadResumeFrame) ? static_cast<unsigned long long>(CadenceFrameNumber + 1 - S.ResimSpreadResumeFrame) : 0ull;
	/** Cadence's own time this frame: from the frame's start to here, less the world tick it ran inside. */
	const double CadenceFrameMs = (FrameBeginCycles != 0) ? FMath::Max(static_cast<double>(NowCycles - FrameBeginCycles) * FPlatformTime::GetSecondsPerCycle64() - S.LastWorldTickSeconds, 0.0) * 1000.0 : 0.0;
	UE_LOGF(LogCadence, Display, "CADENCEBUDGET|t=%.3f|f=%llu|dt=%.1f|resims=%llu|ptResims=%llu|skipped=%llu|depth=%d|steps=%d|groups=%ls|cuts=%ls|stage=%d|stageReason=%d|folded=%llu|byBudget=%llu|groupMaxDt=%.1f|cutBoundary=%llu|cutEdge=%llu|cutFrameCap=%llu|interp=%llu|landingLag=%llu|frameBudget=%.2f|allow=%.2f|stepWall=%.3f|deferBudget=%llu|guardHeld=%llu|guardLeftMs=%.1f|cooldownHeld=%llu|servedBeforeAgeOut=%llu|overruns=%llu|worldTickMs=%.2f|cadenceMs=%.2f|resimWallMs=%.2f|advFrames=%llu|heldTargets=%d|bkBudget=%.2f|bkSpent=%.2f|bkRemain=%.2f|bkLevel=%.2f|bkCap=%.0f|bkPressure=%.2f|bkAborted=%d|bkTripped=%d|coalesce=%d|guard=%d|slow=%d|resimSpread=%d|slices=%llu|slicesOfLast=%d|inFlight=%d|resume=%llu|sliceAllow=%.2f|sliceWall=%.2f|absorbed=%llu|leftForJudge=%llu|spreadAbort=%llu|baseFrameMs=%.2f|resimShare=%.3f|spreadFrames=%d|slicesAllowed=%d|framesLeft=%llu|lastSlice=%d|sliceEnd=%ls|spreadFinish=%ls|pastLimit=%llu",
		World->GetRealTimeSeconds(), (unsigned long long)CadenceFrameNumber, World->DeltaTimeSeconds * 1000.0,
		Resims, PhysicsResims, Skipped, Resims > 0 ? S.LastResimSpanFrames : 0, bStepsRan ? S.LastResimGroupFrames.Num() : 0, *Groups, *Cuts, Resims > 0 ? S.LastResimStage : 0, Resims > 0 ? S.LastStageReason : 0,
		Delta(Now.Coalesced, Prev.Coalesced), Delta(Now.CoalescedByBudget, Prev.CoalescedByBudget), Resims > 0 ? S.LastCoalesceStepSeconds * 1000.0 : 0.0,
		Delta(Now.CutBoundary, Prev.CutBoundary), Delta(Now.CutEdge, Prev.CutEdge), Delta(Now.CutFrameCap, Prev.CutFrameCap), Delta(Now.Interpolated, Prev.Interpolated), (unsigned long long)S.LastLandingLagFrames,
		S.FrameBudgetSeconds * 1000.0, S.LastResimBudgetSeconds * 1000.0, S.LastResimStepSeconds * 1000.0,
		Delta(Now.DeferredForBudget, Prev.DeferredForBudget),
		Delta(Now.RejectedByGuard, Prev.RejectedByGuard), GuardLeftMs, Delta(Now.RejectedByCooldown, Prev.RejectedByCooldown), Delta(Now.ServedBeforeAgeOut, Prev.ServedBeforeAgeOut), Delta(Now.Overruns, Prev.Overruns), S.LastWorldTickSeconds * 1000.0, CadenceFrameMs, S.LastResimWallSeconds * 1000.0, (unsigned long long)S.LastDeferAdvancedFrames, S.LastDeferHeldTargets,
		Breaker ? Breaker->BudgetSeconds * 1000.0 : -1.0, Breaker ? Breaker->SpentSeconds * 1000.0 : -1.0, Breaker ? Breaker->RemainingSeconds * 1000.0 : -1.0, Breaker ? Breaker->Level : -1.0, Breaker ? Breaker->Capacity : -1.0,
		Breaker ? UE::Cadence::ResimBudget::Pressure(Breaker->Level, Breaker->Capacity) : -1.0, (Breaker && Breaker->bAbortedThisFrame) ? 1 : 0, (Breaker && Breaker->bTripped) ? 1 : 0,
		GCadenceResimCoalescingEnable, GCadenceResimGuardFromPerformanceCollapse, S.bSlowMode ? 1 : 0,
		GCadenceResimSpreadEnable, Delta(Now.Slices, Prev.Slices), Resims > 0 ? S.LastResimSlices : 0, S.bResimSpreadInFlight ? 1 : 0, S.bResimSpreadInFlight ? static_cast<unsigned long long>(S.ResimSpreadResumeFrame) : 0ull,
		S.LastSliceAllowanceSeconds * 1000.0, S.LastSliceWallSeconds * 1000.0, Delta(Now.Absorbed, Prev.Absorbed), Delta(Now.LeftForJudge, Prev.LeftForJudge), Delta(Now.SpreadAborted, Prev.SpreadAborted),
		S.BaseFrameSeconds * 1000.0, S.ResimShare,
		S.bResimSpreadInFlight ? S.ResimSpreadFramesUsed : ((Resims > 0) ? S.LastResimSpreadFrames : 0), S.bResimSpreadInFlight ? S.ResimSpreadSlicesAllowed : ((Resims > 0) ? S.LastResimSpreadSlicesAllowed : 0), FramesLeft,
		S.bLastSliceWasLast ? 1 : 0, LexToString(S.LastSliceStop), (Resims > 0 && S.LastResimSlices > 1) ? LexToString(S.LastResimSpreadFinish) : TEXT("-"), Delta(Now.SpreadsPastLimit, Prev.SpreadsPastLimit));
#if CADENCE_PERF_COUNTERS
	/** Where the frame's resim time went, beside the line above: the rewind, the alignment step, the state cache's compare, the head restore of a slice, the resimulated steps and their recaptures; the not-cheaper counts are totals. */
	auto PhaseMs = [this](UE::Cadence::EPerfPhase Phase) { return UE::Cadence::FCadencePerfCounters::CyclesToMilliseconds(PerfCounters.Frame[static_cast<int32>(Phase)].Cycles); };
	UE_LOGF(LogCadence, Display, "CADENCEPHASES|f=%llu|rewindMs=%.4f|alignmentStepMs=%.4f|compareMs=%.4f|headRestoreMs=%.4f|stepsMs=%.4f|recaptureMs=%.4f|notCheaperStarts=%llu|notCheaperFinishes=%llu|",
		(unsigned long long)CadenceFrameNumber, PhaseMs(UE::Cadence::EPerfPhase::Rewind), PhaseMs(UE::Cadence::EPerfPhase::AlignmentStep), PhaseMs(UE::Cadence::EPerfPhase::Judge), PhaseMs(UE::Cadence::EPerfPhase::HeadRestore),
		PhaseMs(UE::Cadence::EPerfPhase::ResimFrame), PhaseMs(UE::Cadence::EPerfPhase::Recapture), (unsigned long long)S.TotalResimSpreadsNotCheaper, (unsigned long long)S.TotalResimSpreadNotCheaperFinishes);
#endif
}

namespace
{
	/** Brackets one replay: the state cache defers registry changes, local controllers report their input as externally replicated, and the engine input accumulators a replay feeds but never drains are put back. */
	class FCadenceResimScope
	{
	public:
		FCadenceResimScope(UWorld& World, UCadenceStateCacheSubsystem* InStateCache)
			: StateCache(InStateCache)
		{
			if (UCadenceStateCacheSubsystem* Cache = StateCache.Get())
			{
				Cache->SetResimInProgress(true);
				/** Before the rewind: what every tracked object shows now is what the correction must fade from. */
				Cache->BeginVisualCorrection();
			}

			for (FConstPlayerControllerIterator It = World.GetPlayerControllerIterator(); It; ++It)
			{
				APlayerController* PC = It->Get();
				if (PC == nullptr || !PC->IsLocalController())
				{
					continue;
				}

				Controllers.Add(FControllerSnapshot{ PC, PC->IsInputReplicatedExternally(), PC->RotationInput });

				/** Replayed input is input the server already has; no feature may send it again. */
				PC->SetInputReplicatedExternally(true);
				AddPawn(PC->GetPawn());
			}

			/** Other players' pawns too: re-fired remote input reaches them through the same accumulators. */
			if (const AGameStateBase* GameState = World.GetGameState())
			{
				for (const APlayerState* PS : GameState->PlayerArray)
				{
					AddPawn(PS ? PS->GetPawn() : nullptr);
				}
			}
		}

		~FCadenceResimScope()
		{
			bool bResimFedAccumulators = false;
			for (const FControllerSnapshot& Snapshot : Controllers)
			{
				if (APlayerController* PC = Snapshot.PC.Get())
				{
					bResimFedAccumulators |= (PC->RotationInput != Snapshot.RotationInput);
					PC->RotationInput = Snapshot.RotationInput;
					PC->SetInputReplicatedExternally(Snapshot.bInputReplicatedExternally);
				}
			}

			for (const FPawnSnapshot& Snapshot : Pawns)
			{
				if (APawn* Pawn = Snapshot.Pawn.Get())
				{
					bResimFedAccumulators |= (Pawn->Internal_GetPendingMovementInputVector() != Snapshot.PendingMovementInput)
						|| (Pawn->Internal_GetLastMovementInputVector() != Snapshot.LastMovementInput);
					RestoreMovementInput(*Pawn, Snapshot);
				}
			}

			/** ensure compiles out with DO_ENSURE, so shipping builds pay nothing but the compare. */
			ensureMsgf(!bResimFedAccumulators, TEXT("A Cadence replay fed APlayerController::RotationInput or APawn movement input, which only a forward tick drains; the replay's contributions were discarded. Input that is not consumed during a resim must not be processed during it."));

			if (UCadenceStateCacheSubsystem* Cache = StateCache.Get())
			{
				/** After the replay reached the present: the jump from what was shown becomes a fading render offset. */
				Cache->EndVisualCorrection();
				Cache->SetResimInProgress(false);
			}
		}

	private:
		struct FControllerSnapshot
		{
			TWeakObjectPtr<APlayerController> PC;
			bool bInputReplicatedExternally = false;
			FRotator RotationInput = FRotator::ZeroRotator;
		};

		struct FPawnSnapshot
		{
			TWeakObjectPtr<APawn> Pawn;
			FVector PendingMovementInput = FVector::ZeroVector;
			FVector LastMovementInput = FVector::ZeroVector;
		};

		void AddPawn(APawn* Pawn)
		{
			if (Pawn != nullptr && !Pawns.ContainsByPredicate([Pawn](const FPawnSnapshot& Snapshot) { return Snapshot.Pawn.Get() == Pawn; }))
			{
				Pawns.Add(FPawnSnapshot{ Pawn, Pawn->Internal_GetPendingMovementInputVector(), Pawn->Internal_GetLastMovementInputVector() });
			}
		}

		static void RestoreMovementInput(APawn& Pawn, const FPawnSnapshot& Snapshot)
		{
			/** Consume copies pending into last and zeroes pending, so last is rebuilt through it before pending is re-added. */
			Pawn.Internal_ConsumeMovementInputVector();
			Pawn.Internal_AddMovementInput(Snapshot.LastMovementInput, /*bForce*/ true);
			Pawn.Internal_ConsumeMovementInputVector();
			Pawn.Internal_AddMovementInput(Snapshot.PendingMovementInput, /*bForce*/ true);
		}

		TWeakObjectPtr<UCadenceStateCacheSubsystem> StateCache;
		TArray<FControllerSnapshot> Controllers;
		TArray<FPawnSnapshot> Pawns;
	};
}

void UCadenceSubsystem::SyncPhysicsResimOwnership(UWorld* World, Chaos::FPhysicsSolver* Solver)
{
	check(IsInGameThread());

	/** Claim keyed on this subsystem, so Release only gives back our own; the fixed sub-tick model alone drives the physics resim from the game thread, the variable frame leaves it to the physics thread. */
	const bool bPhysicsResimEnabled = GCadenceCoupledPhysics != 0 && EngagedFrameModel != ECadenceFrameModel::VariableFrame;
	if (Solver->GetResimulationManager().IsDrivenBy(this) != bPhysicsResimEnabled)
	{
		bool bTransitioned = true;
		if (bPhysicsResimEnabled)
		{
			bTransitioned = Solver->GetResimulationManager().AcquireDriver(this);
		}
		else
		{
			Solver->GetResimulationManager().ReleaseDriver(this);
		}

		/** Log ownership transitions: definitive proof of which path owns physics resim. */
		if (bTransitioned)
		{
			UE_CADENCE_LOG(Log, "Physics resim ownership %ls by Cadence (stock PT resim %ls)",
				bPhysicsResimEnabled ? TEXT("ACQUIRED") : TEXT("RELEASED"),
				bPhysicsResimEnabled ? TEXT("now SUPPRESSED - only the Cadence GT driver can drive the physics resim") : TEXT("now ACTIVE - stock PT resim restored"));
		}
	}

	/** A game-thread divergence can only step physics if the solver records history, which otherwise only physics replication or a NetworkPhysicsComponent turns on. The async solver may still be stepping the last dispatch, which the capture must not race. */
	if (bPhysicsResimEnabled && Solver->GetRewindData() == nullptr)
	{
		Solver->WaitOnPendingTasks_External();
		Solver->EnableRewindCapture(HistoryBudget.StepRecords);
		bRewindCaptureEnabledByCadence = true;
		bRewindCaptureFresh = true;
		UE_CADENCE_LOG(Log, "Enabled physics rewind capture (%d frames) so game-thread resims also step physics (cadence.CoupledPhysics)", HistoryBudget.StepRecords);
	}
	else if (bPhysicsResimEnabled && bRewindCaptureEnabledByCadence && !bRewindCaptureFresh && Solver->GetRewindData() != nullptr)
	{
		/** Cadence's rewind history from an earlier engagement or budget holds another step's frames at another size: it starts over for this one. */
		Solver->WaitOnPendingTasks_External();
		Solver->EnableRewindCapture(HistoryBudget.StepRecords);
		bRewindCaptureFresh = true;
		UE_CADENCE_LOG(Log, "Physics rewind capture started over (%d frames) for the engaged history budget", HistoryBudget.StepRecords);
	}

	/** Declare before recording this frame's history; retract (never just skip) whenever nothing will replay these bodies, or a stale FullResim classification HardDesyncs them. */
	if (bPhysicsResimEnabled)
	{
		DeclareGameThreadDrivenBodies(World, Solver);
	}
	else if (!DeclaredFullResimObjects.IsEmpty() || DeclaredFullResimSolver != nullptr)
	{
		ReleaseFullResimDeclaration(Solver);
	}
}

void UCadenceSubsystem::DrivePhysicsResim(UWorld* World)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Cadence_DrivePhysicsResim);
	UE::Cadence::FCadencePerfScope PhysicsResimScope(&PerfCounters, UE::Cadence::EPerfPhase::PhysicsResim);

	check(IsInGameThread());

	/** Re-entrance guard: GT task during PT wait would run against rewound state. */
	if (!ensureMsgf(!bInResimDrive, TEXT("Cadence physics resim driver re-entered while a resim was already in progress")))
	{
		return;
	}
	TGuardValue<bool> ResimDriveGuard(bInResimDrive, true);

	/** Ownership synced at RunFixedTicks top (before sub-ticks); no-op if Cadence does not own it. */
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	Chaos::FPhysicsSolver* Solver = PhysScene ? PhysScene->GetSolver() : nullptr;
	if (Solver == nullptr || !Solver->GetResimulationManager().IsDrivenBy(this))
	{
		return;
	}

	const bool bLog = GCadenceDebugLogPhysicsResim != 0;
	const bool bReport = UE::Cadence::Reports::IsEnabled();
	const uint64 ResimStartCycles = bReport ? FPlatformTime::Cycles64() : 0;

	/** Every tracked object's head pose before the rewind, so the report can say how far the resim moved each one. */
	if (FCadenceResimReportScratch* ReportScratch = UpdateResimReportScratch(ResimReportScratch, bReport))
	{
		ReportScratch->HeadStatesBefore.Reset();
		if (UCadenceStateCacheSubsystem* HeadCache = UCadenceStateCacheSubsystem::GetActiveFor(World))
		{
			HeadCache->ReadTrackedStates(ReportScratch->HeadStatesBefore);
		}
	}

	if (UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World))
	{
		/** Frame-only request, like a GT-only divergence: attributed to the last simulated frame, so it min-merges with any request made while that frame was stepped. Counted from the last forced resim since a frame advances several sub-ticks at once. */
		const int32 ForceResimInterval = GCadenceDebugForceResimInterval;
		const uint64 ForceResimDepth = static_cast<uint64>(FMath::Max(1, GCadenceDebugForceResimDepth));
		if (ForceResimInterval > 0 && World->GetNetMode() == NM_Client && CadenceFrameNumber > ForceResimDepth
			&& CadenceFrameNumber >= DebugLastForcedResimFrame + static_cast<uint64>(ForceResimInterval))
		{
			DebugLastForcedResimFrame = CadenceFrameNumber;
			Solver->GetResimulationManager().RequestResimFrame_External(static_cast<int32>(CadenceFrameNumber - ForceResimDepth));

			if (bLog)
			{
				UE_CADENCE_LOG(Log, "CadenceFrame=%llu FORCED physics resim from step %llu (cadence.Debug.ForceResimInterval=%d)",
					(unsigned long long)CadenceFrameNumber, (unsigned long long)(CadenceFrameNumber - ForceResimDepth), ForceResimInterval);
			}
		}

		/** Visibility over efficiency: a game-thread-only divergence also resimulates physics, so game-thread-driven bodies take their replayed writes and every resim shows up in CVD. */
		const int32 GameThreadResimFrame = StateCache->PeekEarliestPendingGTResimFrame();
		if (GameThreadResimFrame != INDEX_NONE && CanResimGameThread(World, (uint64)GameThreadResimFrame))
		{
			/** Frame L itself: cache[L] and FRewindData frame L are both the state step L starts from. */
			Solver->GetResimulationManager().RequestResimFrame_External(GameThreadResimFrame);
			if (bLog)
			{
				UE_CADENCE_LOG(Log, "CadenceFrame=%llu game-thread divergence at lf=%d requested a physics resim from step %d (cadence.CoupledPhysics)",
					(unsigned long long)CadenceFrameNumber, GameThreadResimFrame, GameThreadResimFrame);
			}
		}
	}

	/** Query the replayable range; ResimStep is clamped by Begin if push-data history is insufficient; must reach head frame. */
	int32 ResimStep = INDEX_NONE;
	int32 LastStep = INDEX_NONE;
	if (!Solver->GetResimulationManager().QueryResimRange_External(ResimStep, LastStep))
	{
		/** No resim range this frame. Absence of "Physics resim DRIVEN" below is the signal that no resim ran. */
		return;
	}

	/** A game-thread divergence earlier than the resim's step joins it from its own frame, so both halves share one rewind point. */
	const int32 PhysicsResimStep = ResimStep;
	const UCadenceStateCacheSubsystem* PendingStateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);
	const int32 GameThreadResimFrame = PendingStateCache ? PendingStateCache->PeekEarliestPendingGTResimFrame() : INDEX_NONE;

	/** Frame L itself: cache[L] and FRewindData frame L are both the state step L starts from. Begin clamps it to the recorded history. */
	if (GameThreadResimFrame != INDEX_NONE && GameThreadResimFrame < ResimStep && CanResimGameThread(World, (uint64)GameThreadResimFrame))
	{
		if (bLog)
		{
			UE_CADENCE_LOG(Log, "CadenceFrame=%llu game-thread divergence at lf=%d pulls the pending physics resim back from step %d",
				(unsigned long long)CadenceFrameNumber, GameThreadResimFrame, ResimStep);
		}
		ResimStep = GameThreadResimFrame;
	}

	/** Begin can refuse if frame outside rewind history; a pulled-back start falls back to the physics resim's own, which the query validated, and the game-thread targets wait for their own resim. */
	bool bBegun = Solver->GetResimulationManager().BeginResimulation_External(ResimStep, LastStep);
	if (!bBegun && ResimStep != PhysicsResimStep)
	{
		ResimStep = PhysicsResimStep;
		bBegun = Solver->GetResimulationManager().BeginResimulation_External(ResimStep, LastStep);
	}
	if (!bBegun)
	{
		if (bLog)
		{
			UE_CADENCE_LOG(Warning, "CadenceFrame=%llu Physics resim REFUSED at Begin (CanRewind/AllowRewind false) for step %d..%d",
				(unsigned long long)CadenceFrameNumber, ResimStep, LastStep);
		}
		return;
	}

	/** The head is the last simulated frame, and the physics resim must end on it: frame N is step N. */
	ensureMsgf((uint64)LastStep == CadenceFrameNumber, TEXT("Cadence physics resim ends at step %d but the head frame is %llu"), LastStep, (unsigned long long)CadenceFrameNumber);
	const uint64 PhysicsResimStartCycles = FPlatformTime::Cycles64();

	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);

	/** Opened before the game-thread rewind, whose restores already call out into gameplay. */
	TOptional<FCadenceResimScope> ResimScope;
	if (CanResimGameThread(World, (uint64)ResimStep))
	{
		ResimScope.Emplace(*World, StateCache);
	}

	/** Replay GT interleaved with physics steps; marshal ordinary writes to overlays via Begin/EndExternalResimFrame. */
	FCadenceGameThreadResimContext ResimContext;
	bool bResimGameThread = false;
	if (ResimScope.IsSet())
	{
		TArray<FCadenceGTResimTarget> Targets;
		TakeTargetsForPhysicsResim(*StateCache, (uint64)ResimStep, Targets);

		bResimGameThread = BeginGameThreadResim(World, (uint64)ResimStep, /*bPhysicsRewound*/ true, Targets, ResimContext);
		if (bResimGameThread)
		{
			if (GCadenceDebugLogGTResim != 0)
			{
				UE_CADENCE_LOG(Log, "CadenceFrame=%llu GT replay INTERLEAVED with physics resim: rewound %d actor(s) to lf=%llu, replaying %llu..%llu, %d corrected, %d skipped, input re-fired for %ls",
					(unsigned long long)ResimContext.LiveHeadFrame, ResimContext.ResimObjects.Num(), (unsigned long long)ResimStep,
					(unsigned long long)ResimStep, (unsigned long long)ResimContext.LiveHeadFrame, ResimContext.NumCorrections, ResimContext.NumSkipped,
					*DescribeResimPlayers(ResimContext.ResimPlayers));
			}
		}
		else
		{
			/** Nothing rewound: empty set would be full World->Tick; decline (GT has no frame to disagree about); re-queue drained targets. */
			if (!Targets.IsEmpty())
			{
				StateCache->RequeuePendingGTResims(Targets);
			}

			/** Nothing tracked and nothing queued is the ordinary physics-only case - a pawn corrected entirely by the Chaos resim registers nothing with the state cache - so only a skipped actor or a re-queued correction means something that was expected to replay did not. */
			if (ResimContext.NumSkipped == 0 && Targets.IsEmpty())
			{
				UE_CADENCE_LOG(Verbose, "CadenceFrame=%llu GT replay stood down at lf=%llu: no tracked non-physics actors and no player input to re-fire, so the physics resim is the whole correction.",
					(unsigned long long)CadenceFrameNumber, (unsigned long long)ResimStep);
			}
			else
			{
				UE_CADENCE_LOG(Warning, "CadenceFrame=%llu GT replay DECLINED at lf=%llu: the rewind restored 0 of %d tracked actor(s) (no cached state at that frame). %d correction(s) re-queued; the physics resim proceeds alone.",
					(unsigned long long)CadenceFrameNumber, (unsigned long long)ResimStep, ResimContext.NumSkipped, Targets.Num());
			}

			ResimScope.Reset();
		}
	}

	/** Without this the resim below looks the same either way: it steps recorded push data alone, and no input re-fires. */
	if (bLog && !bResimGameThread)
	{
		UE_CADENCE_LOG(Log, "CadenceFrame=%llu GT replay did NOT join the physics resim from step %d: %ls",
			(unsigned long long)CadenceFrameNumber, ResimStep,
			CanResimGameThread(World, (uint64)ResimStep)
				? TEXT("nothing to replay (no tracked actor restored and no player input to re-fire)")
				: TEXT("cannot replay (cadence.ClientPrediction 0, not a client, state cache inactive, or the resim starts at frame 0 / ahead of the head frame)"));
	}

	/** Suppress input recording for replay; pair release on all exits (see SetInputRecordersResimulating). */
	if (bResimGameThread)
	{
		SetInputRecordersResimulating(World, true);
	}
	ON_SCOPE_EXIT
	{
		if (bResimGameThread)
		{
			SetInputRecordersResimulating(World, false);
		}
	};

	if (bResimGameThread)
	{
		/** MUST detach proxies from parked forward producer after rewind but before BeginExternalResimFrame: rewind dirtied them in the forward buffer, but parked buffer silently skips pinned proxies; detaching re-opens them for resim buffer with pending writes intact. */
		DetachTrackedProxiesFromForwardProducer(Solver, ResimContext.StateCache, ResimContext.ResimObjects);

		/** Same for bodies the replayed input drives: a pinned proxy would silently drop the fresh forces. */
		DetachObservedInputBodiesFromForwardProducer(Solver, static_cast<uint64>(ResimStep), static_cast<uint64>(LastStep));
	}

	for (int32 Step = ResimStep; Step <= LastStep; ++Step)
	{
		if (bResimGameThread)
		{
			Solver->GetResimulationManager().BeginStepMarshalling_External(Step);

			/** Cadence frame == solver frame (1:1 pairing), so the step IS the frame to replay; its recapture restores any object whose slot holds server state. */
			ResimGameThreadFrame(ResimContext, (uint64)Step, ResimContext.ResimPlayers);

			/** EVERY replayed frame: the step applies the recorded push data first, so the overlay must be re-dirtied here to win over it. */
			MarkResimBodiesDirtyForMarshalling(ResimContext);
			MarkObservedInputBodiesDirtyForMarshalling(Solver, static_cast<uint64>(Step));

			Solver->GetResimulationManager().EndStepMarshalling_External(Step);
		}

		/** After the marshalling bracket, not inside it: the advance consumes what the bracket captured. */
		Solver->GetResimulationManager().ResimulateStep_External(Step, /*bFirst*/ Step == ResimStep);
	}

	if (bResimGameThread)
	{
		/** Guard, empty while the head equals LastStep (ensured above): trailing GT frames with no physics step re-fire as a GT-only resim would. */
		FCadenceResimSliceEnd UnusedSliceEnd;
		ResimGameThreadToHead(ResimContext, (uint64)LastStep + 1, FCadenceResimAllowance(), UnusedSliceEnd);

		/** Signal DriveGameThreadResim (runs next) not to replay again. */
		bGameThreadResimDrivenByPhysicsThisFrame = true;
	}

	Solver->GetResimulationManager().EndResimulation_External();

	if (bResimGameThread)
	{
		EndGameThreadResim(ResimContext);
		ResimScope.Reset();
		if (bReport)
		{
			ReportResim(World, static_cast<uint64>(ResimStep), ResimContext.LiveHeadFrame, (LastStep - ResimStep) + 1, ResimContext.NumCorrections, ResimStartCycles, ResimContext.StateCache, *ResimReportScratch, /*bSkipped*/ false);
		}

		if (bLog && ResimContext.NumReassertedBodies > 0)
		{
			UE_CADENCE_LOG(Log, "CadenceFrame=%llu Resim re-assert: pushed %d body/bodies of %d object(s) on %d step(s)",
				(unsigned long long)CadenceFrameNumber, ResimContext.NumReassertedBodies, ResimContext.NumReassertedObjects, ResimContext.NumReassertSteps);
		}
	}
	else if (StateCache != nullptr)
	{
		/** Without a game-thread replay the resim stepped recorded writes that may predate a correction, so put tracked bodies back on their head pose. */
		TArray<UObject*> TrackedObjects;
		StateCache->GetTrackedObjects(TrackedObjects);
		const int32 NumPushed = StateCache->PushPhysicsBodies(TrackedObjects);
		if (bLog && NumPushed > 0)
		{
			UE_CADENCE_LOG(Log, "CadenceFrame=%llu physics resim ran without a game-thread replay: re-pushed %d tracked body/bodies at head",
				(unsigned long long)CadenceFrameNumber, NumPushed);
		}
	}

	/** Count here not at request: declined requests would overstate resim rate. */
	++DriverStats.PhysicsResims;
	++DriverStats.TotalPhysicsResims;
	DriverStats.LastResimSpanFrames = (LastStep - ResimStep) + 1;
	DriverStats.MaxResimSpanFrames = FMath::Max(DriverStats.MaxResimSpanFrames, DriverStats.LastResimSpanFrames);
	DriverStats.SumResimSpanFrames += DriverStats.LastResimSpanFrames;
	/** The frame's resim time, as the game-thread driver records its own: the game-thread frames replayed between the physics steps are in it. */
	DriverStats.LastResimWallSeconds = static_cast<double>(FPlatformTime::Cycles64() - PhysicsResimStartCycles) * FPlatformTime::GetSecondsPerCycle64();

	if (bLog)
	{
		/** This line proves Cadence GT driver (not stock PT resim) resimulated the misprediction. */
		UE_CADENCE_LOG(Log, "CadenceFrame=%llu Physics resim DRIVEN by Cadence GT: replayed steps %d..%d (%d frames, ending at solver frame %d)",
			(unsigned long long)CadenceFrameNumber, ResimStep, LastStep, (LastStep - ResimStep) + 1, Solver->GetCurrentFrame());
	}
}

void UCadenceSubsystem::InstallMovementHandler(UWorld* World)
{
	check(IsInGameThread());

	if (World == nullptr || ReplicatedMovementHandler.IsValid())
	{
		return;
	}

	LLM_SCOPE_BYTAG(Cadence_Simulation);
	ReplicatedMovementHandler = MakeUnique<FCadenceReplicatedMovementHandler>(*this, *World->GetSubsystem<UCadenceStateCacheSubsystem>());
	World->SetReplicatedMovementHandler(ReplicatedMovementHandler.Get());
}

void UCadenceSubsystem::ReleaseMovementHandler(UWorld* World)
{
	check(IsInGameThread());

	/** Clear world BEFORE reset: reverse order leaves world pointing at freed memory. */
	if (World != nullptr && ReplicatedMovementHandler.IsValid())
	{
		World->ClearReplicatedMovementHandler(ReplicatedMovementHandler.Get());
	}
	ReplicatedMovementHandler.Reset();
}

bool UCadenceSubsystem::IsResimulatingFrame(const UWorld* World)
{
	if (World == nullptr)
	{
		return false;
	}
	const UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>();
	return Cadence != nullptr && Cadence->bResimulatingFrame;
}

void UCadenceSubsystem::OrderAfterLocalInput(FTickFunction& TickFunction)
{
	check(IsInGameThread());

	if (!InputOrderedTicks.ContainsByPredicate([&TickFunction](const FCadenceInputOrderedTick& Ordered) { return Ordered.TickFunction == &TickFunction; }))
	{
		FCadenceInputOrderedTick& Ordered = InputOrderedTicks.AddDefaulted_GetRef();
		Ordered.TickFunction = &TickFunction;
	}

	/** Ordered at once rather than at the next outer frame, so a tick added mid-frame already waits for input on its first run. */
	RefreshInputTickOrdering();
}

void UCadenceSubsystem::RemoveInputOrdering(FTickFunction& TickFunction)
{
	check(IsInGameThread());

	const int32 Index = InputOrderedTicks.IndexOfByPredicate([&TickFunction](const FCadenceInputOrderedTick& Ordered) { return Ordered.TickFunction == &TickFunction; });
	if (Index != INDEX_NONE)
	{
		SyncInputOrdering(InputOrderedTicks[Index], TConstArrayView<APlayerController*>());
		InputOrderedTicks.RemoveAt(Index);
	}
}

void UCadenceSubsystem::RefreshInputTickOrdering()
{
	UWorld* World = GetWorld();
	TArray<APlayerController*, TInlineAllocator<4>> LocalControllers;
	if (bRunning && World != nullptr)
	{
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			APlayerController* PC = It->Get();
			if (PC != nullptr && PC->IsLocalController())
			{
				LocalControllers.Add(PC);
			}
		}
	}

	for (FCadenceInputOrderedTick& Ordered : InputOrderedTicks)
	{
		SyncInputOrdering(Ordered, LocalControllers);
	}
}

void UCadenceSubsystem::SyncInputOrdering(FCadenceInputOrderedTick& Ordered, TConstArrayView<APlayerController*> LocalControllers)
{
	LLM_SCOPE_BYTAG(Cadence_Simulation);
	for (int32 Index = Ordered.Controllers.Num() - 1; Index >= 0; --Index)
	{
		APlayerController* PC = Ordered.Controllers[Index].Get();
		if (PC == nullptr || !LocalControllers.Contains(PC))
		{
			if (PC != nullptr)
			{
				Ordered.TickFunction->RemovePrerequisite(PC, PC->PrimaryActorTick);
			}
			Ordered.Controllers.RemoveAtSwap(Index);
		}
	}

	for (APlayerController* PC : LocalControllers)
	{
		if (!Ordered.Controllers.Contains(PC))
		{
			Ordered.TickFunction->AddPrerequisite(PC, PC->PrimaryActorTick);
			Ordered.Controllers.Add(PC);
		}
	}
}

bool UCadenceSubsystem::CanResimGameThread(UWorld* World, uint64 FirstResimFrame) const
{
	check(IsInGameThread());

	/** Every precondition knowable before attempting rewind; must agree with Begin to avoid single-half-rewind defect. */
	if (GCadenceClientPrediction == 0 || World == nullptr || World->GetNetMode() != NM_Client)
	{
		return false;
	}

	if (UCadenceStateCacheSubsystem::GetActiveFor(World) == nullptr)
	{
		return false;
	}

	/** Nothing is ever captured into slot 0: capture fills slot N+1 after frame N. */
	if (FirstResimFrame == 0)
	{
		return false;
	}

	/** Nothing to replay forward of physics correction. */
	if (CadenceFrameNumber < FirstResimFrame)
	{
		return false;
	}

	return true;
}

void UCadenceSubsystem::TakeTargetsForPhysicsResim(UCadenceStateCacheSubsystem& StateCache, uint64 FirstResimFrame, TArray<FCadenceGTResimTarget>& OutTargets)
{
	check(IsInGameThread());

	/** Same rewind point for both halves for coherent interleave; every drained divergence at or after it is served by the slots this replay reads. */
	StateCache.TakePendingGTResims(OutTargets);

	/** A divergence at L is served by a replay starting at L or earlier. Older ones go back on the queue and are owed a game-thread resim this same frame, so none can starve behind a physics resim that never reaches back to them. */
	TArray<FCadenceGTResimTarget> TooOldToApply;
	for (int32 Index = OutTargets.Num() - 1; Index >= 0; --Index)
	{
		if (OutTargets[Index].LocalFrame < FirstResimFrame)
		{
			TooOldToApply.Add(OutTargets[Index]);
			OutTargets.RemoveAtSwap(Index, EAllowShrinking::No);
		}
	}

	if (!TooOldToApply.IsEmpty())
	{
		StateCache.RequeuePendingGTResims(TooOldToApply);
		bGameThreadResimOwedAfterPhysics = true;

		UE_CADENCE_LOG(Warning, "GT replay starts at lf=%llu but %d queued correction(s) target an earlier frame (the resim start was clamped forward). Re-queued for a game-thread resim after this one.",
			(unsigned long long)FirstResimFrame, TooOldToApply.Num());
	}
}

bool UCadenceSubsystem::BeginGameThreadResim(UWorld* World, uint64 FirstResimFrame, bool bPhysicsRewound, TConstArrayView<FCadenceGTResimTarget> Targets, FCadenceGameThreadResimContext& OutContext, ECadenceCaptureView View, bool bContinuesResimSpread)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Cadence_ResimRewind);
	check(IsInGameThread());

	if (!CanResimGameThread(World, FirstResimFrame))
	{
		return false;
	}

	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);

	/** Slot N is the state frame N starts from, so the first replayed frame is the one rewound to. */
	const uint64 RewindFrame = FirstResimFrame;
	OutContext.FirstResimFrame = FirstResimFrame;

	/** Replay set IS restored set (not full tracked set): an unrestored object replays from head state, records as corrected history. */
	TArray<UObject*> SkippedObjects;
	StateCache->RewindAllToFrame(RewindFrame, OutContext.ResimObjects, SkippedObjects, CadenceFrameNumber + 1, View);
	OutContext.bFromClientState = View == ECadenceCaptureView::ClientAtCapture;
	OutContext.bToClientStateStart = false;
	OutContext.ResimObjectSet.Reset();
	OutContext.ResimObjectSet.Append(OutContext.ResimObjects);

	GatherResimPlayers(World, StateCache, OutContext.ResimObjects, bPhysicsRewound, OutContext.ResimPlayers);

	OutContext.World = World;
	OutContext.StateCache = StateCache;
	OutContext.InputBuffer = World->GetSubsystem<UCadenceInputSubsystem>();
	OutContext.bVariableFrame = (EngagedFrameModel == ECadenceFrameModel::VariableFrame);
	OutContext.FixedDeltaTime = OutContext.bVariableFrame ? LastVariableFrameDt : FrameFixedDeltaTime;
	OutContext.LiveHeadFrame = CadenceFrameNumber;
	OutContext.FirstResimFrame = FirstResimFrame;
	OutContext.bPhysicsRewound = bPhysicsRewound;
	OutContext.NumCorrections = Targets.Num();
	OutContext.NumSkipped = SkippedObjects.Num();
	OutContext.UnrestoredObjects = SkippedObjects;
	OutContext.NumRefusedRestores = StateCache->GetNumRestoresRefusedByLastRewind();
	OutContext.NewestLandedFrames.Reset();
	if (OutContext.bVariableFrame && !bPhysicsRewound && GCadenceResimCoalescingEnable != 0)
	{
		StateCache->BeginCoalescedResim(Targets, RewindFrame, CadenceFrameNumber, OutContext.NewestLandedFrames, bContinuesResimSpread);
	}

	/** With nothing tracked and nothing queued, a replay of input alone is safe: the resim restores the bodies it drives, and their recorded forces must not outlive a corrected input. */
	const bool bResimInputOnly = OutContext.ResimObjects.IsEmpty() && SkippedObjects.IsEmpty() && Targets.IsEmpty() && !OutContext.ResimPlayers.IsEmpty();
	return !OutContext.ResimObjects.IsEmpty() || bResimInputOnly;
}

int32 UCadenceSubsystem::FindLocalPlayerIdForInputOrder(const UWorld* World) const
{
	if (World == nullptr || World->GetNetMode() != NM_Client)
	{
		return INDEX_NONE;
	}
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		const APlayerController* PC = It->Get();
		const UCadencePlayerInput* Recorder = (PC != nullptr && PC->IsLocalController()) ? Cast<UCadencePlayerInput>(PC->PlayerInput) : nullptr;
		const APlayerState* PS = (PC != nullptr) ? PC->PlayerState.Get() : nullptr;
		/** Only a recorder that dispatches tells when the local input has been raised. */
		if (Recorder != nullptr && Recorder->IsRecordingEnabled() && PS != nullptr && UE::Cadence::IsAssignedPlayerId(PS->GetPlayerId()))
		{
			return PS->GetPlayerId();
		}
	}
	return INDEX_NONE;
}

void UCadenceSubsystem::FireForwardRemoteInput(UCadenceInputSubsystem& InputBuffer, uint64 Frame, const FCadenceStepSpan* Span)
{
	InputOrderLocalPlayerId = FindLocalPlayerIdForInputOrder(GetWorld());
	const bool bOrdered = InputOrderLocalPlayerId != INDEX_NONE;
	BeginInputDispatchCapture();
	InputBuffer.FireSimProxyInputForFrame(Frame, Span, bOrdered ? ECadenceRemoteInputOrder::BeforeLocal : ECadenceRemoteInputOrder::All, InputOrderLocalPlayerId);
	EndInputDispatchCapture(Frame);
	RemoteInputAfterLocal.bPending = bOrdered;
	RemoteInputAfterLocal.bHasSpan = Span != nullptr;
	RemoteInputAfterLocal.Frame = Frame;
	RemoteInputAfterLocal.Span = (Span != nullptr) ? *Span : FCadenceStepSpan();
}

void UCadenceSubsystem::FireRemoteInputAfterLocal()
{
	if (!RemoteInputAfterLocal.bPending)
	{
		return;
	}
	RemoteInputAfterLocal.bPending = false;
	UWorld* World = GetWorld();
	UCadenceInputSubsystem* InputBuffer = (bRunning && World != nullptr) ? World->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	if (InputBuffer == nullptr)
	{
		return;
	}
	BeginInputDispatchCapture();
	InputBuffer->FireSimProxyInputForFrame(RemoteInputAfterLocal.Frame, RemoteInputAfterLocal.bHasSpan ? &RemoteInputAfterLocal.Span : nullptr, ECadenceRemoteInputOrder::AfterLocal, InputOrderLocalPlayerId);
	EndInputDispatchCapture(RemoteInputAfterLocal.Frame);
}

bool UCadenceSubsystem::ResolveResimStepSpan(const UCadenceStateCacheSubsystem& StateCache, uint64 FirstFrame, uint64 LastFrame, double StepSeconds, FCadenceStepSpan& OutSpan) const
{
	const FCadenceFrameMeta* Meta = StateCache.FindFrameMeta(FirstFrame);
	if (Meta == nullptr || Meta->ServerStamp == INDEX_NONE || StepSeconds <= 0.0)
	{
		return false;
	}
	OutSpan.Start = static_cast<double>(Meta->ServerStamp) + Meta->CarrySeconds / StepSeconds;
	/** The span ends where the frame after the last folded one starts, else after the folded frames' recorded dts. */
	const FCadenceFrameMeta* NextMeta = StateCache.FindFrameMeta(LastFrame + 1);
	if (NextMeta != nullptr && NextMeta->Frame == LastFrame + 1 && NextMeta->ServerStamp != INDEX_NONE)
	{
		OutSpan.End = static_cast<double>(NextMeta->ServerStamp) + NextMeta->CarrySeconds / StepSeconds;
	}
	else
	{
		double FoldedSeconds = 0.0;
		for (uint64 Frame = FirstFrame; Frame <= LastFrame; ++Frame)
		{
			const FCadenceFrameMeta* FrameMeta = StateCache.FindFrameMeta(Frame);
			FoldedSeconds += (FrameMeta != nullptr && (FrameMeta->FrameDt > 0.0 || FrameMeta->TimeSeconds > 0.0)) ? FMath::Max(FrameMeta->FrameDt, 0.0) : LastVariableFrameDt;
		}
		OutSpan.End = OutSpan.Start + FoldedSeconds / StepSeconds;
	}
	return true;
}

void UCadenceSubsystem::CompareLandedStates(UCadenceStateCacheSubsystem& StateCache, TConstArrayView<FCadenceLandedState> Landed, FCadenceFromClientStateCompare& Judge) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Cadence_ResimCompare);
	const bool bLog = GCadenceDebugLogGTResim != 0;
	for (const FCadenceLandedState& State : Landed)
	{
		UObject* Object = State.Object.Get();
		if (Object == nullptr || State.CaptureFrame != Judge.JudgeFrame || Judge.Pending.RemoveSingleSwap(Object, EAllowShrinking::No) == 0)
		{
			continue;
		}
		FCadenceAuthoritativeSlot Slot;
		if (!StateCache.ReadAuthoritativeSlot(Object, Judge.JudgeFrame, Slot))
		{
			Judge.bJudgeable = false;
			continue;
		}
		if (Slot.bOpaqueAuthoritative)
		{
			/** The client's vars and the server's stand at one instant: nothing was integrated between them, so the tolerance is the server's own move alone. */
			FString Differences;
			const TOptional<bool> bVarsMatch = StateCache.CompareOpaqueAtServerInstant(Object, Judge.JudgeFrame, static_cast<double>(GSkipVarFractionTolerance), bLog ? &Differences : nullptr);
			if (bVarsMatch.IsSet() && !bVarsMatch.GetValue())
			{
				Judge.bMatches = false;
				UE_CLOGF(bLog, LogCadence, Log, "[gtresim] lf=%llu %ls var state differs from the server's at its instant: resimulating%ls%ls",
					(unsigned long long)Judge.JudgeFrame, *GetNameSafe(Object), Differences.IsEmpty() ? TEXT("") : TEXT(": "), *Differences);
			}
		}
		FCadenceBodyState Server;
		FCadenceBodyState Client;
		if (!Slot.bSummaryAuthoritative)
		{
			continue;
		}
		if (!StateCache.ReadCachedState(Object, Judge.JudgeFrame, Server) || !StateCache.ReadCurrentState(Object, Client))
		{
			Judge.bJudgeable = false;
			continue;
		}
		ComparePoseAtServerInstant(Slot, Object, Client, Server, Judge);
	}
}

void UCadenceSubsystem::CompareLandedStatesInHistory(UCadenceStateCacheSubsystem& StateCache, uint64 BeforeFrame, FCadenceFromClientStateCompare& Judge) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Cadence_ResimCompare);
	const bool bLog = GCadenceDebugLogGTResim != 0;
	const double StepSeconds = GetPhysicsStepSeconds(GetWorld());
	const FCadenceFrameMeta* BeforeMeta = StateCache.FindFrameMeta(BeforeFrame);
	FCadenceStepSpan Span;
	/** Without a clock for the two captures the server's instant has no place between them. */
	if (BeforeMeta == nullptr || Judge.JudgeFrame <= BeforeFrame || !ResolveResimStepSpan(StateCache, BeforeFrame, Judge.JudgeFrame - 1, StepSeconds, Span))
	{
		UE_CLOGF(bLog, LogCadence, Log, "[gtresim] lf=%llu not judgeable: no clock for the captures either side of the server's instant", (unsigned long long)Judge.JudgeFrame);
		Judge.bJudgeable = false;
		return;
	}
	const FCadenceFrameMeta* LandingMeta = StateCache.FindFrameMeta(Judge.JudgeFrame);
	const double MaxGapSteps = MaxAlignmentGapSeconds((LandingMeta != nullptr) ? *LandingMeta : *BeforeMeta, BeforeMeta, StepSeconds) / StepSeconds;
	const TArray<UObject*, TInlineAllocator<16>> Objects = MoveTemp(Judge.Pending);
	Judge.Pending.Reset();
	for (UObject* Object : Objects)
	{
		FCadenceAuthoritativeSlot Slot;
		if (!StateCache.ReadAuthoritativeSlot(Object, Judge.JudgeFrame, Slot))
		{
			Judge.bJudgeable = false;
			continue;
		}
		/** An opaque state the landing found different is judged at the server's instant; one the source cannot judge keeps the resim. */
		if (Slot.bOpaqueAuthoritative && !Slot.bOpaqueMatched)
		{
			FString Differences;
			const TOptional<bool> bVarsMatch = StateCache.CompareOpaqueAtLandedInstant(Object, BeforeFrame, Judge.JudgeFrame, Span.Start, Span.End, MaxGapSteps, static_cast<double>(GSkipVarFractionTolerance), bLog ? &Differences : nullptr);
			if (!bVarsMatch.IsSet() || !bVarsMatch.GetValue())
			{
				UE_CLOGF(bLog, LogCadence, Log, "[gtresim] lf=%llu %ls var state %ls the client's at the server's instant: resimulating%ls%ls",
					(unsigned long long)Judge.JudgeFrame, *GetNameSafe(Object), bVarsMatch.IsSet() ? TEXT("differs from") : TEXT("cannot be judged against"), Differences.IsEmpty() ? TEXT("") : TEXT(": "), *Differences);
				Judge.bMatches = false;
			}
		}
		if (!Slot.bSummaryAuthoritative)
		{
			continue;
		}
		FCadenceBodyState Server;
		FCadenceBodyState Client;
		if (!StateCache.ReadCachedState(Object, Judge.JudgeFrame, Server) || !StateCache.ReadClientSummaryAtLandedInstant(Object, BeforeFrame, Judge.JudgeFrame, Span.Start, Span.End, MaxGapSteps, Client))
		{
			UE_CLOGF(bLog, LogCadence, Log, "[gtresim] lf=%llu not judgeable: %ls has no state of its own either side of the server's instant", (unsigned long long)Judge.JudgeFrame, *GetNameSafe(Object));
			Judge.bJudgeable = false;
			continue;
		}
		ComparePoseAtServerInstant(Slot, Object, Client, Server, Judge);
	}
}

void UCadenceSubsystem::ComparePoseAtServerInstant(const FCadenceAuthoritativeSlot& Slot, const UObject* Object, const FCadenceBodyState& Client, const FCadenceBodyState& Server, FCadenceFromClientStateCompare& Judge) const
{
	const double ToleranceScale = SlowClient.SkipToleranceScale();
	const double PosErr = FVector::Dist(Client.X, Server.X);
	const double RotErrDeg = FMath::RadiansToDegrees(Client.R.AngularDistance(Server.R));
	const double ScaleErr = EnumHasAnyFlags(Slot.ComparedFields, ECadenceStateFields::Scale) ? (Client.S - Server.S).GetAbsMax() : 0.0;
	bool bWithin = PosErr <= GSkipResimWithinCm * ToleranceScale && RotErrDeg <= GSkipResimWithinDeg * ToleranceScale && ScaleErr <= GSkipResimWithinScale;
	/** The tolerance shrinks with the server's move since its previous landing: a state coming to rest gets no later landing to correct what a skip leaves. */
	if (GSkipWithinMovedFraction > 0.0f && Slot.ServerMovedCm >= 0.0)
	{
		bWithin &= PosErr <= FMath::Min(static_cast<double>(GSkipResimWithinCm), FMath::Max(static_cast<double>(GSkipSettledWithinCm), static_cast<double>(GSkipWithinMovedFraction) * Slot.ServerMovedCm)) * ToleranceScale;
	}
	UE_CLOGF(GCadenceDebugLogGTResim != 0 && !bWithin, LogCadence, Log, "[gtresim] lf=%llu %ls is %.3f cm / %.3f deg / %.3f scale from the server's state at its instant: resimulating",
		(unsigned long long)Judge.JudgeFrame, *GetNameSafe(Object), PosErr, RotErrDeg, ScaleErr);
	Judge.bMatches &= bWithin;
	Judge.bMeasured = true;
	Judge.MaxPosErr = FMath::Max(Judge.MaxPosErr, PosErr);
}

/** Whether the predicts breaker has tripped: it runs no handler call from then on, so no judge reads a match from a step run since. A tick over its budget still runs every call. */
static bool IsPredictsBreakerTripped(const UWorld* World)
{
	verse::FClientCircuitBreakerState Breaker;
	return World != nullptr && Verse::CVarPredictsEnabled.GetValueOnAnyThread() && verse::FPredictsContextDelegates::GetClientCircuitBreakerState.IsBound() && verse::FPredictsContextDelegates::GetClientCircuitBreakerState.Execute(World, Breaker) && Breaker.bTripped;
}

void UCadenceSubsystem::RunFromClientStateResimStep(const FCadenceGameThreadResimContext& ResimContext, FCadenceActiveResim& Resim, double StepDeltaTime, FCadenceFromClientStateCompare* Judge)
{
	UWorld* World = ResimContext.World;
	UCadenceStateCacheSubsystem& StateCache = *ResimContext.StateCache;
	const double StepSeconds = GetPhysicsStepSeconds(World);
	/** The clocks the caller set are the step's end: each part ends its share before them of what each clock ran since the frame before, a paused or dilated clock by its own amount. */
	const double EndTimeSeconds = World->TimeSeconds;
	const double EndUnpausedTimeSeconds = World->UnpausedTimeSeconds;
	const double EndRealTimeSeconds = World->RealTimeSeconds;
	const FCadenceFrameMeta* MetaBefore = (Resim.ResimFrame > 0) ? StateCache.FindFrameMeta(Resim.ResimFrame - 1) : nullptr;
	const bool bClocksBefore = MetaBefore != nullptr && MetaBefore->TimeSeconds > 0.0;
	const double TimeSpan = (bClocksBefore && MetaBefore->TimeSeconds <= EndTimeSeconds) ? EndTimeSeconds - MetaBefore->TimeSeconds : StepDeltaTime;
	const double UnpausedSpan = (bClocksBefore && MetaBefore->UnpausedTimeSeconds <= EndUnpausedTimeSeconds) ? EndUnpausedTimeSeconds - MetaBefore->UnpausedTimeSeconds : StepDeltaTime;
	const double RealSpan = (bClocksBefore && MetaBefore->RealTimeSeconds <= EndRealTimeSeconds) ? EndRealTimeSeconds - MetaBefore->RealTimeSeconds : StepDeltaTime / static_cast<double>(FrameWorldDilation);
	auto SetClocksAt = [World, EndTimeSeconds, EndUnpausedTimeSeconds, EndRealTimeSeconds, TimeSpan, UnpausedSpan, RealSpan](double Alpha)
	{
		World->TimeSeconds = EndTimeSeconds - TimeSpan * (1.0 - Alpha);
		World->UnpausedTimeSeconds = EndUnpausedTimeSeconds - UnpausedSpan * (1.0 - Alpha);
		World->RealTimeSeconds = EndRealTimeSeconds - RealSpan * (1.0 - Alpha);
	};

	TArray<FCadenceLandedState> Landed;
	FCadenceStepSpan Span;
	const FCadenceFrameMeta* Meta = StateCache.FindFrameMeta(Resim.ResimFrame);
	const FCadenceFrameMeta* LandingMeta = StateCache.FindFrameMeta(Resim.LastResimFrame + 1);
	/** Frames recorded before the tick offset was known have no span: the states of the capture they end in apply at its instant. */
	const bool bSpanKnown = Meta != nullptr && ResolveResimStepSpan(StateCache, Resim.ResimFrame, Resim.LastResimFrame, StepSeconds, Span);
	const double MaxGapSteps = (bSpanKnown && Meta != nullptr) ? MaxAlignmentGapSeconds((LandingMeta != nullptr) ? *LandingMeta : *Meta, Meta, StepSeconds) / StepSeconds : 0.0;
	StateCache.GetLandedStatesForStep(Resim.ResimFrame, Resim.LastResimFrame, bSpanKnown, Span.Start, Span.End, MaxGapSteps, Landed);
	/** Only what the rewind restored takes a state: an object first captured after the rewind's capture stays on its head state, as a replay leaves it. */
	Landed.RemoveAll([&ResimContext](const FCadenceLandedState& State) { return !ResimContext.ResimObjectSet.Contains(State.Object.Get()); });
	/** A source the rewind found played back is not moved: its state waits for the step's end, and is applied there, in the rewind's order, only once a handler of the resim has written the source. */
	TArray<FCadenceLandedState, TInlineAllocator<4>> PlayedBack;
	for (const FCadenceLandedState& State : Landed)
	{
		if (State.bPlayedBack)
		{
			PlayedBack.Add(State);
		}
	}
	Landed.RemoveAll([](const FCadenceLandedState& State) { return State.bPlayedBack; });
	/** A frame no state landed in is an ordinary resimulated frame; one run in parts shows each part under its own name. */
	const bool bInParts = Landed.Num() > 0;
	if (!bInParts)
	{
		TRACE_CPUPROFILER_EVENT_MANUAL_START("Cadence_ResimGameThreadFrame");
		Resim.bTraceScopeOpen = TRACE_CPUPROFILER_EVENT_MANUAL_IS_ENABLED();
	}

	auto RunPart = [this, World, &Resim, &SetClocksAt, &Span, StepDeltaTime, bInParts, bSpanKnown](double StartAlpha, double EndAlpha)
	{
		/** A part that ends at a server instant runs from the client state before up to it. */
		TRACE_CPUPROFILER_EVENT_SCOPE_CONDITIONAL(Cadence_ResimAlignFromClientState, bInParts && EndAlpha < 1.0);
		const double PartSeconds = StepDeltaTime * (EndAlpha - StartAlpha);
		SetClocksAt(EndAlpha);
		World->DeltaTimeSeconds = static_cast<float>(PartSeconds);
		Resim.PartStartAlpha = StartAlpha;
		Resim.PartEndAlpha = EndAlpha;
		Resim.PartEndInstant = bSpanKnown ? Span.Start + (Span.End - Span.Start) * EndAlpha : -1.0;
		Resim.bHasLaterPart = StepDeltaTime * (1.0 - EndAlpha) > UE_DOUBLE_SMALL_NUMBER;
		const UE::Cadence::VD::FScopedGameThreadStage PartStage(TEXT("ResimPredictedStep"));
		ExecutePredictedStep(World, static_cast<float>(PartSeconds), &Resim);
		DriverStats.TotalFromClientStateParts += (Resim.FramePart > 0) ? 1 : 0;
		++Resim.FramePart;
		Resim.PartAppliedObjects = TConstArrayView<UObject*>();
	};

	double Alpha = 0.0;
	TArray<UObject*, TInlineAllocator<8>> Applied;
	for (int32 Index = 0; Index < Landed.Num();)
	{
		/** The states of one server instant are judged and applied together. */
		const double PartAlpha = Landed[Index].Alpha;
		int32 GroupEnd = Index + 1;
		while (GroupEnd < Landed.Num() && StepDeltaTime * (Landed[GroupEnd].Alpha - PartAlpha) <= UE_DOUBLE_SMALL_NUMBER)
		{
			++GroupEnd;
		}
		/** The part up to the instant; a step a dispatch cap left no time runs first too, its input before the states its capture received. */
		if (StepDeltaTime * (PartAlpha - Alpha) > UE_DOUBLE_SMALL_NUMBER || (Resim.FramePart == 0 && StepDeltaTime <= UE_DOUBLE_SMALL_NUMBER))
		{
			RunPart(Alpha, PartAlpha);
			Alpha = PartAlpha;
		}
		/** The clocks stand at the instant while the states are compared and take their place: a restore can call out. */
		SetClocksAt(PartAlpha);
		const TConstArrayView<FCadenceLandedState> Group = MakeArrayView(&Landed[Index], GroupEnd - Index);
		if (Judge != nullptr)
		{
			const UE::Cadence::VD::FScopedGameThreadStage CompareStage(TEXT("ServerStateCompare"));
			CompareLandedStates(StateCache, Group, *Judge);
			Judge->bJudgeable &= !IsPredictsBreakerTripped(World);
		}
		{
			const UE::Cadence::VD::FScopedGameThreadStage ApplyStage(TEXT("ServerStateApply"));
			Applied.Reset();
			for (const FCadenceLandedState& State : Group)
			{
				UObject* Object = State.Object.Get();
				if (Object != nullptr && StateCache.ApplyLandedState(Object, State.CaptureFrame, ResimContext.LiveHeadFrame + 1))
				{
					Applied.Add(Object);
				}
			}
		}
		if (GCadenceDebugLogGTResim != 0)
		{
			UE_CADENCE_LOG(Log, "FromClientState step lf=%llu..%llu: %d server state(s) applied at %.4f of %.4f s (instant %.3f, span %.3f..%.3f)",
				(unsigned long long)Resim.ResimFrame, (unsigned long long)Resim.LastResimFrame, Applied.Num(), PartAlpha, StepDeltaTime, Landed[Index].Instant, Span.Start, Span.End);
		}
		Resim.PartAppliedObjects = Applied;
		Index = GroupEnd;
	}
	/** From the last server instant the frame walks on to the next client state: one scope to the frame's end. */
	if (bInParts)
	{
		TRACE_CPUPROFILER_EVENT_MANUAL_START("Cadence_ResimAlignToClientState");
		Resim.bTraceScopeOpen = TRACE_CPUPROFILER_EVENT_MANUAL_IS_ENABLED();
	}
	/** The rest of the step, the whole of it when no state was received in it; a step a dispatch cap left no time still fires its input once. */
	if (Resim.FramePart == 0 || StepDeltaTime * (1.0 - Alpha) > UE_DOUBLE_SMALL_NUMBER)
	{
		RunPart(Alpha, 1.0);
	}
	Resim.PartAppliedObjects = TConstArrayView<UObject*>();
	for (const FCadenceLandedState& State : PlayedBack)
	{
		if (UObject* Object = State.Object.Get())
		{
			StateCache.ApplyLandedState(Object, State.CaptureFrame, ResimContext.LiveHeadFrame + 1);
		}
	}
}

void UCadenceSubsystem::FireRemoteResimInputOverFrames(const FCadenceActiveResim& Resim, uint64 FirstFrame, uint64 LastFrame, double StepSeconds, ECadenceRemoteInputOrder Order)
{
	const FCadenceGameThreadResimContext& ResimContext = *Resim.Context;
	UCadenceInputSubsystem* RemoteInput = ResimContext.InputBuffer;
	const FCadenceFrameMeta* Meta = ResimContext.StateCache != nullptr ? ResimContext.StateCache->FindFrameMeta(FirstFrame) : nullptr;
	if (RemoteInput == nullptr || Meta == nullptr || Meta->ServerStamp == INDEX_NONE || FirstFrame == 0)
	{
		return;
	}
	FCadenceStepSpan Span;
	bool bHasSpan = false;
	/** The restored instants, within the alignment gap, of the first resimulated frame's objects: each player's edges fire from the oldest state of the objects it drives, so an edge a later restored state already holds does not fire again. */
	TArray<TPair<UObject*, double>, TInlineAllocator<8>> RestoredInstants;
	/** A span of one frame needs sub-step input to be more than the frame; a group's span resolves its levels once either way, as the server does over a frame. */
	const bool bSpanResolved = StepSeconds > 0.0 && (CadenceIsSubStepInputEnabled() || LastFrame > FirstFrame);
	if (bSpanResolved)
	{
		ResolveResimStepSpan(*ResimContext.StateCache, FirstFrame, LastFrame, StepSeconds, Span);
		/** A part of a step run in parts covers its own share of the span: an edge fires in the part its instant lies in, a level as that part's mean. */
		if (Resim.PartStartAlpha > 0.0 || Resim.PartEndAlpha < 1.0)
		{
			const double WholeSpan = Span.End - Span.Start;
			Span.End = Span.Start + WholeSpan * Resim.PartEndAlpha;
			Span.Start += WholeSpan * Resim.PartStartAlpha;
		}
		bHasSpan = Span.End > Span.Start;

		/** The first resimulated frame starts from server states older than the slot by the alignment gap; an edge in that gap is in the ring but not in the restored state, so it fires here. A FromClientState resim starts on the client's own state at the capture's instant, with no such gap, unless it had no capture before the landing one to start from. */
		if (bHasSpan && FirstFrame == ResimContext.FirstResimFrame && Resim.FramePart == 0 && (!ResimContext.bFromClientState || ResimContext.bToClientStateStart))
		{
			/** As far back as the alignment step aligns a state: an edge older than that has no restored state to follow. */
			const FCadenceFrameMeta* MetaBefore = ResimContext.StateCache->FindFrameMeta(FirstFrame - 1);
			const double GapSteps = MaxAlignmentGapSeconds(*Meta, MetaBefore, StepSeconds) / StepSeconds;
			TArray<UObject*> AuthoritativeObjects;
			TArray<int64> Stamps;
			ResimContext.StateCache->GetAuthoritativeObjectsAtFrame(FirstFrame, AuthoritativeObjects, &Stamps);
			for (int32 Index = 0; Index < AuthoritativeObjects.Num() && Index < Stamps.Num(); ++Index)
			{
				if (Stamps[Index] == INDEX_NONE || !ResimContext.ResimObjectSet.Contains(AuthoritativeObjects[Index]))
				{
					continue;
				}
				int64 StampStep = 0;
				double StampFraction = 0.0;
				DecodeStamp(Stamps[Index], StampStep, StampFraction);
				const double StateInstant = static_cast<double>(StampStep) + StampFraction;
				if (StateInstant < Span.Start && Span.Start - StateInstant <= GapSteps)
				{
					RestoredInstants.Emplace(AuthoritativeObjects[Index], StateInstant);
				}
			}
		}
	}
	const FCadenceFrameMeta* PreviousMeta = ResimContext.StateCache->FindFrameMeta(FirstFrame - 1);
	/** A span resolved empty is a frame a dispatch cap left no time: the forward pass fired nothing for it, so neither does the resim; without a span the frame-by-frame path fires once per step as before. */
	if (bHasSpan || (!bSpanResolved && (PreviousMeta == nullptr || PreviousMeta->ServerStamp != Meta->ServerStamp)))
	{
		TArray<const APlayerState*> Drivers;
		for (const FCadenceResimPlayer& ResimPlayer : Resim.ResimPlayers)
		{
			if (ResimPlayer.Mode != ECadenceResimInput::RemoteSinks)
			{
				continue;
			}
			FCadenceStepSpan PlayerSpan = Span;
			for (const TPair<UObject*, double>& Restored : RestoredInstants)
			{
				Drivers.Reset();
				ResimContext.StateCache->GetDrivingPlayers(MakeArrayView(&Restored.Key, 1), Drivers);
				if (Drivers.Contains(ResimPlayer.Player.Get()) && (PlayerSpan.EdgesFrom < 0.0 || Restored.Value < PlayerSpan.EdgesFrom))
				{
					PlayerSpan.EdgesFrom = Restored.Value;
				}
			}
			/** A part that starts from a server state just applied: the state vouches for the level of the players who drive its object through the part's start. */
			if (bHasSpan && !Resim.PartAppliedObjects.IsEmpty())
			{
				Drivers.Reset();
				ResimContext.StateCache->GetDrivingPlayers(Resim.PartAppliedObjects, Drivers);
				PlayerSpan.EdgesFrom = Drivers.Contains(ResimPlayer.Player.Get()) ? PlayerSpan.Start : PlayerSpan.EdgesFrom;
			}
			RemoteInput->FireResimInputForPlayer(ResimPlayer, LastFrame, ResimContext.ResimObjects, bHasSpan ? &PlayerSpan : nullptr, Order, InputOrderLocalPlayerId);
		}
	}
}

TCHAR UCadenceSubsystem::CutResimGroupAtStops(const FCadenceGameThreadResimContext& ResimContext, const FCadenceResimGroupCuts& Cuts, bool bEndsOnCapture, uint64 Frame, uint64& InOutLastFrame, TCHAR Reason)
{
	/** Only the local player's edges ever start a step; a remote player's resolve over the group's span as the server resolves a frame. */
	static const TArray<int32, TInlineAllocator<8>> NoRemoteIds;
	uint64& LastFrame = InOutLastFrame;
	TCHAR CutReason = Reason;
	if (!Cuts.bForcedGroups && Cuts.MaxGroupFrames > 0 && LastFrame - Frame >= static_cast<uint64>(Cuts.MaxGroupFrames))
	{
		/** The frame cap bounds what one step stands for whatever the frames' length; a forced group keeps the shape it was asked for. */
		LastFrame = Frame + static_cast<uint64>(Cuts.MaxGroupFrames) - 1;
		++DriverStats.TotalGroupsCutAtFrameCap;
		CutReason = TEXT('N');
	}
	if (LastFrame > Frame && Cuts.bAtTimeCap)
	{
		const uint64 CappedFrame = UE::Cadence::ResimBudget::LastFrameUnderTimeCap(Frame, LastFrame, Cuts.FrameDtOf, Cuts.MaxStepSeconds);
		if (CappedFrame < LastFrame)
		{
			LastFrame = CappedFrame;
			++DriverStats.TotalGroupsCutAtTimeCap;
			CutReason = TEXT('T');
		}
	}
	if (LastFrame > Frame && Cuts.bAtBoundaries)
	{
		/** FromClientState alignment: the frame that ends in a capture a state landed in is a step of its own, run in parts at the server's instants; the group ends before it. */
		const uint64 Boundary = ResimContext.StateCache->FirstBoundaryFrameAfter(Frame, LastFrame + 1);
		if (Boundary != TNumericLimits<uint64>::Max())
		{
			LastFrame = (Boundary >= Frame + 2) ? Boundary - 2 : Frame;
			++DriverStats.TotalGroupsCutAtBoundary;
			CutReason = TEXT('L');
		}
	}
	if (LastFrame > Frame && Cuts.bAtBoundaries)
	{
		/** The newest landed state of an object this resim corrects is restored only by the recapture at its frame: the group ends before it. */
		for (const uint64 LandedFrame : ResimContext.NewestLandedFrames)
		{
			if (LandedFrame > Frame)
			{
				if (LandedFrame - 1 < LastFrame)
				{
					LastFrame = LandedFrame - 1;
					++DriverStats.TotalGroupsCutAtBoundary;
					CutReason = TEXT('L');
				}
				break;
			}
		}
	}
	if (LastFrame > Frame && Cuts.bAtTimeouts)
	{
		/** A timeout-corrected state is restored only by the recapture at its frame, so its boundary ends the group before it: a silent server sends no later landing to correct it. */
		const uint64 TimeoutBoundary = ResimContext.StateCache->FirstTimeoutBoundaryFrameAfter(Frame, LastFrame);
		if (TimeoutBoundary != TNumericLimits<uint64>::Max() && TimeoutBoundary - 1 < LastFrame)
		{
			LastFrame = TimeoutBoundary - 1;
			++DriverStats.TotalGroupsCutAtBoundary;
			CutReason = TEXT('O');
		}
	}
	if (LastFrame > Frame)
	{
		/** A press or a release starts a step: a handler that sets its state on the edge integrates from it, as the server's frame did. From stage 2 the groups fold over them. */
		const uint64 EdgeFrame = Cuts.bAtLocalEdges ? ResimContext.StateCache->FirstInputEdgeFrameAfter(Frame, LastFrame, /*bOwnerResimulated*/ true, NoRemoteIds) : TNumericLimits<uint64>::Max();
		if (EdgeFrame != TNumericLimits<uint64>::Max())
		{
			LastFrame = EdgeFrame - 1;
			++DriverStats.TotalGroupsCutAtInputEdge;
			CutReason = TEXT('E');
		}
		/** From stage 2 a group holds Stage2MaxEdgeFrames of the local player's edge frames at most, its own first frame counted: the next one starts a step, so the span's re-fire has no more transitions than it raises in order. */
		uint64 EdgeFrom = (Frame > 0) ? Frame - 1 : Frame;
		for (int32 NumEdgeFrames = 0; Cuts.MaxFoldedEdgeFrames > 0 && LastFrame > Frame;)
		{
			const uint64 FoldedEdgeFrame = ResimContext.StateCache->FirstInputEdgeFrameAfter(EdgeFrom, LastFrame, /*bOwnerResimulated*/ true, NoRemoteIds);
			if (FoldedEdgeFrame == TNumericLimits<uint64>::Max())
			{
				break;
			}
			if (++NumEdgeFrames > Cuts.MaxFoldedEdgeFrames)
			{
				LastFrame = FoldedEdgeFrame - 1;
				++DriverStats.TotalGroupsCutAtInputEdge;
				CutReason = TEXT('E');
				break;
			}
			EdgeFrom = FoldedEdgeFrame;
		}
		/** The local edges the group folds over, counted so a run shows the burst at work. */
		if (!Cuts.bAtLocalEdges && LastFrame > Frame)
		{
			DriverStats.TotalLocalEdgesFoldedOver += static_cast<uint64>(Cuts.CountLocalEdges(Frame, LastFrame));
		}
	}
	if (bEndsOnCapture && !Cuts.bForcedGroups && LastFrame > Frame && LastFrame < ResimContext.LiveHeadFrame)
	{
		/** A group that stops between two captures leaves the slice no place to end until a later group happens to stop at one: it goes back to the last capture it passed; one that passed none runs as it is. */
		const uint64 PassedCaptureFrame = ResimContext.StateCache->CaptureFrameAtOrBefore(LastFrame + 1);
		if (PassedCaptureFrame != TNumericLimits<uint64>::Max() && PassedCaptureFrame > Frame && PassedCaptureFrame - 1 < LastFrame)
		{
			LastFrame = PassedCaptureFrame - 1;
			CutReason = TEXT('C');
		}
	}
	return CutReason;
}

UCadenceSubsystem::ECadenceResimOutcome UCadenceSubsystem::ResimGameThreadToHead(const FCadenceGameThreadResimContext& ResimContext, uint64 FirstFrame, const FCadenceResimAllowance& Allowance, FCadenceResimSliceEnd& OutSliceEnd, FCadenceFromClientStateCompare* Judge)
{
	DriverStats.LastResimGroupFrames.Reset();
	DriverStats.LastCoalesceStepSeconds = 0.0;
	OutSliceEnd = FCadenceResimSliceEnd();
	OutSliceEnd.ResumeFrame = FirstFrame;
	ECadenceResimOutcome Outcome = ECadenceResimOutcome::ReachedHead;
	if (FirstFrame <= ResimContext.LiveHeadFrame)
	{
		/** Frames with no physics step replay as a game-thread-only resim does: only input driving a rewound object re-fires. */
		TArray<FCadenceResimPlayer> UnsteppedResimPlayers;
		TConstArrayView<FCadenceResimPlayer> ResimPlayers = ResimContext.ResimPlayers;
		if (ResimContext.bPhysicsRewound)
		{
			GatherResimPlayers(ResimContext.World, ResimContext.StateCache, ResimContext.ResimObjects, /*bPhysicsRewound*/ false, UnsteppedResimPlayers);
			ResimPlayers = UnsteppedResimPlayers;
		}

		/** Coalescing: after the accurate head each step is sized from the last step's measured cost against what is left of the budget, so the groups spread the remainder evenly and re-size as the cost moves; a group folds whole recorded frames, never more than the time cap of summed dt, and never across a capture where a payload, a summary or an timeout-corrected state landed (only its recapture restores them). ForceGroupFrames folds that many frames at every step, for the specs and the coalesced desync pass. */
		const int32 ForceGroupFrames = GCadenceResimCoalescingForceGroupFrames;
		const bool bGameThreadOnly = ResimContext.bVariableFrame && !ResimContext.bPhysicsRewound && ResimContext.StateCache != nullptr;
		const bool bForce = (ForceGroupFrames > 1 || ForceGroupFrames < 0) && bGameThreadOnly && GCadenceResimCoalescingEnable != 0;
		/** The cuts a forced group ignores (ForceIgnoreCuts); the budget-sized groups keep every cut. */
		const int32 IgnoreCuts = bForce ? GCadenceResimCoalescingForceIgnoreCuts : 0;
		const bool bCutAtBoundaries = (IgnoreCuts & 1) == 0;
		const bool bCutAtTimeouts = (IgnoreCuts & 2) == 0;
		const bool bCutAtTimeCap = (IgnoreCuts & 16) == 0;
		DriverStats.LastResimGroupCuts.Reset();
		const bool bCoalesce = GCadenceResimCoalescingEnable != 0 && bGameThreadOnly;
		const int32 AccurateHeadFrames = FMath::Max(GCadenceResimCoalescingAccurateHeadFrames, 0);
		const double StepSeconds = GetPhysicsStepSeconds(ResimContext.World);
		const double MaxStepSeconds = UE::Cadence::ResimBudget::MaxStepSecondsFrom(GCadenceResimCoalescingMaxStepMs);
		const int32 MaxGroupFrames = FMath::Max(GCadenceResimCoalescingMaxGroupFrames, 0);
		DriverStats.LastLandingLagFrames = (bCoalesce && ResimContext.StateCache != nullptr) ? ResimContext.StateCache->RecentLandingLagFrames() : 0;
		/** The wall-clock budget: the frame allowance when the drive gave one, else the frame's own time (or one step) times the multiplier, under one cycle still coalescing every frame past the head, which the specs use to force it. */
		const double WallBudgetSeconds = (Allowance.FrameSeconds >= 0.0) ? Allowance.FrameSeconds : FMath::Max(static_cast<double>(ResimContext.World->DeltaTimeSeconds), StepSeconds) * FMath::Max(GCadenceResimCoalescingBudgetMultiplier, 0.0f);
		const uint64 WallBudgetCycles = FMath::Max<uint64>(1, static_cast<uint64>(WallBudgetSeconds / FPlatformTime::GetSecondsPerCycle64()));
		/** The wall clock starts where the drive's did when it gave an allowance, so the rewind and the restores already spent count against the groups, as they do against the guard. */
		const uint64 StartCycles = (Allowance.StartCycles != 0) ? Allowance.StartCycles : FPlatformTime::Cycles64();
		/** ResimSpread: the steps are counted in whole steps per slice, this one's and the later ones', and the slice may end short of the head. */
		const bool bResimSpreadPlanning = Allowance.bResimSpread && bGameThreadOnly;
		/** Under the virtual step cost the wall budget reads no clock: every step counts the same, so a spec's slice counts are exact. */
		const bool bVirtualCost = bResimSpreadPlanning && GCadenceDebugResimVirtualStepMs > 0.0f;
		const double VirtualStepSeconds = static_cast<double>(GCadenceDebugResimVirtualStepMs) * 0.001;
		uint64 FramesDone = 0;
		double StepWallSeconds = 0.0;
		/** The step cost the groups are sized at: the running average over earlier steps, the newest weighted by CostAverageWeight; a step's own measurement folds in as it completes. */
		const double AverageWeight = FMath::Clamp(static_cast<double>(GCadenceResimCoalescingCostAverageWeight), 0.0, 1.0);
		auto Average = [AverageWeight](double& Avg, double Sample)
		{
			Avg = (Avg > 0.0) ? Avg + AverageWeight * (Sample - Avg) : Sample;
		};
		/** Only the local player's edges ever start a step; a remote player's resolve over the group's span as the server resolves a frame. */
		static const TArray<int32, TInlineAllocator<8>> NoRemoteIds;
		auto CountLocalEdges = [&ResimContext](uint64 From, uint64 To)
		{
			int32 Count = 0;
			while (From < To)
			{
				const uint64 EdgeFrame = ResimContext.StateCache->FirstInputEdgeFrameAfter(From, To, /*bOwnerResimulated*/ true, NoRemoteIds);
				if (EdgeFrame == TNumericLimits<uint64>::Max())
				{
					break;
				}
				++Count;
				From = EdgeFrame;
			}
			return Count;
		};
		/** The stage: edges split the groups while the resim can afford it (1); with more edge steps than its allowance pays for, the groups fold over them (2), at the desync that costs. The resim's own budget decides it, nothing an earlier tick left behind. */
		int32 Stage = FMath::Clamp(GCadenceResimCoalescingStage, 0, 2);
		DriverStats.LastStageReason = (Stage != 0) ? 1 : 0;
		if (Stage == 0)
		{
			Stage = 1;
			/** Without a frame budget in force nothing real-time moves the stage: the fallback wall budget below only sizes the groups. */
			const bool bHasBudget = Allowance.FrameSeconds >= 0.0;
			if (bHasBudget && bCoalesce && FirstFrame < ResimContext.LiveHeadFrame)
			{
				/** The accurate head's frames are a step each whatever they hold; past them one step, and one more per edge that starts a later frame: what cutting at every edge costs at the least. */
				const uint64 HeadSteps = FMath::Min<uint64>(static_cast<uint64>(AccurateHeadFrames), ResimContext.LiveHeadFrame - FirstFrame + 1);
				const uint64 TailFirstFrame = FirstFrame + HeadSteps;
				const double EdgeSteps = static_cast<double>(HeadSteps) + ((TailFirstFrame <= ResimContext.LiveHeadFrame) ? static_cast<double>(1 + CountLocalEdges(TailFirstFrame, ResimContext.LiveHeadFrame)) : 0.0);
				const bool bWallDoesNotFit = DriverStats.AvgResimWallStepSeconds > 0.0 && EdgeSteps * DriverStats.AvgResimWallStepSeconds > WallBudgetSeconds;
				if (bResimSpreadPlanning)
				{
					/** Against the steps of every slice left, not one frame's: the edge steps and the frame each later slice adds as the head moves, over what this slice and the later ones pay. */
					const double WallStepAtStart = bVirtualCost ? VirtualStepSeconds : DriverStats.AvgResimWallStepSeconds;
					const int32 WallStepsAtStart = UE::Cadence::ResimBudget::StepsAffordable(WallBudgetSeconds - Allowance.VirtualOverheadSeconds, WallStepAtStart);
					const double StepsAhead = static_cast<double>(FMath::Max(WallStepsAtStart, 1)) + static_cast<double>(FMath::Max(Allowance.SlicesLeft - 1, 0)) * static_cast<double>(FMath::Max(Allowance.StepsPerLaterSlice, 0));
					if (EdgeSteps + static_cast<double>(FMath::Max(Allowance.SlicesLeft - 1, 0)) > StepsAhead)
					{
						Stage = 2;
						DriverStats.LastStageReason = 4;
					}
				}
				else if (bWallDoesNotFit)
				{
					Stage = 2;
					DriverStats.LastStageReason = 4;
				}
			}
		}
		/** A ResimSpread never lowers its stage between slices. */
		Stage = FMath::Max(Stage, FMath::Min(Allowance.StageBefore, 2));
		if (!bCoalesce)
		{
			Stage = 1;
		}
		DriverStats.LastResimStage = Stage;
		const bool bCutAtLocalEdges = Stage < 2 && (IgnoreCuts & 4) == 0;
		const int32 MaxFoldedEdgeFrames = (Stage >= 2 && (IgnoreCuts & 4) == 0 && bCoalesce) ? FMath::Max(GCadenceResimCoalescingStage2MaxEdgeFrames, 0) : 0;
		bResimFoldsLocalEdges = !bCutAtLocalEdges && bCoalesce;
		DriverStats.TotalResimsFoldingEdges += bResimFoldsLocalEdges ? 1 : 0;
		auto FrameDtOf = [&ResimContext](uint64 Frame) -> double
		{
			const FCadenceFrameMeta* Meta = ResimContext.StateCache != nullptr ? ResimContext.StateCache->FindFrameMeta(Frame) : nullptr;
			return (Meta != nullptr && (Meta->FrameDt > 0.0 || Meta->TimeSeconds > 0.0)) ? Meta->FrameDt : ResimContext.FixedDeltaTime;
		};
		/** What cuts the groups short, fixed for the resim. */
		FCadenceResimGroupCuts GroupCuts{ FrameDtOf, CountLocalEdges };
		GroupCuts.bForcedGroups = bForce;
		GroupCuts.MaxGroupFrames = MaxGroupFrames;
		GroupCuts.MaxStepSeconds = MaxStepSeconds;
		GroupCuts.bAtTimeCap = bCutAtTimeCap;
		GroupCuts.bAtBoundaries = bCutAtBoundaries;
		GroupCuts.bAtTimeouts = bCutAtTimeouts;
		GroupCuts.bAtLocalEdges = bCutAtLocalEdges;
		GroupCuts.MaxFoldedEdgeFrames = MaxFoldedEdgeFrames;
		int32 StepsDone = 0;
		int32 LargestGroup = 1;
		double LargestGroupSeconds = 0.0;
		uint64 LastStepCycles = 0;
		/** ResimSpread: a slice with slices left may end short of the head; the last one runs to it whatever its allowance pays, as a resim does with ResimSpread off. */
		const bool bSlicesLeft = bResimSpreadPlanning && Allowance.SlicesLeft > 1;
		/** ResimSpread: the frames the slice's first step and the steps it paid for planned to cover; a cut that shortens a group leaves the slice short of them. */
		uint64 FramesPlanned = 0;

		/** Each recapture restores objects whose slot holds server state. */
		uint64 Frame = FirstFrame;
		while (Frame <= ResimContext.LiveHeadFrame)
		{
			uint64 LastFrame = Frame;
			const uint64 Remaining = ResimContext.LiveHeadFrame - Frame + 1;
			bool bByBudget = false;
			/** What ended this step, for the budget log: the head or a plain frame until a size or a cut says otherwise. */
			TCHAR CutReason = TEXT('H');
			UE::Cadence::ResimBudget::FCadenceSliceSteps SliceSteps;
			/** What a plain step costs as this step is sized: the running average, the last step's (the last resim's while this one has none) until there is one; the step's own measurement folds in as it completes. */
			const double PlainWallStep = (DriverStats.AvgResimWallStepSeconds > 0.0) ? DriverStats.AvgResimWallStepSeconds : static_cast<double>(LastStepCycles > 0 ? LastStepCycles : LastResimStepCycles) * FPlatformTime::GetSecondsPerCycle64();
			/** ResimSpread: a slice ends only at a frame that holds a capture, so the last step it pays for, and any step past that, stops at the next one. Captures a frame apart make every frame such a place. */
			bool bEndsOnCapture = false;
			if (bResimSpreadPlanning)
			{
				const double ElapsedSeconds = bVirtualCost ? Allowance.VirtualOverheadSeconds + static_cast<double>(StepsDone) * VirtualStepSeconds : static_cast<double>(FPlatformTime::Cycles64() - StartCycles) * FPlatformTime::GetSecondsPerCycle64();
				const double PlannedWallStep = bVirtualCost ? VirtualStepSeconds : PlainWallStep;
				SliceSteps.StepsNow = UE::Cadence::ResimBudget::StepsAffordable(WallBudgetSeconds - ElapsedSeconds, PlannedWallStep);
				SliceSteps.StepsPerLaterSlice = Allowance.StepsPerLaterSlice;
				SliceSteps.SlicesLeft = Allowance.SlicesLeft;
				bEndsOnCapture = bSlicesLeft && !Allowance.bForcedSlices && SliceSteps.StepsNow <= 1;
				/** The slice's first frame is the slot it rewound to; a later one can be resumed from when the step before it left a fresh capture there. */
				const bool bResumable = StepsDone == 0 || ResimContext.StateCache->IsResumableFrame(Frame);
				const bool bForcedEnd = Allowance.bForcedSlices && bSlicesLeft && FramesDone >= static_cast<uint64>(FMath::Max(Allowance.ForcedSliceFrames, 1));
				/** The budget ends a slice only once it covered what its paid steps planned to, two frames at least so it gains on the head: a group a cut made shorter is made up for in this slice, never left to pile up on the last one, past the wall allowance if it must. */
				const uint64 FramesBeforeEnd = UE::Cadence::ResimBudget::FramesBeforeSliceEnd(FramesPlanned);
				const bool bBudgetEnd = !Allowance.bForcedSlices && UE::Cadence::ResimBudget::ShouldEndSlice(SliceSteps, StepsDone, FramesDone, FramesBeforeEnd, bResumable);
				/** The compare answers inside the slice that began it: no planned end before its capture is recaptured, so the slice may run past its allowance by the steps up to that capture. */
				const bool bComparePending = Judge != nullptr && Frame < Judge->JudgeFrame;
				if (bResumable && !bComparePending && (bForcedEnd || bBudgetEnd))
				{
					OutSliceEnd.Stop = bForcedEnd ? ECadenceResimSliceStop::ForcedFrames : ECadenceResimSliceStop::BudgetSpent;
					OutSliceEnd.ResumeFrame = Frame;
					Outcome = ECadenceResimOutcome::Suspended;
					break;
				}
			}
			/** Under ResimSpread a group is sized past the accurate head as elsewhere, but the head is kept only while the slice pays for it and a step more, and forced slices fold nothing. */
			const bool bSizeGroup = bResimSpreadPlanning
				? (!Allowance.bForcedSlices && !UE::Cadence::ResimBudget::HonoursAccurateHead(Allowance.StepsDoneBefore + StepsDone, AccurateHeadFrames, SliceSteps.StepsNow))
				: (StepsDone >= AccurateHeadFrames);
			/** The group as the budget sizes it, before a cut shortens it, and whether it is a share of the frames ahead (not a forced group or a single frame). */
			uint64 PlannedLastFrame = Frame;
			bool bSharedOut = false;
			if (bForce)
			{
				/** A negative frame count is the whole resim. */
				if (ForceGroupFrames > 1)
				{
					LastFrame = FMath::Min(Frame + static_cast<uint64>(ForceGroupFrames) - 1, ResimContext.LiveHeadFrame);
				}
				else
				{
					LastFrame = ResimContext.LiveHeadFrame;
				}
				CutReason = (LastFrame < ResimContext.LiveHeadFrame) ? TEXT('F') : TEXT('H');
				++DriverStats.TotalGroupsForced;
				PlannedLastFrame = LastFrame;
			}
			else if (bCoalesce && bSizeGroup && Remaining > 1)
			{
				int32 Group = 1;
				if (bResimSpreadPlanning)
				{
					/** The frames ahead over the whole steps this slice and the later ones pay for; a slice's first step runs whatever it pays, and so does one that makes up for a group a cut made shorter. */
					Group = UE::Cadence::ResimBudget::ResimSpreadGroupFrames(SliceSteps, Remaining, StepsDone == 0 || FramesDone < FramesPlanned);
					bSharedOut = true;
				}
				else
				{
					/** A plain step's wall cost against what is left of the wall-clock budget. */
					if (WallBudgetCycles > 0 && PlainWallStep > 0.0)
					{
						const uint64 Elapsed = FPlatformTime::Cycles64() - StartCycles;
						const double RemainingBudget = (WallBudgetCycles > Elapsed) ? static_cast<double>(WallBudgetCycles - Elapsed) * FPlatformTime::GetSecondsPerCycle64() : 0.0;
						Group = UE::Cadence::ResimBudget::GroupFramesFor(RemainingBudget, PlainWallStep, Remaining);
					}
				}
				LastFrame = FMath::Min(Frame + static_cast<uint64>(Group) - 1, ResimContext.LiveHeadFrame);
				PlannedLastFrame = LastFrame;
				bByBudget = LastFrame > Frame && Allowance.FrameSeconds >= 0.0;
				if (LastFrame < ResimContext.LiveHeadFrame)
				{
					CutReason = TEXT('B');
				}
			}
			else if (bResimSpreadPlanning && !bCoalesce && !Allowance.bForcedSlices && Remaining > 1)
			{
				/** With coalescing off nothing folds, and the frames a step would have folded are still its slice's to cover, frame by frame. */
				const int32 ShareFrames = UE::Cadence::ResimBudget::ResimSpreadGroupFrames(SliceSteps, Remaining, StepsDone == 0 || FramesDone < FramesPlanned);
				PlannedLastFrame = FMath::Min(Frame + static_cast<uint64>(ShareFrames) - 1, ResimContext.LiveHeadFrame);
				bSharedOut = true;
			}
			CutReason = CutResimGroupAtStops(ResimContext, GroupCuts, bEndsOnCapture, Frame, LastFrame, CutReason);
			/** The slice's first step and the steps it pays for each stand for a share of the frames ahead, and their sum is what the slice owes before its budget may end it; a share is taken of the frames past those already owed, so no frame is counted twice. */
			const bool bPaidStep = bResimSpreadPlanning && SliceSteps.StepsNow >= 1;
			if (bPaidStep || (bResimSpreadPlanning && StepsDone == 0))
			{
				const uint64 FramesOwed = (FramesPlanned > FramesDone) ? FramesPlanned - FramesDone : 0;
				FramesPlanned += UE::Cadence::ResimBudget::FramesPlannedByStep(SliceSteps, Remaining, FramesOwed, bSharedOut, PlannedLastFrame - Frame + 1);
			}
			const uint64 StepStartCycles = FPlatformTime::Cycles64();
			/** The judge speaks on the steps up to its capture; past it the resim is on its way to the head. */
			ResimGameThreadFrames(ResimContext, Frame, LastFrame, ResimPlayers, (Judge != nullptr && LastFrame < Judge->JudgeFrame) ? Judge : nullptr);
			LastStepCycles = FMath::Max<uint64>(FPlatformTime::Cycles64() - StepStartCycles, 1);
			const double LastStepWallSeconds = static_cast<double>(LastStepCycles) * FPlatformTime::GetSecondsPerCycle64();
			Average(DriverStats.AvgResimWallStepSeconds, LastStepWallSeconds);
			const int32 GroupFrames = static_cast<int32>(LastFrame - Frame + 1);
			if (GroupFrames > 1)
			{
				double GroupSeconds = 0.0;
				for (uint64 Folded = Frame; Folded <= LastFrame; ++Folded)
				{
					GroupSeconds += FrameDtOf(Folded);
				}
				LargestGroupSeconds = FMath::Max(LargestGroupSeconds, GroupSeconds);
			}
			LargestGroup = FMath::Max(LargestGroup, GroupFrames);
			DriverStats.TotalCoalescedFrames += LastFrame - Frame;
			DriverStats.TotalCoalescedByBudgetFrames += bByBudget ? (LastFrame - Frame) : 0;
			if (DriverStats.LastResimGroupFrames.Num() < 64)
			{
				DriverStats.LastResimGroupFrames.Add(GroupFrames);
				DriverStats.LastResimGroupCuts.Add(CutReason);
			}
			Frame = LastFrame + 1;
			++StepsDone;
			FramesDone += static_cast<uint64>(GroupFrames);
			StepWallSeconds += LastStepWallSeconds;
			if (Judge != nullptr && Judge->bSkipped)
			{
				Outcome = ECadenceResimOutcome::MatchedByCompare;
				break;
			}
		}
		DriverStats.LastCoalesceMultiplier = LargestGroup;
		DriverStats.LastCoalesceStepSeconds = LargestGroupSeconds;
		/** A slice that ran no step leaves the last step's cost as the estimate the next one is sized from. */
		if (!bResimSpreadPlanning || StepsDone > 0)
		{
			LastResimStepCycles = LastStepCycles;
			DriverStats.LastResimStepSeconds = static_cast<double>(LastStepCycles) * FPlatformTime::GetSecondsPerCycle64();
		}
		OutSliceEnd.StepsRun = StepsDone;
		OutSliceEnd.FramesRun = FramesDone;
		OutSliceEnd.Stage = Stage;
		OutSliceEnd.StepWallSeconds = StepWallSeconds;
		if (bResimSpreadPlanning && Outcome == ECadenceResimOutcome::ReachedHead)
		{
			OutSliceEnd.Stop = ECadenceResimSliceStop::ReachedHead;
		}
	}

	CadenceFrameNumber = ResimContext.LiveHeadFrame;
	return Outcome;
}

void UCadenceSubsystem::EndGameThreadResim(const FCadenceGameThreadResimContext& ResimContext)
{
	/** Restores and recaptures generated no overlaps; one refresh at head brings overlap state to the net result. */
	if (ResimContext.StateCache != nullptr)
	{
		ResimContext.StateCache->RefreshOverlaps(ResimContext.ResimObjects);
	}
}

void UCadenceSubsystem::DeclareGameThreadDrivenBodies(UWorld* World, Chaos::FPhysicsSolver* Solver)
{
	LLM_SCOPE_BYTAG(Cadence_Simulation);
	check(IsInGameThread());

	TArray<Chaos::FConstPhysicsObjectHandle> PhysicsObjects;
	TArray<UObject*> TrackedObjects;

	/** Null if Cadence/state-cache gone: empty set retracts declaration rather than leaving it stale. */
	if (UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World))
	{
		/** The same bodies MarkResimBodiesDirtyForMarshalling pushes: a pushed body left undeclared resimulates as a follower and its replayed write is snapped away. */
		StateCache->GetTrackedObjects(TrackedObjects);
		TArray<FBodyInstance*> Bodies;
		StateCache->GetPhysicsBodies(TrackedObjects, Bodies);
		PhysicsObjects.Reserve(Bodies.Num());

		for (FBodyInstance* Body : Bodies)
		{
			FPhysicsActorHandle ActorHandle = Body->GetPhysicsActor();
			if (Chaos::FPhysicsObjectHandle PhysicsObject = ActorHandle ? ActorHandle->GetPhysicsObject() : nullptr)
			{
				PhysicsObjects.Add(PhysicsObject);
			}
		}
	}

	/** Sorted by handle address and made unique: the declared set is compared against the previous one to decide whether to re-push. Algo::Sort, not TArray::Sort. */
	Algo::Sort(PhysicsObjects, [](Chaos::FConstPhysicsObjectHandle A, Chaos::FConstPhysicsObjectHandle B)
		{
			return reinterpret_cast<UPTRINT>(A) < reinterpret_cast<UPTRINT>(B);
		});
	PhysicsObjects.SetNum(Algo::Unique(PhysicsObjects), EAllowShrinking::No);

	/** Push only on change: SetFullResimObjects_External is too heavy to run unconditionally every frame. */
	if (Solver == DeclaredFullResimSolver && PhysicsObjects == DeclaredFullResimObjects)
	{
		return;
	}

	/** Send even when empty: empties the set when the last object unregisters. */
	Solver->GetResimulationManager().SetFullResimObjects_External(PhysicsObjects);

	/** Logged on change only: zero declared while tracked is silent failure (all fall back to object-state heuristic). */
	if (PhysicsObjects.IsEmpty() && !TrackedObjects.IsEmpty())
	{
		UE_CADENCE_LOG(Warning, "Declared NO game-thread-driven bodies to the solver though %d source(s) are tracked - none of them moves a valid FBodyInstance. Every body will be classified from object state instead (a kinematic body becomes ResimAsFollower and is driven from recorded history during a resim).",
			TrackedObjects.Num());
	}
	else
	{
		UE_CADENCE_LOG(Log, "Declared %d game-thread-driven body/bodies to the solver as FullResim, from %d tracked source(s)",
			PhysicsObjects.Num(), TrackedObjects.Num());
	}

	DeclaredFullResimSolver = Solver;
	DeclaredFullResimObjects = MoveTemp(PhysicsObjects);
	PeakDeclaredFullResimObjects = FMath::Max(PeakDeclaredFullResimObjects, DeclaredFullResimObjects.Num());
}

void UCadenceSubsystem::DetachTrackedProxiesFromForwardProducer(Chaos::FPhysicsSolver* Solver, const UCadenceStateCacheSubsystem* StateCache, const TArray<UObject*>& ResimObjects)
{
	check(IsInGameThread());

	if (Solver == nullptr)
	{
		return;
	}

	const bool bLog = GCadenceDebugLogPhysicsResim != 0;

	/** Tracked sources name their own bodies, which reaches entities as well as actors. */
	TArray<FBodyInstance*> Bodies;
	if (StateCache != nullptr)
	{
		StateCache->GetPhysicsBodies(ResimObjects, Bodies);
	}

	int32 NumDetached = 0;
	for (FBodyInstance* Body : Bodies)
	{
		/** Chaos physics actor handle IS the proxy (FDirtySet key). */
		if (IPhysicsProxyBase* Proxy = Body->GetPhysicsActor())
		{
			if (Proxy->GetDirtyIdx() != INDEX_NONE)
			{
				Solver->RemoveDirtyProxy(Proxy);
				++NumDetached;
			}
		}
	}

	if (bLog && NumDetached > 0)
	{
		UE_CADENCE_LOG(Log, "Resim: detached %d tracked prox(y/ies) pinned by the forward producer, so the replay can marshal them",
			NumDetached);
	}
}

void UCadenceSubsystem::MarkResimBodiesDirtyForMarshalling(FCadenceGameThreadResimContext& ResimContext)
{
	check(IsInGameThread());

	UCadenceStateCacheSubsystem* StateCache = ResimContext.StateCache;
	if (StateCache == nullptr)
	{
		return;
	}

	/** Every replayed frame, even an unchanged pose: the recorded write is dropped only for a body the overlay re-pushes. */
	int32 NumObjectsPushed = 0;
	for (UObject* Object : ResimContext.ResimObjects)
	{
		const int32 NumPushed = StateCache->PushPhysicsBodies(MakeArrayView(&Object, 1));
		ResimContext.NumReassertedBodies += NumPushed;
		NumObjectsPushed += (NumPushed > 0) ? 1 : 0;
	}

	ResimContext.NumReassertedObjects = FMath::Max(ResimContext.NumReassertedObjects, NumObjectsPushed);
	++ResimContext.NumReassertSteps;
}

void UCadenceSubsystem::GatherResimPlayers(UWorld* World, UCadenceStateCacheSubsystem* StateCache, const TArray<UObject*>& ResimObjects, bool bPhysicsRewound, TArray<FCadenceResimPlayer>& OutPlayers) const
{
	check(IsInGameThread());

	OutPlayers.Reset();
	UCadenceInputSubsystem* InputBuffer = World ? World->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	const AGameStateBase* GameState = World ? World->GetGameState() : nullptr;
	if (InputBuffer == nullptr || GameState == nullptr || StateCache == nullptr || !UCadenceInputSubsystem::IsInputEnabled())
	{
		return;
	}

	/** A tracked pawn the rewind skipped would move twice if its input fired from head state. */
	TArray<UObject*> TrackedObjects;
	StateCache->GetTrackedObjects(TrackedObjects);

	/** Without a physics rewind only input whose effects land on something this resim rewound re-fires: a replayed force would ride into the next forward step. */
	TArray<const APlayerState*> RewoundDrivers;
	StateCache->GetDrivingPlayers(ResimObjects, RewoundDrivers);

	/** PlayerArray rather than controllers: a client has no controller for another player; one entry per player keeps the re-fire disjoint. */
	FCadenceInputSinks Sinks;
	for (const APlayerState* PS : GameState->PlayerArray)
	{
		/** Bots and unregistered players have nothing keyed under their id. */
		if (!UCadenceInputSubsystem::IsInputSourcePlayer(PS))
		{
			continue;
		}

		/** Rewound: the GT rewind restored the pawn, or the physics rewind restores its untracked simulating body; an untracked kinematic pawn is not rewound and its input would move it again. */
		APawn* Pawn = PS->GetPawn();
		const bool bPawnResimulated = Pawn != nullptr && ResimObjects.Contains(Pawn);
		const UPrimitiveComponent* Root = Pawn ? Cast<UPrimitiveComponent>(Pawn->GetRootComponent()) : nullptr;
		const bool bPawnPhysicsRewound = bPhysicsRewound && !bPawnResimulated && Root != nullptr && Root->IsSimulatingPhysics() && !TrackedObjects.Contains(Pawn);
		APawn* RewoundPawn = (bPawnResimulated || bPawnPhysicsRewound) ? Pawn : nullptr;

		if (!bPhysicsRewound && RewoundPawn == nullptr && !RewoundDrivers.Contains(PS))
		{
			continue;
		}

		FCadenceResimPlayer ResimPlayer;
		ResimPlayer.Player = PS;
		ResimPlayer.RewoundPawn = RewoundPawn;

		const APlayerController* PC = PS->GetPlayerController();
		if (PC != nullptr && PC->IsLocalController())
		{
			/** Replayed from Cadence's recorder, or from one outside Cadence that bound OnResimLocalInput. */
			if (!UCadenceInputSubsystem::HasLocalRecorder(PC) && !InputBuffer->OnResimLocalInput.IsBound())
			{
				continue;
			}
			ResimPlayer.Mode = (RewoundPawn != nullptr) ? ECadenceResimInput::LocalFullRecord : ECadenceResimInput::LocalControllerRecord;
		}
		else
		{
			/** Remote input fires from the ring, which only a client replays; a player with nothing to fire into, no sink and no listener, is left out. */
			Sinks.Reset();
			if (World->GetNetMode() == NM_Client)
			{
				InputBuffer->GatherInputSinks(*PS, ECadenceInputPass::Observer, /*bIncludePawn*/ RewoundPawn != nullptr, Sinks);
			}
			if (Sinks.IsEmpty() && (World->GetNetMode() != NM_Client || !InputBuffer->OnClientRemoteInputFired.IsBound()))
			{
				continue;
			}
			ResimPlayer.Mode = ECadenceResimInput::RemoteSinks;
			/** Kept for every resimulated frame of this resim, which fires into the same sinks while each keeps the owner it had here. */
			ResimPlayer.Sinks = Sinks;
			ResimPlayer.SinkOwners.Reset();
			for (const TWeakObjectPtr<UEnhancedInputComponent>& Sink : Sinks)
			{
				ResimPlayer.SinkOwners.Add(Sink.IsValid() ? Sink->GetOwner() : nullptr);
			}
			ResimPlayer.bSinksGathered = true;
		}

		OutPlayers.Add(ResimPlayer);
	}
}

UCadenceSubsystem::FInputDispatchCaptureScope::FInputDispatchCaptureScope(const UWorld* World)
	: Cadence(UCadenceSubsystem::GetActiveFor(World))
{
	if (Cadence != nullptr)
	{
		Cadence->BeginInputDispatchCapture();
	}
}

UCadenceSubsystem::FInputDispatchCaptureScope::~FInputDispatchCaptureScope()
{
	if (Cadence != nullptr)
	{
		Cadence->EndInputDispatchCapture(Cadence->CadenceFrameNumber);
	}
}

bool UCadenceSubsystem::WantsObservedInputBodies() const
{
	return EngagedFrameModel != ECadenceFrameModel::VariableFrame && GCadenceCoupledPhysics != 0;
}

void UCadenceSubsystem::BeginInputDispatchCapture()
{
	check(IsInGameThread());

	if (InputDispatchCaptureDepth++ > 0)
	{
		return;
	}

	/** Nothing reads the observed frames but the fixed tick's physics resim. */
	if (!WantsObservedInputBodies())
	{
		return;
	}

	/** Clients only: a server never resimulates, and a replayed frame re-derives rather than records. */
	UWorld* World = GetWorld();
	Chaos::FPhysicsSolver* Solver = CadenceResolveSolver(World);
	if (bResimulatingFrame || Solver == nullptr || World->GetNetMode() != NM_Client || GetActiveFor(World) == nullptr)
	{
		return;
	}

	LLM_SCOPE_BYTAG(Cadence_Simulation);
	bInputDispatchCaptureOpen = true;
	InputDispatchPreDirtyBodies.Reset();
	ForEachBodyWithPendingForce(*Solver, [this](const Chaos::FGeometryParticle& Particle)
		{
			InputDispatchPreDirtyBodies.Add(&Particle);
		});
}

void UCadenceSubsystem::EndInputDispatchCapture(uint64 Frame)
{
	check(IsInGameThread());

	/** Engagement can change between a Begin and its End; an End with no Begin has nothing to close. */
	if (InputDispatchCaptureDepth == 0 || --InputDispatchCaptureDepth > 0 || !bInputDispatchCaptureOpen)
	{
		return;
	}
	bInputDispatchCaptureOpen = false;

	Chaos::FPhysicsSolver* Solver = CadenceResolveSolver(GetWorld());
	if (Solver == nullptr)
	{
		return;
	}

	LLM_SCOPE_BYTAG(Cadence_Simulation);
	if (ObservedInputFrames.IsEmpty())
	{
		ObservedInputFrames.SetNum(HistoryBudget.FrameRecords);
	}

	FCadenceObservedInputFrame& Slot = ObservedInputFrames[Frame % static_cast<uint64>(ObservedInputFrames.Num())];
	if (Slot.Frame != Frame)
	{
		Slot.Frame = Frame;
		Slot.Bodies.Reset();
	}

	ForEachBodyWithPendingForce(*Solver, [this, &Slot](const Chaos::FGeometryParticle& Particle)
		{
			if (InputDispatchPreDirtyBodies.Contains(&Particle))
			{
				return;
			}

			if (!Slot.Bodies.ContainsByPredicate([&Particle](const FCadenceObservedBody& Body) { return Body.Particle == &Particle; }))
			{
				Slot.Bodies.Add(FCadenceObservedBody{ Particle.UniqueIdx(), &Particle });
			}
		});
}

void UCadenceSubsystem::HandleRecorderBeginDispatch(const UCadencePlayerInput& PlayerInput, uint64 Frame)
{
	const APlayerController* PC = PlayerInput.GetOuterAPlayerController();
	if (PC != nullptr && PC->GetWorld() == GetWorld())
	{
		BeginInputDispatchCapture();
	}
}

void UCadenceSubsystem::HandleRecorderEndDispatch(const UCadencePlayerInput& PlayerInput, uint64 Frame)
{
	const APlayerController* PC = PlayerInput.GetOuterAPlayerController();
	if (PC != nullptr && PC->GetWorld() == GetWorld())
	{
		EndInputDispatchCapture(Frame);

		/** The local player's input has been raised: the other players whose id comes after it follow, before any tick ordered after local input. */
		if (PC->IsLocalController() && !bResimulatingFrame)
		{
			FireRemoteInputAfterLocal();
		}

		/** A press or a release in this frame's dispatch, a press also as the first level event of an action after a frame without one (a binding on Triggered alone records no Started), a release also as a level in the frame before with none now (the same binding records no Completed), and a Triggered after a frame without one (a hold reaching its threshold): a coalesced group never folds the edge with the frames before it. */
		const TArray<FCadenceInputFrameRecord>& Records = PlayerInput.GetRecordedFrames();
		if (GetWorld()->GetNetMode() == NM_Client && !Records.IsEmpty())
		{
			const FCadenceInputFrameRecord* Current = (Records.Last().CadenceFrame == Frame) ? &Records.Last() : nullptr;
			const FCadenceInputFrameRecord* Before = nullptr;
			if (Current != nullptr)
			{
				Before = (Records.Num() >= 2 && Records[Records.Num() - 2].CadenceFrame + 1 == Frame) ? &Records[Records.Num() - 2] : nullptr;
			}
			else if (Records.Last().CadenceFrame + 1 == Frame)
			{
				Before = &Records.Last();
			}
			bool bEdge = false;
			/** A level in the frame before with none now is the release a binding on Triggered alone never records. */
			for (int32 Index = 0; Before != nullptr && !bEdge && Index < Before->Events.Num(); ++Index)
			{
				const FCadenceInputEventRecord& Earlier = Before->Events[Index];
				if (Earlier.TriggerEvent != ETriggerEvent::Triggered && Earlier.TriggerEvent != ETriggerEvent::Ongoing)
				{
					continue;
				}
				bEdge = Current == nullptr || !Current->Events.ContainsByPredicate([&Earlier](const FCadenceInputEventRecord& Now)
				{
					return Now.Action == Earlier.Action && (Now.TriggerEvent == ETriggerEvent::Triggered || Now.TriggerEvent == ETriggerEvent::Ongoing);
				});
			}
			const auto* CurrentEvents = (Current != nullptr) ? &Current->Events : nullptr;
			for (int32 Index = 0; !bEdge && CurrentEvents != nullptr && Index < CurrentEvents->Num(); ++Index)
			{
				const FCadenceInputEventRecord& Record = (*CurrentEvents)[Index];
				if (Record.TriggerEvent == ETriggerEvent::Started || Record.TriggerEvent == ETriggerEvent::Completed || Record.TriggerEvent == ETriggerEvent::Canceled)
				{
					bEdge = true;
					break;
				}
				if (Record.TriggerEvent == ETriggerEvent::Triggered || Record.TriggerEvent == ETriggerEvent::Ongoing)
				{
					auto HadBefore = [Before, &Record](bool bTriggeredOnly)
					{
						return Before != nullptr && Before->Events.ContainsByPredicate([&Record, bTriggeredOnly](const FCadenceInputEventRecord& Earlier)
						{
							return Earlier.Action == Record.Action && (Earlier.TriggerEvent == ETriggerEvent::Triggered || (!bTriggeredOnly && Earlier.TriggerEvent == ETriggerEvent::Ongoing));
						});
					};
					if (!HadBefore(false) || (Record.TriggerEvent == ETriggerEvent::Triggered && !HadBefore(true)))
					{
						bEdge = true;
						break;
					}
				}
			}
			if (bEdge)
			{
				if (UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(GetWorld()))
				{
					StateCache->MarkInputEdgeFrame(Frame, INDEX_NONE);
				}
			}
		}
	}
}

void UCadenceSubsystem::ForEachLiveObservedInputBody(Chaos::FPhysicsSolver* Solver, uint64 FirstFrame, uint64 LastFrame, TFunctionRef<void(IPhysicsProxyBase&)> Visit) const
{
	if (Solver == nullptr || ObservedInputFrames.IsEmpty())
	{
		return;
	}

	const uint64 NumSlots = static_cast<uint64>(ObservedInputFrames.Num());
	for (uint64 Frame = FirstFrame; Frame <= LastFrame; ++Frame)
	{
		const FCadenceObservedInputFrame& Slot = ObservedInputFrames[Frame % NumSlots];
		if (Slot.Frame != Frame)
		{
			continue;
		}

		for (const FCadenceObservedBody& Body : Slot.Bodies)
		{
			/** The solver still mapping the index to this same particle is what proves it alive; a destroyed body is never dereferenced. */
			if (!Body.UniqueIdx.IsValid() || Solver->UniqueIdxToGTParticle_External(Body.UniqueIdx) != Body.Particle)
			{
				continue;
			}

			IPhysicsProxyBase* Proxy = Body.Particle->GetProxy();
			if (Proxy != nullptr && !Proxy->GetMarkedDeleted())
			{
				Visit(*Proxy);
			}
		}
	}
}

void UCadenceSubsystem::DetachObservedInputBodiesFromForwardProducer(Chaos::FPhysicsSolver* Solver, uint64 FirstFrame, uint64 LastFrame)
{
	check(IsInGameThread());

	ForEachLiveObservedInputBody(Solver, FirstFrame, LastFrame, [Solver](IPhysicsProxyBase& Proxy)
		{
			if (Proxy.GetDirtyIdx() != INDEX_NONE)
			{
				Solver->RemoveDirtyProxy(&Proxy);
			}
		});
}

void UCadenceSubsystem::MarkObservedInputBodiesDirtyForMarshalling(Chaos::FPhysicsSolver* Solver, uint64 Frame)
{
	check(IsInGameThread());

	int32 NumMarked = 0;
	ForEachLiveObservedInputBody(Solver, Frame, Frame, [Solver, &NumMarked](IPhysicsProxyBase& Proxy)
		{
			Solver->AddDirtyProxy(&Proxy);
			++NumMarked;
		});

	if (NumMarked > 0 && GCadenceDebugLogPhysicsResim != 0)
	{
		UE_CADENCE_LOG(Log, "Resim step %llu: re-pushed %d body/bodies the forward pass's input gave a force", (unsigned long long)Frame, NumMarked);
	}
}

void UCadenceSubsystem::RefireResimInput(const FCadenceActiveResim& Resim)
{
	UE::Cadence::FCadencePerfScope RefireScope(&PerfCounters, UE::Cadence::EPerfPhase::InputRefire);
	const FCadenceGameThreadResimContext& ResimContext = *Resim.Context;
	UWorld* World = ResimContext.World;

	/** Re-fire the frame's input so the resim consumes what the forward pass did; a coalesced step resolves each player's input once over the frames it stands for, as the server resolves a frame over its span. */
	if (ResimContext.bVariableFrame)
	{
		const double StepSeconds = GetPhysicsStepSeconds(World);
		/** The folded frames' recorded dts weigh the owner's levels, zero for a frame a dispatch cap left without time; a frame without a recorded clock weighs as the last forward frame did. */
		TArray<double, TInlineAllocator<16>> FrameWeights;
		for (uint64 ResimFrame = Resim.ResimFrame; ResimFrame <= Resim.LastResimFrame; ++ResimFrame)
		{
			const FCadenceFrameMeta* Meta = ResimContext.StateCache != nullptr ? ResimContext.StateCache->FindFrameMeta(ResimFrame) : nullptr;
			FrameWeights.Add((Meta != nullptr && (Meta->FrameDt > 0.0 || Meta->TimeSeconds > 0.0)) ? FMath::Max(Meta->FrameDt, 0.0) : FMath::Max(LastVariableFrameDt, ResimContext.FixedDeltaTime));
		}
		CadenceFrameNumber = Resim.LastResimFrame;
		/** Other players' input re-fires from the ring as forward did: with sub-step input once over the step's span of step instants (a group's span covers every frame it folds), else frame by frame once per physics step, by the step's first part, the handlers holding the level through the later ones; a held level decays with its age. */
		auto FireRemote = [this, &Resim, &ResimContext, StepSeconds](ECadenceRemoteInputOrder Order)
		{
			if ((CadenceIsSubStepInputEnabled() || Resim.LastResimFrame > Resim.ResimFrame) && StepSeconds > 0.0 && ResimContext.StateCache != nullptr)
			{
				FireRemoteResimInputOverFrames(Resim, Resim.ResimFrame, Resim.LastResimFrame, StepSeconds, Order);
			}
			else if (Resim.FramePart == 0)
			{
				for (uint64 ResimFrame = Resim.ResimFrame; ResimFrame <= Resim.LastResimFrame; ++ResimFrame)
				{
					CadenceFrameNumber = ResimFrame;
					FireRemoteResimInputOverFrames(Resim, ResimFrame, ResimFrame, StepSeconds, Order);
				}
			}
			CadenceFrameNumber = Resim.LastResimFrame;
		};
		/** The players in the forward pass's order: what fired before the local player's input there fires before its record here. After the step only the local player's trailing releases are owed: the other players' span fired whole before it. */
		const bool bOrdered = World != nullptr && World->GetNetMode() == NM_Client;
		const bool bAfterStep = ResimInputPhase == ECadenceSpanInputPhase::AfterStep;
		if (bOrdered && !bAfterStep)
		{
			FireRemote((InputOrderLocalPlayerId != INDEX_NONE) ? ECadenceRemoteInputOrder::BeforeLocal : ECadenceRemoteInputOrder::All);
		}
		/** The local player's recorded input as the phase asks: the record in a step's first part, the levels alone in a later part, the trailing releases after the step. */
		RefireRecordedInput(World, Resim.ResimFrame, Resim.LastResimFrame, ResimContext.ResimObjectSet, FrameWeights);
		if (bAfterStep)
		{
			return;
		}
		if (!bOrdered)
		{
			FireRemote(ECadenceRemoteInputOrder::All);
		}
		else if (InputOrderLocalPlayerId != INDEX_NONE)
		{
			FireRemote(ECadenceRemoteInputOrder::AfterLocal);
		}
	}
	else if (UCadenceInputSubsystem* InputBuffer = ResimContext.InputBuffer)
	{
		/** One entry per player, so no player's input fires twice in one frame. */
		for (const FCadenceResimPlayer& ResimPlayer : Resim.ResimPlayers)
		{
			InputBuffer->FireResimInputForPlayer(ResimPlayer, Resim.ResimFrame, ResimContext.ResimObjects);
		}
	}
}

void UCadenceSubsystem::ResimGameThreadFrame(const FCadenceGameThreadResimContext& ResimContext, uint64 ResimFrame, TConstArrayView<FCadenceResimPlayer> ResimPlayers)
{
	ResimGameThreadFrames(ResimContext, ResimFrame, ResimFrame, ResimPlayers);
}

void UCadenceSubsystem::ResimGameThreadFrames(const FCadenceGameThreadResimContext& ResimContext, uint64 ResimFrame, uint64 LastResimFrame, TConstArrayView<FCadenceResimPlayer> ResimPlayers, FCadenceFromClientStateCompare* Judge)
{
	UE::Cadence::FCadencePerfScope ResimFrameScope(&PerfCounters, UE::Cadence::EPerfPhase::ResimFrame);

	UWorld* World = ResimContext.World;
	const uint64 HeadFrame = ResimContext.LiveHeadFrame;

	/** A variable frame replays with the dt and clocks it recorded; a fixed one with the step. */
	const FCadenceFrameMeta* Meta = (ResimContext.bVariableFrame && ResimContext.StateCache != nullptr) ? ResimContext.StateCache->FindFrameMeta(ResimFrame) : nullptr;
	/** A frame the driver recorded, its dt included when a dispatch cap left it 0: a recorded frame carries its world time, a claimed slot carries neither. */
	auto IsRecorded = [](const FCadenceFrameMeta* FrameMeta) { return FrameMeta != nullptr && (FrameMeta->FrameDt > 0.0 || FrameMeta->TimeSeconds > 0.0); };
	double FixedDeltaTime = IsRecorded(Meta) ? Meta->FrameDt : ResimContext.FixedDeltaTime;
	/** A coalesced step ends where its last folded frame did: that frame's clock and stamp are the step's, as the summed dt runs to its end. */
	const FCadenceFrameMeta* LastMeta = (LastResimFrame > ResimFrame && ResimContext.bVariableFrame && ResimContext.StateCache != nullptr) ? ResimContext.StateCache->FindFrameMeta(LastResimFrame) : nullptr;
	if (!IsRecorded(LastMeta))
	{
		LastMeta = Meta;
	}
	const bool bRecordedClock = IsRecorded(LastMeta);
	/** A coalesced step integrates the frames it stands for at once: their recorded dts summed. */
	for (uint64 Folded = ResimFrame + 1; Folded <= LastResimFrame; ++Folded)
	{
		const FCadenceFrameMeta* FoldedMeta = (ResimContext.StateCache != nullptr) ? ResimContext.StateCache->FindFrameMeta(Folded) : nullptr;
		FixedDeltaTime += (FoldedMeta != nullptr && (FoldedMeta->FrameDt > 0.0 || FoldedMeta->TimeSeconds > 0.0)) ? FoldedMeta->FrameDt : ResimContext.FixedDeltaTime;
	}

	/** Only place both resim paths replay frames: sole location to count without forgetting a path. */
	++DriverStats.GTResimFrames;
	++DriverStats.TotalGTResimFrames;

	CadenceFrameNumber = LastResimFrame;

	/** The frame's own stamp under the variable frame, what the driver reports while the frame replays: the live physics clock stays at the head through a game-thread replay. */
	int64 ResimStamp = INDEX_NONE;
	if (ResimContext.bVariableFrame)
	{
		const double StepSeconds = GetPhysicsStepSeconds(World);
		if (LastMeta != nullptr && LastMeta->ServerStamp > 0 && StepSeconds > 0.0)
		{
			ResimStamp = EncodeStamp(LastMeta->ServerStamp, LastMeta->CarrySeconds / StepSeconds);
		}
	}
	TGuardValue<int64> ResimulatedStampGuard(ResimulatedFrameStamp, ResimStamp);

	/** This frame again on the world's CVD game-thread track, numbered as its forward frame was: the slot's stamp under the variable frame, the server frame under fixed sub-ticks. */
	TOptional<UE::Cadence::VD::FScopedGameThreadFrame> GameThreadTrackFrame;
	if (UE::Cadence::VD::IsGameThreadTrackEnabled())
	{
		int64 TrackStamp = INDEX_NONE;
		if (ResimContext.bVariableFrame)
		{
			TrackStamp = ResimStamp;
		}
		else if (const uint64 TrackServerFrame = GetCadenceServerFrameNumber(World); TrackServerFrame > 0)
		{
			/**
			 * The live Cadence tick offset, not the one the frame was captured under: no slot records it. They differ only if the offset moved
			 * between the frame and its replay, which a replay within the rings rarely spans; a recorded offset per slot would make it exact.
			 */
			TrackStamp = EncodeStamp(static_cast<int64>(TrackServerFrame), 0.0);
		}
		GameThreadTrackFrame.Emplace(*World, TrackStamp, UE::Cadence::VD::EGameThreadFrameKind::ResimFrame);
		if (FCadenceVDFrameInfo* TrackFrameInfo = UE::Cadence::VD::GetOpenFrameInfo(*World))
		{
			TrackFrameInfo->CadenceFrameNumber = CadenceFrameNumber;
			TrackFrameInfo->ResimSpreadSlice = ResimContext.ResimSpreadSlice;
			TrackFrameInfo->ResimSpreadSlicesAllowed = ResimContext.ResimSpreadSlicesAllowed;
		}
	}

	/** Guard scope ensures bResimulatingFrame cannot remain set if a resimulated tick throws or early-returns. */
	TGuardValue<bool> ResimulatingGuard(bResimulatingFrame, true);

	/** Restore world time for this frame so predicted ticks see correct time (not head frame's time); components cannot fix this themselves. */
	const double HeadTimeSeconds = World->TimeSeconds;
	const double HeadUnpausedTimeSeconds = World->UnpausedTimeSeconds;
	const double HeadRealTimeSeconds = World->RealTimeSeconds;
	const float HeadDeltaTimeSeconds = World->DeltaTimeSeconds;

	/** The frames back to the head at the per-frame fallback: FixedDeltaTime above is the coalesced step's summed dt, not a frame's. */
	const double FramesBack = (HeadFrame > LastResimFrame) ? static_cast<double>(HeadFrame - LastResimFrame) : 0.0;
	const double RewoundBy = FramesBack * ResimContext.FixedDeltaTime;

	if (bRecordedClock && LastMeta != nullptr)
	{
		World->TimeSeconds = LastMeta->TimeSeconds;
		World->UnpausedTimeSeconds = LastMeta->UnpausedTimeSeconds;
		World->RealTimeSeconds = LastMeta->RealTimeSeconds;
	}
	else
	{
		/** Game time advanced by the step each frame; real time by the undilated delta UWorld::Tick was handed. */
		World->TimeSeconds = HeadTimeSeconds - RewoundBy;
		World->UnpausedTimeSeconds = HeadUnpausedTimeSeconds - RewoundBy;
		World->RealTimeSeconds = HeadRealTimeSeconds - RewoundBy / (double)FrameWorldDilation;
	}
	World->DeltaTimeSeconds = static_cast<float>(FixedDeltaTime);

	/** The replayed frame's clock on its CVD frame info, and the slot the resim rewound to, numbered as the track numbers frames. */
	if (FCadenceVDFrameInfo* TrackFrameInfo = UE::Cadence::VD::GetOpenFrameInfo(*World))
	{
		TrackFrameInfo->FrameDt = World->DeltaTimeSeconds;
		TrackFrameInfo->HandlerDeltaSeconds = static_cast<float>(FixedDeltaTime);
		TrackFrameInfo->TimeSeconds = World->TimeSeconds;
		if (ResimContext.bVariableFrame)
		{
			const double StepSeconds = GetPhysicsStepSeconds(World);
			const FCadenceFrameMeta* RewindMeta = ResimContext.StateCache ? ResimContext.StateCache->FindFrameMeta(ResimContext.FirstResimFrame) : nullptr;
			TrackFrameInfo->CarrySeconds = LastMeta != nullptr ? LastMeta->CarrySeconds : 0.0;
			TrackFrameInfo->StepSeconds = StepSeconds;
			if (RewindMeta != nullptr && RewindMeta->ServerStamp > 0 && StepSeconds > 0.0)
			{
				TrackFrameInfo->RewindSlotStamp = EncodeStamp(RewindMeta->ServerStamp, RewindMeta->CarrySeconds / StepSeconds);
			}
		}
		else
		{
			const uint64 TrackServerFrame = GetCadenceServerFrameNumber(World);
			const uint64 FramesSinceRewind = ResimFrame - ResimContext.FirstResimFrame;
			TrackFrameInfo->StepSeconds = ResimContext.FixedDeltaTime;
			if (TrackServerFrame > FramesSinceRewind)
			{
				TrackFrameInfo->RewindSlotStamp = EncodeStamp(static_cast<int64>(TrackServerFrame - FramesSinceRewind), 0.0);
			}
		}
	}

	FCadenceActiveResim Resim;
	/** One trace scope a resimulated frame, its wall-clock in Insights: an ordinary frame's opens here, a FromClientState step opens its own once it knows whether the frame runs in parts, and whichever is open ends with the frame. */
	if (!ResimContext.bFromClientState || ResimContext.StateCache == nullptr)
	{
		TRACE_CPUPROFILER_EVENT_MANUAL_START("Cadence_ResimGameThreadFrame");
		Resim.bTraceScopeOpen = TRACE_CPUPROFILER_EVENT_MANUAL_IS_ENABLED();
	}
	ON_SCOPE_EXIT
	{
		if (Resim.bTraceScopeOpen)
		{
			TRACE_CPUPROFILER_EVENT_MANUAL_END();
		}
	};
	Resim.Context = &ResimContext;
	Resim.ResimFrame = ResimFrame;
	Resim.LastResimFrame = LastResimFrame;
	Resim.ResimPlayers = ResimPlayers;
	Resim.bEndEventsAfterStep = bResimFoldsLocalEdges && LastResimFrame > ResimFrame;

	/** A coalesced step: each object's state before the step is the start its passed-over captures are interpolated from. */
	const bool bInterpolateFolded = LastResimFrame > ResimFrame && ResimContext.StateCache != nullptr;
	if (bInterpolateFolded)
	{
		ResimContext.StateCache->BeginFoldedGroup(ResimContext.ResimObjects, ResimFrame, LastResimFrame + 1);
	}

	/** Frame's simulation: same ordered registry walk as the forward pass (one implementation); the replay's input re-fires inside it. A FromClientState resim runs it in parts, the server's states applied between them at their own instants. */
	const bool bFromClientState = ResimContext.bFromClientState && ResimContext.StateCache != nullptr;
	bool bCompareSkipped = false;
	if (bFromClientState)
	{
		RunFromClientStateResimStep(ResimContext, Resim, FixedDeltaTime, Judge);
	}
	else
	{
		const UE::Cadence::VD::FScopedGameThreadStage ResimPredictedStepStage(TEXT("ResimPredictedStep"));
		ExecutePredictedStep(World, static_cast<float>(FixedDeltaTime), &Resim);
	}
	if (GCadenceDebugResimSleepMs > 0)
	{
		FPlatformProcess::Sleep(static_cast<float>(GCadenceDebugResimSleepMs) / 1000.0f);
	}
	if (GCadenceDebugResimBurnUs > 0)
	{
		/** A spin, not a sleep: the perf ladders need a step cost finer than the scheduler's quantum. */
		const double BurnUntilSeconds = FPlatformTime::Seconds() + static_cast<double>(GCadenceDebugResimBurnUs) * 1e-6;
		while (FPlatformTime::Seconds() < BurnUntilSeconds)
		{
		}
	}

	World->TimeSeconds = HeadTimeSeconds;
	World->UnpausedTimeSeconds = HeadUnpausedTimeSeconds;
	World->RealTimeSeconds = HeadRealTimeSeconds;
	World->DeltaTimeSeconds = HeadDeltaTimeSeconds;

	/** The judge's second question, once every state agreed at its instant: what the step left at the judged capture against the prediction recorded there, which the recapture below would replace. */
	if (bFromClientState && Judge != nullptr && LastResimFrame + 1 == Judge->JudgeFrame && Judge->Skips() && !IsPredictsBreakerTripped(ResimContext.World))
	{
		/** The compare at the capture is a scope of its own, beside the frame's. */
		if (Resim.bTraceScopeOpen)
		{
			TRACE_CPUPROFILER_EVENT_MANUAL_END();
			Resim.bTraceScopeOpen = false;
		}
		const UE::Cadence::VD::FScopedGameThreadStage CompareStage(TEXT("ServerStateCompare"));
		Judge->bSkipped = Judge->MatchesAtCapture();
		bCompareSkipped = Judge->bSkipped;
	}

	/** The judge found every target's state matching: the head stands, so nothing of this step is recorded. */
	if (bCompareSkipped)
	{
		return;
	}

	/** Overwrite predictions with the replay result, keeping history truthful for the next compare (only ResimObjects scoped). The state leaving this frame is the next frame's slot. */
	if (ResimContext.StateCache != nullptr)
	{
		const UE::Cadence::VD::FScopedGameThreadStage RecaptureStage(TEXT("Recapture"));
		/** The captures a coalesced step passed hold the forward pass's predictions: marked, so they are never judged against or rewound to. */
		if (LastResimFrame > ResimFrame)
		{
			ResimContext.StateCache->MarkCapturesStale(ResimFrame + 1, LastResimFrame);
			UE_CLOGF(GCadenceDebugLogGTResim != 0, LogCadence, Log, "[gtresim] resimulated lf=%llu..%llu as one step of %.4f s", (unsigned long long)ResimFrame, (unsigned long long)LastResimFrame, FixedDeltaTime);
		}
		if (bInterpolateFolded)
		{
			/** The captures the step passed over, marked stale above, get interpolated predictions and are usable again: before the recapture, so the interpolation ends on what the step left, not on a server state the recapture restores at the group's end. */
			ResimContext.StateCache->InterpolateFoldedCaptures(ResimFrame, LastResimFrame, [&ResimContext](uint64 Frame)
			{
				const FCadenceFrameMeta* FrameMeta = ResimContext.StateCache->FindFrameMeta(Frame);
				return (FrameMeta != nullptr && (FrameMeta->FrameDt > 0.0 || FrameMeta->TimeSeconds > 0.0)) ? FrameMeta->FrameDt : ResimContext.FixedDeltaTime;
			});
			DriverStats.TotalCapturesInterpolated = ResimContext.StateCache->GetCounters().NumCapturesInterpolated;
		}
		ResimContext.StateCache->RecaptureFrame(LastResimFrame + 1, ResimContext.ResimObjects, ResimContext.LiveHeadFrame + 1, bFromClientState ? ECadenceCaptureView::ClientAtCapture : ECadenceCaptureView::ServerWhereLanded);
		UE::Cadence::VD::TraceTrackedSourceParticles(*World, *ResimContext.StateCache);
	}
}

namespace
{
	/**
	 * Opens the CVD game-thread frame of an alignment step from RewindFrame when the track is traced. It is numbered with the instant the step
	 * starts from, the server's: the slot's authoritative stamp. INDEX_NONE when no server state landed in the slot (the alignment step then
	 * does nothing). The frame stays open through the skip decision: after a skip its particles show the restored prediction pose, traced as
	 * it closes, while the correction the skip judged is in the frame info (UE::Cadence::VD::SetAlignmentStepOutcome).
	 */
	void OpenAlignmentStepTrackFrame(TOptional<UE::Cadence::VD::FScopedGameThreadFrame>& OutFrame, const UWorld& World, const UCadenceStateCacheSubsystem& StateCache, uint64 RewindFrame)
	{
		if (!UE::Cadence::VD::IsGameThreadTrackEnabled())
		{
			return;
		}

		const FCadenceFrameMeta* Meta = StateCache.FindFrameMeta(RewindFrame);
		const int64 TrackStamp = (Meta != nullptr && (Meta->AuthoritativeStamp >> UCadenceSubsystem::GetStampFractionBits()) > 0) ? Meta->AuthoritativeStamp : static_cast<int64>(INDEX_NONE);
		OutFrame.Emplace(World, TrackStamp, UE::Cadence::VD::EGameThreadFrameKind::AlignmentStep);

		/** The frame RunAlignmentStep runs as (the tail of the frame before the slot), set here so a step that returns early still carries it. */
		if (FCadenceVDFrameInfo* TrackFrameInfo = UE::Cadence::VD::GetOpenFrameInfo(World))
		{
			TrackFrameInfo->CadenceFrameNumber = (RewindFrame > 0) ? RewindFrame - 1 : 0;
		}
	}

	/**
	 * Reads, once the alignment step has aligned them, the states the correction at RewindFrame compares for each of the Restored objects whose
	 * slot holds a server summary over a prediction: the client's prediction at the slot (FCadenceAuthoritativeSlot::PredictedSummary) into
	 * OutPredicted and the aligned current state into OutAligned, the pair AlignedStateMatchesPrediction judges. An object without a predicted
	 * summary is skipped. For the alignment step's frame (UE::Cadence::VD::SetAlignmentStepOutcome); reads only while that frame is open and traced,
	 * so a resim the track does not record reads nothing.
	 */
	void ReadAlignmentStepCorrection(const TOptional<UE::Cadence::VD::FScopedGameThreadFrame>& AlignmentStepTrackFrame, const UWorld& World, const UCadenceStateCacheSubsystem& StateCache,
		uint64 RewindFrame, TConstArrayView<UObject*> Restored, TArray<FCadenceTrackedState>& OutPredicted, TArray<FCadenceTrackedState>& OutAligned)
	{
		if (!AlignmentStepTrackFrame.IsSet() || UE::Cadence::VD::GetOpenFrameInfo(World) == nullptr)
		{
			return;
		}

		for (UObject* Object : Restored)
		{
			FCadenceAuthoritativeSlot Slot;
			FCadenceBodyState Aligned;
			if (Object == nullptr || !StateCache.ReadAuthoritativeSlot(Object, RewindFrame, Slot) || !Slot.bSummaryAuthoritative || !Slot.PredictedSummary.IsSet()
				|| !StateCache.ReadCurrentState(Object, Aligned))
			{
				continue;
			}
			FCadenceTrackedState& Predicted = OutPredicted.AddDefaulted_GetRef();
			Predicted.Object = Object;
			Predicted.State = *Slot.PredictedSummary;
			FCadenceTrackedState& AlignedState = OutAligned.AddDefaulted_GetRef();
			AlignedState.Object = Object;
			AlignedState.State = Aligned;
		}
	}
}

/** Moves each server-state target to the newest frame past its own that holds a landing for its object in every channel its own slot had (a newer summary for a summary, a newer opaque state for an opaque one), matched or not, scanning down from the head slot; reports the frames advanced in all and the targets held where nothing newer landed. With bIncludeInputTargets a target queued for a corrected input that waited behind a ResimSpread moves too, once a slot past it holds a received state in every channel the server corrects for its object: the server state at the newer slot holds that input up to its own instant, and the resim from it fires what came after. What the input did to another object before that slot is not resimulated: that object keeps its prediction until its own next server state, the price of a wait that never deepens the resim. */
static void CadenceAdvanceDeferredTargets(const UCadenceStateCacheSubsystem& StateCache, TArray<FCadenceGTResimTarget>& Targets, uint64 HeadSlot, bool bIncludeInputTargets, uint64& OutAdvancedFrames, int32& OutHeldTargets)
{
	OutAdvancedFrames = 0;
	OutHeldTargets = 0;
	for (FCadenceGTResimTarget& Target : Targets)
	{
		UObject* Object = Target.Object.Get();
		/** A target queued to record its object's captures stays at its frame too: moved to a newer state, the replay would leave the captures before it as they are. */
		if (Object == nullptr || Target.bRecordsCaptures || (Target.bResimsInput && !(bIncludeInputTargets && Target.bWaitedForResimSpread)))
		{
			continue;
		}
		/** The oldest of each channel's newest landing from the target's slot to the head, matched or not: a newer landing supersedes an older divergence of the same object (the server agreed with the client there, or the resim from it restores the newer state), so a wait never deepens the resim past the object's newest state. */
		uint64 NewestSummary = TNumericLimits<uint64>::Max();
		uint64 NewestOpaque = TNumericLimits<uint64>::Max();
		bool bServerSendsSummary = false;
		bool bServerSendsOpaque = false;
		for (uint64 Frame = HeadSlot; Frame >= Target.LocalFrame && (NewestSummary == TNumericLimits<uint64>::Max() || NewestOpaque == TNumericLimits<uint64>::Max()); --Frame)
		{
			FCadenceAuthoritativeSlot Slot;
			if (StateCache.ReadAuthoritativeSlot(Object, Frame, Slot))
			{
				/** A state the misprediction timeout made up is the source's last received one, older than the input: no landing for a target that waits to replay it. */
				const bool bCounts = !(Target.bResimsInput && Slot.bTimeoutCorrected);
				NewestSummary = (NewestSummary == TNumericLimits<uint64>::Max() && bCounts && Slot.bSummaryAuthoritative) ? Frame : NewestSummary;
				NewestOpaque = (NewestOpaque == TNumericLimits<uint64>::Max() && bCounts && Slot.bOpaqueAuthoritative) ? Frame : NewestOpaque;
				bServerSendsSummary |= Slot.bServerSendsSummary;
				bServerSendsOpaque |= Slot.bServerSendsOpaque;
			}
			if (Frame == 0)
			{
				break;
			}
		}
		/** A target queued for a corrected input moves only to landings that carry every channel the server corrects for its object: one channel alone leaves standing, in the other, what the old input wrote, which no resim from the newer slot redoes. A landing that carries a channel in part leaves the same in what it omits, until the server sends it or the misprediction timeout corrects it: accepted, an input bearing no state, since a resim that passes the object's newest state on the way fires no input edge in that state's alignment gap and ends further off. */
		const bool bInputTargetLacksChannel = Target.bResimsInput && ((bServerSendsSummary && NewestSummary == TNumericLimits<uint64>::Max()) || (bServerSendsOpaque && NewestOpaque == TNumericLimits<uint64>::Max()));
		/** A capture a coalesced resim stepped over is no place to rewind to: the newest recomputed one at or before it that holds a slot for the object, or none; a landing past the rewind frame is the resim's to restore, never the aligned compare's to skip. */
		const uint64 Chosen = bInputTargetLacksChannel ? TNumericLimits<uint64>::Max() : FMath::Min(NewestSummary, NewestOpaque);
		const uint64 Advanced = (Chosen != TNumericLimits<uint64>::Max()) ? StateCache.FreshFrameAtOrBefore(Chosen) : Chosen;
		FCadenceAuthoritativeSlot AdvancedSlot;
		const bool bHoldsSlot = Advanced != TNumericLimits<uint64>::Max() && Advanced > Target.LocalFrame && StateCache.ReadAuthoritativeSlot(Object, Advanced, AdvancedSlot);
		/** A corrected input is given up only for a slot the server's own state fills in every channel it sends for the object: with one channel there, the resim from the slot would integrate from what the old input wrote in the other until its later landing. */
		const bool bInputSlotIsWhole = !Target.bResimsInput || (!AdvancedSlot.bTimeoutCorrected && (!bServerSendsSummary || AdvancedSlot.bSummaryAuthoritative) && (!bServerSendsOpaque || AdvancedSlot.bOpaqueAuthoritative));
		if (bHoldsSlot && bInputSlotIsWhole)
		{
			OutAdvancedFrames += Advanced - Target.LocalFrame;
			Target.LocalFrame = Advanced;
			/** Short of its landing, or of the other channel's later landing, the target is no candidate for the aligned skip: the resim must restore what lies past the rewind slot. */
			const uint64 Latest = FMath::Max(NewestSummary != TNumericLimits<uint64>::Max() ? NewestSummary : Chosen, NewestOpaque != TNumericLimits<uint64>::Max() ? NewestOpaque : Chosen);
			Target.bLandsLater = Advanced < Latest;
		}
		else
		{
			++OutHeldTargets;
		}
	}
}

void UCadenceSubsystem::DriveGameThreadResim(UWorld* World)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Cadence_DriveGameThreadResim);

	check(IsInGameThread());

	/** Same guard as DrivePhysicsResim (called sequentially, not nested). */
	if (!ensureMsgf(!bInResimDrive, TEXT("Cadence game-thread resim driver re-entered while a resim was already in progress")))
	{
		return;
	}
	TGuardValue<bool> ResimDriveGuard(bInResimDrive, true);

	if (bGameThreadResimDrivenByPhysicsThisFrame)
	{
		bGameThreadResimDrivenByPhysicsThisFrame = false;

		/** Physics already replayed the GT interleaved with its steps; replaying again would double-apply, unless it re-queued divergences older than its start, which are served here rather than left to starve. */
		const bool bServeOwed = bGameThreadResimOwedAfterPhysics;
		bGameThreadResimOwedAfterPhysics = false;
		if (!bServeOwed)
		{
			return;
		}
	}
	bGameThreadResimOwedAfterPhysics = false;

	if (GCadenceClientPrediction == 0 || World == nullptr)
	{
		/** Drain queue (don't let it accumulate for multi-second hitches when driver re-enabled). */
		if (World != nullptr)
		{
			if (UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World))
			{
				StateCache->DiscardPendingGTResims();
			}
		}
		/** A ResimSpread in flight goes with the queue: nothing would run its next slice. */
		ClearResimSpread();
		bDroppedResimSpreadUnserved = false;
		return;
	}
	/** Client only: only client runs ahead and mispredicts. */
	if (World->GetNetMode() != NM_Client)
	{
		return;
	}
	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);
	if (StateCache == nullptr)
	{
		return;
	}

	/** Already aged out against the rings in RunFixedTicks, so every target here is restorable. */
	TArray<FCadenceGTResimTarget> Targets;
	StateCache->TakePendingGTResims(Targets);

	/** A ResimSpread dropped in this drive puts its corrections back for the next frame: what the drive serves below is not them. */
	bool bDroppedResimSpreadNow = false;
	/** A ResimSpread in flight runs its next slice, or holds for this frame; no second resim starts beside it. One that can no longer carry on is dropped: its targets go back on the queue for the next frame, and what the queue held this frame is served below. */
	if (ResimSpread.IsSet())
	{
		const ECadenceResimSpreadEnd SpreadEnd = FindResimSpreadEnd(*StateCache);
		if (SpreadEnd == ECadenceResimSpreadEnd::None)
		{
			ContinueResimSpread(World, *StateCache, Targets);
			return;
		}
		AbortResimSpread(*StateCache, SpreadEnd);
		bDroppedResimSpreadNow = true;
		/** What was queued beside it is served by a resim too: the history it would be judged against is corrected behind the dropped ResimSpread's resume slot and the head is not. */
		for (FCadenceGTResimTarget& Target : Targets)
		{
			Target.bAlwaysResims = true;
		}
	}
	if (Targets.Num() == 0)
	{
		/** Absence of "GT resim DRIVEN" line is signal that no resim ran. Nothing is left on the queue of what an earlier drop put back. */
		bDroppedResimSpreadUnserved = bDroppedResimSpreadUnserved && bDroppedResimSpreadNow;
		return;
	}

	/** A divergence a ResimSpread left on the queue waited as a deferred one does: every target, one queued for a corrected input too, is served from its object's newest server state, so the resim starts at that state's slot, where an input edge in the state's alignment gap is fired, instead of passing it on the way, where it is not. */
	if (Targets.ContainsByPredicate([](const FCadenceGTResimTarget& Target) { return Target.bWaitedForResimSpread; }))
	{
		CadenceAdvanceDeferredTargets(*StateCache, Targets, CadenceFrameNumber + 1, /*bIncludeInputTargets*/ true, DriverStats.LastDeferAdvancedFrames, DriverStats.LastDeferHeldTargets);
	}

	const bool bLog = GCadenceDebugLogGTResim != 0;
	/** cadence.Resim.ResimSpread.Enable: a resim over its slice allowance runs in slices; the budget wait and the guard are not used. */
	const bool bResimSpread = GCadenceResimSpreadEnable != 0 && EngagedFrameModel == ECadenceFrameModel::VariableFrame;

	/** Rewind to earliest divergence, replay whole registered set (rewinding one object alone breaks interactions). */
	uint64 RewindFrame = TNumericLimits<uint64>::Max();
	for (const FCadenceGTResimTarget& Target : Targets)
	{
		if (Target.Object.IsValid() && Target.LocalFrame < RewindFrame)
		{
			RewindFrame = Target.LocalFrame;
		}
	}

	/** Every queued object died. */
	const uint64 LiveHeadFrame = CadenceFrameNumber;
	if (RewindFrame == TNumericLimits<uint64>::Max())
	{
		bDroppedResimSpreadUnserved = bDroppedResimSpreadUnserved && bDroppedResimSpreadNow;
		return;
	}

	/** Slot Head+1 is the live state after the head frame. A divergence past it cannot be applied yet, so it waits for the head. */
	const uint64 NextFrame = LiveHeadFrame + 1;
	if (RewindFrame > NextFrame)
	{
		StateCache->RequeuePendingGTResims(Targets);
		return;
	}

	/** A resim takes the targets from here: one it puts back waits as a deferred target does, no longer as one a ResimSpread left, which the returns above still are. */
	for (FCadenceGTResimTarget& Target : Targets)
	{
		Target.bWaitedForResimSpread = false;
	}
	/** Called where a resim begins on the targets: what an earlier drop put back is served from there, not before; a wait leaves the head uncorrected for it and the misprediction timeout held. */
	auto NoteResimBegins = [this, bDroppedResimSpreadNow]()
	{
		bDroppedResimSpreadUnserved = bDroppedResimSpreadUnserved && bDroppedResimSpreadNow;
	};

	const bool bReport = UE::Cadence::Reports::IsEnabled();
	const uint64 ResimStartCycles = bReport ? FPlatformTime::Cycles64() : 0;
	/** Set when the aligned server state matched the prediction, so the report says nothing replayed by choice. */
	bool bSkipped = false;
	/** Every tracked object's head pose before the rewind, so the report can say how far the resim moved each one. */
	if (FCadenceResimReportScratch* ReportScratch = UpdateResimReportScratch(ResimReportScratch, bReport))
	{
		ReportScratch->HeadStatesBefore.Reset();
		StateCache->ReadTrackedStates(ReportScratch->HeadStatesBefore);
	}
	const int32 NumTargets = Targets.Num();

	/** The aligned error at the rewind slot, for the report: the largest distance between a target's server state and the prediction there; negative until measured. */
	double RewindErrorCm = -1.0;

	/** Set while the FromClientState alignment's judge asks at the capture after the server's instant agreed: the slot then holds the instant's verdict on the vars, not the capture's. */
	bool bCaptureAfterInstant = false;
	/** After rewind and alignment to the rewind slot: whether the server state of every target queued there matches the prediction closely enough to skip; measures the aligned error there for the report either way. */
	auto AlignedStateMatchesPrediction = [this, StateCache, &Targets, RewindFrame, bLog, &RewindErrorCm, &bCaptureAfterInstant]() -> bool
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Cadence_ResimCompare);
		double MaxPosErr = 0.0;
		double MaxRotErrDeg = 0.0;
		double MaxScaleErr = 0.0;
		const UObject* WorstObject = nullptr;
		bool bMeasured = false;
		bool bJudgeable = true;
		/** Why the slot cannot be judged, for the log. */
		FString NotJudgeable;
		TArray<UObject*, TInlineAllocator<16>> SlotObjects;
		for (const FCadenceGTResimTarget& Target : Targets)
		{
			/** A divergence for a corrected input, for a state that landed past the rewind slot, for one that is always resimulated (a timeout correction, or left over from a dropped ResimSpread), for an object that died, or at a slot no judge rewinds to needs the resim. */
			if (Target.bResimsInput || Target.bLandsLater || Target.bAlwaysResims || !Target.Object.IsValid() || Target.LocalFrame != RewindFrame)
			{
				if (bLog)
				{
					NotJudgeable += FString::Printf(TEXT(" %ls(%ls%ls%ls%ls%ls)"), *GetNameSafe(Target.Object.Get()), Target.bResimsInput ? TEXT("input ") : TEXT(""), Target.bLandsLater ? TEXT("lands-later ") : TEXT(""), Target.bAlwaysResims ? TEXT("always ") : TEXT(""),
						(Target.LocalFrame != RewindFrame) ? TEXT("other-slot ") : TEXT(""), Target.Object.IsValid() ? TEXT("") : TEXT("dead "));
				}
				bJudgeable = false;
				continue;
			}
			SlotObjects.AddUnique(Target.Object.Get());
		}
		for (UObject* Object : SlotObjects)
		{
			FCadenceAuthoritativeSlot Slot;
			if (Object == nullptr || !StateCache->ReadAuthoritativeSlot(Object, RewindFrame, Slot))
			{
				NotJudgeable += bLog ? FString::Printf(TEXT(" %ls(no slot)"), *GetNameSafe(Object)) : FString();
				bJudgeable = false;
				continue;
			}
			/** An misprediction-timeout correction stands in for a server state nobody compared the prediction with: it is applied, never skipped. */
			if (Slot.bTimeoutCorrected)
			{
				NotJudgeable += bLog ? FString::Printf(TEXT(" %ls(timeout-corrected)"), *GetNameSafe(Object)) : FString();
				bJudgeable = false;
			}
			/** No server state at the slot is an input misprediction: only a resim can tell what followed. */
			if (!Slot.bSummaryAuthoritative && !Slot.bOpaqueAuthoritative)
			{
				NotJudgeable += bLog ? FString::Printf(TEXT(" %ls(no server state)"), *GetNameSafe(Object)) : FString();
				bJudgeable = false;
			}
			/** An opaque state the landing found different is judged here, integrated to the slot's instant by the alignment step; one the source cannot judge keeps the resim. */
			const bool bVarsDiffered = Slot.bOpaqueAuthoritative && !Slot.bOpaqueMatched && !Slot.bTimeoutCorrected;
			/** Vars that agreed at the server's instant are judged again at the capture, where input that arrived after the frame first ran shows; a source that cannot be judged there keeps the instant's verdict. */
			const bool bVarsAgreedAtInstant = bCaptureAfterInstant && Slot.bOpaqueAuthoritative && Slot.bOpaqueMatched && !Slot.bTimeoutCorrected;
			if (bVarsDiffered || bVarsAgreedAtInstant)
			{
				FString Differences;
				const TOptional<bool> bAlignedMatches = StateCache->JudgeAlignedOpaqueState(Object, RewindFrame, static_cast<double>(GSkipVarFractionTolerance), bLog ? &Differences : nullptr);
				if (bVarsDiffered ? (!bAlignedMatches.IsSet() || !bAlignedMatches.GetValue()) : (bAlignedMatches.IsSet() && !bAlignedMatches.GetValue()))
				{
					UE_CLOGF(bLog, LogCadence, Log, "[gtresim] lf=%llu %ls aligned var state %ls the prediction: resimulating%ls%ls",
						(unsigned long long)RewindFrame, *GetNameSafe(Object), bAlignedMatches.IsSet() ? TEXT("differs from") : TEXT("cannot be judged against"), Differences.IsEmpty() ? TEXT("") : TEXT(": "), *Differences);
					NotJudgeable += bLog ? FString::Printf(TEXT(" %ls(%ls)"), *GetNameSafe(Object), bAlignedMatches.IsSet() ? TEXT("vars differ") : TEXT("vars unjudgeable")) : FString();
					bJudgeable = false;
				}
			}
			FCadenceBodyState Aligned;
			if (!Slot.bSummaryAuthoritative)
			{
				continue;
			}
			if (!Slot.PredictedSummary.IsSet() || !StateCache->ReadCurrentState(Object, Aligned))
			{
				NotJudgeable += bLog ? FString::Printf(TEXT(" %ls(no predicted summary)"), *GetNameSafe(Object)) : FString();
				bJudgeable = false;
				continue;
			}
			const double PosErr = FVector::Dist(Aligned.X, Slot.PredictedSummary->X);
			const double RotErrDeg = FMath::RadiansToDegrees(Aligned.R.AngularDistance(Slot.PredictedSummary->R));
			bMeasured = true;
			/** The tolerance shrinks with the server's move since its previous landing: a state coming to rest gets no later landing to correct what a skip leaves. */
			if (GSkipWithinMovedFraction > 0.0f && Slot.ServerMovedCm >= 0.0)
			{
				const double MovedWithinCm = FMath::Min(static_cast<double>(GSkipResimWithinCm), FMath::Max(static_cast<double>(GSkipSettledWithinCm), static_cast<double>(GSkipWithinMovedFraction) * Slot.ServerMovedCm)) * SlowClient.SkipToleranceScale();
				if (PosErr > MovedWithinCm)
				{
					NotJudgeable += bLog ? FString::Printf(TEXT(" %ls(moved %.2f cm, %.2f cm off)"), *GetNameSafe(Object), Slot.ServerMovedCm, PosErr) : FString();
					bJudgeable = false;
				}
			}
			if (PosErr >= MaxPosErr)
			{
				WorstObject = Object;
			}
			MaxPosErr = FMath::Max(MaxPosErr, PosErr);
			MaxRotErrDeg = FMath::Max(MaxRotErrDeg, RotErrDeg);
			if (EnumHasAnyFlags(Slot.ComparedFields, ECadenceStateFields::Scale))
			{
				MaxScaleErr = FMath::Max(MaxScaleErr, (Aligned.S - Slot.PredictedSummary->S).GetAbsMax());
			}
		}
		if (bMeasured)
		{
			RewindErrorCm = MaxPosErr;
		}
		const double WithinCm = GSkipResimWithinCm * SlowClient.SkipToleranceScale();
		if (EngagedFrameModel != ECadenceFrameModel::VariableFrame || WithinCm <= 0.0 || !bJudgeable)
		{
			UE_CLOGF(bLog && !bJudgeable, LogCadence, Log, "[gtresim] lf=%llu not judgeable: %ls", (unsigned long long)RewindFrame, *NotJudgeable);
			return false;
		}
		/** A forced misprediction (cadence.StateCache.Debug.ForceMispredict) is there to drive its resim: never skipped. */
		if (UCadenceStateCacheSubsystem::ForcesMispredicts())
		{
			return false;
		}
		const double WithinDeg = GSkipResimWithinDeg * SlowClient.SkipToleranceScale();
		const double WithinScale = GSkipResimWithinScale;
		if (MaxPosErr > WithinCm || MaxRotErrDeg > WithinDeg || MaxScaleErr > WithinScale)
		{
			UE_CLOGF(bLog, LogCadence, Log, "[gtresim] lf=%llu %ls aligned server state is %.3f cm / %.3f deg / %.3f scale from the prediction: resimulating",
				(unsigned long long)RewindFrame, *GetNameSafe(WorstObject), MaxPosErr, MaxRotErrDeg, MaxScaleErr);
			return false;
		}
		return true;
	};

	/** Variable frame: the resim applies each received state at the server's instant, and starts at the capture before the rewind slot's, on the client's own state; with no such capture it starts at the rewind slot, after the alignment step. */
	const bool bFromClientState = EngagedFrameModel == ECadenceFrameModel::VariableFrame;
	bool bNoCaptureBefore = false;
	const uint64 ResimStartFrame = bFromClientState ? StateCache->FindFromClientStateResimStartFrame(RewindFrame, StateCache->GetOldestRestorableFrame(NextFrame), bNoCaptureBefore) : RewindFrame;
	const ECadenceCaptureView CaptureView = bFromClientState ? ECadenceCaptureView::ClientAtCapture : ECadenceCaptureView::ServerWhereLanded;

	/** The FromClientState judge over the targets at the rewind slot: what AlignedStateMatchesPrediction refuses to judge, it refuses too. */
	auto MakeFromClientStateCompare = [this, StateCache, &Targets, RewindFrame, bLog]()
	{
		FCadenceFromClientStateCompare Judge;
		Judge.JudgeFrame = RewindFrame;
		Judge.bJudgeable = GSkipResimWithinCm * SlowClient.SkipToleranceScale() > 0.0 && !UCadenceStateCacheSubsystem::ForcesMispredicts();
		for (const FCadenceGTResimTarget& Target : Targets)
		{
			if (Target.bResimsInput || Target.bLandsLater || Target.bAlwaysResims || Target.LocalFrame != RewindFrame || !Target.Object.IsValid())
			{
				UE_CLOGF(bLog && Judge.bJudgeable, LogCadence, Log, "[gtresim] lf=%llu not judgeable: %ls%ls%ls%ls%ls", (unsigned long long)RewindFrame, *GetNameSafe(Target.Object.Get()),
					Target.bResimsInput ? TEXT(" input") : TEXT(""), Target.bLandsLater ? TEXT(" lands-later") : TEXT(""), Target.bAlwaysResims ? TEXT(" always") : TEXT(""), (Target.LocalFrame != RewindFrame) ? TEXT(" other-slot") : TEXT(""));
				Judge.bJudgeable = false;
				continue;
			}
			Judge.Pending.AddUnique(Target.Object.Get());
		}
		for (const UObject* Object : Judge.Pending)
		{
			/** A timeout correction, or a slot with no server state, stands in for nothing the client's state can be compared with. */
			FCadenceAuthoritativeSlot Slot;
			if (!StateCache->ReadAuthoritativeSlot(Object, RewindFrame, Slot) || Slot.bTimeoutCorrected || (!Slot.bSummaryAuthoritative && !Slot.bOpaqueAuthoritative))
			{
				UE_CLOGF(bLog && Judge.bJudgeable, LogCadence, Log, "[gtresim] lf=%llu not judgeable: %ls holds no received state", (unsigned long long)RewindFrame, *GetNameSafe(Object));
				Judge.bJudgeable = false;
			}
		}
		return Judge;
	};

	/** Slot Head+1 is the live state, so restoring it applies the correction with nothing to replay; a FromClientState resim of a state received there starts at the capture before it instead. */
	if (ResimStartFrame == NextFrame)
	{
		NoteResimBegins();
		/** The correction at the head is resim time as a resim's steps are, not the forward frame the slow-client relaxation judges. */
		const uint64 HeadCorrectionStartCycles = FPlatformTime::Cycles64();
		ON_SCOPE_EXIT
		{
			DriverStats.LastResimWallSeconds = static_cast<double>(FPlatformTime::Cycles64() - HeadCorrectionStartCycles) * FPlatformTime::GetSecondsPerCycle64();
			if (bReport)
			{
				ReportResim(World, RewindFrame, LiveHeadFrame, 0, NumTargets, ResimStartCycles, StateCache, *ResimReportScratch, bSkipped, RewindErrorCm);
			}
		};
		TRACE_CPUPROFILER_EVENT_SCOPE(Cadence_ResimHeadRestore);
		UE::Cadence::FCadencePerfScope HeadRestoreScope(&PerfCounters, UE::Cadence::EPerfPhase::HeadRestore);
		FCadenceResimScope HeadScope(*World, StateCache);
		TArray<UObject*> Restored;
		TArray<UObject*> Skipped;
		StateCache->RewindAllToFrame(RewindFrame, Restored, Skipped, NextFrame);
		{
			/** The alignment step's frame stays open through the skip decision, so it carries the outcome and the correction at the rewind slot. */
			TOptional<UE::Cadence::VD::FScopedGameThreadFrame> AlignmentStepTrackFrame;
			TArray<FCadenceTrackedState> PredictedAtSlot;
			TArray<FCadenceTrackedState> AlignedAtSlot;
			if (EngagedFrameModel == ECadenceFrameModel::VariableFrame)
			{
				OpenAlignmentStepTrackFrame(AlignmentStepTrackFrame, *World, *StateCache, RewindFrame);
				{
					const UE::Cadence::VD::FScopedGameThreadStage AlignmentStepStage(TEXT("AlignmentStep"));
					RunAlignmentStep(World, *StateCache, RewindFrame, Restored);
				}
				ReadAlignmentStepCorrection(AlignmentStepTrackFrame, *World, *StateCache, RewindFrame, Restored, PredictedAtSlot, AlignedAtSlot);
			}
			if (AlignedStateMatchesPrediction())
			{
				/** The server agrees with the prediction within tolerance: the prediction stays. */
				StateCache->RestorePredictedAtFrame(RewindFrame, Restored);
				bSkipped = true;
				++DriverStats.TotalSkippedGameThreadResims;
				++DriverStats.SkippedGameThreadResims;
			}
			if (AlignmentStepTrackFrame.IsSet())
			{
				UE::Cadence::VD::SetAlignmentStepOutcome(*World, bSkipped, PredictedAtSlot, AlignedAtSlot);
			}
		}
		if (bFromClientState && !bSkipped)
		{
			/** What the correction left is the client's own state at the live slot from here on: a later FromClientState resim that starts there reads it. */
			StateCache->RecaptureFrame(RewindFrame, Restored, NextFrame, ECadenceCaptureView::ClientAtCapture);
		}
		else if (!bSkipped)
		{
			/** Under the fixed frame model the head goes on from the server's state in this slot, as a driven resim does from its rewind slot. */
			StateCache->NoteResimFromLandedSlots(RewindFrame, Restored);
		}
		++DriverStats.TotalHeadGameThreadResims;
		StateCache->RefreshOverlaps(Restored);
		if (bLog)
		{
			UE_CADENCE_LOG(Log, "CadenceFrame=%llu GT resim at head: restored %d actor(s) from lf=%llu, nothing to replay, %d corrected, %d skipped",
				(unsigned long long)LiveHeadFrame, Restored.Num(), (unsigned long long)RewindFrame, Targets.Num(), Skipped.Num());
		}
		return;
	}

	/** A resim a guard defers waits in the queue, re-queued at each object's newest server state; the next allowed drive serves every divergence from there, as the solver's guards do. */
	const bool bGuardCooldown = !bResimSpread && GCadenceResimGuardFromPerformanceCollapse != 0 && ResimGuardUntilCycles > FPlatformTime::Cycles64();
	bool bDefer = GCadenceResimForceSkip != 0;

	/** The frame budget (cadence.Perf.FrameBudgetMs), variable frame: what the frame has left of it is the resim's, and a resim that cannot fit it even with every group at the time cap waits for the next frame, re-queued at the newest server state (cadence.Perf.MaxBudgetDeferFrames). */
	const double StepSeconds = GetPhysicsStepSeconds(World);
	const bool bVariableFrame = EngagedFrameModel == ECadenceFrameModel::VariableFrame;
	const double FrameBudgetSeconds = bVariableFrame ? UE::Cadence::ResimBudget::FrameBudgetSeconds(GCadencePerfFrameBudgetMs) : 0.0;
	const bool bFrameBudget = FrameBudgetSeconds > 0.0;
	const double FrameSpendSeconds = (FrameBeginCycles != 0) ? static_cast<double>(FPlatformTime::Cycles64() - FrameBeginCycles) * FPlatformTime::GetSecondsPerCycle64() : 0.0;
	FCadenceResimAllowance Allowance;
	Allowance.FrameSeconds = bFrameBudget ? UE::Cadence::ResimBudget::ResimBudgetSeconds(FrameBudgetSeconds, FrameSpendSeconds, GCadencePerfBudgetReserveMs, GCadencePerfResimFloorMs) : -1.0;
	/** The guard measures real time, so it judges against the frame allowance, else the frame's own time. */
	const double GuardBudgetSeconds = bFrameBudget ? Allowance.FrameSeconds : FMath::Max(static_cast<double>(World->DeltaTimeSeconds), StepSeconds);
	DriverStats.FrameBudgetSeconds = FrameBudgetSeconds;
	DriverStats.LastResimBudgetSeconds = GuardBudgetSeconds;
	bool bBudgetDefer = false;
	/** No budget wait under ResimSpread: a resim that does not fit becomes one, and one that cannot runs. */
	if (bFrameBudget && !bDefer && !bGuardCooldown && !bResimSpread && GCadenceResimCoalescingEnable != 0)
	{
		const double MaxStepSeconds = UE::Cadence::ResimBudget::MaxStepSecondsFrom(GCadenceResimCoalescingMaxStepMs);
		const int32 AccurateHeadFrames = FMath::Max(GCadenceResimCoalescingAccurateHeadFrames, 0);
		/** The fewest steps these frames can take: the accurate head one by one, then whole frames packed under the time cap from the slots' dts. */
		const double FallbackDt = LastVariableFrameDt;
		auto FrameDtOf = [StateCache, FallbackDt](uint64 Frame) -> double
		{
			const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(Frame);
			return (Meta != nullptr && (Meta->FrameDt > 0.0 || Meta->TimeSeconds > 0.0)) ? FMath::Max(Meta->FrameDt, 0.0) : FallbackDt;
		};
		const int32 FewestSteps = UE::Cadence::ResimBudget::FewestStepsPacked(AccurateHeadFrames, ResimStartFrame, NextFrame - 1, FrameDtOf, MaxStepSeconds, FMath::Max(GCadenceResimCoalescingMaxGroupFrames, 0));
		/** Priced at the wall clock's step cost against the frame allowance. */
		const double WallStepSeconds = (DriverStats.AvgResimWallStepSeconds > 0.0) ? DriverStats.AvgResimWallStepSeconds : static_cast<double>(LastResimStepCycles) * FPlatformTime::GetSecondsPerCycle64();
		const bool bFrameDoesNotFit = WallStepSeconds > 0.0 && static_cast<double>(FewestSteps) * WallStepSeconds > Allowance.FrameSeconds;
		bBudgetDefer = bFrameDoesNotFit && ConsecutiveBudgetDeferrals < FMath::Max(GCadencePerfMaxBudgetDeferFrames, 0);
	}
	if (bGuardCooldown || bBudgetDefer)
	{
		/** A deferral that would outlast the oldest target's slot serves it now instead: aged out of the history, a correction could only snap at the head. The history is indexed by frames: the variable frame's are the world's, the fixed tick's the steps; a budget deferral waits one frame. */
		const double FrameSeconds = (EngagedFrameModel == ECadenceFrameModel::VariableFrame) ? FMath::Max(static_cast<double>(World->DeltaTimeSeconds), 0.001) : GetPhysicsStepSeconds(World);
		const double GuardSeconds = bGuardCooldown ? static_cast<double>(ResimGuardUntilCycles - FPlatformTime::Cycles64()) * FPlatformTime::GetSecondsPerCycle64() : 0.0;
		const uint64 GuardFrames = (FrameSeconds > 0.0) ? static_cast<uint64>(FMath::CeilToDouble(GuardSeconds / FrameSeconds)) : 0;
		const uint64 WaitFrames = FMath::Max(GuardFrames, bBudgetDefer ? static_cast<uint64>(1) : static_cast<uint64>(0));
		const bool bOutlastsSlot = ResimStartFrame < StateCache->GetOldestRestorableFrame(NextFrame) + WaitFrames;
		bDefer |= !bOutlastsSlot;
		DriverStats.TotalResimServedBeforeAgeOut += bOutlastsSlot ? 1 : 0;
	}
	if (bDefer)
	{
		const bool bBudgetOnly = bBudgetDefer && !bGuardCooldown && GCadenceResimForceSkip == 0;
		DriverStats.TotalResimRejectedByGuard += bGuardCooldown ? 1 : 0;
		DriverStats.TotalResimDeferredForBudget += bBudgetOnly ? 1 : 0;
		DriverStats.TotalResimRejectedByCooldown += (!bGuardCooldown && !bBudgetOnly) ? 1 : 0;
		ConsecutiveBudgetDeferrals += bBudgetOnly ? 1 : 0;
		/** Re-queued at each object's newest server state: the frames the deferral waits do not deepen the resim that serves it. */
		CadenceAdvanceDeferredTargets(*StateCache, Targets, NextFrame, /*bIncludeInputTargets*/ false, DriverStats.LastDeferAdvancedFrames, DriverStats.LastDeferHeldTargets);
		DriverStats.TotalDeferHeldTargets += DriverStats.LastDeferHeldTargets;
		StateCache->RequeuePendingGTResims(Targets);
		return;
	}
	ConsecutiveBudgetDeferrals = 0;
	NoteResimBegins();
	/** ResimSpread: the wall allowance is a fraction of the frame's own time, whatever the frame has spent, and the resim may take the slices its limit allows. */
	if (bResimSpread)
	{
		/** Counted from where the resim starts: under the FromClientState alignment the capture before the rewind slot, further back where captures are sparse. */
		const uint64 FramesToResim = NextFrame - FMath::Min(ResimStartFrame, RewindFrame);
		const double BaseFrameSeconds = (DriverStats.BaseFrameSeconds > 0.0) ? DriverStats.BaseFrameSeconds : FMath::Max(static_cast<double>(World->DeltaTimeSeconds), StepSeconds);
		/** A resim of a frame or two gains nothing on the head in a slice and runs through; so does one whose slice could not put every source back on the live frame's capture, a resimulated frame running every handler; never more slices than fit in half the history, so the resume slot outlives the ResimSpread. */
		int32 SlicesAllowed = 1;
		if (FramesToResim >= 3 && StateCache->CanRestoreForwardStateAtFrame(NextFrame))
		{
			SlicesAllowed = (GCadenceResimSpreadForceSlices > 1) ? GCadenceResimSpreadForceSlices : UE::Cadence::ResimBudget::SlicesAllowed(GCadenceResimSpreadMaxMs, GCadenceResimSpreadMaxFrames, BaseFrameSeconds, 0.5 * HistoryBudget.DepthSeconds, GCadenceResimSpreadMinFrames);
		}
		Allowance = MakeSliceAllowance(World, FramesToResim, SlicesAllowed);
		if (Allowance.SlicesLeft > 1 && !IsResimSpreadWorthIt(*StateCache, FMath::Min(ResimStartFrame, RewindFrame), NextFrame - 1, Allowance, FMath::Max(GCadenceResimCoalescingAccurateHeadFrames, 0)))
		{
			Allowance.SlicesLeft = 1;
			/** Run to the head, the slice puts no head back: the virtual cost counts the rewind alone. */
			Allowance.VirtualOverheadSeconds = FMath::Max(Allowance.VirtualOverheadSeconds - static_cast<double>(FMath::Max(GCadenceDebugResimVirtualHeadRestoreMs, 0.0f)) * 0.001, 0.0);
			++DriverStats.TotalResimSpreadsNotCheaper;
		}
	}
	/** Whether this resim may end short of the head, as the first slice of a ResimSpread. */
	bool bMaySuspend = bResimSpread && Allowance.SlicesLeft > 1;
	const uint64 DriveStartCycles = FPlatformTime::Cycles64();
	/** The guard: a resim, skipped or not, that cost more real time than its budget (the frame budget's remainder, else the frame it ran in) defers the next ones by the excess, as p.Resim.GuardFromPerformanceCollapse does for the solver. */
	auto ArmResimGuard = [this, DriveStartCycles, GuardBudgetSeconds, bFrameBudget, bResimSpread]()
	{
		const uint64 ResimCycles = FPlatformTime::Cycles64() - DriveStartCycles;
		DriverStats.LastResimWallSeconds = static_cast<double>(ResimCycles) * FPlatformTime::GetSecondsPerCycle64();
		const uint64 BudgetCycles = static_cast<uint64>(GuardBudgetSeconds / FPlatformTime::GetSecondsPerCycle64());
		/** Under ResimSpread nothing delays a resim but its own slices, so an overrun arms nothing. */
		if (ResimCycles > BudgetCycles && !bResimSpread)
		{
			DriverStats.TotalResimBudgetOverruns += bFrameBudget ? 1 : 0;
			/** Capped at half the history, so a correction the guard defers still has a slot to resim from when it runs. */
			const uint64 MaxDeferCycles = static_cast<uint64>(0.5 * HistoryBudget.DepthSeconds / FPlatformTime::GetSecondsPerCycle64());
			ResimGuardUntilCycles = FPlatformTime::Cycles64() + FMath::Min(ResimCycles - BudgetCycles, FMath::Max<uint64>(MaxDeferCycles, BudgetCycles));
		}
	};

	/** Opened before the rewind, whose restores already call out into gameplay. */
	FCadenceResimScope ResimScope(*World, StateCache);

	/** FromClientState alignment: the targets' received states against the client's own captured history at the server's instants, before anything is rewound; when every one agrees the head stands. */
	FCadenceFromClientStateCompare FromClientStateCompare;
	bool bHistoryCompared = false;
	if (bFromClientState)
	{
		DriverStats.TotalFromClientStateLiveSlotDrives += (RewindFrame == NextFrame) ? 1 : 0;
		FromClientStateCompare = MakeFromClientStateCompare();
		FromClientStateCompare.bJudgeable &= ResimStartFrame < RewindFrame;
		bHistoryCompared = FromClientStateCompare.bJudgeable;
		if (bHistoryCompared)
		{
			CompareLandedStatesInHistory(*StateCache, ResimStartFrame, FromClientStateCompare);
			RewindErrorCm = FromClientStateCompare.bMeasured ? FromClientStateCompare.MaxPosErr : RewindErrorCm;
			if (FromClientStateCompare.Skips())
			{
				/** A state received at the live slot re-syncs what no step integrates, as a skip always left it. */
				TArray<UObject*> HeadObjects;
				StateCache->GetAuthoritativeObjectsAtFrame(NextFrame, HeadObjects);
				StateCache->RestorePredictedAtFrame(NextFrame, HeadObjects);
				bSkipped = true;
				++DriverStats.TotalSkippedGameThreadResims;
				++DriverStats.SkippedGameThreadResims;
				ArmResimGuard();
				if (bReport)
				{
					ReportResim(World, RewindFrame, LiveHeadFrame, 0, NumTargets, ResimStartCycles, StateCache, *ResimReportScratch, bSkipped, RewindErrorCm);
				}
				UE_CLOGF(bLog, LogCadence, Log, "CadenceFrame=%llu GT resim SKIPPED: the server's state at lf=%llu matches the client's own at its instant for %d target(s), nothing rewound",
					(unsigned long long)LiveHeadFrame, (unsigned long long)RewindFrame, Targets.Num());
				return;
			}
		}
	}

	/** The aligned judge, the alignment step's: under the fixed frame model, and under the variable one where the resim starts at the rewind slot, with no capture before it to start from or no state in it an instant places. */
	const bool bToClientStateCompare = !bFromClientState || bNoCaptureBefore || ResimStartFrame == RewindFrame;
	/** The judge at the server's instant starts over with every target: the history check used its list up. */
	if (bFromClientState && bHistoryCompared)
	{
		FromClientStateCompare = MakeFromClientStateCompare();
		FromClientStateCompare.bJudgeable &= ResimStartFrame < RewindFrame;
	}
	const uint64 FirstRewindFrame = bToClientStateCompare ? RewindFrame : ResimStartFrame;

	/** The same replay the physics driver interleaves with its steps, with no step bracket; no physics rewind, so only input driving the rewound objects re-fires. */
	FCadenceGameThreadResimContext ResimContext;
	/** After a rewind that restored nothing: a correction at a frame after the rewind slot whose object still holds a capture there is queued again, and the next drive rewinds to that. Returns how many were. */
	auto RequeueTargetsStillServable = [StateCache, &Targets, RewindFrame]() -> int32
	{
		TArray<FCadenceGTResimTarget, TInlineAllocator<8>> StillServable;
		FCadenceSourceState Captured;
		for (const FCadenceGTResimTarget& Target : Targets)
		{
			if (Target.LocalFrame > RewindFrame && Target.Object.IsValid() && StateCache->ReadCapturedState(Target.Object.Get(), Target.LocalFrame, Captured))
			{
				StillServable.Add(Target);
			}
		}
		StateCache->RequeuePendingGTResims(StillServable);
		return StillServable.Num();
	};
	if (!BeginGameThreadResim(World, FirstRewindFrame, /*bPhysicsRewound*/ false, Targets, ResimContext, bToClientStateCompare ? ECadenceCaptureView::ServerWhereLanded : CaptureView))
	{
		/** No ring holds the rewind frame, so retrying from it cannot succeed: the corrections at the rewind slot are dropped. */
		const int32 NumQueuedAgain = RequeueTargetsStillServable();
		++DriverStats.TotalAbortedGameThreadResims;
		UE_CADENCE_LOG(Warning, "CadenceFrame=%llu GT resim ABORTED at lf=%llu: the rewind restored 0 of %d tracked actor(s) (no cached state at that frame). %d correction(s) dropped, %d of later frames queued again.",
			(unsigned long long)LiveHeadFrame, (unsigned long long)FirstRewindFrame, ResimContext.NumSkipped, Targets.Num() - NumQueuedAgain, NumQueuedAgain);
		return;
	}
	/** A source that held a slot and refused the rewind's restore takes no restore just now: a slice that ended short of the head could not put it back once the resimulated frames' handlers had moved it, so the resim runs to the head, as with ResimSpread off. */
	if (bMaySuspend && ResimContext.NumRefusedRestores > 0)
	{
		Allowance.SlicesLeft = 1;
		bMaySuspend = false;
	}
	ResimContext.ResimSpreadSlice = bResimSpread ? 1 : 0;
	ResimContext.ResimSpreadSlicesAllowed = bResimSpread ? Allowance.SlicesLeft : 0;

	/** What the rewind left out, a source tracked since the rewind frame was captured for instance, is moved all the same by every handler and input the resim runs: it is held on its live state, under ResimSpread across every slice until the resim reaches the head. */
	TArray<FCadenceLiveState> LeftOutLiveStates;
	StateCache->SaveLiveStatesOfSourcesNotIn(ResimContext.ResimObjectSet, LeftOutLiveStates);
	/** Their own corrections, served by a resim from their own frame; one left out at its own frame has no capture to be served from. */
	TArray<FCadenceGTResimTarget, TInlineAllocator<8>> LeftOutTargets;
	for (const FCadenceGTResimTarget& Target : Targets)
	{
		if (Target.LocalFrame > RewindFrame && Target.Object.IsValid() && !ResimContext.ResimObjectSet.Contains(Target.Object.Get()))
		{
			LeftOutTargets.Add(Target);
		}
	}

	/** Suppress local input recording (scoped scope-exit ensures release on all exit paths). */
	SetInputRecordersResimulating(World, true);
	ON_SCOPE_EXIT{ SetInputRecordersResimulating(World, false); };

	/** Starts a ResimSpread from this drive: what its later slices and its report need of the first. */
	auto StartResimSpread = [this, StateCache, &Targets, &Allowance, &RewindErrorCm, &ResimContext, RewindFrame, NextFrame, ResimStartCycles, DriveStartCycles]()
	{
		FCadenceResimSpread& Spread = ResimSpread.Emplace();
		/** The resim started at the frame its rewind restored. */
		const uint64 FirstFrame = ResimContext.FirstResimFrame;
		Spread.ResumeFrame = FirstFrame;
		Spread.FirstRewindFrame = RewindFrame;
		Spread.FirstResimFrame = FirstFrame;
		Spread.Targets = Targets;
		RequeueTargetsLeftOutOfSlice(*StateCache, ResimContext);
		Spread.FramesUsed = 1;
		Spread.SlicesAllowed = Allowance.SlicesLeft;
		Spread.StartCycles = DriveStartCycles;
		Spread.FramesLeftAtLastTick = NextFrame - FirstFrame;
		Spread.HistoryGeneration = StateCache->GetHistoryGeneration();
		Spread.FrameModel = EngagedFrameModel;
		Spread.ReportStartCycles = ResimStartCycles;
		Spread.RewindErrorCm = RewindErrorCm;
		++DriverStats.ResimSpreadSerial;
	};

	if (bToClientStateCompare)
	{
		/** The alignment step's frame stays open through the skip decision, so it carries the outcome and the correction at the rewind slot; it closes before the replay opens its own. */
		TOptional<UE::Cadence::VD::FScopedGameThreadFrame> AlignmentStepTrackFrame;
		TArray<FCadenceTrackedState> PredictedAtSlot;
		TArray<FCadenceTrackedState> AlignedAtSlot;

		/** The server's state sits before the slot's instant; the recorded frames assume the slot's. */
		if (ResimContext.bVariableFrame)
		{
			OpenAlignmentStepTrackFrame(AlignmentStepTrackFrame, *World, *StateCache, RewindFrame);
			{
				const UE::Cadence::VD::FScopedGameThreadStage AlignmentStepStage(TEXT("AlignmentStep"));
				RunAlignmentStep(World, *StateCache, RewindFrame, ResimContext.ResimObjects);
			}
			ReadAlignmentStepCorrection(AlignmentStepTrackFrame, *World, *StateCache, RewindFrame, ResimContext.ResimObjects, PredictedAtSlot, AlignedAtSlot);
		}

		/** Aligned, the server state may agree with the prediction within tolerance: the head stands and nothing replays. */
		if (AlignedStateMatchesPrediction())
		{
			StateCache->RestorePredictedAtFrame(NextFrame, ResimContext.ResimObjects);
			bSkipped = true;
		}
		if (AlignmentStepTrackFrame.IsSet())
		{
			UE::Cadence::VD::SetAlignmentStepOutcome(*World, bSkipped, PredictedAtSlot, AlignedAtSlot);
		}
	}

	/** The judge the resim's own frames answer to, when one does: at the server's instants on the way to the rewind slot's capture, and at that capture as well. */
	FCadenceFromClientStateCompare* ResimCompare = nullptr;
	if (bFromClientState && !bSkipped)
	{
		if (bToClientStateCompare)
		{
			/** No capture before to start over from, or no state the rewind slot places at an instant: the resim goes on from the slot as the alignment step left it, which is the client's own state there from here on. */
			ResimContext.bFromClientState = true;
			ResimContext.bToClientStateStart = true;
			StateCache->RecaptureFrame(RewindFrame, ResimContext.ResimObjects, NextFrame, ECadenceCaptureView::ClientAtCapture);
		}
		++DriverStats.TotalFromClientStateResims;
		DriverStats.TotalFromClientStateResimsWithoutCaptureBefore += bNoCaptureBefore ? 1 : 0;
		if (!bToClientStateCompare && FromClientStateCompare.bJudgeable)
		{
			/** A target whose state no instant places is in no step's list: it leaves the judge here with the verdict of its landing. */
			for (int32 Index = FromClientStateCompare.Pending.Num() - 1; Index >= 0; --Index)
			{
				FCadenceAuthoritativeSlot Slot;
				if (StateCache->ReadAuthoritativeSlot(FromClientStateCompare.Pending[Index], RewindFrame, Slot) && !Slot.bPlacedAtInstant)
				{
					FromClientStateCompare.bMatches &= !Slot.bOpaqueAuthoritative || Slot.bOpaqueMatched;
					FromClientStateCompare.Pending.RemoveAtSwap(Index, EAllowShrinking::No);
				}
			}
			/** The resim's own frames up to the rewind slot are the alignment, every handler and the frame's input in them: each target's state is compared with the server's at its instant before it is applied, and once more where the frame ends, against the prediction recorded there, where input that arrived since the frame first ran shows as a difference. */
			FromClientStateCompare.MatchesAtCapture = [&AlignedStateMatchesPrediction, &bCaptureAfterInstant]()
			{
				TGuardValue<bool> CaptureAfterInstant(bCaptureAfterInstant, true);
				return AlignedStateMatchesPrediction();
			};
			ResimCompare = &FromClientStateCompare;
		}
	}

	/** A resim a judge skipped: the head stands, and the judging's rewinds and steps count against the guard as a resim would. */
	auto FinishSkippedResim = [this, World, StateCache, &ResimContext, &ArmResimGuard, &RewindErrorCm, &Targets, &LeftOutLiveStates, &LeftOutTargets, RewindFrame, LiveHeadFrame, NumTargets, ResimStartCycles, bLog, bReport](const TCHAR* How)
	{
		++DriverStats.TotalSkippedGameThreadResims;
		++DriverStats.SkippedGameThreadResims;
		CadenceFrameNumber = ResimContext.LiveHeadFrame;
		/** The judging's rewind and alignment step moved the sources it left out as a resim would. */
		StateCache->RestoreLiveStatesAtHead(LeftOutLiveStates);
		StateCache->RequeueGTResimsAtFreshCaptures(LeftOutTargets);
		EndGameThreadResim(ResimContext);
		ArmResimGuard();
		if (bReport)
		{
			ReportResim(World, RewindFrame, LiveHeadFrame, 0, NumTargets, ResimStartCycles, StateCache, *ResimReportScratch, /*bSkipped*/ true, RewindErrorCm);
		}
		if (bLog)
		{
			UE_CADENCE_LOG(Log, "CadenceFrame=%llu GT resim SKIPPED: the server's state at lf=%llu, %ls, matches the prediction for %d target(s)",
				(unsigned long long)LiveHeadFrame, (unsigned long long)RewindFrame, How, Targets.Num());
		}
	};
	if (bSkipped)
	{
		FinishSkippedResim(TEXT("aligned"));
		return;
	}
	/** The resim goes on from the server's state where it landed in the rewind slot: a FromClientState rewind that later starts there takes the slot, not the prediction kept at the landing. */
	if (!bFromClientState)
	{
		StateCache->NoteResimFromLandedSlots(RewindFrame, ResimContext.ResimObjects);
	}

	Allowance.StartCycles = DriveStartCycles;
	FCadenceResimSliceEnd SliceEnd;
	const ECadenceResimOutcome Outcome = ResimGameThreadToHead(ResimContext, ResimStartFrame, Allowance, SliceEnd, ResimCompare);
	if (ResimCompare != nullptr && FromClientStateCompare.bMeasured)
	{
		RewindErrorCm = FromClientStateCompare.MaxPosErr;
	}
	if (Outcome == ECadenceResimOutcome::MatchedByCompare)
	{
		/** The steps up to the judged capture ran every enrolled object, those the rewind found no slot for too: all go back to the head. */
		StateCache->RestorePredictedAtFrame(NextFrame, ResimContext.ResimObjects);
		StateCache->RestorePredictedAtFrame(NextFrame, ResimContext.UnrestoredObjects);
		StateCache->RefreshOverlaps(ResimContext.UnrestoredObjects);
		FinishSkippedResim(TEXT("at its own instant and resimulated to its capture"));
		return;
	}
	if (Outcome == ECadenceResimOutcome::Suspended)
	{
		/** The slice ended short of the head with slices left: the head goes back on its prediction and the next frame's slice carries on from the slot this one left. */
		ensureMsgf(bMaySuspend, TEXT("A game-thread resim allowed one slice ended short of the head"));
		StartResimSpread();
		SuspendResimSlice(*StateCache, NextFrame, SliceEnd, DriveStartCycles);
		if (bLog)
		{
			UE_CADENCE_LOG(Log, "CadenceFrame=%llu GT resim SUSPENDED: slice 1 of %d resimulated %llu frame(s) in %d step(s) from lf=%llu, resumes from lf=%llu",
				(unsigned long long)LiveHeadFrame, Allowance.SlicesLeft, (unsigned long long)SliceEnd.FramesRun, SliceEnd.StepsRun, (unsigned long long)ResimStartFrame, (unsigned long long)SliceEnd.ResumeFrame);
		}
		return;
	}
	StateCache->RequeueGTResimsAtFreshCaptures(LeftOutTargets);
	StateCache->RestoreLiveStatesAtHead(LeftOutLiveStates);
	EndGameThreadResim(ResimContext);
	if (bReport)
	{
		ReportResim(World, RewindFrame, LiveHeadFrame, static_cast<int32>(NextFrame - ResimStartFrame), NumTargets, ResimStartCycles, StateCache, *ResimReportScratch, bSkipped, RewindErrorCm);
	}

	++DriverStats.GameThreadResims;
	++DriverStats.TotalGameThreadResims;
	DriverStats.LastResimSpanFrames = (int32)(NextFrame - ResimStartFrame);
	DriverStats.MaxResimSpanFrames = FMath::Max(DriverStats.MaxResimSpanFrames, DriverStats.LastResimSpanFrames);
	DriverStats.SumResimSpanFrames += DriverStats.LastResimSpanFrames;

	ArmResimGuard();
	if (bResimSpread)
	{
		/** A resim that ran in one frame is one slice of its own. */
		++DriverStats.TotalResimSlices;
		DriverStats.LastResimSlices = 1;
		DriverStats.LastResimSpreadFrames = 1;
		DriverStats.LastResimSpreadSlicesAllowed = Allowance.SlicesLeft;
		DriverStats.LastResimSpreadFinish = ECadenceResimSpreadFinish::Planned;
		DriverStats.LastSliceStop = SliceEnd.Stop;
		DriverStats.bLastSliceWasLast = !bMaySuspend;
		DriverStats.LastSliceWallSeconds = DriverStats.LastResimWallSeconds;
		DriverStats.MaxSliceWallSeconds = FMath::Max(DriverStats.MaxSliceWallSeconds, DriverStats.LastResimWallSeconds);
		/** A resim run in one frame pays the rewind and no head restore: what the slices are weighed against. */
		if (SliceEnd.StepsRun > 0)
		{
			const double Weight = FMath::Clamp(static_cast<double>(GCadenceResimCoalescingCostAverageWeight), 0.0, 1.0);
			const double RewindSeconds = FMath::Max(DriverStats.LastResimWallSeconds - SliceEnd.StepWallSeconds, 0.0);
			DriverStats.AvgRewindSeconds = (DriverStats.AvgRewindSeconds > 0.0) ? DriverStats.AvgRewindSeconds + Weight * (RewindSeconds - DriverStats.AvgRewindSeconds) : RewindSeconds;
		}
	}

	if (bLog)
	{
		UE_CADENCE_LOG(Log, "CadenceFrame=%llu GT resim DRIVEN: rewound %d actor(s) to lf=%llu, replayed %llu..%llu (%llu frame(s)), %d corrected, %d skipped, input re-fired for %ls",
			(unsigned long long)LiveHeadFrame, ResimContext.ResimObjects.Num(), (unsigned long long)ResimStartFrame,
			(unsigned long long)ResimStartFrame, (unsigned long long)LiveHeadFrame,
			(unsigned long long)(NextFrame - ResimStartFrame), Targets.Num(), ResimContext.NumSkipped,
			*DescribeResimPlayers(ResimContext.ResimPlayers));
	}
}

UCadenceSubsystem::FCadenceResimAllowance UCadenceSubsystem::MakeSliceAllowance(UWorld* World, uint64 FramesLeft, int32 SlicesLeft)
{
	FCadenceResimAllowance Allowance;
	Allowance.bResimSpread = true;
	const double StepSeconds = GetPhysicsStepSeconds(World);
	const double FrameBudgetSeconds = UE::Cadence::ResimBudget::FrameBudgetSeconds(GCadencePerfFrameBudgetMs);
	/** Until a frame has been measured the frame's own delta stands in. */
	const double BaseFrameSeconds = (DriverStats.BaseFrameSeconds > 0.0) ? DriverStats.BaseFrameSeconds : FMath::Max(static_cast<double>(World->DeltaTimeSeconds), StepSeconds);
	Allowance.FrameSeconds = UE::Cadence::ResimBudget::SliceAllowanceSeconds(BaseFrameSeconds, GCadenceResimSpreadSliceFrameFraction, FrameBudgetSeconds, GCadencePerfResimFloorMs);

	/** What a later slice pays in whole steps: what its allowance pays past the slice's own work, one step at least. */
	const bool bVirtualCost = GCadenceDebugResimVirtualStepMs > 0.0f;
	const double WallStepSeconds = bVirtualCost ? static_cast<double>(GCadenceDebugResimVirtualStepMs) * 0.001
		: ((DriverStats.AvgResimWallStepSeconds > 0.0) ? DriverStats.AvgResimWallStepSeconds : static_cast<double>(LastResimStepCycles) * FPlatformTime::GetSecondsPerCycle64());
	const double OverheadSeconds = bVirtualCost ? static_cast<double>(FMath::Max(GCadenceDebugResimVirtualSliceOverheadMs, 0.0f)) * 0.001 : DriverStats.AvgSliceOverheadSeconds;
	Allowance.VirtualOverheadSeconds = bVirtualCost ? OverheadSeconds : 0.0;
	/** An allowance that pays for no step never takes slices away: every slice still runs a step, so the resim folds further and stays shared out over the slices its limit allows, never run in one frame. */
	Allowance.StepsPerLaterSlice = FMath::Max(UE::Cadence::ResimBudget::StepsAffordable(Allowance.FrameSeconds - OverheadSeconds, WallStepSeconds), 1);
	Allowance.SlicesLeft = FMath::Max(SlicesLeft, 1);
	if (GCadenceResimSpreadForceSlices > 1)
	{
		/** Forced slices cover equal frame counts, the frame each later slice adds as the head moves among them. */
		Allowance.bForcedSlices = true;
		const uint64 Slices = static_cast<uint64>(Allowance.SlicesLeft);
		Allowance.ForcedSliceFrames = static_cast<int32>(FMath::Min<uint64>((FramesLeft + 2 * (Slices - 1)) / Slices, static_cast<uint64>(MAX_int32)));
	}

	DriverStats.FrameBudgetSeconds = FrameBudgetSeconds;
	DriverStats.LastSliceAllowanceSeconds = Allowance.FrameSeconds;
	DriverStats.LastResimBudgetSeconds = Allowance.FrameSeconds;
	return Allowance;
}

bool UCadenceSubsystem::IsResimSpreadWorthIt(const UCadenceStateCacheSubsystem& StateCache, uint64 FirstFrame, uint64 LastFrame, const FCadenceResimAllowance& Allowance, int32 AccurateHeadFramesLeft) const
{
	if (GCadenceResimSpreadOnlyWhenCheaper == 0 || Allowance.bForcedSlices || Allowance.SlicesLeft <= 1 || LastFrame < FirstFrame)
	{
		return true;
	}
	UE::Cadence::ResimBudget::FCadenceResimSpreadCosts Costs;
	if (GCadenceDebugResimVirtualStepMs > 0.0f)
	{
		Costs.StepSeconds = static_cast<double>(GCadenceDebugResimVirtualStepMs) * 0.001;
		Costs.HeadRestoreSeconds = static_cast<double>(FMath::Max(GCadenceDebugResimVirtualHeadRestoreMs, 0.0f)) * 0.001;
		Costs.RewindSeconds = FMath::Max(static_cast<double>(GCadenceDebugResimVirtualSliceOverheadMs) * 0.001 - Costs.HeadRestoreSeconds, 0.0);
	}
	else
	{
		Costs.StepSeconds = (DriverStats.AvgResimWallStepSeconds > 0.0) ? DriverStats.AvgResimWallStepSeconds : static_cast<double>(LastResimStepCycles) * FPlatformTime::GetSecondsPerCycle64();
		Costs.RewindSeconds = DriverStats.AvgRewindSeconds;
		/** Until a slice has put the head back, its restore is taken to cost what the rewind does: both restore tracked sources from a slot. */
		Costs.HeadRestoreSeconds = (DriverStats.AvgHeadRestoreSeconds > 0.0) ? DriverStats.AvgHeadRestoreSeconds : DriverStats.AvgRewindSeconds;
	}
	const int32 Frames = static_cast<int32>(FMath::Min<uint64>(LastFrame - FirstFrame + 1, static_cast<uint64>(MAX_int32 / 2)));
	int32 FewestSteps = Frames;
	if (GCadenceResimCoalescingEnable != 0)
	{
		const double FallbackDt = LastVariableFrameDt;
		auto FrameDtOf = [&StateCache, FallbackDt](uint64 Frame) -> double
		{
			const FCadenceFrameMeta* Meta = StateCache.FindFrameMeta(Frame);
			return (Meta != nullptr && (Meta->FrameDt > 0.0 || Meta->TimeSeconds > 0.0)) ? FMath::Max(Meta->FrameDt, 0.0) : FallbackDt;
		};
		FewestSteps = FMath::Min(UE::Cadence::ResimBudget::FewestStepsPacked(FMath::Max(AccurateHeadFramesLeft, 0), FirstFrame, LastFrame, FrameDtOf, UE::Cadence::ResimBudget::MaxStepSecondsFrom(GCadenceResimCoalescingMaxStepMs), FMath::Max(GCadenceResimCoalescingMaxGroupFrames, 0)), Frames);
	}
	const int32 StepsOneFramePays = UE::Cadence::ResimBudget::StepsAffordable(Allowance.FrameSeconds - Costs.RewindSeconds, Costs.StepSeconds, Frames);
	/** The allowance pays for every frame: the planner runs it in one slice as it is. */
	if (StepsOneFramePays >= Frames)
	{
		return true;
	}
	/** In one frame the resim folds to what the slice allowance pays past the rewind, as far as the coalescing rules let it. */
	const int32 StepsOneFrame = FMath::Clamp(StepsOneFramePays, FewestSteps, Frames);
	const int32 WallStepsPerSlice = FMath::Max(UE::Cadence::ResimBudget::StepsAffordable(Allowance.FrameSeconds - Costs.RewindSeconds - Costs.HeadRestoreSeconds, Costs.StepSeconds, Frames), 1);
	const int32 StepsPerSlice = FMath::Min(WallStepsPerSlice, FMath::Max(Allowance.StepsPerLaterSlice, 1));
	/** The slices run a step each at least, over the frames left and the one each later slice adds as the head moves. */
	const int64 FramesSpread = static_cast<int64>(Frames) + static_cast<int64>(Allowance.SlicesLeft) - 1;
	const int64 StepsSpread = FMath::Min<int64>(static_cast<int64>(Allowance.SlicesLeft) * static_cast<int64>(StepsPerSlice), FramesSpread);
	/** Weighed over the same frames as the one frame's steps: the frames the head adds while the slices run are not steps that fold less. */
	const int64 StepsSpreadOverSpan = StepsSpread * static_cast<int64>(Frames) / FramesSpread;
	return UE::Cadence::ResimBudget::ResimSpreadIsWorthIt(Costs, StepsOneFrame, StepsPerSlice, static_cast<int32>(StepsSpreadOverSpan), GCadenceResimSpreadSameCostTolerance);
}

UCadenceSubsystem::ECadenceResimSpreadEnd UCadenceSubsystem::FindResimSpreadEnd(const UCadenceStateCacheSubsystem& StateCache) const
{
	const FCadenceResimSpread& Spread = ResimSpread.GetValue();
	if (StateCache.GetHistoryGeneration() != Spread.HistoryGeneration)
	{
		return ECadenceResimSpreadEnd::HistoryStartedOver;
	}
	if (GCadenceResimSpreadEnable == 0)
	{
		return ECadenceResimSpreadEnd::TurnedOff;
	}
	if (GCadenceResimForceSkip != 0)
	{
		return ECadenceResimSpreadEnd::ResimsForcedToSkip;
	}
	if (EngagedFrameModel != Spread.FrameModel)
	{
		return ECadenceResimSpreadEnd::FrameModelChanged;
	}
	if (Spread.ResumeFrame > CadenceFrameNumber || Spread.ResumeFrame < StateCache.GetOldestRestorableFrame(CadenceFrameNumber + 1))
	{
		return ECadenceResimSpreadEnd::ResumeSlotLeftHistory;
	}
	if (!StateCache.IsResumableFrame(Spread.ResumeFrame))
	{
		return ECadenceResimSpreadEnd::ResumeSlotNotFresh;
	}
	return ECadenceResimSpreadEnd::None;
}

void UCadenceSubsystem::ClearResimSpread()
{
	ResimSpread.Reset();
	DriverStats.bResimSpreadInFlight = false;
	DriverStats.ResimSpreadFramesUsed = 0;
	DriverStats.ResimSpreadSlicesAllowed = 0;
}

void UCadenceSubsystem::RequeueTargetsLeftOutOfSlice(UCadenceStateCacheSubsystem& StateCache, const FCadenceGameThreadResimContext& ResimContext)
{
	FCadenceResimSpread& Spread = ResimSpread.GetValue();
	TArray<FCadenceGTResimTarget, TInlineAllocator<8>> LeftOutTargets;
	for (int32 Index = Spread.Targets.Num() - 1; Index >= 0; --Index)
	{
		const UObject* Object = Spread.Targets[Index].Object.Get();
		if (Object != nullptr && ResimContext.ResimObjectSet.Contains(Object))
		{
			continue;
		}
		if (Object != nullptr)
		{
			FCadenceGTResimTarget& LeftOut = LeftOutTargets.Add_GetRef(Spread.Targets[Index]);
			LeftOut.bWaitedForResimSpread = true;
			LeftOut.bJoinedSinceLastSlice = false;
			/** Once a slice has run, the history behind the resume slot is corrected and the head is not: its resim is never skipped, as with the corrections a dropped ResimSpread puts back. */
			LeftOut.bAlwaysResims = LeftOut.bAlwaysResims || Spread.SlicesRun > 0;
			/** Counted the first time, as a target held behind the resume slot is. */
			if (!Spread.HeldObjects.Contains(LeftOut.Object))
			{
				Spread.HeldObjects.Add(LeftOut.Object);
				++DriverStats.TotalTargetsHeld;
			}
		}
		Spread.Targets.RemoveAt(Index, EAllowShrinking::No);
	}
	if (LeftOutTargets.Num() > 0)
	{
		StateCache.RequeuePendingGTResims(LeftOutTargets);
	}
	Spread.NumTargets = Spread.Targets.Num();
}

double UCadenceSubsystem::ResimSpreadElapsedSeconds(const FCadenceResimSpread& Spread) const
{
	return (GCadenceDebugBaseFrameFromDelta != 0) ? Spread.ElapsedFrameSeconds : static_cast<double>(FPlatformTime::Cycles64() - Spread.StartCycles) * FPlatformTime::GetSecondsPerCycle64();
}

void UCadenceSubsystem::AbortResimSpread(UCadenceStateCacheSubsystem& StateCache, ECadenceResimSpreadEnd Why)
{
	FCadenceResimSpread& Spread = ResimSpread.GetValue();
	const bool bRequeueTargets = Why != ECadenceResimSpreadEnd::HistoryStartedOver;
	if (bRequeueTargets)
	{
		/** The queue drops a target when its object stops being tracked; the ResimSpread's own set is checked here, so nothing is put back that no resim could restore. */
		Spread.Targets.RemoveAll([&StateCache](const FCadenceGTResimTarget& Target) { return !StateCache.IsTracked(Target.Object.Get()); });
	}
	const TCHAR* WhyText = TEXT("nothing stops it");
	switch (Why)
	{
	case ECadenceResimSpreadEnd::HistoryStartedOver: WhyText = TEXT("the history was started over"); break;
	case ECadenceResimSpreadEnd::TurnedOff: WhyText = TEXT("cadence.Resim.ResimSpread.Enable was turned off"); break;
	case ECadenceResimSpreadEnd::ResimsForcedToSkip: WhyText = TEXT("cadence.Resim.ForceSkip is on"); break;
	case ECadenceResimSpreadEnd::FrameModelChanged: WhyText = TEXT("the frame model changed"); break;
	case ECadenceResimSpreadEnd::ResumeSlotLeftHistory: WhyText = TEXT("its resume slot left the history"); break;
	case ECadenceResimSpreadEnd::ResumeSlotNotFresh: WhyText = TEXT("its resume slot holds no fresh capture"); break;
	case ECadenceResimSpreadEnd::ResumeSlotRestoredNothing: WhyText = TEXT("the rewind to its resume slot restored no tracked object"); break;
	case ECadenceResimSpreadEnd::NothingLeftTracked: WhyText = TEXT("nothing it tracked is left"); break;
	default: break;
	}
	const FString Message = FString::Printf(TEXT("CadenceFrame=%llu ResimSpread from lf=%llu DROPPED at lf=%llu after %d slice(s): %s. Its %d correction(s) are %s."),
		(unsigned long long)CadenceFrameNumber, (unsigned long long)Spread.FirstResimFrame, (unsigned long long)Spread.ResumeFrame, Spread.SlicesRun, WhyText, Spread.Targets.Num(),
		bRequeueTargets ? TEXT("served again from their objects' newest states") : TEXT("dropped with the history they named"));
	/** A resume slot lost under a ResimSpread is a fault worth a warning; a setting changed under it or a history started over is what was asked for. */
	if (Why == ECadenceResimSpreadEnd::ResumeSlotLeftHistory || Why == ECadenceResimSpreadEnd::ResumeSlotNotFresh || Why == ECadenceResimSpreadEnd::ResumeSlotRestoredNothing)
	{
		UE_CADENCE_LOG(Warning, "%ls", *Message);
	}
	else
	{
		UE_CADENCE_LOG(Log, "%ls", *Message);
	}
	if (bRequeueTargets)
	{
		/** The history behind the resume slot is corrected and the head is not: a judge that compared with it would call the head's wrong prediction confirmed. */
		for (FCadenceGTResimTarget& Target : Spread.Targets)
		{
			Target.bAlwaysResims = true;
			Target.bWaitedForResimSpread = true;
		}
		CadenceAdvanceDeferredTargets(StateCache, Spread.Targets, CadenceFrameNumber + 1, /*bIncludeInputTargets*/ true, DriverStats.LastDeferAdvancedFrames, DriverStats.LastDeferHeldTargets);
		/** Back on the queue rather than into this frame's drive: the next frame ages out those whose slot the history no longer holds, and serves the rest. */
		StateCache.RequeuePendingGTResims(Spread.Targets);
		bDroppedResimSpreadUnserved = bDroppedResimSpreadUnserved || Spread.Targets.Num() > 0;
	}
	++DriverStats.TotalResimSpreadAborted;
	ClearResimSpread();
}

double UCadenceSubsystem::AccountResimSlice(const FCadenceResimSliceEnd& SliceEnd, uint64 SliceStartCycles, double HeadRestoreSeconds)
{
	const double SliceWallSeconds = static_cast<double>(FPlatformTime::Cycles64() - SliceStartCycles) * FPlatformTime::GetSecondsPerCycle64();
	DriverStats.LastResimWallSeconds = SliceWallSeconds;
	DriverStats.LastSliceWallSeconds = SliceWallSeconds;
	DriverStats.MaxSliceWallSeconds = FMath::Max(DriverStats.MaxSliceWallSeconds, SliceWallSeconds);
	++DriverStats.TotalResimSlices;
	/** What a slice costs beyond its steps (the rewind, the alignment, the restore of the head) is what the planner takes out of a later slice's allowance. */
	if (SliceEnd.StepsRun > 0)
	{
		const double Weight = FMath::Clamp(static_cast<double>(GCadenceResimCoalescingCostAverageWeight), 0.0, 1.0);
		const double OverheadSeconds = FMath::Max(SliceWallSeconds - SliceEnd.StepWallSeconds, 0.0);
		DriverStats.AvgSliceOverheadSeconds = (DriverStats.AvgSliceOverheadSeconds > 0.0) ? DriverStats.AvgSliceOverheadSeconds + Weight * (OverheadSeconds - DriverStats.AvgSliceOverheadSeconds) : OverheadSeconds;
		const double RewindSeconds = FMath::Max(OverheadSeconds - HeadRestoreSeconds, 0.0);
		DriverStats.AvgRewindSeconds = (DriverStats.AvgRewindSeconds > 0.0) ? DriverStats.AvgRewindSeconds + Weight * (RewindSeconds - DriverStats.AvgRewindSeconds) : RewindSeconds;
		if (HeadRestoreSeconds > 0.0)
		{
			DriverStats.AvgHeadRestoreSeconds = (DriverStats.AvgHeadRestoreSeconds > 0.0) ? DriverStats.AvgHeadRestoreSeconds + Weight * (HeadRestoreSeconds - DriverStats.AvgHeadRestoreSeconds) : HeadRestoreSeconds;
		}
	}
	if (FCadenceResimSpread* Spread = ResimSpread.GetPtrOrNull())
	{
		++Spread->SlicesRun;
		Spread->StepsDone += SliceEnd.StepsRun;
		Spread->FramesResimulated += SliceEnd.FramesRun;
		Spread->WallSeconds += SliceWallSeconds;
		Spread->MaxSliceWallSeconds = FMath::Max(Spread->MaxSliceWallSeconds, SliceWallSeconds);
		Spread->Stage = FMath::Max(Spread->Stage, SliceEnd.Stage);
	}
	return SliceWallSeconds;
}

void UCadenceSubsystem::SuspendResimSlice(UCadenceStateCacheSubsystem& StateCache, uint64 LiveSlotFrame, const FCadenceResimSliceEnd& SliceEnd, uint64 SliceStartCycles)
{
	bool bHeadRestored = false;
	const uint64 HeadRestoreStartCycles = FPlatformTime::Cycles64();
	{
		/** The resimulated frames ran every delivered handler, so every tracked object, not the resim's set alone, goes back on what the head's capture holds: the forward pass's state, or the result of a step that reached the head in full before the alignment after it was cut. */
		TRACE_CPUPROFILER_EVENT_SCOPE(Cadence_ResimHeadRestore);
		UE::Cadence::FCadencePerfScope HeadRestoreScope(&PerfCounters, UE::Cadence::EPerfPhase::HeadRestore);
		bHeadRestored = StateCache.RestoreForwardStateAtFrame(LiveSlotFrame);
	}
	AccountResimSlice(SliceEnd, SliceStartCycles, static_cast<double>(FPlatformTime::Cycles64() - HeadRestoreStartCycles) * FPlatformTime::GetSecondsPerCycle64());
	FCadenceResimSpread& Spread = ResimSpread.GetValue();
	/** A source that took the rewind and then refused the head restore stands where the slice left it: the next slice is the last, so the resim itself brings it to the head. */
	if (!bHeadRestored)
	{
		Spread.SlicesAllowed = FMath::Min(Spread.SlicesAllowed, Spread.FramesUsed + 1);
	}
	Spread.ResumeFrame = SliceEnd.ResumeFrame;
	DriverStats.LastSliceStop = SliceEnd.Stop;
	DriverStats.bResimSpreadInFlight = true;
	DriverStats.ResimSpreadResumeFrame = Spread.ResumeFrame;
	DriverStats.ResimSpreadFramesUsed = Spread.FramesUsed;
	DriverStats.ResimSpreadSlicesAllowed = Spread.SlicesAllowed;
}

void UCadenceSubsystem::ContinueResimSpread(UWorld* World, UCadenceStateCacheSubsystem& StateCache, TArray<FCadenceGTResimTarget>& NewTargets)
{
	FCadenceResimSpread& Spread = ResimSpread.GetValue();
	const bool bLog = GCadenceDebugLogGTResim != 0;
	const uint64 LiveHeadFrame = CadenceFrameNumber;
	const uint64 NextFrame = LiveHeadFrame + 1;

	/** What was queued since the last slice: a divergence at or past the resume slot, of an object the slice from that slot restores, joins the ResimSpread, whose slice restores it on the way; any other goes back on the queue and is judged against the corrected history once the ResimSpread is done. */
	if (NewTargets.Num() > 0)
	{
		CadenceAdvanceDeferredTargets(StateCache, NewTargets, NextFrame, /*bIncludeInputTargets*/ false, DriverStats.LastDeferAdvancedFrames, DriverStats.LastDeferHeldTargets);
		TArray<FCadenceGTResimTarget, TInlineAllocator<8>> HeldTargets;
		for (const FCadenceGTResimTarget& Target : NewTargets)
		{
			const UObject* Object = Target.Object.Get();
			if (Object == nullptr)
			{
				continue;
			}
			if (Target.LocalFrame > NextFrame)
			{
				/** Past the live slot: it cannot be applied yet and no slice would reach it, so it waits on the queue as in a drive with no ResimSpread. */
				HeldTargets.Add(Target);
				continue;
			}
			/** Behind the resume slot the slices have passed it. At or past it only a slice whose rewind restores its object serves it, and an object tracked since the resume frame holds no slot there: joined all the same, its state would be restored by no slice and its correction lost. */
			/** A state of the resume capture itself belongs to the step that ended there, which the slices have run: it waits as one behind the resume slot does. */
			const bool bAtPassedCapture = Target.LocalFrame == Spread.ResumeFrame;
			if (Target.LocalFrame < Spread.ResumeFrame || bAtPassedCapture || !StateCache.HoldsSlotAtFrame(Object, Spread.ResumeFrame))
			{
				/** Taken off the queue and put back every frame of the flight: counted the first time. */
				if (!Spread.HeldObjects.Contains(Target.Object))
				{
					Spread.HeldObjects.Add(Target.Object);
					++DriverStats.TotalTargetsHeld;
				}
				HeldTargets.Add(Target);
				HeldTargets.Last().bWaitedForResimSpread = true;
				continue;
			}
			++DriverStats.TotalTargetsAbsorbed;
			FCadenceGTResimTarget* Existing = Spread.Targets.FindByPredicate([Object](const FCadenceGTResimTarget& Other) { return Other.Object.Get() == Object; });
			if (Existing == nullptr)
			{
				Spread.Targets.Add(Target);
				Spread.Targets.Last().bJoinedSinceLastSlice = true;
				++Spread.NumTargets;
				continue;
			}
			/** One target per object, as on the queue, which merges two of an object the same way: at the earlier frame, and for a corrected input when either is; such a target names no newest landing for a group to end before, as UCadenceStateCacheSubsystem::BeginCoalescedResim says why. */
			Existing->LocalFrame = FMath::Min(Existing->LocalFrame, Target.LocalFrame);
			Existing->bResimsInput |= Target.bResimsInput;
			Existing->bRecordsCaptures &= Target.bRecordsCaptures;
			Existing->bJoinedSinceLastSlice = true;
		}
		if (HeldTargets.Num() > 0)
		{
			StateCache.RequeuePendingGTResims(HeldTargets);
		}
	}

	/** This frame counts against the limit; the slice of the last frame allowed is the last, and the last slice runs to the head in its tick, so no ResimSpread uses a frame more than it was allowed. */
	++Spread.FramesUsed;
	Spread.ElapsedFrameSeconds += LastVariableFrameDt;
	DriverStats.ResimSpreadFramesUsed = Spread.FramesUsed;
	if (!ensureMsgf(Spread.FramesUsed <= Spread.SlicesAllowed, TEXT("A ResimSpread is in its frame %d of the %d its limit allows"), Spread.FramesUsed, Spread.SlicesAllowed))
	{
		DriverStats.TotalResimSpreadsPastLimit += (Spread.FramesUsed == Spread.SlicesAllowed + 1) ? 1 : 0;
	}
	int32 SlicesLeft = FMath::Max(Spread.SlicesAllowed - Spread.FramesUsed + 1, 1);
	ECadenceResimSpreadFinish Finish = (SlicesLeft == 1) ? ECadenceResimSpreadFinish::LimitReached : ECadenceResimSpreadFinish::Planned;
	/** The time limit counts from the first slice's start, whatever the frames since took: a frame rate that fell during the flight leaves fewer slices, and the slice that starts within a base frame of the limit is the last, once the flight has had its MinFrames frames. Forced slices are counted only. */
	if (GCadenceResimSpreadForceSlices <= 1)
	{
		const double BaseFrameSeconds = (DriverStats.BaseFrameSeconds > 0.0) ? DriverStats.BaseFrameSeconds : FMath::Max(static_cast<double>(World->DeltaTimeSeconds), GetPhysicsStepSeconds(World));
		const int32 SlicesLeftByTime = UE::Cadence::ResimBudget::SlicesLeftBeforeDeadline(ResimSpreadElapsedSeconds(Spread), GCadenceResimSpreadMaxMs, BaseFrameSeconds, GCadenceResimSpreadMinFrames, Spread.FramesUsed);
		if (SlicesLeftByTime < SlicesLeft)
		{
			SlicesLeft = SlicesLeftByTime;
			Finish = (SlicesLeft == 1) ? ECadenceResimSpreadFinish::DeadlinePassed : Finish;
		}
	}
	/** A tick that left as many frames to the head as it found, having kept under two or run nothing, did not gain on it: a ResimSpread has one such tick, and the slice after it is the last. */
	const uint64 FramesLeft = NextFrame - Spread.ResumeFrame;
	/** The first step of the resim is the one frame run in parts, which no slice folds: a flight that has run that step alone is given one more tick before a tick without gain ends it. */
	const bool bOnlyRanFrameInParts = Spread.StepsDone == 1 && !Spread.bFrameInPartsTickGiven;
	if (SlicesLeft > 1 && FramesLeft >= Spread.FramesLeftAtLastTick)
	{
		if (bOnlyRanFrameInParts)
		{
			Spread.bFrameInPartsTickGiven = true;
		}
		else
		{
			SlicesLeft = 1;
			Finish = ECadenceResimSpreadFinish::NoGain;
		}
	}
	/** A slice that ends short of the head puts every source back on the live frame's capture, a resimulated frame running every handler: with a source that capture does not hold, this slice is the last. */
	if (SlicesLeft > 1 && !StateCache.CanRestoreForwardStateAtFrame(NextFrame))
	{
		SlicesLeft = 1;
		Finish = ECadenceResimSpreadFinish::HeadNotRestorable;
	}
	Spread.FramesLeftAtLastTick = FramesLeft;
	bool bLastSlice = SlicesLeft == 1;
	FCadenceResimAllowance Allowance = MakeSliceAllowance(World, FramesLeft, SlicesLeft);
	Allowance.StepsDoneBefore = Spread.StepsDone;
	Allowance.StageBefore = Spread.Stage;
	/** Another slice short of the head has to beat running what is left in this frame, as the first did. */
	if (!bLastSlice && !IsResimSpreadWorthIt(StateCache, Spread.ResumeFrame, LiveHeadFrame, Allowance, FMath::Max(GCadenceResimCoalescingAccurateHeadFrames - Spread.StepsDone, 0)))
	{
		bLastSlice = true;
		Allowance.SlicesLeft = 1;
		Allowance.VirtualOverheadSeconds = FMath::Max(Allowance.VirtualOverheadSeconds - static_cast<double>(FMath::Max(GCadenceDebugResimVirtualHeadRestoreMs, 0.0f)) * 0.001, 0.0);
		Finish = ECadenceResimSpreadFinish::NotCheaper;
	}
	DriverStats.LastResimWallSeconds = 0.0;
	DriverStats.LastSliceWallSeconds = 0.0;
	DriverStats.bLastSliceWasLast = bLastSlice;

	if (bLastSlice && !Spread.bLastSliceCounted)
	{
		Spread.bLastSliceCounted = true;
		Spread.Finish = Finish;
		DriverStats.TotalResimSpreadLimitFinishes += (Finish == ECadenceResimSpreadFinish::LimitReached || Finish == ECadenceResimSpreadFinish::DeadlinePassed) ? 1 : 0;
		DriverStats.TotalResimSpreadNoGainFinishes += (Finish == ECadenceResimSpreadFinish::NoGain) ? 1 : 0;
		DriverStats.TotalResimSpreadNotCheaperFinishes += (Finish == ECadenceResimSpreadFinish::NotCheaper) ? 1 : 0;
	}

	/** Every tracked object's head state before the slice, so the report of the slice that reaches the head says how far the correction moved each. */
	const bool bReport = UE::Cadence::Reports::IsEnabled();
	if (FCadenceResimReportScratch* ReportScratch = UpdateResimReportScratch(ResimReportScratch, bReport))
	{
		ReportScratch->HeadStatesBefore.Reset();
		StateCache.ReadTrackedStates(ReportScratch->HeadStatesBefore);
	}

	const uint64 SliceStartCycles = FPlatformTime::Cycles64();
	/** Opened before the rewind, whose restores already call out into gameplay. */
	FCadenceResimScope ResimScope(*World, &StateCache);
	FCadenceGameThreadResimContext ResimContext;
	const bool bResimBegan = BeginGameThreadResim(World, Spread.ResumeFrame, /*bPhysicsRewound*/ false, Spread.Targets, ResimContext, ECadenceCaptureView::ClientAtCapture, /*bContinuesResimSpread*/ true);
	/** What joined since the last slice was entered by this one's begin. */
	for (FCadenceGTResimTarget& Target : Spread.Targets)
	{
		Target.bJoinedSinceLastSlice = false;
	}
	if (!bResimBegan)
	{
		/** Nothing could be restored at the resume slot, so no slice can carry on from it: the corrections go back on the queue, where a resim from their own slots serves those whose objects are still there. With nothing tracked skipped either, everything was unregistered under it, as when the world's sources are torn down in flight. */
		++DriverStats.TotalAbortedGameThreadResims;
		AbortResimSpread(StateCache, (ResimContext.NumSkipped > 0) ? ECadenceResimSpreadEnd::ResumeSlotRestoredNothing : ECadenceResimSpreadEnd::NothingLeftTracked);
		/** What this frame left on the queue beside it is served by a resim too, as when the drive drops a ResimSpread. */
		TArray<FCadenceGTResimTarget> Queued;
		StateCache.TakePendingGTResims(Queued);
		for (FCadenceGTResimTarget& Target : Queued)
		{
			Target.bAlwaysResims = true;
		}
		StateCache.RequeuePendingGTResims(Queued);
		return;
	}
	/** A target whose object this slice's rewind left out, its restore refused or its source gone invalid or attached since it joined, is not served from here on. */
	RequeueTargetsLeftOutOfSlice(StateCache, ResimContext);
	/** A source that held a slot at the resume slot and refused the rewind's restore takes no restore just now: a slice that ended short of the head could not put it back once the resimulated frames' handlers had moved it, so this slice is the last. */
	if (!bLastSlice && ResimContext.NumRefusedRestores > 0)
	{
		bLastSlice = true;
		Allowance.SlicesLeft = 1;
		Spread.bLastSliceCounted = true;
		Spread.Finish = ECadenceResimSpreadFinish::HeadNotRestorable;
		DriverStats.bLastSliceWasLast = true;
	}
	/** What the rewind left out, a source tracked since the resume slot was captured for instance, is moved all the same by every handler the resimulated frames run. A slice that suspends puts it back on the live frame's capture; one that reaches the head, planned as the last or not, puts it back on the live state read here, as an alignment step holds still the objects its segment is not for. */
	TArray<FCadenceLiveState> LeftOutLiveStates;
	StateCache.SaveLiveStatesOfSourcesNotIn(ResimContext.ResimObjectSet, LeftOutLiveStates);
	ResimContext.ResimSpreadSlice = Spread.SlicesRun + 1;
	ResimContext.ResimSpreadSlicesAllowed = Spread.SlicesAllowed;

	/** Suppress local input recording (scoped scope-exit ensures release on all exit paths). */
	SetInputRecordersResimulating(World, true);
	ON_SCOPE_EXIT{ SetInputRecordersResimulating(World, false); };

	FCadenceResimSliceEnd SliceEnd;
	SliceEnd.ResumeFrame = Spread.ResumeFrame;
	Allowance.StartCycles = SliceStartCycles;
	const uint64 SliceFirstFrame = Spread.ResumeFrame;
	const ECadenceResimOutcome Outcome = ResimGameThreadToHead(ResimContext, SliceFirstFrame, Allowance, SliceEnd);
	if (Outcome == ECadenceResimOutcome::Suspended)
	{
		ensureMsgf(!bLastSlice, TEXT("The last slice of a ResimSpread ended short of the head"));
		SuspendResimSlice(StateCache, NextFrame, SliceEnd, SliceStartCycles);
		if (bLog)
		{
			UE_CADENCE_LOG(Log, "CadenceFrame=%llu GT resim SUSPENDED: slice %d (frame %d of %d allowed) resimulated %llu frame(s) in %d step(s) from lf=%llu and stopped for %ls, resumes from lf=%llu",
				(unsigned long long)LiveHeadFrame, Spread.SlicesRun, Spread.FramesUsed, Spread.SlicesAllowed, (unsigned long long)SliceEnd.FramesRun, SliceEnd.StepsRun, (unsigned long long)SliceFirstFrame, LexToString(SliceEnd.Stop), (unsigned long long)SliceEnd.ResumeFrame);
		}
		return;
	}

	/** What this slice's rewind left out goes back on the live state read before its steps, as every slice before it put it back on the live frame's capture when it suspended. */
	StateCache.RestoreLiveStatesAtHead(LeftOutLiveStates);
	/** The slice reached the head: the correction shows now, and the ResimSpread is reported as the one resim it is. */
	EndGameThreadResim(ResimContext);
	AccountResimSlice(SliceEnd, SliceStartCycles);
	const int32 ResimulatedFrames = static_cast<int32>(FMath::Min<uint64>(Spread.FramesResimulated, static_cast<uint64>(MAX_int32)));
	FCadenceResimSpreadTotals ReportTotals;
	ReportTotals.Slices = Spread.SlicesRun;
	ReportTotals.Frames = Spread.FramesUsed;
	ReportTotals.SumSliceSeconds = Spread.WallSeconds;
	ReportTotals.MaxSliceSeconds = Spread.MaxSliceWallSeconds;
	if (bReport)
	{
		ReportResim(World, Spread.FirstRewindFrame, LiveHeadFrame, ResimulatedFrames, Spread.NumTargets, Spread.ReportStartCycles, &StateCache, *ResimReportScratch, /*bSkipped*/ false, Spread.RewindErrorCm, &ReportTotals);
	}

	++DriverStats.GameThreadResims;
	++DriverStats.TotalGameThreadResims;
	++DriverStats.TotalResimSpreads;
	DriverStats.LastResimSpanFrames = ResimulatedFrames;
	DriverStats.MaxResimSpanFrames = FMath::Max(DriverStats.MaxResimSpanFrames, DriverStats.LastResimSpanFrames);
	DriverStats.SumResimSpanFrames += DriverStats.LastResimSpanFrames;
	DriverStats.LastResimSlices = Spread.SlicesRun;
	DriverStats.LastResimSpreadFrames = Spread.FramesUsed;
	DriverStats.LastResimSpreadSlicesAllowed = Spread.SlicesAllowed;
	DriverStats.LastResimSpreadFinish = Spread.Finish;
	DriverStats.LastSliceStop = SliceEnd.Stop;

	if (bLog)
	{
		UE_CADENCE_LOG(Log, "CadenceFrame=%llu GT resim DRIVEN as a ResimSpread: %d slice(s) over %d of the %d frame(s) allowed, the last one by %ls, resimulated %llu frame(s) in %d step(s) from lf=%llu, %d corrected, input re-fired for %ls",
			(unsigned long long)LiveHeadFrame, Spread.SlicesRun, Spread.FramesUsed, Spread.SlicesAllowed, LexToString(Spread.Finish), (unsigned long long)Spread.FramesResimulated, Spread.StepsDone, (unsigned long long)Spread.FirstResimFrame, Spread.NumTargets,
			*DescribeResimPlayers(ResimContext.ResimPlayers));
	}
	ClearResimSpread();
}

void UCadenceSubsystem::HandleClientCircuitBreakerChanged(const UWorld* World)
{
	if (World != GetWorld())
	{
		return;
	}
	bEngagementReevaluationPending = true;
	/** The trip's reason next to the disengage it causes: the bucket and what the tick had spent. */
	verse::FClientCircuitBreakerState Breaker;
	if (verse::FPredictsContextDelegates::GetClientCircuitBreakerState.IsBound() && verse::FPredictsContextDelegates::GetClientCircuitBreakerState.Execute(World, Breaker) && Breaker.bTripped)
	{
		UE_LOGF(LogCadence, Warning, "The predicts circuit breaker tripped (bucket %.1f of %.0f; %.2f ms of the tick's %.2f ms spent): Cadence disengages.",
			Breaker.Level, Breaker.Capacity, Breaker.SpentSeconds * 1000.0, Breaker.BudgetSeconds * 1000.0);
	}
}

void UCadenceSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	LLM_SCOPE_BYTAG(Cadence_Simulation);
	Super::Initialize(Collection);

	ClientCircuitBreakerChangedHandle = verse::FPredictsContextDelegates::OnClientCircuitBreakerChanged.AddUObject(this, &UCadenceSubsystem::HandleClientCircuitBreakerChanged);

	/** TryEngage installs the movement handler, which takes the state cache. */
	Collection.InitializeDependency<UCadenceStateCacheSubsystem>();

	/** Engagement must be settled before FIRST tick: components query IsRunning() from OnRegister during level load. */
	EnsureCadenceCVarHooks();
	AppliedEngagementGeneration = GCadenceEngagementGeneration;
	TryEngage();

	/** Install world tick driver: MUST be before FIRST tick and survive runtime cadence.Enable toggle (per-frame decision via WantsToDriveWorld; latched engagement changes land in its BeginWorldFrame). */
	if (UWorld* World = GetWorld())
	{
		WorldTickDriver = MakeUnique<FCadenceWorldTickDriver>();
		World->SetWorldTickDriver(WorldTickDriver.Get());
	}

	/** Every world's recorder fires these; the handlers keep only this world's. */
	RecorderBeginDispatchHandle = UCadencePlayerInput::OnBeginInputDispatch().AddUObject(this, &UCadenceSubsystem::HandleRecorderBeginDispatch);
	RecorderEndDispatchHandle = UCadencePlayerInput::OnEndInputDispatch().AddUObject(this, &UCadenceSubsystem::HandleRecorderEndDispatch);

	/** Records are keyed like the state cache slots, which under the variable frame is not the simulation frame the driver reports. */
	if (!UCadencePlayerInput::OnResolveFrameKey().IsBound())
	{
		UCadencePlayerInput::OnResolveFrameKey().BindStatic(&UCadenceSubsystem::ResolveRecorderFrameKey);
	}
}

void UCadenceSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	LLM_SCOPE_BYTAG(Cadence_Simulation);
	Super::OnWorldBeginPlay(InWorld);

	/** Install CVar hooks so runtime cadence.Enable 0 reaches Disengage (stops silent solver ownership). */
	EnsureCadenceCVarHooks();

	/** A client's wait for the server's config starts once it is in the game, not during map load. */
	if (InWorld.GetNetMode() == NM_Client)
	{
		ServerConfigWaitStartSeconds = FPlatformTime::Seconds();
	}

	/** THE engage point: validation and CVar overrides (once per world begin-play). */
	const bool bEngaged = TryEngage();

	/** Subscribe unconditionally (not behind engagement test): allows runtime cadence.Enable 0->1 to spawn managers. */
	if (InWorld.GetNetMode() != NM_Client)
	{
		SubscribeGameModeEvents();
	}

	if (bEngaged)
	{
		SweepExistingPlayerControllers();
	}
}

void UCadenceSubsystem::SweepExistingPlayerControllers()
{
	check(IsInGameThread());

	UWorld* World = GetWorld();
	if (World == nullptr || World->GetNetMode() == NM_Client)
	{
		return;
	}

	/** Not backstop: covers 4 cases including seamless travel (only thing recreating managers) and runtime cadence.Enable. Registers only with players present: a NetDriver restarted before they connect, as a forked server's is, must not take the world's one registration. */
	if (GCadenceEnable != 0 && World->GetPlayerControllerIterator())
	{
		TryRegisterServerNetAnalytics();
	}
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		EnsureManagerForController(It->Get());
	}
}

void UCadenceSubsystem::Deinitialize()
{
	verse::FPredictsContextDelegates::OnClientCircuitBreakerChanged.Remove(ClientCircuitBreakerChangedHandle);
	ClientCircuitBreakerChangedHandle.Reset();

	/** Clear world BEFORE reset (UWorld holds raw ptr it doesn't own). */
	if (UWorld* World = GetWorld())
	{
		World->ClearWorldTickDriver(WorldTickDriver.Get());
	}
	WorldTickDriver.Reset();

	UCadencePlayerInput::OnBeginInputDispatch().Remove(RecorderBeginDispatchHandle);
	UCadencePlayerInput::OnEndInputDispatch().Remove(RecorderEndDispatchHandle);
	RecorderBeginDispatchHandle.Reset();
	RecorderEndDispatchHandle.Reset();
	ObservedInputFrames.Reset();
	InputDispatchPreDirtyBodies.Reset();
	InputDispatchCaptureDepth = 0;
	bInputDispatchCaptureOpen = false;

	UnsubscribeGameModeEvents();
	FoldServerNetAnalytics();
	SpawnedManagers.Reset();
	SplitScreenConnections.Reset();
	LocalPlayerManager.Reset();
	LocalManager.Reset();

	/** Clear tick offset (per-world: tearing one world down doesn't disturb another's). */
	CurrentTickOffset = 0;
	bTickOffsetAssigned = false;
	NewestServerFrameHeard = TNumericLimits<uint64>::Max();

	bServerConfigAnnounced = false;
	bServerConfigReceived = false;
	bServerRatePending = false;
	AnnouncedFixedDeltaTime = 0.0;

	/** Re-arm frame-model check for next world (solver gets same startup grace). */
	bFrameModelCheckArmed = false;
	FrameModelPreArmFrames = 0;
	bFrameModelEnsureFired = false;

	/** Hand solver back and restore CVar overrides, so teardown cannot leave the solver owned. */
	Disengage();

	/** Ticks still ordered here belong to features tearing down with the world; none may keep a prerequisite on a controller. */
	for (FCadenceInputOrderedTick& Ordered : InputOrderedTicks)
	{
		SyncInputOrdering(Ordered, TConstArrayView<APlayerController*>());
	}
	InputOrderedTicks.Reset();

	Super::Deinitialize();
}

void UCadenceSubsystem::SubscribeGameModeEvents()
{
	if (bSubscribedToGameModeEvents)
	{
		return;
	}

	PostLoginHandle = FGameModeEvents::OnGameModePostLoginEvent().AddUObject(this, &UCadenceSubsystem::OnGameModePostLogin);
	LogoutHandle = FGameModeEvents::OnGameModeLogoutEvent().AddUObject(this, &UCadenceSubsystem::OnGameModeLogout);
	bSubscribedToGameModeEvents = true;
}

void UCadenceSubsystem::UnsubscribeGameModeEvents()
{
	if (!bSubscribedToGameModeEvents)
	{
		return;
	}

	FGameModeEvents::OnGameModePostLoginEvent().Remove(PostLoginHandle);
	FGameModeEvents::OnGameModeLogoutEvent().Remove(LogoutHandle);
	PostLoginHandle.Reset();
	LogoutHandle.Reset();
	bSubscribedToGameModeEvents = false;
}

void UCadenceSubsystem::OnGameModePostLogin(AGameModeBase* GameMode, APlayerController* NewPlayer)
{
	/** FGameModeEvents are global; filter to our own world. */
	if (GameMode == nullptr || GameMode->GetWorld() != GetWorld())
	{
		return;
	}

	/** Logins follow the game's attach of the NetDriver's analytics; a refused physics config reports from here too, with cadence.Enable on and nothing engaged. */
	if (GCadenceEnable != 0)
	{
		TryRegisterServerNetAnalytics();
	}

	EnsureManagerForController(NewPlayer);
}

void UCadenceSubsystem::OnGameModeLogout(AGameModeBase* GameMode, AController* Exiting)
{
	if (GameMode == nullptr || GameMode->GetWorld() != GetWorld())
	{
		return;
	}

	APlayerController* PC = Cast<APlayerController>(Exiting);
	if (PC == nullptr)
	{
		return;
	}

	UNetConnection* Parent = ResolveParentConnection(PC);
	if (Parent == nullptr)
	{
		/** Null on remote disconnect (OnNetCleanup clears connection before Destroy); fall back to manager owner identity. */
		if (DestroyManagerOwnedBy(PC))
		{
			return;
		}

		/** No manager for this controller; the local player's manager persists for the session. */
		return;
	}

	/** Only tear down shared manager if parent connection has no other PlayerController left (split-screen child safe). */
	if (UWorld* World = GetWorld())
	{
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			APlayerController* Other = It->Get();
			if (Other != nullptr && Other != PC && ResolveParentConnection(Other) == Parent)
			{
				/** Connection still in use. */
				return;
			}
		}
	}

	if (TObjectPtr<ACadenceClientManager>* Found = SpawnedManagers.Find(Parent))
	{
		if (ACadenceClientManager* Manager = Found->Get())
		{
			if (GCadenceDebugLogClientManager != 0)
			{
				UE_CADENCE_LOG(Log, "Destroying ClientManager %ls for departing connection [%ls]", *Manager->GetName(), *CadenceWorldTag(GetWorld()));
			}
			Manager->Destroy();
		}
		SpawnedManagers.Remove(Parent);
	}
}

bool UCadenceSubsystem::DestroyManagerOwnedBy(const APlayerController* PC)
{
	check(IsInGameThread());

	if (PC == nullptr)
	{
		return false;
	}

	/** Keyed on ownership (survives OnNetCleanup nulling): child controller never owner, so child departing cannot destroy shared manager (same protection as connection-based path). */
	for (TMap<TObjectPtr<UNetConnection>, TObjectPtr<ACadenceClientManager>>::TIterator It = SpawnedManagers.CreateIterator(); It; ++It)
	{
		ACadenceClientManager* Manager = It->Value.Get();
		if (Manager == nullptr)
		{
			It.RemoveCurrent();
			continue;
		}

		if (Manager->GetOwner() == PC)
		{
			if (GCadenceDebugLogClientManager != 0)
			{
				UE_CADENCE_LOG(Log, "Destroying ClientManager %ls for departing connection, matched by owner %ls [%ls]",
					*Manager->GetName(), *GetNameSafe(PC), *CadenceWorldTag(GetWorld()));
			}
			/** Removed before Destroy: EndPlay reaches NotifyClientManagerEndPlay, which would remove this entry again under the live iterator. */
			It.RemoveCurrent();
			Manager->Destroy();
			return true;
		}
	}

	return false;
}

void UCadenceSubsystem::ReconcileSpawnedManagers()
{
	check(IsInGameThread());

	/** Backstop for event-driven teardown misses (timeout/travel/crash); stale entry pins dead connection and manager. */
	int32 NumDropped = 0;
	TArray<ACadenceClientManager*, TInlineAllocator<4>> ManagersToDestroy;
	for (TMap<TObjectPtr<UNetConnection>, TObjectPtr<ACadenceClientManager>>::TIterator It = SpawnedManagers.CreateIterator(); It; ++It)
	{
		const UNetConnection* Connection = It->Key.Get();
		const ACadenceClientManager* Manager = It->Value.Get();

		/** Closed connection signal: Driver cleared on close (catches dropouts without Logout). */
		const bool bConnectionDead = (Connection == nullptr) || (Connection->Driver == nullptr);
		const bool bManagerDead = (Manager == nullptr);

		if (bConnectionDead || bManagerDead)
		{
			if (ACadenceClientManager* LiveManager = It->Value.Get())
			{
				ManagersToDestroy.Add(LiveManager);
			}
			It.RemoveCurrent();
			++NumDropped;
		}
	}

	/** Destroyed after the loop: EndPlay reaches NotifyClientManagerEndPlay, which iterates and edits SpawnedManagers. */
	for (ACadenceClientManager* Manager : ManagersToDestroy)
	{
		Manager->Destroy();
	}

	for (TSet<TWeakObjectPtr<UNetConnection>>::TIterator It = SplitScreenConnections.CreateIterator(); It; ++It)
	{
		const UNetConnection* Connection = It->Get();
		if (Connection == nullptr || Connection->Driver == nullptr)
		{
			It.RemoveCurrent();
		}
	}

	if (NumDropped > 0 && GCadenceDebugLogClientManager != 0)
	{
		UE_CADENCE_LOG(Log, "Reconciled ClientManagers: dropped %d stale entry/entries [%ls]", NumDropped, *CadenceWorldTag(GetWorld()));
	}
}

void UCadenceSubsystem::EnsureManagerForController(APlayerController* PC)
{
	/** Reconcile on login/begin-play sweep (when map is about to be read, costs one pass). */
	ReconcileSpawnedManagers();

	UWorld* World = GetWorld();
	if (PC == nullptr || World == nullptr || World->GetNetMode() == NM_Client)
	{
		return;
	}
	UNetConnection* Parent = ResolveParentConnection(PC);
	if (Parent != nullptr && ExcludeIfSplitScreenConnection(*Parent))
	{
		return;
	}
	if (!IsRunning(World))
	{
		return;
	}

	/** Dedup: one manager per parent connection (split-screen children share); one for local player on listen-server. */
	if (Parent != nullptr)
	{
		if (TObjectPtr<ACadenceClientManager>* Existing = SpawnedManagers.Find(Parent))
		{
			if (Existing->Get() != nullptr)
			{
				return;
			}
		}
	}
	else if (LocalPlayerManager.IsValid())
	{
		return;
	}

	LLM_SCOPE_BYTAG(Cadence_Simulation);
	/** SpawnActorDeferred so per-connection state in place before BeginPlay (SpawnActor dispatches BeginPlay immediately). */
	ACadenceClientManager* Manager = World->SpawnActorDeferred<ACadenceClientManager>(
		ACadenceClientManager::StaticClass(), FTransform::Identity, PC, /*Instigator*/ nullptr,
		ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Manager == nullptr)
	{
		return;
	}

	/** SetOwningConnection drives IsNetRelevantFor; SetAutonomousProxy allows owning client Server RPC. */
	Manager->SetOwningConnection(Parent); /** Drives IsNetRelevantFor. */
	Manager->SetAutonomousProxy(true); /** The owning client's instance becomes AutonomousProxy so it can send the Server RPC. */

	/** BeginPlay runs once the manager is fully configured. */
	Manager->FinishSpawning(FTransform::Identity);

	if (Parent != nullptr)
	{
		SpawnedManagers.Add(Parent, Manager);
		PeakClientManagers = FMath::Max(PeakClientManagers, SpawnedManagers.Num());
	}
	else
	{
		LocalPlayerManager = Manager;
	}

	if (GCadenceDebugLogClientManager != 0)
	{
		UE_CADENCE_LOG(Log, "Spawned ClientManager %ls for PC %ls (%ls connection) [%ls]",
			*Manager->GetName(), *GetNameSafe(PC), Parent ? TEXT("remote") : TEXT("local"), *CadenceWorldTag(World));
	}
}

UNetConnection* UCadenceSubsystem::ResolveParentConnection(APlayerController* PC)
{
	if (PC == nullptr)
	{
		return nullptr;
	}

	UNetConnection* Connection = PC->GetNetConnection();
	if (UChildConnection* Child = Cast<UChildConnection>(Connection))
	{
		Connection = Child->GetParentConnection();
	}
	return Connection;
}

bool UCadenceSubsystem::ExcludeIfSplitScreenConnection(UNetConnection& Parent)
{
	if (GCadenceAllowSplitScreen != 0)
	{
		return false;
	}
	if (Parent.Children.IsEmpty() && !SplitScreenConnections.Contains(&Parent))
	{
		return false;
	}

	bool bAlreadyExcluded = false;
	SplitScreenConnections.Add(&Parent, &bAlreadyExcluded);
	if (bAlreadyExcluded)
	{
		return true;
	}

	UE_CADENCE_LOG(Log, "Cadence off for %ls until it closes: it carries splitscreen players (cadence.AllowSplitScreen 0) [%ls]", *Parent.Describe(), *CadenceWorldTag(GetWorld()));
	TObjectPtr<ACadenceClientManager> Manager;
	/** Removed before Destroy, whose EndPlay edits SpawnedManagers. */
	if (SpawnedManagers.RemoveAndCopyValue(&Parent, Manager) && Manager != nullptr)
	{
		Manager->Destroy();
	}
	return true;
}

void UCadenceSubsystem::NotifyClientManagerBeginPlay(ACadenceClientManager* Manager)
{
	if (Manager == nullptr)
	{
		return;
	}

	/** A joining connection needs every subscription made before it. */
	if (Manager->HasAuthority())
	{
		if (UCadenceInputSubsystem* InputSubsystem = GetWorld() ? GetWorld()->GetSubsystem<UCadenceInputSubsystem>() : nullptr)
		{
			InputSubsystem->MarkServerInputSubscriptionsDirty();
		}
	}

	/** Server spawns managers; clients receive via replication and record as local manager. */
	if (!Manager->HasAuthority())
	{
		LocalManager = Manager;
		if (GCadenceDebugLogClientManager != 0)
		{
			UE_CADENCE_LOG(Log, "Client received ClientManager %ls [%ls]", *Manager->GetName(), *CadenceWorldTag(Manager->GetWorld()));
		}
	}
}

void UCadenceSubsystem::NotifyClientManagerEndPlay(ACadenceClientManager* Manager)
{
	if (LocalManager.Get() == Manager)
	{
		LocalManager.Reset();
		bServerConfigAnnounced = false;

		/** The server destroys the managers when it stops running Cadence; the config they carried goes with them. */
		UWorld* World = GetWorld();
		if (World != nullptr && World->GetNetMode() == NM_Client && bServerConfigReceived && !World->bIsTearingDown)
		{
			bServerConfigReceived = false;
			bServerRatePending = false;
			bEngagementReevaluationPending = true;
			ServerConfigWaitStartSeconds = FPlatformTime::Seconds();
			bLoggedAwaitingServerConfig = false;
			bLoggedServerConfigTimeout = false;

			/** The offset belonged to that manager's handshake; a new one must not be read as assigned before its own handshake. */
			SetClientTickOffset(0, false, 0.0);
			UE_CADENCE_LOG(Log, "The server's Cadence client manager went away; this client returns to the stock tick until the server announces its config again.");
		}
	}
	if (LocalPlayerManager.Get() == Manager)
	{
		LocalPlayerManager.Reset();
	}

	for (TMap<TObjectPtr<UNetConnection>, TObjectPtr<ACadenceClientManager>>::TIterator It(SpawnedManagers); It; ++It)
	{
		if (It->Value.Get() == Manager)
		{
			It.RemoveCurrent();
		}
	}
}

ACadenceClientManager* UCadenceSubsystem::FindManagerForConnection(const UNetConnection* Connection) const
{
	if (Connection == nullptr)
	{
		/** Listen-server local player: tracked separately from the per-connection map. */
		return LocalPlayerManager.Get();
	}

	/** Splitscreen child connections dedup to their parent, which is the SpawnedManagers key. */
	const UNetConnection* ParentConnection = Connection;
	if (const UChildConnection* Child = Cast<UChildConnection>(Connection))
	{
		ParentConnection = Child->Parent;
	}

	if (const TObjectPtr<ACadenceClientManager>* Found = SpawnedManagers.Find(const_cast<UNetConnection*>(ParentConnection)))
	{
		return *Found;
	}
	return nullptr;
}

ACadenceClientManager* UCadenceSubsystem::GetLocalClientManager() const
{
	return LocalManager.Get();
}

void UCadenceSubsystem::ServerFanOutProxyInput(int32 SourcePlayerId, const FCadenceNetInputBatch& Batch, const ACadenceClientManager* ExceptManager)
{
	check(IsInGameThread());
	if (Batch.Windows.IsEmpty())
	{
		return;
	}

	/** Windows oldest-first; the holdback withholds each window's newest N. Holdback covering whole window starves proxies (useful test case). */
	FCadenceNetInputBatch ToSend = Batch;
	const int32 Holdback = FMath::Max(GCadenceDebugFanOutHoldbackFrames, 0);
	if (Holdback > 0)
	{
		for (int32 Index = ToSend.Windows.Num() - 1; Index >= 0; --Index)
		{
			TArray<FCadenceNetInputEntry>& Entries = ToSend.Windows[Index].Entries;
			const int32 NumToSend = Entries.Num() - Holdback;
			if (NumToSend <= 0)
			{
				ToSend.Windows.RemoveAt(Index);
				continue;
			}
			Entries.SetNum(NumToSend);
		}
		if (ToSend.Windows.IsEmpty())
		{
			return;
		}
	}

	UCadenceInputSubsystem* InputSubsystem = GetWorld() ? GetWorld()->GetSubsystem<UCadenceInputSubsystem>() : nullptr;

	/** A subscription replicates as a property, later than this unreliable RPC; an observer resolves its ID only once the item has arrived, so a new item travels by reference for a grace period. */
	const double NotAddedAfterSeconds = (GetWorld() ? GetWorld()->GetRealTimeSeconds() : 0.0) - FMath::Max(GCadenceInputSubscriptionIdGraceSeconds, 0.0f);

	/** Each manager is owner-scoped so RPC reaches exact connection; subscription IDs are per connection. */
	for (const TPair<TObjectPtr<UNetConnection>, TObjectPtr<ACadenceClientManager>>& Pair : SpawnedManagers)
	{
		if (ACadenceClientManager* Manager = Pair.Value; Manager != nullptr && Manager != ExceptManager)
		{
			Manager->FillSubscriptionIds(ToSend, NotAddedAfterSeconds);
			Manager->ClientReceiveCadenceInput(SourcePlayerId, ToSend);
			if (InputSubsystem != nullptr)
			{
				InputSubsystem->RecordFanOutSent(ToSend);
			}
		}
	}
}

ACadenceClientManager* UCadenceSubsystem::FindManagerForPlayer(int32 PlayerId) const
{
	const AGameStateBase* GameState = GetWorld() ? GetWorld()->GetGameState() : nullptr;
	if (GameState == nullptr)
	{
		return nullptr;
	}
	/** The player's connection, through its state: a split-screen child resolves to its parent's manager. */
	const TObjectPtr<APlayerState>* Found = GameState->PlayerArray.FindByPredicate([PlayerId](const TObjectPtr<APlayerState>& PS) { return PS != nullptr && PS->GetPlayerId() == PlayerId; });
	const APlayerController* PC = (Found != nullptr && *Found != nullptr) ? (*Found)->GetPlayerController() : nullptr;
	return PC != nullptr ? FindManagerForConnection(PC->GetNetConnection()) : nullptr;
}

void UCadenceSubsystem::ServerSendOwnerInputEcho(int32 PlayerId, const FCadenceNetInputBatch& Batch)
{
	check(IsInGameThread());
	ACadenceClientManager* Manager = Batch.Windows.IsEmpty() ? nullptr : FindManagerForPlayer(PlayerId);
	if (Manager == nullptr)
	{
		return;
	}

	/** An action the connection never subscribed travels by reference, the owner has it since it raised the input; a new subscription travels by reference for the grace period, as in the fan-out, since its ID replicates later than this RPC. */
	FCadenceNetInputBatch ToSend = Batch;
	const double NotAddedAfterSeconds = (GetWorld() ? GetWorld()->GetRealTimeSeconds() : 0.0) - FMath::Max(GCadenceInputSubscriptionIdGraceSeconds, 0.0f);
	Manager->FillSubscriptionIds(ToSend, NotAddedAfterSeconds);
	Manager->ClientReceiveCadenceInput(PlayerId, ToSend);
	if (UCadenceInputSubsystem* InputSubsystem = GetWorld()->GetSubsystem<UCadenceInputSubsystem>())
	{
		InputSubsystem->RecordFanOutSent(ToSend);
	}
}

void UCadenceSubsystem::ServerAddInputSubscription(const UInputAction* Action, ETriggerEvent TriggerEventMask)
{
	check(IsInGameThread());
	for (const TPair<TObjectPtr<UNetConnection>, TObjectPtr<ACadenceClientManager>>& Pair : SpawnedManagers)
	{
		if (ACadenceClientManager* Manager = Pair.Value)
		{
			Manager->ServerAddInputSubscription(Action, TriggerEventMask);
		}
	}
}

void UCadenceSubsystem::ServerFanOutInputHeartbeat(TArray<FCadenceInputHeartbeat>& Heartbeats)
{
	check(IsInGameThread());

	/** The holdback withholds each window's newest frames, so the heartbeat claims only what the windows sent. */
	const uint32 Holdback = static_cast<uint32>(FMath::Max(GCadenceDebugFanOutHoldbackFrames, 0));
	for (int32 Index = Heartbeats.Num() - 1; Index >= 0; --Index)
	{
		if (Heartbeats[Index].ServerFrame < Holdback)
		{
			Heartbeats.RemoveAtSwap(Index);
			continue;
		}
		Heartbeats[Index].ServerFrame -= Holdback;
	}
	if (Heartbeats.IsEmpty())
	{
		return;
	}

	for (const TPair<TObjectPtr<UNetConnection>, TObjectPtr<ACadenceClientManager>>& Pair : SpawnedManagers)
	{
		if (ACadenceClientManager* Manager = Pair.Value)
		{
			Manager->ClientReceiveCadenceInputHeartbeat(Heartbeats);
		}
	}
}

void UCadenceSubsystem::EnsureCadenceCVarHooks()
{
	if (GCadenceCVarHooksInstalled)
	{
		return;
	}
	GCadenceCVarHooksInstalled = true;

	/** A change can come from a Blueprint or the console mid-sub-tick or mid-resim, so it only marks re-evaluation; every world applies it at the top of its next frame. */
	const auto OnCadenceCVarChanged = [](IConsoleVariable*)
	{
		++GCadenceEngagementGeneration;
	};

	CVarCadenceEnable->OnChangedDelegate().AddLambda(OnCadenceCVarChanged);
	CVarCadenceFixedDeltaTime->OnChangedDelegate().AddLambda(OnCadenceCVarChanged);
	CVarCadenceFrameModel->OnChangedDelegate().AddLambda(OnCadenceCVarChanged);
}

void UCadenceSubsystem::ApplyPendingEngagementChanges()
{
	check(IsInGameThread());

	UWorld* World = GetWorld();
	if (World == nullptr || World->bIsTearingDown)
	{
		return;
	}

	StopBeforeStampRangeEnds();

	/** A world runs Cadence only at a ratio of 1, so a ratio change in either direction engages or disengages it again. */
	const bool bNetworkPhysicsFrameRatioChanged = AppliedNetworkPhysicsFrameRatio != UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();

	if (bEngagementReevaluationPending || AppliedEngagementGeneration != GCadenceEngagementGeneration || bNetworkPhysicsFrameRatioChanged)
	{
		bEngagementReevaluationPending = false;
		AppliedEngagementGeneration = GCadenceEngagementGeneration;

		/** TryEngage calls Disengage when disabled or config invalid (one call covers both directions). */
		TryEngage();
	}

	if (World->GetNetMode() == NM_Client && !bServerConfigReceived && !bLoggedServerConfigTimeout && ServerConfigWaitStartSeconds > 0.0
		&& GCadenceEnable != 0
		&& FPlatformTime::Seconds() - ServerConfigWaitStartSeconds > CadenceServerConfigTimeoutSeconds)
	{
		/** Log, not Warning: a server that vetoed this world's Cadence announces nothing, and the client cannot tell that from a server without Cadence. */
		bLoggedServerConfigTimeout = true;
		UE_CADENCE_LOG(Log, "cadence.Enable=1 on this client, but no Cadence config arrived from the server within %.0f s: the server is not running Cadence (it vetoed it, or runs a build without it). This client stays on the stock tick.",
			CadenceServerConfigTimeoutSeconds);
	}
}

void UCadenceSubsystem::StopBeforeStampRangeEnds()
{
	const UWorld* World = GetWorld();
	int32 DispatchedSteps = 0;
	double CarrySeconds = 0.0;
	double StepSeconds = 0.0;
	if (!bRunning || bEngagementVetoed || EngagedFrameModel != ECadenceFrameModel::VariableFrame
		|| World == nullptr || World->GetNetMode() == NM_Client || !ReadPhysicsClock(World, DispatchedSteps, CarrySeconds, StepSeconds))
	{
		return;
	}

	/** A state's stamp reaches replication as an int32 (GetReplicatedStateFrame), and a frame's end stamp runs ahead of the clock read here: the stop comes a thousandth of the range early, and never less than sixteen steps. */
	const uint64 Range = uint64(1) << FMath::Clamp(GDebugStampRangeBits, GetStampFractionBits() + 8, 31);
	const uint64 Margin = FMath::Max(Range / 1024, uint64(16) << GetStampFractionBits());
	const uint64 Stamp = GetPhysicsStateFrame();
	if (Stamp + Margin >= Range)
	{
		bEngagementVetoed = true;
		bEngagementReevaluationPending = true;
		EngagementVetoReason = FString::Printf(TEXT("its variable-frame stamps reached the end of their range (cadence.VariableFrame.StampFractionBits %d)"), GetStampFractionBits());
		UE_CADENCE_LOG(Error, "Cadence stops in this world for the rest of its life: %ls. Its clients run the stock path from here. Restart the world to run Cadence again.", *EngagementVetoReason);
	}
	else if (!bWarnedOfStampRange && Stamp >= Range / 10 * 9)
	{
		bWarnedOfStampRange = true;
		const double HoursLeft = static_cast<double>((Range - Stamp) >> GetStampFractionBits()) * StepSeconds / 3600.0;
		UE_CADENCE_LOG(Warning, "This world's variable-frame stamps have used 90 percent of their range (cadence.VariableFrame.StampFractionBits %d): Cadence stops in this world in about %.1f hours. Restart the world before then.",
			GetStampFractionBits(), HoursLeft);
	}
}

double UCadenceSubsystem::GetDesiredFixedDeltaTime() const
{
	const UWorld* World = GetWorld();
	if (World != nullptr && World->GetNetMode() == NM_Client && bServerConfigReceived)
	{
		return ServerFixedDeltaTime;
	}
	return FMath::Max((double)GCadenceFixedDeltaTime, CadenceMinFixedDeltaTime);
}

bool UCadenceSubsystem::IsSubStepInputEnabled()
{
	return CadenceIsSubStepInputEnabled();
}

bool UCadenceSubsystem::FollowServerConfigSwitches(bool bVariableFrame)
{
	if (!bVariableFrame || ServerStampFractionBits == INDEX_NONE)
	{
		return true;
	}

	/** A stamp decodes only with the bits it was encoded with, and a process latches one precision while any of its worlds runs. */
	if (ServerStampFractionBits != GCadenceStampFractionBits)
	{
		bServerConfigRefused = true;
		if (!bLoggedStampBitsMismatch)
		{
			bLoggedStampBitsMismatch = true;
			UE_CADENCE_LOG(Error, "The server stamps with %d fraction bits but another world of this process already runs with %d: running the stock tick in this world. One process follows one cadence.VariableFrame.StampFractionBits at a time.",
				ServerStampFractionBits, GCadenceStampFractionBits);
		}
		return false;
	}
	if (!bLoggedServerStampBits && ServerStampFractionBits != FMath::Clamp(GStampFractionBits, 6, 12))
	{
		bLoggedServerStampBits = true;
		UE_CADENCE_LOG(Log, "This client stamps with %d fraction bits, the server's value, in place of its own cadence.VariableFrame.StampFractionBits %d.", ServerStampFractionBits, GStampFractionBits);
	}

	/** The switch is read process-wide and the histories of a running engagement were recorded under the value it started with: one that has to change it starts over. */
	if (bRunning && bServerSubStepInput != CadenceIsSubStepInputEnabled())
	{
		UE_CADENCE_LOG(Log, "The server's cadence.VariableFrame.SubStepInput is now %d; this client re-engages with it.", bServerSubStepInput ? 1 : 0);
		Disengage();
	}
	if (!bRunning && !bFollowsServerSubStepInput && (bServerSubStepInput != CadenceIsSubStepInputCVarOn() || bServerSubStepInput != CadenceIsSubStepInputEnabled()))
	{
		bFollowsServerSubStepInput = true;
		CadenceFollowServerSubStepInput(bServerSubStepInput);
		UE_CADENCE_LOG(Log, "This client runs cadence.VariableFrame.SubStepInput %d, the server's value, in place of its own.", bServerSubStepInput ? 1 : 0);
	}
	return true;
}

void UCadenceSubsystem::SendServerConfig(ACadenceClientManager* Manager)
{
	check(IsInGameThread());

	if (Manager == nullptr || !bRunning)
	{
		return;
	}

	const double FixedDeltaTime = (EngagedFrameModel == ECadenceFrameModel::VariableFrame) ? VariableFrameAnnouncedStep : GetFixedStepSeconds();
	Manager->ClientCadenceConfig(UE::Cadence::ProtocolVersion, FixedDeltaTime, HistoryBudget.DepthSeconds, static_cast<int32>(CadenceFrameNumber), GetStampFractionBits(), CadenceIsSubStepInputEnabled());
}

void UCadenceSubsystem::BroadcastServerConfig()
{
	AnnouncedFixedDeltaTime = FrameFixedDeltaTime;
	bAnnouncedSubStepInput = CadenceIsSubStepInputEnabled();
	for (const TPair<TObjectPtr<UNetConnection>, TObjectPtr<ACadenceClientManager>>& Pair : SpawnedManagers)
	{
		SendServerConfig(Pair.Value.Get());
	}
}

void UCadenceSubsystem::ReceiveServerConfig(int32 InProtocolVersion, double InFixedDeltaTime, double InHistoryDepthSeconds, int32 EffectiveServerFrame, int32 InStampFractionBits, bool bInSubStepInput)
{
	check(IsInGameThread());

	bServerConfigAnnounced = true;
	if (InProtocolVersion != UE::Cadence::ProtocolVersion)
	{
		bServerConfigRefused = true;
		if (!bLoggedProtocolMismatch)
		{
			bLoggedProtocolMismatch = true;
			UE_CADENCE_LOG(Error, "The server runs Cadence protocol %d but this client supports protocol %d: running the stock tick. Server and client builds must match.",
				InProtocolVersion, UE::Cadence::ProtocolVersion);
		}

		if (bServerConfigReceived)
		{
			bServerConfigReceived = false;
			bServerRatePending = false;
			bEngagementReevaluationPending = true;
		}
		return;
	}

	/** The models differ in who steps the solver and who owns the tick offset, so a client never runs one against a server on the other. */
	const bool bServerVariableFrame = (InFixedDeltaTime == VariableFrameAnnouncedStep);
	const bool bClientVariableFrame = (GCadenceFrameModel != 0);
	if (bServerVariableFrame != bClientVariableFrame)
	{
		bServerConfigRefused = true;
		if (!bLoggedFrameModelMismatch)
		{
			bLoggedFrameModelMismatch = true;
			UE_CADENCE_LOG(Error, "The server runs Cadence's %ls frame model but this client is set to the %ls one: running the stock tick. Set the same cadence.FrameModel on both.",
				bServerVariableFrame ? TEXT("variable") : TEXT("fixed sub-tick"), bClientVariableFrame ? TEXT("variable") : TEXT("fixed sub-tick"));
		}

		if (bServerConfigReceived)
		{
			bServerConfigReceived = false;
			bServerRatePending = false;
			bEngagementReevaluationPending = true;
		}
		return;
	}

	/** The client runs both as the server does (FollowServerConfigSwitches); a change under a config already accepted has the engagement looked at again. */
	const int32 ServerBits = FMath::Clamp(InStampFractionBits, 6, 12);
	if (bServerConfigReceived && (ServerBits != ServerStampFractionBits || bInSubStepInput != bServerSubStepInput))
	{
		bEngagementReevaluationPending = true;
	}
	ServerStampFractionBits = ServerBits;
	bServerSubStepInput = bInSubStepInput;

	/** The server's depth sizes this client's rings as it does the server's, so the stamps the server accepts always fit an observer's ring; a change while running latches the budget again. */
	const double DepthSeconds = (FMath::IsFinite(InHistoryDepthSeconds) && InHistoryDepthSeconds > 0.0) ? InHistoryDepthSeconds : 0.0;
	const bool bDepthChanged = DepthSeconds > 0.0 && DepthSeconds != ServerHistoryDepthSeconds && bServerConfigReceived && bRunning;
	ServerHistoryDepthSeconds = DepthSeconds;
	if (bDepthChanged)
	{
		RelatchHistoryBudget(HistoryBudget.StepSeconds);
	}

	if (bServerVariableFrame)
	{
		if (!bServerConfigReceived || !bRunning)
		{
			const bool bFirst = !bServerConfigReceived;
			bServerConfigReceived = true;
			ServerFixedDeltaTime = InFixedDeltaTime;
			bServerRatePending = false;
			bEngagementReevaluationPending = true;
			if (bFirst)
			{
				UE_CADENCE_LOG(Log, "Server Cadence config received (protocol %d, variable frame model); this client engages at the top of the next frame.", InProtocolVersion);
			}
		}
		return;
	}

	if (!FMath::IsFinite(InFixedDeltaTime) || InFixedDeltaTime < CadenceMinFixedDeltaTime)
	{
		UE_CADENCE_LOG(Error, "The server announced a Cadence fixed step of %.8f s, which this client cannot run; ignoring it.", InFixedDeltaTime);
		return;
	}

	if (!bServerConfigReceived || !bRunning)
	{
		const bool bFirst = !bServerConfigReceived;
		bServerConfigReceived = true;
		ServerFixedDeltaTime = InFixedDeltaTime;
		bServerRatePending = false;
		bEngagementReevaluationPending = true;
		if (bFirst)
		{
			UE_CADENCE_LOG(Log, "Server Cadence config received (protocol %d, fixed dt %.8f); this client engages at the top of the next frame.",
				InProtocolVersion, InFixedDeltaTime);
		}
		return;
	}

	if (InFixedDeltaTime != ServerFixedDeltaTime)
	{
		bServerRatePending = true;
		PendingServerFixedDeltaTime = InFixedDeltaTime;
		PendingServerRateFrame = EffectiveServerFrame;
		UE_CADENCE_LOG(Log, "Server Cadence fixed dt changes %.8f -> %.8f at server frame %d.", ServerFixedDeltaTime, InFixedDeltaTime, EffectiveServerFrame);
	}
	else if (bServerRatePending)
	{
		/** The server reverted before the pending change took effect, and it only re-announces when its own step changes. */
		bServerRatePending = false;
		UE_CADENCE_LOG(Log, "Server Cadence fixed dt reverted to %.8f before the pending change to %.8f took effect; cancelled.", ServerFixedDeltaTime, PendingServerFixedDeltaTime);
	}
}

void UCadenceSubsystem::ApplyScheduledServerRate()
{
	if (!bServerRatePending)
	{
		return;
	}

	/** Without an offset there is no server frame to wait for, so the change applies at once. */
	const TOptional<int32> Offset = UE::Cadence::GetTickOffset(GetWorld());
	const int64 ServerFrame = static_cast<int64>(CadenceFrameNumber) + static_cast<int64>(Offset.Get(0));
	if (Offset.IsSet() && ServerFrame < static_cast<int64>(PendingServerRateFrame))
	{
		return;
	}

	ServerFixedDeltaTime = PendingServerFixedDeltaTime;
	bServerRatePending = false;

	/** Validated again next frame, as a cadence.FixedDeltaTime change would be. */
	bEngagementReevaluationPending = true;
}

void UCadenceSubsystem::DestroyAllManagers()
{
	TArray<ACadenceClientManager*> Managers;
	for (const TPair<TObjectPtr<UNetConnection>, TObjectPtr<ACadenceClientManager>>& Pair : SpawnedManagers)
	{
		if (ACadenceClientManager* Manager = Pair.Value.Get())
		{
			Managers.AddUnique(Manager);
		}
	}
	if (ACadenceClientManager* LocalManagerToDestroy = LocalPlayerManager.Get())
	{
		Managers.AddUnique(LocalManagerToDestroy);
	}

	SpawnedManagers.Reset();
	LocalPlayerManager.Reset();
	AnnouncedFixedDeltaTime = 0.0;

	for (ACadenceClientManager* Manager : Managers)
	{
		Manager->Destroy();
	}
}

void UCadenceSubsystem::UpdateLocalInputReplicationClaims(UWorld* World, const UCadenceInputSubsystem* InputBuffer)
{
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		APlayerController* PC = It->Get();
		if (PC != nullptr && PC->IsLocalController())
		{
			PC->SetInputReplicatedExternally(InputBuffer != nullptr && InputBuffer->SendsInputFor(PC));
		}
	}
}

void UCadenceSubsystem::ClearLocalInputReplicationClaims(UWorld* World)
{
	if (World == nullptr)
	{
		return;
	}

	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		APlayerController* PC = It->Get();
		if (PC != nullptr && PC->IsLocalController())
		{
			PC->SetInputReplicatedExternally(false);
		}
	}
}

void UCadenceSubsystem::ReleaseSolverOwnership()
{
	check(IsInGameThread());

	UWorld* World = GetWorld();
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	Chaos::FPhysicsSolver* Solver = PhysScene ? PhysScene->GetSolver() : nullptr;
	if (Solver == nullptr)
	{
		/** No solver: drop cached declaration key so later solver is re-declared, not compared against dead ptr. */
		DeclaredFullResimObjects.Reset();
		DeclaredFullResimSolver = nullptr;
		return;
	}

	if (Solver->GetResimulationManager().IsDrivenBy(this))
	{
		Solver->GetResimulationManager().ReleaseDriver(this);
		UE_CADENCE_LOG(Log, "Physics resim ownership RELEASED by Cadence (stock PT resim restored)");
	}

	/** Retract declaration (bodies left declared FullResim is unrecoverable HardDesync). */
	ReleaseFullResimDeclaration(Solver);
}

void UCadenceSubsystem::ReleaseFullResimDeclaration(Chaos::FPhysicsSolver* Solver)
{
	check(IsInGameThread());

	if (Solver != nullptr && !DeclaredFullResimObjects.IsEmpty())
	{
		/** An empty view retracts the declaration. */
		Solver->GetResimulationManager().SetFullResimObjects_External(TConstArrayView<Chaos::FConstPhysicsObjectHandle>());
		UE_CADENCE_LOG(Log, "Retracted the FullResim body declaration (nothing is replaying the game thread for these bodies)");
	}
	DeclaredFullResimObjects.Reset();

	/** Clear solver key so later declaration is pushed, not compared equal against stale key. */
	DeclaredFullResimSolver = nullptr;
}

bool UCadenceSubsystem::IsClientPredictionEnabled()
{
	return GCadenceClientPrediction != 0;
}

bool UCadenceSubsystem::IsRunning(const UWorld* World)
{
	/** Resolves this world's subsystem rather than reading a process-wide flag: PIE engages and disengages each world on its own schedule. */
	const UCadenceSubsystem* Subsystem = World ? World->GetSubsystem<UCadenceSubsystem>() : nullptr;
	return Subsystem != nullptr && Subsystem->bRunning;
}

bool UCadenceSubsystem::IsServerRunning(const UWorld* World)
{
	const UCadenceSubsystem* Subsystem = World ? World->GetSubsystem<UCadenceSubsystem>() : nullptr;
	if (Subsystem == nullptr)
	{
		return false;
	}
	return World->GetNetMode() == NM_Client ? Subsystem->bServerConfigAnnounced : Subsystem->bRunning;
}

void UCadenceSubsystem::Disengage()
{
	/** Release solver ownership first while scene is resolvable (key part even if nothing else installed). */
	ReleaseSolverOwnership();

	/** The process reads its own cvar again once this world no longer runs on a server's switch. */
	if (bFollowsServerSubStepInput)
	{
		bFollowsServerSubStepInput = false;
		CadenceStopFollowingServerSubStepInput();
	}

	if (!bRunning)
	{
		return;
	}

	UWorld* World = GetWorld();
	/** The next engagement's server timeline dates its own silence. */
	NewestServerFrameHeard = TNumericLimits<uint64>::Max();
	/** And orders the players' input against the local player it finds then. */
	RemoteInputAfterLocal = FCadenceRemoteInputAfterLocal();
	InputOrderLocalPlayerId = INDEX_NONE;

	/** Before bRunning is cleared, so the scene still resolves while the world is intact. */
	ReleaseMovementHandler(World);
	ClearLocalInputReplicationClaims(World);

	/** Make the recorders drop this engagement's frames and record nothing until the next engagement. */
	if (World != nullptr)
	{
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			const APlayerController* PC = It->Get();
			if (UCadencePlayerInput* Recorder = PC ? Cast<UCadencePlayerInput>(PC->PlayerInput) : nullptr)
			{
				Recorder->SetRecordingActive(false);
			}
		}
	}

	/** The input ring's frame mapping belonged to this engagement's model; unbound, the input subsystem falls back to the tick offset. */
	if (UCadenceInputSubsystem* InputBuffer = World ? World->GetSubsystem<UCadenceInputSubsystem>() : nullptr)
	{
		InputBuffer->MapLocalToServerFrameHook.Unbind();
		InputBuffer->MapServerToLocalFrameHook.Unbind();
	}
	CurrentFrameServerStamp = INDEX_NONE;
	LastSimProxyInputStamp = INDEX_NONE;
	LastServerInputStep = INDEX_NONE;
	/** A ResimSpread in flight has no history to resume in once the engagement ends: its corrections go back on the queue, which the state cache delivers at the live state. */
	if (ResimSpread.IsSet())
	{
		if (UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World))
		{
			StateCache->RequeuePendingGTResims(ResimSpread.GetValue().Targets);
		}
	}
	ClearResimSpread();
	bDroppedResimSpreadUnserved = false;

	if (bRunning)
	{
		--GCadenceRunningWorlds;
	}
	UE::Cadence::VD::UnbindRecords(World);
	bRunning = false;
	RefreshInputTickOrdering();
	RestoreSolverStepMode(World);
	ValidityVerdict = ECadenceValidity::Disabled;

	/** Clients learn that the server stopped running Cadence from their managers going away. */
	if (World != nullptr && World->GetNetMode() != NM_Client && !World->bIsTearingDown)
	{
		DestroyAllManagers();
	}

	EngagementChanged.Broadcast(false);

	UE_CADENCE_LOG(Log, "Cadence disengaged: solver stepping handed back, solver ownership released.");
}

FCadenceEngagementVeto& UCadenceSubsystem::OnQueryEngagementVeto()
{
	static FCadenceEngagementVeto EngagementVeto;
	return EngagementVeto;
}

void UCadenceSubsystem::RequestEngagementReevaluation(const UWorld* World)
{
	if (UCadenceSubsystem* Subsystem = World ? World->GetSubsystem<UCadenceSubsystem>() : nullptr)
	{
		Subsystem->bEngagementReevaluationPending = true;
	}
}

bool UCadenceSubsystem::IsEngagementVetoed() const
{
	return bEngagementVetoed;
}

const FString& UCadenceSubsystem::GetEngagementVetoReason() const
{
	return EngagementVetoReason;
}

bool UCadenceSubsystem::TryEngage()
{
	LLM_SCOPE_BYTAG(Cadence_Simulation);
	AppliedNetworkPhysicsFrameRatio = UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();
	const UWorld* World = GetWorld();
	const bool bClientWorld = World != nullptr && World->GetNetMode() == NM_Client;
	if (ShouldStopForPredictsCircuitBreaker(World))
	{
		Disengage();
		return false;
	}

	/**
	 * The veto is the server's: a client runs the server's config or none, and a vetoed server announces none, so a client world is never asked.
	 * It is asked ahead of cadence.Enable so that a binding hears every server world, whatever the cvar says. Once it vetoes, this world stays
	 * off for its life, whatever the query answers later.
	 */
	if (!bEngagementVetoed && World != nullptr && !bClientWorld && OnQueryEngagementVeto().IsBound())
	{
		FString Reason;
		if (OnQueryEngagementVeto().Execute(World, Reason))
		{
			bEngagementVetoed = true;
			EngagementVetoReason = MoveTemp(Reason);
			UE_CADENCE_LOG(Log, "Cadence stays off in this world: %ls", *EngagementVetoReason);
		}
	}
	if (bEngagementVetoed)
	{
		Disengage();
		return false;
	}

	if (GCadenceEnable == 0)
	{
		/** Otherwise a silent degradation: this client's input goes unstamped and its state uncorrected while the server simulates at fixed frames. */
		if (bClientWorld && bServerConfigReceived && !bLoggedClientDisabledMismatch)
		{
			bLoggedClientDisabledMismatch = true;
			UE_CADENCE_LOG(Error, "The server runs Cadence (protocol %d, fixed dt %.8f) but this client has cadence.Enable 0: running the stock tick, so this client's input is not frame-stamped and Cadence does not correct its state. Set cadence.Enable 1 on the client.",
				UE::Cadence::ProtocolVersion, ServerFixedDeltaTime);
		}

		Disengage();
		return false;
	}

	/** Stamp precision is latched as the first world in the process engages, before anything is stamped, and holds while any world runs, so every stamp in flight decodes with the bits it was encoded with. */
	if (!bRunning && GCadenceRunningWorlds == 0)
	{
		/** A client stamps with the precision the server's config names; the cvar is a server's and a standalone world's. */
		const bool bServerNamesBits = bClientWorld && bServerConfigReceived && ServerStampFractionBits != INDEX_NONE;
		GCadenceStampFractionBits = FMath::Clamp(bServerNamesBits ? ServerStampFractionBits : GStampFractionBits, 6, 12);
	}

	/** A client runs the server's config or none, so it stays stock until the server announces one it can run. */
	if (bClientWorld && !bServerConfigReceived)
	{
		if (!bLoggedAwaitingServerConfig)
		{
			bLoggedAwaitingServerConfig = true;
			UE_CADENCE_LOG(Log, "cadence.Enable=1 on this client: running the stock tick until the server's Cadence config arrives.");
		}

		Disengage();
		return false;
	}

	/** A model change is a full re-engage: the solver's step ownership and the client handshake differ between the two. */
	const ECadenceFrameModel DesiredFrameModel = (GCadenceFrameModel != 0) ? ECadenceFrameModel::VariableFrame : ECadenceFrameModel::FixedSubTick;
	if (bRunning && DesiredFrameModel != EngagedFrameModel)
	{
		UE_CADENCE_LOG(Log, "cadence.FrameModel changed while running; re-engaging with the %ls model.", DesiredFrameModel == ECadenceFrameModel::VariableFrame ? TEXT("variable frame") : TEXT("fixed sub-tick"));
		Disengage();
	}
	const bool bVariableFrame = (DesiredFrameModel == ECadenceFrameModel::VariableFrame);
	if (bClientWorld && !FollowServerConfigSwitches(bVariableFrame))
	{
		Disengage();
		return false;
	}

	const double FixedDeltaTime = GetDesiredFixedDeltaTime();

	TArray<FString> Failures;
	if (!ValidateCadencePhysicsConfig(GetWorld(), FixedDeltaTime, bVariableFrame, Failures))
	{
		Disengage();

		/** Refuse to enable: run stock and explain why (logged once on transition). */
		if (ValidityVerdict != ECadenceValidity::Invalid)
		{
			ValidityVerdict = ECadenceValidity::Invalid;
			UE_CADENCE_LOG(Error, "cadence.Enable=1 but the physics config is invalid - REFUSING to enable (running stock). Fix:");
			for (const FString& Failure : Failures)
			{
				UE_CADENCE_LOG(Error, "  - %ls", *Failure);
			}
		}
		return false;
	}

	const bool bWasRunning = bRunning;
	if (!bWasRunning)
	{
		/** Every history is sized for the depth at the step and model this engage runs, latched until the next engage: the rings are allocated from it on their first write. */
		/** The solver's own async step where a solver exists already, the project's setting until then; the variable frame latches again when the clock it reads differs. */
		const Chaos::FPhysicsSolver* BudgetSolver = bVariableFrame ? CadenceResolveSolver(GetWorld()) : nullptr;
		const double SolverAsyncStep = (BudgetSolver != nullptr) ? static_cast<double>(BudgetSolver->GetAsyncDeltaTime()) : 0.0;
		const UPhysicsSettings* BudgetPhysicsSettings = UPhysicsSettings::Get();
		const double SettingsAsyncStep = BudgetPhysicsSettings ? static_cast<double>(BudgetPhysicsSettings->AsyncFixedTimeStepSize) : 0.0;
		const double BudgetStepSeconds = !bVariableFrame ? FixedDeltaTime : ((SolverAsyncStep > 0.0) ? SolverAsyncStep : SettingsAsyncStep);
		HistoryBudget = UE::Cadence::FCadenceHistoryBudget::Compute(BudgetStepSeconds, bVariableFrame, BudgetDepthSeconds());
		ObservedInputFrames.Reset();
		/** The counters and the rewind history belong to the engagement that starts. */
		PerfCounters.Reset();
		bRewindCaptureFresh = false;
		/** The resim guards, the slow-client relaxation and the once-per-engagement warnings restart with it: the frame counter they compare against does. */
		ResimGuardUntilCycles = 0;
		ConsecutiveBudgetDeferrals = 0;
		SlowClient.Reset();
		DriverStats.bSlowMode = false;
		DriverStats.LastForwardFrameSeconds = 0.0;
		bWarnedOffsetMovePastWindow = false;
	}

	/** The variable frame leaves the solver its own async fixed step; only the sub-tick model steps it. */
	if (!bVariableFrame)
	{
		ApplySolverStepMode(GetWorld());
	}
	EngagedFrameModel = DesiredFrameModel;

	/** Sweep on false->true transition: runtime cadence.Enable 1 creates managers for logged-in players (tested before flag set, sweep's IsRunning gates would refuse later). */
	bRunning = true;
	if (!bWasRunning)
	{
		++GCadenceRunningWorlds;
		bEverEngaged = true;
		/** The counters describe one engagement; the track's CVD solver id lives as long as the world. */
		if (World != nullptr)
		{
			UE::Cadence::VD::ResetStats(*World);
		}
		UE_CADENCE_LOG(Log, "Cadence history: %.2f s deep; %d frame records (%.2f s at %d fps), %d step records (%.2f s at %.1f Hz), %d remote input records, input lead %lld steps, %d state slots (%d per step, %.1f ms apart).",
			HistoryBudget.DepthSeconds, HistoryBudget.FrameRecords, UE::Cadence::FCadenceHistoryBudget::SecondsCovered(HistoryBudget.FrameRecords, 1.0 / static_cast<double>(HistoryBudget.MaxFrameRate)),
			HistoryBudget.MaxFrameRate, HistoryBudget.StepRecords, UE::Cadence::FCadenceHistoryBudget::SecondsCovered(HistoryBudget.StepRecords, HistoryBudget.StepSeconds), 1.0 / HistoryBudget.StepSeconds,
			HistoryBudget.RemoteInputRecords, static_cast<long long>(HistoryBudget.MaxInputFrameLead), HistoryBudget.StateSlots, HistoryBudget.CaptureFractionsPerStep, HistoryBudget.CaptureSpacingSeconds * 1000.0);
		WarnIfStateCapturesCapped();
		SweepExistingPlayerControllers();
	}

	/** The movement handler never asks whether Cadence is running: it is installed only after bRunning is set, and Disengage releases it before clearing bRunning. */
	InstallMovementHandler(GetWorld());

	if (!bWasRunning)
	{
		EngagementChanged.Broadcast(true);
	}

	if (ValidityVerdict != ECadenceValidity::Valid)
	{
		ValidityVerdict = ECadenceValidity::Valid;
		if (bVariableFrame)
		{
			const UPhysicsSettings* PhysicsSettings = UPhysicsSettings::Get();
			UE_CADENCE_LOG(Log, "Cadence enabled: variable frame model, one World->Tick per frame over async fixed-step physics (%.5f), state and input stamped with the physics frame.",
				PhysicsSettings ? PhysicsSettings->AsyncFixedTimeStepSize : 0.f);
			if (GCadenceCoupledPhysics != 0)
			{
				UE_CADENCE_LOG(Log, "cadence.CoupledPhysics is set but has no effect under the variable frame model: physics resimulates on its own.");
			}
		}
		else
		{
			UE_CADENCE_LOG(Log, "Cadence enabled: driving the solver at a fixed dt of %.5f (%ls), single-threaded, no time accumulation.",
				FixedDeltaTime, bClientWorld ? TEXT("the server's") : TEXT("cadence.FixedDeltaTime"));
		}

		if (GCadenceDebugLogPhysicsStep != 0)
		{
			const UPhysicsSettings* PhysicsSettings = UPhysicsSettings::Get();
			const Chaos::FPhysicsSolver* Solver = CadenceResolveSolver(GetWorld());
			UE_CADENCE_LOG(Log, "  Config: bTickPhysicsAsync=%d AsyncFixedTimeStepSize=%.8f MaxPhysicsDeltaTime=%.5f | solver: ThreadingMode=%d (2 == SingleThread) IsUsingFixedDt=%d IsUsingAsyncResults=%d",
				PhysicsSettings ? (PhysicsSettings->bTickPhysicsAsync ? 1 : 0) : -1,
				PhysicsSettings ? PhysicsSettings->AsyncFixedTimeStepSize : 0.f,
				PhysicsSettings ? PhysicsSettings->MaxPhysicsDeltaTime : 0.f,
				Solver ? (int32)Solver->GetThreadingMode() : -1,
				Solver ? (Solver->IsUsingFixedDt() ? 1 : 0) : -1,
				Solver ? (Solver->IsUsingAsyncResults() ? 1 : 0) : -1);
		}
	}
	return true;
}

FCadenceAnalyticsSnapshot UCadenceSubsystem::GetAnalyticsSnapshot() const
{
	FCadenceAnalyticsSnapshot Snapshot;
	Snapshot.bEverEngaged = bEverEngaged;
	Snapshot.bServerConfigRefused = bServerConfigRefused;
	Snapshot.FrameModel = static_cast<uint8>(EngagedFrameModel);
	Snapshot.ValidityVerdict = static_cast<uint8>(ValidityVerdict);
	Snapshot.PeakClientManagers = PeakClientManagers;
	Snapshot.FixedDeltaTime = bEverEngaged ? GetDesiredFixedDeltaTime() : 0.0;
	Snapshot.NumClampedFrames = DriverStats.TotalClampedFrames;
	Snapshot.DiscardedSeconds = DriverStats.TotalDiscardedSeconds;
	Snapshot.PeakFullResimObjects = PeakDeclaredFullResimObjects;
	Snapshot.NumTickOffsetChanges = NumTickOffsetChanges;
	Snapshot.MaxTickOffsetChangeFrames = MaxTickOffsetChangeFrames;

	Snapshot.NumPhysicsResims = DriverStats.TotalPhysicsResims;
	Snapshot.NumGameThreadResims = DriverStats.TotalGameThreadResims;
	Snapshot.NumHeadGameThreadResims = DriverStats.TotalHeadGameThreadResims;
	Snapshot.NumSkippedGameThreadResims = DriverStats.TotalSkippedGameThreadResims;
	Snapshot.NumAbortedGameThreadResims = DriverStats.TotalAbortedGameThreadResims;
	Snapshot.NumResimulatedFrames = DriverStats.TotalGTResimFrames;
	Snapshot.MaxResimSpanFrames = DriverStats.MaxResimSpanFrames;
	Snapshot.SumResimSpanFrames = DriverStats.SumResimSpanFrames;

	const UWorld* World = GetWorld();
	if (const UCadenceStateCacheSubsystem* StateCache = World ? World->GetSubsystem<UCadenceStateCacheSubsystem>() : nullptr)
	{
		const FCadenceStateCacheCounters& Counters = StateCache->GetCounters();
		Snapshot.NumCompares = Counters.NumCompares;
		Snapshot.NumAboveThreshold = Counters.NumAboveThreshold;
		Snapshot.NumPositionCompares = Counters.NumPositionCompares;
		Snapshot.MaxPosErrCm = Counters.MaxPosErrCm;
		Snapshot.SumPosErrCm = Counters.SumPosErrCm;
		Snapshot.NumOpaqueCompares = Counters.NumOpaqueCompares;
		Snapshot.NumOpaqueMismatches = Counters.NumOpaqueMismatches;
		Snapshot.NumAgedOutCorrections = Counters.NumAgedOutCorrections;
		Snapshot.NumVisualSnaps = Counters.NumVisualSnaps;
	}
	return Snapshot;
}

void FCadenceAnalyticsSnapshot::Accumulate(const FCadenceAnalyticsSnapshot& Other)
{
	bEverEngaged |= Other.bEverEngaged;
	bServerConfigRefused |= Other.bServerConfigRefused;
	if (Other.bEverEngaged)
	{
		FrameModel = Other.FrameModel;
		FixedDeltaTime = Other.FixedDeltaTime;
	}
	ValidityVerdict = Other.ValidityVerdict;
	PeakClientManagers = FMath::Max(PeakClientManagers, Other.PeakClientManagers);
	NumClampedFrames += Other.NumClampedFrames;
	DiscardedSeconds += Other.DiscardedSeconds;
	PeakFullResimObjects = FMath::Max(PeakFullResimObjects, Other.PeakFullResimObjects);

	NumCompares += Other.NumCompares;
	NumAboveThreshold += Other.NumAboveThreshold;
	NumPositionCompares += Other.NumPositionCompares;
	MaxPosErrCm = FMath::Max(MaxPosErrCm, Other.MaxPosErrCm);
	SumPosErrCm += Other.SumPosErrCm;
	NumOpaqueCompares += Other.NumOpaqueCompares;
	NumOpaqueMismatches += Other.NumOpaqueMismatches;

	NumPhysicsResims += Other.NumPhysicsResims;
	NumGameThreadResims += Other.NumGameThreadResims;
	NumHeadGameThreadResims += Other.NumHeadGameThreadResims;
	NumSkippedGameThreadResims += Other.NumSkippedGameThreadResims;
	NumAbortedGameThreadResims += Other.NumAbortedGameThreadResims;
	NumAgedOutCorrections += Other.NumAgedOutCorrections;
	NumResimulatedFrames += Other.NumResimulatedFrames;
	MaxResimSpanFrames = FMath::Max(MaxResimSpanFrames, Other.MaxResimSpanFrames);
	SumResimSpanFrames += Other.SumResimSpanFrames;

	NumTickOffsetChanges += Other.NumTickOffsetChanges;
	MaxTickOffsetChangeFrames = FMath::Max(MaxTickOffsetChangeFrames, Other.MaxTickOffsetChangeFrames);
	NumVisualSnaps += Other.NumVisualSnaps;
}

void UCadenceSubsystem::TryRegisterServerNetAnalytics()
{
	if (bServerNetAnalyticsRegistered)
	{
		return;
	}

	const UWorld* World = GetWorld();
	const UNetDriver* NetDriver = World ? World->GetNetDriver() : nullptr;
	if (NetDriver == nullptr || !NetDriver->AnalyticsAggregator.IsValid() || !NetDriver->AnalyticsAggregator->IsAnalyticsDataEnabled("Cadence.ServerStats"))
	{
		return;
	}

	if (TNetAnalyticsDataPtr<FCadenceServerAnalyticsData> AnalyticsData = REGISTER_NET_ANALYTICS(NetDriver->AnalyticsAggregator, FCadenceServerAnalyticsData, "Cadence.ServerStats"); AnalyticsData.IsValid())
	{
		bServerNetAnalyticsRegistered = true;
		AnalyticsData->Subsystem = this;
		ServerNetAnalyticsData = AnalyticsData;
	}
}

void UCadenceSubsystem::FoldServerNetAnalytics()
{
	/** Expired in the common case: the NetDriver shut down, and sent, before the world was cleaned up. */
	if (TNetAnalyticsDataPtr<FCadenceServerAnalyticsData> AnalyticsData = ServerNetAnalyticsData.Pin())
	{
		AnalyticsData->Accumulated.Accumulate(GetAnalyticsSnapshot());
		if (AnalyticsData->Subsystem == this)
		{
			AnalyticsData->Subsystem.Reset();
		}
	}
	ServerNetAnalyticsData.Reset();
}

void UCadenceSubsystem::SetClientTickOffset(int32 InOffset, bool bInAssigned, double InAssignedTime)
{
	if (bInAssigned && bTickOffsetAssigned && InOffset != CurrentTickOffset)
	{
		++NumTickOffsetChanges;
		MaxTickOffsetChangeFrames = FMath::Max(MaxTickOffsetChangeFrames, FMath::Abs(InOffset - CurrentTickOffset));
	}

	/** These three members ARE the storage GetTickOffset reads (single write point). */
	CurrentTickOffset = InOffset;
	bTickOffsetAssigned = bInAssigned;
	TickOffsetLastAssignedTime = InAssignedTime;
}

void UCadenceSubsystem::NoteServerFrameHeard(uint64 ServerFrame)
{
	NewestServerFrameHeard = (NewestServerFrameHeard == TNumericLimits<uint64>::Max()) ? ServerFrame : FMath::Max(NewestServerFrameHeard, ServerFrame);
}

bool FCadenceWorldTickDriver::WantsToDriveWorld(const UWorld* World) const
{
	return UCadenceSubsystem::GetActiveFor(World) != nullptr;
}

void FCadenceWorldTickDriver::BeginWorldFrame(UWorld* World)
{
	/** Not GetActiveFor: a disengaged world is the one that must get to re-evaluate. */
	if (UCadenceSubsystem* Cadence = World ? World->GetSubsystem<UCadenceSubsystem>() : nullptr)
	{
		Cadence->ApplyPendingEngagementChanges();
	}
}

FString FCadenceWorldTickDriver::GetDriverName() const
{
	return TEXT("Cadence");
}

TOptional<uint64> FCadenceWorldTickDriver::GetSimulationFrame(const UWorld* World) const
{
	if (const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(World))
	{
		/** The variable frame's shared identity is the physics frame; one less, because the predicts payload stamps the frame after this one. */
		if (Cadence->GetFrameModel() == ECadenceFrameModel::VariableFrame)
		{
			/** A game-thread replay leaves the physics clock at the head: a replayed frame, or the alignment step, names its own stamp. */
			if (Cadence->GetResimulatedFrameStamp() > 0)
			{
				return TOptional<uint64>(static_cast<uint64>(Cadence->GetResimulatedFrameStamp()) - 1);
			}
			/** Sub-step input, server: the payload is gathered next frame, so the instant recorded after the step is the state's own. */
			const int64 PredictedStateStamp = Cadence->GetLastServerPredictedStateStamp();
			if (CadenceIsSubStepInputEnabled() && World != nullptr && World->GetNetMode() != NM_Client && PredictedStateStamp > 0)
			{
				UE_CLOGF(GCadenceDebugLogGTResim != 0, LogCadence, Log, "[server] predicts payload stamp %lld (physics clock now %llu)",
					(long long)PredictedStateStamp, (unsigned long long)Cadence->GetPhysicsStateFrame());
				return TOptional<uint64>(static_cast<uint64>(PredictedStateStamp) - 1);
			}
			const uint64 StateFrame = Cadence->GetPhysicsStateFrame();
			return (StateFrame > 0) ? TOptional<uint64>(StateFrame - 1) : TOptional<uint64>();
		}

		/** Same value the replay assigns, so a caller reading it from a replayed tick sees the frame being replayed rather than the head frame. */
		return Cadence->GetCadenceFrameNumber();
	}

	return TOptional<uint64>();
}

bool FCadenceWorldTickDriver::IsResimulatingFrame(const UWorld* World) const
{
	/** What the engine's has_dynamics guard asks: a physics write made now would be resimulated, so it stands down. */
	return UCadenceSubsystem::IsResimulatingFrame(World);
}

void FCadenceWorldTickDriver::TickWorld(UWorld* World, ELevelTick TickType, float DeltaSeconds)
{
	if (ShouldStopForPredictsCircuitBreaker(World))
	{
		if (UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>())
		{
			Cadence->Disengage();
		}
	}

	/** Null if Cadence off/validation refused; decision per frame (not lifetime) keeps driver install free. */
	if (UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(World))
	{
		if (Cadence->GetFrameModel() == ECadenceFrameModel::VariableFrame)
		{
			Cadence->RunVariableFrame(World, DeltaSeconds);
		}
		else
		{
			Cadence->RunFixedTicks(World, DeltaSeconds);
		}

		/** After every game-thread frame of the engine frame (forward, alignment step and replay run inside the frame driver, under either model). */
		UE::Cadence::VD::EndEngineFrameRecords(*World);
		return;
	}

	World->Tick(TickType, DeltaSeconds);
}
