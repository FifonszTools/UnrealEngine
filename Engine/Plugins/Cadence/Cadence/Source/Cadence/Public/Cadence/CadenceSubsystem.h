// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Delegates/IDelegateInstance.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"
#include "UObject/WeakObjectPtr.h"
#include "Subsystems/WorldSubsystem.h"
#include "Cadence/CadenceSlowClientRelaxation.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceHistoryBudget.h"
#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadencePhysicsPacing.h"
#include "CadencePerfCounters.h"
#include "CadencePlayerInput.h"
#include "Chaos/Declares.h"
#include "Chaos/GeometryParticlesfwd.h"
#include "Chaos/ParticleHandleFwd.h"
#include "Chaos/PhysicsObject.h"
#include "Engine/EngineBaseTypes.h"
#include "WorldTickDriver.h"
#include "CadenceSubsystem.generated.h"

class UCadenceSubsystem;
class UWorld;
class UNetConnection;
class AController;
class APawn;
class APlayerController;
class AGameModeBase;
class ACadenceClientManager;
/** The predicts circuit breaker's state (VersePredictsContext.h), handed to the budget log by pointer. */
namespace verse { struct FClientCircuitBreakerState; }
class UCadenceStateCacheSubsystem;
class UCadenceInputSubsystem;
class UCadencePlayerInput;
class IPhysicsProxyBase;
struct FCadenceNetInputBatch;
struct FCadenceInputHeartbeat;
namespace Chaos { enum class EThreadingModeTemp : uint8; enum class EPhysicsSolverStepMode : uint8; }
namespace UE::Cadence::VD { struct FCadenceVDStats; }

/**
 * The predicted step of a replayed frame or an alignment step: fired once per step after the input re-fire,
 * with the world marked in-tick at PrePhysics.
 * Whoever owns predicted work runs it from here, in its own order.
 * A forward frame has no step of its own, the engine tick is it.
 */
DECLARE_MULTICAST_DELEGATE_OneParam(FCadencePredictedStep, float /*DeltaTime*/);

/** A world's Cadence driver engaged (true) or disengaged (false). */
DECLARE_MULTICAST_DELEGATE_OneParam(FCadenceEngagementChanged, bool);

/**
 * The server's veto: true keeps Cadence off World for the rest of its life, OutReason saying why. Asked of every world GetNetMode() does not report as
 * a client, first from the subsystem's Initialize during UWorld::InitWorld (before the world's actors are initialized), then on every later attempt
 * until it answers true. A client is never asked: it runs the server's config or none.
 */
DECLARE_DELEGATE_RetVal_TwoParams(bool, FCadenceEngagementVeto, const UWorld* /*World*/, FString& /*OutReason*/);

/** How Cadence advances a world's game thread: fixed sub-ticks paired 1:1 with physics steps, or one variable-dt frame per engine frame over the solver's own async fixed step. */
enum class ECadenceFrameModel : uint8
{
	FixedSubTick = 0,
	VariableFrame = 1,
};

/** Why the slice that reached the head was a ResimSpread's last: nothing was left to resimulate, its limit of engine frames or of time was reached, a tick of it had not gained on the head, or a slice that ended short could not have put the head back: the live frame's capture did not hold every tracked source, or a source refused the rewind's restore. */
enum class ECadenceResimSpreadFinish : uint8
{
	Planned,
	LimitReached,
	DeadlinePassed,
	NoGain,
	HeadNotRestorable,
	/** Another slice short of the head would have cost its frame more than running the rest in this one. */
	NotCheaper,
};

/** Why a slice of a ResimSpread stopped, None for a frame that ran none: at the head, with its budget spent, or with its forced frame count run. */
enum class ECadenceResimSliceStop : uint8
{
	None,
	ReachedHead,
	BudgetSpent,
	ForcedFrames,
};


/**
 * One world's Cadence counters since the world was created, for an analytics event sent once per session (UCadenceSubsystem::GetAnalyticsSnapshot).
 * Counters are plain increments on paths that already compute the value; nothing here is sampled or gated.
 * The compare, resim and tick-offset counters describe the client: a server compares nothing.
 */
struct FCadenceAnalyticsSnapshot
{
	bool bEverEngaged = false;
	/** A client that refused the server's config (protocol or frame model mismatch) runs the stock tick with cadence.Enable on. */
	bool bServerConfigRefused = false;
	/** The engaged ECadenceFrameModel (0 FixedSubTick, 1 VariableFrame) and the physics-config verdict (0 Unknown, 1 Disabled, 2 Invalid, 3 Valid). */
	uint8 FrameModel = 0;
	uint8 ValidityVerdict = 0;

	/** Server: the most per-connection managers alive at once. */
	int32 PeakClientManagers = 0;

	/** The engaged fixed step in seconds (0 before an engagement); frames whose sub-tick backlog hit cadence.MaxSubsteps, and the simulated seconds they discarded. */
	double FixedDeltaTime = 0.0;
	uint64 NumClampedFrames = 0;
	double DiscardedSeconds = 0.0;
	/** The most bodies declared for full physics resim at once. */
	int32 PeakFullResimObjects = 0;

	/** Transform compares against received server state, and how many were past the mispredict thresholds; with cadence.VariableFrame.ResimAlways every compare resims, so NumAboveThreshold is the misprediction signal, not NumGameThreadResims. */
	uint64 NumCompares = 0;
	uint64 NumAboveThreshold = 0;
	/** Position error over the compares whose source declares position meaningful (mean = Sum / NumPositionCompares). */
	uint64 NumPositionCompares = 0;
	double MaxPosErrCm = 0.0;
	double SumPosErrCm = 0.0;

	/** Opaque-state compares (Verse <predicts> vars and other source-owned state) and their mismatches. */
	uint64 NumOpaqueCompares = 0;
	uint64 NumOpaqueMismatches = 0;

	/** Resims by driver: a physics resim replays game-thread frames between its physics steps, a game-thread resim replays them alone. */
	uint64 NumPhysicsResims = 0;
	uint64 NumGameThreadResims = 0;
	uint64 NumHeadGameThreadResims = 0;
	uint64 NumSkippedGameThreadResims = 0;
	uint64 NumAbortedGameThreadResims = 0;
	/** Corrections dropped because their frame left the state rings, one per target. */
	uint64 NumAgedOutCorrections = 0;
	uint64 NumResimulatedFrames = 0;
	/** Frames rewound by a resim of either kind: the deepest, and the sum over NumPhysicsResims + NumGameThreadResims for the mean. */
	int32 MaxResimSpanFrames = 0;
	uint64 SumResimSpanFrames = 0;

	/** Changes of an assigned client tick offset published by ACadenceClientManager, and the largest change in frames. */
	uint64 NumTickOffsetChanges = 0;
	int32 MaxTickOffsetChangeFrames = 0;

	/** Render smoothing corrections too large to fade: a visible snap. */
	uint64 NumVisualSnaps = 0;

	/** Folds another world's snapshot into this one: flags OR, peaks and maxima max, counters sum, frame model and verdict from Other (the later world). */
	CADENCE_API void Accumulate(const FCadenceAnalyticsSnapshot& Other);
};

namespace UE::Cadence
{
	/** Cadence-owned per-world tick offset (LocalFrame + Offset == ServerFrame); 0 on the server, unset on a client until the handshake completes, which callers must not treat as 0; game thread only. */
	CADENCE_API TOptional<int32> GetTickOffset(const UWorld* World);
}

/** Per-world state subsystem for Cadence fixed-tick system; not ticked itself: FCadenceWorldTickDriver, installed on its world, runs the world through it. Owns accumulator, N fixed-dt ticks, per-world frame number, physics config validation, dilation, client managers, resim drivers. */
UCLASS(MinimalAPI)
class UCadenceSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	/** Active Cadence subsystem for World, or nullptr if disabled (cadence.Enable==0), World is null, or no subsystem; engine tick driver uses this to decide fixed-tick vs stock tick. Game thread only. */
	static CADENCE_API UCadenceSubsystem* GetActiveFor(const UWorld* World);

	/** Run N fixed-dt World->Tick calls to consume OuterDt of wall-clock time (N from accumulator); called once per outer frame in place of stock World->Tick. Game thread only. */
	CADENCE_API void RunFixedTicks(UWorld* World, float OuterDt);

	/** Variable frame: one stock World->Tick per engine frame with the predicted step after it; capture and resim are keyed by a per-frame counter whose slots carry the physics frame. Game thread only. */
	CADENCE_API void RunVariableFrame(UWorld* World, float OuterDt);

	/** Top of this world's frame (the tick driver's BeginWorldFrame, driven or not), never mid-sub-tick or mid-resim: re-evaluate engagement when a CVar hook or the server config asked for it, and time out a client still waiting for the server's config. Game thread only. */
	CADENCE_API void ApplyPendingEngagementChanges();

	/** The frame model this world engaged with (cadence.FrameModel latched at engage, so a change re-engages instead of switching mid-frame). */
	ECadenceFrameModel GetFrameModel() const
	{
		return EngagedFrameModel;
	}

	/** True when Cadence runs World with the variable frame model. */
	static CADENCE_API bool IsVariableFrame(const UWorld* World);

	/** Variable frame: the physics-frame identity of this world's current state, the steps dispatched so far rounded by the accumulator carry, plus the network physics tick offset on a client; 0 with no solver. */
	CADENCE_API uint64 GetPhysicsStateFrame() const;

	/** The frame a replicated state of Replicated written now is stamped with: the frame the next one starts from under fixed sub-ticks, the physics frame the state is at under the variable frame, inside the forward tick the one it ends on. */
	CADENCE_API int32 GetReplicatedStateFrame(const UObject* Replicated) const;

	/** Variable frame, inside the forward tick: the time the physics scene advances by this frame, the world delta under the world's and the scene's dilation as the scene holds it now; 0 outside the tick or with cadence.VariableFrame.StepWithPhysicsClock off. */
	CADENCE_API float GetForwardFrameDeltaSeconds() const;

	/** Whether GetForwardFrameDeltaSeconds speaks for this frame: inside the forward tick with the physics clock, where its 0 means the dispatch cap let no step run; false outside the tick or with cadence.VariableFrame.StepWithPhysicsClock 0, where a caller falls back to the world delta. */
	CADENCE_API bool HasForwardFrameDelta() const;


	/** As IsVariableFrameResimAlways(), except while World's client runs the slow-client relaxation (cadence.Perf.*), which compares against the thresholds instead. */
	static CADENCE_API bool IsVariableFrameResimAlways(const UWorld* World);

	/** Variable frame: whether every authoritative state a client receives resimulates, not only one past the compare thresholds (cadence.VariableFrame.ResimAlways). */
	static CADENCE_API bool IsVariableFrameResimAlways();

	/** The async physics step in seconds, 0 without a fixed-step solver. */
	static CADENCE_API double GetPhysicsStepSeconds(const UWorld* World);

	/** A variable-frame stamp is the physics step over GetStampFractionBits() bits of fraction: one precision per process, latched as the first world engages and held while any runs, so a server and its clients must run the same cadence.VariableFrame.StampFractionBits. */
	static CADENCE_API int32 GetStampFractionBits();
	static CADENCE_API int64 EncodeStamp(int64 Step, double Fraction);
	static CADENCE_API void DecodeStamp(int64 Encoded, int64& OutStep, double& OutFraction);

	/** Sub-step input (cadence.VariableFrame.SubStepInput) as this process runs it: the cvar, or the server's value while a client world of the process follows a server's config. */
	static CADENCE_API bool IsSubStepInputEnabled();

	/** True while the alignment step runs, the step that brings restored server state to its slot's instant; only the objects in GetAlignmentStepObjects may step. */
	bool IsAlignmentStepActive() const
	{
		return bAlignmentStepActive;
	}
	const TSet<UObject*>& GetAlignmentStepObjects() const
	{
		return AlignmentStepObjects;
	}

	/** Per-world simulation frame, 1:1 with the physics step: the frame being simulated inside a sub-tick or replayed inside a resim, else the last simulated frame (flat across render-only frames); use this, never GFrameCounter. */
	uint64 GetCadenceFrameNumber() const
	{
		return CadenceFrameNumber;
	}

	/** Cadence sim frame for World (or 0 if no subsystem); uses raw subsystem not GetActiveFor so frame is available even when Cadence not running. */
	static CADENCE_API uint64 GetCadenceFrameNumber(const UWorld* World);

	/** The frame a local input executed now is recorded under, which a resimulation of that frame replays: the Cadence frame while Cadence runs, else the world tick driver's simulation frame. */
	static CADENCE_API uint64 GetLocalInputFrameKey(const UWorld* World);

	/** Server sim frame for World (local+offset on client, local on server for comparison across machines); the offset is per world. */
	static CADENCE_API uint64 GetCadenceServerFrameNumber(const UWorld* World);

	/** Synchronized server simulation time in seconds for World when Cadence's cross-machine frame clock is aligned; unset before a client's offset is assigned or when Cadence is not running. */
	static CADENCE_API TOptional<double> GetServerSimulationTimeSeconds(const UWorld* World);

	/** Converts a Predicts payload ServerFrame stamp into server simulation seconds on the same scale as GetServerSimulationTimeSeconds, without needing the client's tick offset. */
	static CADENCE_API TOptional<double> DecodeServerFrameTimeSeconds(const UWorld* World, uint64 ServerFrame);

	/** Bounds SetCurrentDilation holds the acked dilation within. */
	static constexpr float MinDilation = 0.05f;
	static constexpr float MaxDilation = 20.0f;

	/** Time-dilation multiplier (single source): scales accumulator wall-clock budget to modulate sub-tick COUNT, never per-step dt. */
	CADENCE_API void SetCurrentDilation(float InDilation);
	float GetCurrentDilation() const
	{
		return CurrentDilation;
	}

	/** Per-frame and cumulative driver measurements (reset at top of RunFixedTicks); published to CSV, on-screen, DumpState. */
	struct FCadenceDriverStats
	{
		/** Reset every outer frame. */
		int32 SubTicks = 0;
		double UnspentTime = 0.0;
		float Dilation = 1.0f;
		bool bClamped = false;
		/** Simulated seconds the MaxSubsteps clamp threw away this frame. The number that makes a clamp actionable. */
		double DiscardedSeconds = 0.0;
		int32 PhysicsResims = 0;
		int32 GameThreadResims = 0;
		/** Game-thread resims the aligned judge skipped this frame; not in GameThreadResims. */
		int32 SkippedGameThreadResims = 0;
		int32 GTResimFrames = 0;

		/** Kept across frames, like the totals below: frames replayed by the most recent resim of either kind; 0 until one runs. */
		int32 LastResimSpanFrames = 0;
		/** The deepest resim of either kind, and the sum over both totals. */
		int32 MaxResimSpanFrames = 0;
		uint64 SumResimSpanFrames = 0;
		uint64 TotalPhysicsResims = 0;
		uint64 TotalGameThreadResims = 0;
		uint64 TotalGTResimFrames = 0;
		uint64 TotalClampedFrames = 0;
		double TotalDiscardedSeconds = 0.0;

		/**
		 * Game-thread resims whose earliest divergence was the live slot (head + 1): restored with nothing to replay, and not counted in
		 * TotalGameThreadResims. It moves under both frame models; only under the variable frame does such a restore also run an alignment step.
		 */
		uint64 TotalHeadGameThreadResims = 0;

		/** Game-thread resims that replayed nothing: the aligned server state matched the prediction (skipped; a head restore that skips is in both this and TotalHeadGameThreadResims), or the rewind restored no object (aborted). Neither is in TotalGameThreadResims. */
		uint64 TotalSkippedGameThreadResims = 0;
		uint64 TotalAbortedGameThreadResims = 0;
		/** Variable frame: forward frames whose predicted frame-end stamp lay past the clock the tick reached, and the largest such overshoot in steps. */
		uint64 TotalStampOvershootFrames = 0;
		int32 MaxStampOvershootSteps = 0;
		/** Variable frame: forward frames whose predicted frame-end stamp stopped short of the clock the tick reached, a cap sampled before the tick that a completed task let the solver exceed: a stamp one step early. */
		uint64 TotalStampUndershootFrames = 0;
		/** Variable frame: frames whose stamps were a step off only because the scene's network time scale changed inside the tick (a dilation acknowledged there), the known slip. */
		uint64 TotalStampDilationSlipFrames = 0;
		/** Variable frame: physics steps the frames asked for beyond what the solver's per-frame cap dispatched, summed. */
		uint64 TotalDroppedStepsSeen = 0;
		/** Variable frame: moves of the network physics tick offset seen, and the largest in steps. */
		uint64 TotalOffsetMoves = 0;
		int32 MaxOffsetMoveSteps = 0;
		/** Game-thread resims deferred by cadence.Resim.GuardFromPerformanceCollapse, and by cadence.Resim.ForceSkip. */
		uint64 TotalResimRejectedByGuard = 0;
		uint64 TotalResimRejectedByCooldown = 0;
		/** Resims that ran under an active guard or budget wait because deferring them would have aged their target out of the history. */
		uint64 TotalResimServedBeforeAgeOut = 0;
		/** Recorded frames a game-thread resim folded into another frame's step (cadence.Resim.Coalescing), and the largest group of the last resim. */
		uint64 TotalCoalescedFrames = 0;
		int32 LastCoalesceMultiplier = 1;
		/** The last resim's largest group in recorded seconds, and the frames of each of its steps in order (a plain frame is 1; at most 64 kept). */
		double LastCoalesceStepSeconds = 0.0;
		TArray<int32, TInlineAllocator<16>> LastResimGroupFrames;
		/** What ended each of those steps, one letter per step: H the head or a plain frame, F the forced size, B the budget, T the time cap, N the frame cap, L a landed state, O a timeout correction, E an input edge, C the capture a slice can end at. */
		TArray<TCHAR, TInlineAllocator<16>> LastResimGroupCuts;
		/** Steps a force mode sized (cadence.Resim.Coalescing.ForceGroupFrames), groups the time cap cut short, and local input edges a group folded over and fired with its step (stage 2). */
		uint64 TotalGroupsForced = 0;
		uint64 TotalGroupsCutAtTimeCap = 0;
		/** Groups the frame cap cut short (cadence.Resim.Coalescing.MaxGroupFrames). */
		uint64 TotalGroupsCutAtFrameCap = 0;
		uint64 TotalLocalEdgesFoldedOver = 0;
		/** Resims whose groups folded over the local player's edges (stage 2); the last resim's stage (cadence.Resim.Coalescing.Stage), and why: 0 nothing asked for more than stage 1, 1 the setting, 4 the steps the edges ask for do not fit the allowance (2 and 3 are no longer given). */
		uint64 TotalResimsFoldingEdges = 0;
		/** Captures a coalesced step passed over that were given interpolated predictions, as the state cache counted them at the last such step. */
		uint64 TotalCapturesInterpolated = 0;
		int32 LastResimStage = 1;
		int32 LastStageReason = 0;
		/** The frame budget (cadence.Perf.FrameBudgetMs) and what the last resim was given of it; 0 without one. */
		double FrameBudgetSeconds = 0.0;
		double LastResimBudgetSeconds = 0.0;
		/** The last resim's last step in seconds, the cost the next resim is sized from. */
		double LastResimStepSeconds = 0.0;
		/** Frames folded because of the frame budget, resims that waited a frame because they could not fit it, and resims that overran it. */
		uint64 TotalCoalescedByBudgetFrames = 0;
		uint64 TotalResimDeferredForBudget = 0;
		uint64 TotalResimBudgetOverruns = 0;
		/** Running average over the resims' steps (cadence.Resim.Coalescing.CostAverageWeight) of a step's wall time: what the sizer and the deferral price a step at, so the first step of a resim can be a group. */
		double AvgResimWallStepSeconds = 0.0;
		/** Coalesced groups a landed state or an input edge cut short: what a populated world leaves coalescing to fold. */
		uint64 TotalGroupsCutAtBoundary = 0;
		uint64 TotalGroupsCutAtInputEdge = 0;
		/** The largest lag behind the newest capture, in frames, of the server states that landed lately, as the last resim read it. */
		uint64 LastLandingLagFrames = 0;
		/** This frame's world tick, the resim's wall time (0 without one), and what the last deferral did to its targets: the frames they advanced in all and the targets held where nothing newer had landed. */
		double LastWorldTickSeconds = 0.0;
		double LastResimWallSeconds = 0.0;
		uint64 LastDeferAdvancedFrames = 0;
		int32 LastDeferHeldTargets = 0;
		uint64 TotalDeferHeldTargets = 0;
		/** Frames spent in the slow-client relaxation (cadence.Perf.*), whether it is engaged now, and the game thread's own time for the last frame without the resim it ran, what the relaxation judges a slow frame by. */
		uint64 TotalSlowModeFrames = 0;
		bool bSlowMode = false;
		/** FromClientState alignment, the variable frame model's: resims that ran in parts, the parts their steps ran beyond one each, and resims with no capture before the server's state to start from, which ran the alignment step instead. */
		uint64 TotalFromClientStateResims = 0;
		uint64 TotalFromClientStateParts = 0;
		uint64 TotalFromClientStateResimsWithoutCaptureBefore = 0;
		/** FromClientState alignment: drives whose state was received in the live slot, which no frame follows: judged, and resimulated from the capture before it. */
		uint64 TotalFromClientStateLiveSlotDrives = 0;
		double LastForwardFrameSeconds = 0.0;

		/** ResimSpread (cadence.Resim.ResimSpread.*): resims that ran in more than one slice, the slices run, ResimSpreads dropped before the head, and those whose last slice ran because the limit was reached (its frames or its time) or because a tick of it had not gained on the head. */
		uint64 TotalResimSpreads = 0;
		uint64 TotalResimSlices = 0;
		uint64 TotalResimSpreadAborted = 0;
		uint64 TotalResimSpreadLimitFinishes = 0;
		uint64 TotalResimSpreadNoGainFinishes = 0;
		/** cadence.Resim.ResimSpread.OnlyWhenCheaper: resims of three frames or more run in one frame because a slice would have cost its frame more, and ResimSpreads whose last slice ran for the same reason. */
		uint64 TotalResimSpreadsNotCheaper = 0;
		uint64 TotalResimSpreadNotCheaperFinishes = 0;
		/** ResimSpreads that used an engine frame more than their limit allowed: none, by the rules a ResimSpread runs under. */
		uint64 TotalResimSpreadsPastLimit = 0;
		/** Server states that arrived while a ResimSpread was in flight: at or past its resume slot and joined to it, or before it and left on the queue, to be served from their objects' newest states once it is done. */
		uint64 TotalTargetsAbsorbed = 0;
		uint64 TotalTargetsHeld = 0;
		/** The slices of the last completed ResimSpread (1 for a resim that ran in one frame), the slice this frame ran in wall seconds (0 without one) and the costliest so far, and the running average of what a slice costs beyond its steps. */
		int32 LastResimSlices = 0;
		double LastSliceWallSeconds = 0.0;
		double MaxSliceWallSeconds = 0.0;
		double AvgSliceOverheadSeconds = 0.0;
		/** That overhead in its two parts, as running averages: the rewind and alignment every resim pays, and the head restore only a slice that ends short of the head pays. */
		double AvgRewindSeconds = 0.0;
		double AvgHeadRestoreSeconds = 0.0;
		/** The frame's own time without its resim, as a running average: what a slice's allowance is a fraction of; that allowance at the last drive; and the share of the last second's frame time that resims took. */
		double BaseFrameSeconds = 0.0;
		double LastSliceAllowanceSeconds = 0.0;
		float ResimShare = 0.0f;
		/** Whether a ResimSpread is in flight, the slot its next slice resumes from, the engine frames it has used and the most it may use, and a number that goes up with every ResimSpread started. */
		bool bResimSpreadInFlight = false;
		uint64 ResimSpreadResumeFrame = 0;
		int32 ResimSpreadFramesUsed = 0;
		int32 ResimSpreadSlicesAllowed = 0;
		uint64 ResimSpreadSerial = 0;
		/** The last ResimSpread that reached the head: the engine frames it used, the most it was allowed, and why its last slice was the last. */
		int32 LastResimSpreadFrames = 0;
		int32 LastResimSpreadSlicesAllowed = 0;
		ECadenceResimSpreadFinish LastResimSpreadFinish = ECadenceResimSpreadFinish::Planned;
		/** This frame's slice: why it stopped (None without one), and whether it ran as its ResimSpread's last. */
		ECadenceResimSliceStop LastSliceStop = ECadenceResimSliceStop::None;
		bool bLastSliceWasLast = false;

		/** Rolling one-second window for resims/second RATE (average hides burst behavior); uses FPlatformTime not FApp (which resim rewrites every sub-tick). */
		double RateWindowStartTime = 0.0;
		uint64 RateWindowResims = 0;
		float ResimsPerSecond = 0.0f;
		/** The same window for the game-thread resims the aligned judge skipped, which ResimsPerSecond leaves out. */
		uint64 RateWindowSkippedResims = 0;
		float SkippedResimsPerSecond = 0.0f;
		/** The same window's resim wall seconds, what ResimShare is taken from. */
		double RateWindowResimSeconds = 0.0;
	};

	const FCadenceDriverStats& GetDriverStats() const
	{
		return DriverStats;
	}

	/** This world's counters for a once-per-session analytics event, merged from the driver and the state cache; allocates nothing. Game thread. */
	CADENCE_API FCadenceAnalyticsSnapshot GetAnalyticsSnapshot() const;

	/** Cycles and calls per phase of this world's Cadence frames (UE::Cadence::EPerfPhase); the frame's part restarts at the top of RunFixedTicks and RunVariableFrame. */
	const UE::Cadence::FCadencePerfCounters& GetPerfCounters() const
	{
		return PerfCounters;
	}
	UE::Cadence::FCadencePerfCounters& GetPerfCountersMutable()
	{
		return PerfCounters;
	}

	/** The ring capacities this world's histories run with, latched by the last engage (cadence.History.*); the defaults before one. */
	const UE::Cadence::FCadenceHistoryBudget& GetHistoryBudget() const
	{
		return HistoryBudget;
	}

	/** Bytes Cadence owns in this world by structure: the driver's, the state cache's, the input's, the local recorders' and what OnMemoryFootprint adds. */
	CADENCE_API void GetMemoryFootprint(UE::Cadence::FCadenceMemoryFootprint& OutFootprint) const;

	DECLARE_MULTICAST_DELEGATE_OneParam(FCadenceMemoryFootprintRequested, UE::Cadence::FCadenceMemoryFootprint&);
	/** Other modules add what they own for this world to GetMemoryFootprint here. */
	FCadenceMemoryFootprintRequested OnMemoryFootprint;

	/** Log engagement, frame numbers, tick offset, accumulator state, resim rate, clamp toll, FullResim declaration count, SpawnedManagers registry. */
	CADENCE_API void DumpState() const;

#if WITH_DEV_AUTOMATION_TESTS
	/** What this world's Chaos Visual Debugger game-thread track traced since Cadence last engaged here (UE::Cadence::VD). */
	CADENCE_API const UE::Cadence::VD::FCadenceVDStats& GetVisualDebuggerStatsForTest() const;
#endif

	/** Called by ACadenceClientManager::BeginPlay / EndPlay to (de)register with this subsystem. */
	CADENCE_API void NotifyClientManagerBeginPlay(ACadenceClientManager* Manager);
	CADENCE_API void NotifyClientManagerEndPlay(ACadenceClientManager* Manager);

	/** Server: per-connection ACadenceClientManager for Connection (splitscreen child resolves to parent), or null; pass null for listen-server local player. */
	CADENCE_API ACadenceClientManager* FindManagerForConnection(const UNetConnection* Connection) const;

	/** The manager of the connection PlayerId's player state leads to, a split-screen child resolving to its parent's; null without one. */
	CADENCE_API ACadenceClientManager* FindManagerForPlayer(int32 PlayerId) const;

	/** Client: the per-connection manager replicated to this client (the local player's manager), or null. */
	CADENCE_API ACadenceClientManager* GetLocalClientManager() const;

	/** Server: send this world's Cadence config (protocol version, fixed step, effective frame) to Manager's client. */
	CADENCE_API void SendServerConfig(ACadenceClientManager* Manager);

	/** Client: the server's Cadence config arrived; engagement is re-evaluated at the top of the next outer frame, a rate change waits for EffectiveServerFrame, and the world runs the server's stamp precision and sub-step input switch. */
	CADENCE_API void ReceiveServerConfig(int32 InProtocolVersion, double InFixedDeltaTime, double InHistoryDepthSeconds, int32 EffectiveServerFrame, int32 InStampFractionBits, bool bInSubStepInput);

	/** Is Cadence driver currently running? THE hot-path query (one cached bool, no CVar writes); engagement is TryEngage/Disengage, not this query. World parameter required. */
	static CADENCE_API bool IsRunning(const UWorld* World);

	/** Whether World's server runs Cadence. On a server, that the driver is running there. On a client, that the server has announced a config, whether or not this client can run it. */
	static CADENCE_API bool IsServerRunning(const UWorld* World);

	/** Validate the physics config and engage if sound: solver step mode under the fixed sub-tick model, player sweep, movement handler; refuses and runs stock on an invalid config or before the server's config arrives; idempotent. */
	CADENCE_API bool TryEngage();

	/** Stop running: release solver ownership and step mode, the movement handler, the input claims and frame mapping, and destroy the managers; idempotent. */
	CADENCE_API void Disengage();

	/** Fired on every engage / disengage transition; a client engages only once the server's config arrives, usually after level objects registered, so anything that sets itself up for Cadence at registration must also listen here. */
	FCadenceEngagementChanged& OnEngagementChanged()
	{
		return EngagementChanged;
	}

	/** Fired when the history budget is latched again while running, as a fixed step change does; the rings sized from it start over at their next write. */
	FSimpleMulticastDelegate& OnHistoryBudgetChanged()
	{
		return HistoryBudgetChanged;
	}

	/**
	 * The game's veto (FCadenceEngagementVeto), asked by TryEngage ahead of cadence.Enable so a binding hears every server world; once it vetoes a
	 * world, that world stays off until it goes away and is not asked again. Client worlds are never asked. Game thread only.
	 */
	static CADENCE_API FCadenceEngagementVeto& OnQueryEngagementVeto();

	/** Re-evaluates World's engagement at the top of the next engine frame, so a changed veto answer is heard; no-op for a null world or one without the subsystem. */
	static CADENCE_API void RequestEngagementReevaluation(const UWorld* World);

	/** Did the veto keep Cadence off this world? */
	CADENCE_API bool IsEngagementVetoed() const;

	/** The reason the veto gave; empty while not vetoed. */
	CADENCE_API const FString& GetEngagementVetoReason() const;

	/** The forward frame's tick and the input that closes it are done, so state read for clients here is what the frame ended on; a replayed frame fires OnPredictedStep instead. */
	FSimpleMulticastDelegate& OnForwardFrameComplete()
	{
		return ForwardFrameComplete;
	}

	/** The driver's frame is over: the world ticked, overdue predictions were corrected and any game-thread resim has run, so tracked state is what the next frame starts from. */
	FSimpleMulticastDelegate& OnFrameSettled()
	{
		return FrameSettled;
	}

	/** cadence.ClientPrediction: whether the state cache takes received states from the stock path and the game thread resimulates to correct them. */
	static CADENCE_API bool IsClientPredictionEnabled();

	/** Would game-thread half accept a joint resim replaying from FirstResimFrame? (Physics cannot un-rewind, so physics pre-check must use same logic.) */
	bool CanResimGameThread(UWorld* World, uint64 FirstResimFrame) const;

	/** The subscribers of the predicted step FCadencePredictedStep describes. */
	FCadencePredictedStep& OnPredictedStep()
	{
		return PredictedStep;
	}

	/**
	 * Brackets forward predicted work that may apply forces from input: every body it gives a force is recorded
	 * as input-driven at the current frame, as the input dispatch's own are, so a correction detaches the forward write
	 * and re-marshals the replayed one.
	 * Nothing on a server, during a resim or without an engaged Cadence.
	 */
	struct FInputDispatchCaptureScope
	{
		CADENCE_API explicit FInputDispatchCaptureScope(const UWorld* World);
		CADENCE_API ~FInputDispatchCaptureScope();

	private:
		UCadenceSubsystem* Cadence = nullptr;
	};

	/** True while resimulating a frame (replaces ELevelTick visibility to specific ticks); pair with GetCadenceFrameNumber for the current resim frame. */
	static CADENCE_API bool IsResimulatingFrame(const UWorld* World);

	/** Order TickFunction after every local PlayerController's tick, where Enhanced Input dispatches, while Cadence runs; refreshed once per outer frame so local players joining or leaving are followed. */
	CADENCE_API void OrderAfterLocalInput(FTickFunction& TickFunction);

	/** Stop ordering TickFunction after local input and remove the prerequisites it was given; must be called before the tick function is destroyed. Safe for one never ordered. */
	CADENCE_API void RemoveInputOrdering(FTickFunction& TickFunction);

private:
	/** A tick ordered after local input, and the controllers it currently waits for. */
	struct FCadenceInputOrderedTick
	{
		FTickFunction* TickFunction = nullptr;
		TArray<TWeakObjectPtr<APlayerController>> Controllers;
	};

	/** Point every ordered tick's prerequisites at exactly this world's local controllers, or at none while Cadence is not running. */
	void RefreshInputTickOrdering();

	/** Add and remove Ordered's prerequisites so it waits for exactly LocalControllers. */
	static void SyncInputOrdering(FCadenceInputOrderedTick& Ordered, TConstArrayView<APlayerController*> LocalControllers);

	TArray<FCadenceInputOrderedTick> InputOrderedTicks;

	/** Install the world's replicated-movement handler (frame stamping and receive routing for tracked objects). */
	void InstallMovementHandler(UWorld* World);

	/** Clear the world's replicated-movement handler. */
	void ReleaseMovementHandler(UWorld* World);

	/** Declare to this world's solver that Cadence owns its stepping: cadence.FixedDeltaTime becomes the solver's fixed step, run inline, one sub-tick's delta at a time. */
	void ApplySolverStepMode(UWorld* World);

	/** Hand this world's solver its stepping back (no-op if never declared). */
	void RestoreSolverStepMode(UWorld* World);

	/** Settle who owns the fixed step this frame and return it: Cadence pushes cadence.FixedDeltaTime, but follows the solver if anything else moved it. */
	double ReconcileSolverFixedDeltaTime(Chaos::FPhysicsSolver* Solver);

	struct FCadenceActiveResim;
	struct FCadenceFromClientStateCompare;

	/**
	 * Run the predicted step of a replayed frame or an alignment step outside the tick manager:
	 * re-fire Resim's input, none from an alignment step, then broadcast OnPredictedStep.
	 */
	void ExecutePredictedStep(UWorld* World, float DeltaTime, const FCadenceActiveResim* Resim);

	/** Variable frame: integrate those of MovedObjects restored to server state at RewindFrame from the server's instant to the slot's own, so the recorded frames continue from aligned time. */
	void RunAlignmentStep(UWorld* World, UCadenceStateCacheSubsystem& StateCache, uint64 RewindFrame, TConstArrayView<UObject*> MovedObjects);

	/** Variable frame: execute again the local recorders' delegates of FirstFrame..LastFrame that fed the controller, its player state or a resimulated object; a group of frames (FrameWeights their dts) fires each binding once, as the server resolves a frame over its span. */
	void RefireRecordedInput(UWorld* World, uint64 FirstFrame, uint64 LastFrame, const TSet<const UObject*>& ResimObjects, TConstArrayView<double> FrameWeights) const;

	/** The solver clock on the game thread: steps dispatched so far, the carry past the last one and the fixed step; false with no solver or no fixed step. */
	bool ReadPhysicsClock(const UWorld* World, int32& OutDispatchedSteps, double& OutCarrySeconds, double& OutStepSeconds) const;

	/** Variable frame, server: the stamp the clock reaches once the tick advances the scene by FrameDelta from the clock read at the frame start; under a dispatch cap (StepCap, the steps the solver runs this frame) the steps past it never run and the end is where the capped delta ends, never before the start; INDEX_NONE is no cap. */
	int64 PredictForwardFrameEndStamp(int32 DispatchedSteps, double CarrySeconds, double StepSeconds, double FrameDelta, int32 StepCap = INDEX_NONE) const;

	/** Variable frame, server: the clock read at the start of the running forward tick, from which GetReplicatedStateFrame names the frame's end; no steps outside the tick. */
	int32 ForwardFrameStartSteps = 0;
	double ForwardFrameStartCarry = 0.0;
	double ForwardFrameStepSeconds = 0.0;
	/** The dispatch cap the frame's prediction applied, INDEX_NONE where every step runs. */
	int32 ForwardFrameStepCap = INDEX_NONE;

	/** The world delta of the running forward tick, which the forward step's delta derives from; 0 outside the tick. */
	float ForwardFrameOuterDt = 0.0f;

	uint64 ReadPhysicsStateFrame(double& OutStepSeconds, bool bRequireAssignedOffset) const;
	static TOptional<double> DecodeVariableFrameStampSeconds(uint64 Stamp, double StepSeconds, int32 FractionBits);

	/** The stock network physics tick offset: 0 on a server, the local controller's once stock netphys assigned it, unset before. */
	static TOptional<int32> GetNetworkPhysicsOffset(const UWorld* World);

	/** The frame the input recorders key their records by: the slot counter while Cadence runs, else the world's simulation frame. */
	static uint64 ResolveRecorderFrameKey(const UWorld* World);

	/** Variable frame: announced in place of a fixed step, so a client on the other model refuses instead of running a step the server does not. */
	static constexpr double VariableFrameAnnouncedStep = -1.0;

	/** Cadence input under the variable frame: the physics step this frame's input is stamped with (INDEX_NONE while unknown), the step other players' input last fired on, and the step the server last applied input for. */
	int64 CurrentFrameServerStamp = INDEX_NONE;
	int64 LastSimProxyInputStamp = INDEX_NONE;
	int64 LastServerInputStep = INDEX_NONE;

	/** Variable frame, client: a local frame to the physics step its input is stamped with, from the slot's meta or this frame's clock, and back; false under the fixed model, which keys by tick offset. */
	bool MapLocalFrameToServerInputFrame(uint64 LocalFrame, uint64& OutServerFrame) const;
	bool MapServerInputFrameToLocal(uint64 ServerFrame, uint64& OutLocalFrame) const;

	/** Sub-step input, client: the fraction of its physics step at which a local frame started, from the slot's meta or the clock. */
	bool MapLocalFrameToStepFraction(uint64 LocalFrame, float& OutFraction) const;
	double CurrentFrameCarrySeconds = 0.0;
	double CurrentFrameStepSeconds = 0.0;

	/** Sub-step input, server: the stamp the last predicted step left the state at; the next frame's <predicts> payload carries it. */
	int64 LastServerPredictedStateStamp = INDEX_NONE;

public:
	int64 GetLastServerPredictedStateStamp() const { return LastServerPredictedStateStamp; }
	int64 GetResimulatedFrameStamp() const { return ResimulatedFrameStamp; }
	/** FromClientState alignment: the server instant, in steps, at which the running part of a resimulated step ends; negative outside a part that ends before its step does. */
	double GetResimulatedPartEndInstant() const { return ResimulatedPartEndInstant; }

private:

	ECadenceFrameModel EngagedFrameModel = ECadenceFrameModel::FixedSubTick;
	bool bAlignmentStepActive = false;
	TSet<UObject*> AlignmentStepObjects;

	/** Whether this world's driver is engaged: what IsRunning reports, owned by TryEngage and Disengage. Per-world, because single-process PIE engages and disengages each world separately. */
	bool bRunning = false;

	/** This world's last config verdict: re-evaluated live, logged only when it changes. */
	enum class ECadenceValidity : uint8 { Unknown, Disabled, Invalid, Valid };
	ECadenceValidity ValidityVerdict = ECadenceValidity::Unknown;

	/** Engagement history for the analytics snapshot. */
	bool bEverEngaged = false;
	bool bServerConfigRefused = false;
	int32 PeakClientManagers = 0;
	int32 PeakDeclaredFullResimObjects = 0;
	uint64 NumTickOffsetChanges = 0;
	int32 MaxTickOffsetChangeFrames = 0;

	/**
	 * Server: this world's "Cadence.ServerStats" data holder, owned by the game NetDriver's net analytics aggregator. Registered once per world, at the first login or sweep with players present, so only the NetDriver players connected to reports;
	 * a later world of the same NetDriver finds the same holder, into which this world folded its snapshot at cleanup. The weak pointer's mode is the aggregator's.
	 */
	TWeakPtr<struct FCadenceServerAnalyticsData, ESPMode::ThreadSafe> ServerNetAnalyticsData;
	bool bServerNetAnalyticsRegistered = false;
	void TryRegisterServerNetAnalytics();
	void FoldServerNetAnalytics();

	/** When this world last warned that the sub-tick clamp discarded time (throttled to once a second). */
	double LastClampLogTime = 0.0;

	/** The threading mode this world's solver had before the declaration, and the declaration's only latch; per-world because single-process PIE runs a solver per world. */
	TOptional<Chaos::EThreadingModeTemp> SavedThreadingMode;

	/** The solver's own step mode and fixed step before Cadence took it over, put back on disengage. */
	Chaos::EPhysicsSolverStepMode SavedStepMode{};
	double SavedFixedDeltaTime = -1.0;

	/** The fixed step currently in force, and the cadence.FixedDeltaTime that produced it; the pair is what tells a CVar change apart from someone else moving the solver. */
	double AppliedFixedDeltaTime = 0.0;
	double RequestedFixedDeltaTime = 0.0;

	/** Non-physics movement-replication handler owned here; UWorld holds raw pointer and never destroys it. */
	TUniquePtr<class FCadenceReplicatedMovementHandler> ReplicatedMovementHandler;

	/** Tick driver for WHOLE life of gameplay world (not just while engaged): cadence.Enable is runtime toggle, installed driver falls through to stock when not driving. */
	TUniquePtr<class FCadenceWorldTickDriver> WorldTickDriver;

	/** Hand solver back to stock resim path and retract FullResim declaration (its own increment); cadence.Enable false->true at runtime requires release to avoid dead physics resim. */
	void ReleaseSolverOwnership();

	/** Retract FullResim body declaration (pushing empty set); skipping the call leaves the previous set standing. */
	void ReleaseFullResimDeclaration(Chaos::FPhysicsSolver* Solver);

	/** Install cadence.Enable / cadence.FixedDeltaTime change hooks (once per process); they only mark engagement for re-evaluation, which ApplyPendingEngagementChanges performs. */
	static void EnsureCadenceCVarHooks();

	/** The fixed step this world must run: the server's announced step on a client, cadence.FixedDeltaTime elsewhere. */
	double GetDesiredFixedDeltaTime() const;
	double GetFixedStepSeconds() const;

	/** Client: adopt a scheduled server rate change once this client's server frame reaches its effective frame. */
	void ApplyScheduledServerRate();

	/** Server: send the config to every remote connection's manager (the fixed step changed). */
	void BroadcastServerConfig();

	/** Server: destroy every per-connection manager, so clients see the server stop running Cadence. */
	void DestroyAllManagers();

	/** Warn once per engage when the solver keeps more rewind history than the state and input rings can serve. */
	void WarnIfRewindHistoryExceedsRings(Chaos::FPhysicsSolver* Solver) const;

	/** One stock tick of a paused world: no sub-ticks, no input, no capture, no resim, no accumulation. */
	void RunPausedFrame(UWorld* World, float OuterDt);

	/** Mark each local controller's input as replicated by Cadence exactly when Cadence sends it. */
	void UpdateLocalInputReplicationClaims(UWorld* World, const UCadenceInputSubsystem* InputBuffer);

	/** Hand every local controller's input replication back to its own features. */
	void ClearLocalInputReplicationClaims(UWorld* World);

	FCadenceEngagementChanged EngagementChanged;
	FSimpleMulticastDelegate HistoryBudgetChanged;
	/** The subscribers OnForwardFrameComplete hands out. */
	FSimpleMulticastDelegate ForwardFrameComplete;
	/** The subscribers OnFrameSettled hands out. */
	FSimpleMulticastDelegate FrameSettled;

	/** Bumped by the CVar hooks; each world re-evaluates when its applied value falls behind. */
	uint32 AppliedEngagementGeneration = 0;

	/** Set when this world's engagement must be re-evaluated for a reason local to it (the server config, a veto request). */
	bool bEngagementReevaluationPending = false;

	/** The network physics frame ratio TryEngage last saw: a change of it is not a Cadence cvar change, so the world compares it itself. */
	int32 AppliedNetworkPhysicsFrameRatio = 1;

	/** Set once the veto keeps this world off, for the world's life, with the reason it gave. */
	bool bEngagementVetoed = false;
	FString EngagementVetoReason;

	/** Server, variable frame: warns once when this world's stamps have used most of the int32 range replication carries them in, and vetoes the world's Cadence before they leave it. */
	void StopBeforeStampRangeEnds();
	bool bWarnedOfStampRange = false;

	FDelegateHandle BeginFrameHandle;

	/** An announcement identifies a Cadence server even when the client cannot accept its frame model. */
	bool bServerConfigAnnounced = false;
	/** An accepted config enables local simulation. */
	bool bServerConfigReceived = false;
	double ServerFixedDeltaTime = 0.0;
	bool bServerRatePending = false;
	double PendingServerFixedDeltaTime = 0.0;
	int32 PendingServerRateFrame = 0;
	/** Client: the seconds of history the server's budget covers, 0 until its config arrives; the budget takes it over the cvar. */
	double ServerHistoryDepthSeconds = 0.0;
	/** Client: the stamp precision and the sub-step input switch the server's config names (INDEX_NONE until it arrives), and whether this world has the process read the server's switch in place of the cvar. */
	int32 ServerStampFractionBits = INDEX_NONE;
	bool bServerSubStepInput = false;
	bool bFollowsServerSubStepInput = false;
	/** Client, before it engages: takes up the server's sub-step input switch; false, after one Error, when the server stamps with a precision this process cannot take up because another of its worlds runs with its own. */
	bool FollowServerConfigSwitches(bool bVariableFrame);

	/** Client: when this world began waiting for the server's config, and which one-time messages were logged. */
	double ServerConfigWaitStartSeconds = 0.0;
	bool bLoggedAwaitingServerConfig = false;
	bool bLoggedServerConfigTimeout = false;
	bool bLoggedClientDisabledMismatch = false;
	bool bLoggedProtocolMismatch = false;
	bool bLoggedFrameModelMismatch = false;
	bool bLoggedStampBitsMismatch = false;
	bool bLoggedServerStampBits = false;

	/** Server: the fixed step and the sub-step input switch last announced to clients. */
	double AnnouncedFixedDeltaTime = 0.0;
	bool bAnnouncedSubStepInput = false;

	/** The fixed step and world time dilation this outer frame ran with; replay uses them rather than re-reading anything. */
	double FrameFixedDeltaTime = 0.0;
	float FrameWorldDilation = 1.0f;

	/** Variable frame: the dt the last forward frame ran with, the fallback for a slot with no record. */
	double LastVariableFrameDt = 0.0;
	/** How far before its slot a server state can lie and still be aligned: the alignment step's bound, and how far back a resim's first frame re-fires the edges of that gap. */
	double MaxAlignmentGapSeconds(const FCadenceFrameMeta& SlotMeta, const FCadenceFrameMeta* MetaBefore, double StepSeconds) const;
	/** The offset-move Warning fired this engagement; the later moves log at Log. */
	bool bWarnedOffsetMovePastWindow = false;

	/** Game-thread resims wait until these cycles (cadence.Resim.GuardFromPerformanceCollapse). */
	uint64 ResimGuardUntilCycles = 0;
	/** The cycles this world's Cadence frame began at (RunVariableFrame, RunFixedTicks), what the frame budget's spend is measured from; 0 before the first frame. */
	uint64 FrameBeginCycles = 0;
	/** The last game-thread resim's last step in cycles, the cost the next resim's fit is estimated from; 0 before one ran. */
	uint64 LastResimStepCycles = 0;
	/** Resims that waited in a row because they could not fit the frame budget (cadence.Perf.MaxBudgetDeferFrames serves the next one anyway). */
	int32 ConsecutiveBudgetDeferrals = 0;

	/** The totals the last CADENCEBUDGET line (cadence.Debug.BudgetLog) was computed against, so each line carries its frame's deltas. */
	struct FCadenceBudgetLogTotals
	{
		uint64 GameThreadResims = 0;
		uint64 PhysicsResims = 0;
		uint64 Skipped = 0;
		uint64 Coalesced = 0;
		uint64 CoalescedByBudget = 0;
		uint64 CutBoundary = 0;
		uint64 CutEdge = 0;
		uint64 CutFrameCap = 0;
		uint64 Interpolated = 0;
		uint64 DeferredForBudget = 0;
		uint64 RejectedByGuard = 0;
		uint64 RejectedByCooldown = 0;
		uint64 ServedBeforeAgeOut = 0;
		uint64 Overruns = 0;
		uint64 Slices = 0;
		uint64 Absorbed = 0;
		uint64 LeftForJudge = 0;
		uint64 SpreadAborted = 0;
		uint64 SpreadsPastLimit = 0;
		double BreakerLevel = 0.0;
		bool bBreakerTripped = false;
	};
	FCadenceBudgetLogTotals BudgetLogPrev;
	/** The CADENCEBUDGET line for this client frame (Breaker null when none is bound), on a resim event or a breaker change at level 1, every frame at 2. */
	void LogBudgetFrame(const UWorld* World, const verse::FClientCircuitBreakerState* Breaker);

	/** The slow-client relaxation (cadence.Perf.*), updated once per client frame; DriverStats mirrors its state for the CSV and the tests. */
	FCadenceSlowClientRelaxation SlowClient;

public:

	/** Server: fan player's authoritative input, every action's window in one batch, to every connection's ACadenceClientManager but ExceptManager via Client RPC, each named by that connection's subscription IDs. Game thread only; no-op with no managers. */
	CADENCE_API void ServerFanOutProxyInput(int32 SourcePlayerId, const FCadenceNetInputBatch& Batch, const ACadenceClientManager* ExceptManager = nullptr);

	/** Server: Batch, the input the server applied for PlayerId's own actions, to that player's connection alone as its echo. Game thread only; no-op without its manager. */
	CADENCE_API void ServerSendOwnerInputEcho(int32 PlayerId, const FCadenceNetInputBatch& Batch);

	/** Server: subscribe every connection to Action; entries are only ever added, so this is cheap to repeat every frame. */
	CADENCE_API void ServerAddInputSubscription(const UInputAction* Action, ETriggerEvent TriggerEventMask);

	/** Server: send every source's newest processed frame to every connection, held back like the windows (cadence.Debug.FanOutHoldbackFrames); GT only. */
	CADENCE_API void ServerFanOutInputHeartbeat(TArray<FCadenceInputHeartbeat>& Heartbeats);

	/** Client: publish the per-connection tick offset computed by the local ACadenceClientManager. */
	CADENCE_API void SetClientTickOffset(int32 InOffset, bool bInAssigned, double InAssignedTime);
	int32 GetClientTickOffset() const
	{
		return CurrentTickOffset;
	}
	bool IsClientTickOffsetAssigned() const
	{
		return bTickOffsetAssigned;
	}

	/**
	 * Client: the server reported having run ServerFrame.
	 * It is the frame of a <predicts> payload, the manager's replicated progress where none carries it, or the fixed tick's dilation ack.
	 * The newest such frame dates silence for the state cache.
	 */
	CADENCE_API void NoteServerFrameHeard(uint64 ServerFrame);
	/** Variable frame: the dt the last forward frame ran with, what a frame without a recorded clock weighs as. */
	double GetLastVariableFrameDt() const
	{
		return LastVariableFrameDt;
	}
	/** The phase of the local input re-fire under way (All outside a coalesced step that folds edges), for a recorder outside Cadence that re-fires through OnResimLocalInput. */
	ECadenceSpanInputPhase GetResimInputPhase() const
	{
		return ResimInputPhase;
	}

	uint64 GetNewestServerFrameHeard() const
	{
		return NewestServerFrameHeard;
	}

protected:
	//~ Begin USubsystem / UWorldSubsystem interface
	CADENCE_API virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	/** Engage here (not OnWorldBeginPlay): components ask IsRunning while REGISTERING during level load, before begin-play (subsystem init closes that window). */
	CADENCE_API virtual void Initialize(FSubsystemCollectionBase& Collection) override;

	CADENCE_API virtual void OnWorldBeginPlay(UWorld& InWorld) override;
	CADENCE_API virtual void Deinitialize() override;
	//~ End interface

private:
	/** When cadence.CoupledPhysics is set, take ownership of solver's CHAOS PHYSICS resimulation and drive it (one fixed step at a time) instead of stock PT resim; no-op when disabled, under the variable frame or no rigids solver. */
	void DrivePhysicsResim(UWorld* World);

	/** Sync physics resim ownership and the FullResim body declaration with cadence.CoupledPhysics, before the frame's dispatch; the variable frame only ever releases, the physics thread owns its resim. */
	void SyncPhysicsResimOwnership(UWorld* World, Chaos::FPhysicsSolver* Solver);

	/** Close out outer frame's measurements: latch per-frame values, advance resim rate window, emit CSV stats and on-screen line; called at end of RunFixedTicks after FApp restore. */
	void PublishDriverStats(UWorld* World, int32 NumSubticks);

	/** GAME-THREAD-NATIVE resim: rewind and replay tracked NON-physics objects entirely on game thread (sibling of DrivePhysicsResim, not part of it); skipped if physics interleaved it this frame. */
	void DriveGameThreadResim(UWorld* World);

	/** Everything per-frame game-thread replay needs, gathered once per resim by BeginGameThreadResim; shared by both resim drivers. */
	struct FCadenceGameThreadResimContext
	{
		UWorld* World = nullptr;
		UCadenceStateCacheSubsystem* StateCache = nullptr;
		TArray<UObject*> ResimObjects;
		/** ResimObjects as a set, for the per-frame membership tests. */
		TSet<const UObject*> ResimObjectSet;
		TArray<FCadenceResimPlayer> ResimPlayers;
		/** Queued divergences this resim consumed; their server states are already in the ring slots the replay reads. */
		int32 NumCorrections = 0;
		/** Tracked objects the rewind could not restore, and of those the ones that held a slot and refused the restore. */
		int32 NumSkipped = 0;
		/** Those objects; a FromClientState resim that is skipped or stops short puts them back on the head state its parts stepped them off. */
		TArray<UObject*> UnrestoredObjects;
		int32 NumRefusedRestores = 0;
		/** Frames past the rewind slot that hold the newest landed state of an object this resim corrects, ascending: a coalesced group ends before each, so the recapture there restores it. */
		TArray<uint64, TInlineAllocator<8>> NewestLandedFrames;
		/** This world's input buffer, resolved once per resim. Null when there is none (cadence.Input never engaged). */
		UCadenceInputSubsystem* InputBuffer = nullptr;
		double FixedDeltaTime = 0.0;
		uint64 LiveHeadFrame = 0;
		/** The frame the replay rewound to: the slot its first replayed frame starts from. */
		uint64 FirstResimFrame = 0;
		/** Physics was rewound with the game thread, which widens who re-fires on the frames physics steps. */
		bool bPhysicsRewound = false;
		/** Frames replay with their recorded dt and clocks, and input re-fires from the local recorders. */
		bool bVariableFrame = false;
		/** The resim rewound to the client's own state and applies each received state at the server's instant: the variable frame model's resim. */
		bool bFromClientState = false;
		/** FromClientState alignment: with no capture before the landing one to start from, the resim's first frame stands on the states an alignment step aligned there. */
		bool bToClientStateStart = false;
		/** Per-step body re-assert totals, summarised in one log line per resim. */
		int32 NumReassertedBodies = 0;
		int32 NumReassertedObjects = 0;
		int32 NumReassertSteps = 0;
		/** With cadence.Resim.ResimSpread.Enable on: the slice of its resim this replay is, from 1, and the most slices that resim may take; 0 otherwise. For the frames' CVD frame info. */
		int32 ResimSpreadSlice = 0;
		int32 ResimSpreadSlicesAllowed = 0;
	};

	/** Drain the queued game-thread divergences a physics resim from FirstResimFrame can serve; older ones are re-queued and owed a game-thread resim this frame. */
	void TakeTargetsForPhysicsResim(UCadenceStateCacheSubsystem& StateCache, uint64 FirstResimFrame, TArray<FCadenceGTResimTarget>& OutTargets);

	/** Rewind tracked objects to FirstResimFrame, the slot that frame starts from, and gather who re-fires; false when nothing was restored and there is no input-only replay to run (Targets are the divergences this replay serves). View ClientAtCapture makes it a FromClientState resim. */
	bool BeginGameThreadResim(UWorld* World, uint64 FirstResimFrame, bool bPhysicsRewound, TConstArrayView<FCadenceGTResimTarget> Targets, FCadenceGameThreadResimContext& OutContext, ECadenceCaptureView View = ECadenceCaptureView::ServerWhereLanded, bool bContinuesResimSpread = false);

	/** What a game-thread resim may spend, from the drive: the frame allowance on the wall clock, negative when absent. */
	struct FCadenceResimAllowance
	{
		double FrameSeconds = -1.0;
		uint64 StartCycles = 0;
		/** ResimSpread (cadence.Resim.ResimSpread.Enable): the resim is planned in whole steps per slice and may end short of the head as Suspended. */
		bool bResimSpread = false;
		/** The slices left with this one (1: this resim or slice runs to the head), the whole steps a later slice pays, and the steps earlier slices of the same ResimSpread ran. */
		int32 SlicesLeft = 1;
		int32 StepsPerLaterSlice = 1;
		int32 StepsDoneBefore = 0;
		/** cadence.Resim.ResimSpread.ForceSlices: the slices end by frame count alone and fold nothing for a budget; and the frames this slice resimulates before it ends. */
		bool bForcedSlices = false;
		int32 ForcedSliceFrames = 0;
		/** The coalescing stage the earlier slices of the same ResimSpread reached, never lowered; 0 on a first slice. */
		int32 StageBefore = 0;
		/** The wall cost a slice counts before its first step under cadence.Debug.ResimVirtualStepMs: the rewind and the head restore. */
		double VirtualOverheadSeconds = 0.0;
	};

	/** How a game-thread resim ended: at the head, or short of it. */
	enum class ECadenceResimOutcome : uint8
	{
		ReachedHead,
		/** FromClientState alignment: the judge found the resim's own frames in agreement before the head was reached: nothing more replays and the drive puts the head back. */
		MatchedByCompare,
		/** ResimSpread: the slice ended short of the head with the rest left to the next frame, which resumes from the slot FCadenceResimSliceEnd names. */
		Suspended,
	};

	/** What a slice of a ResimSpread ran and where it stopped, for the slice that follows it and for the stats. */
	struct FCadenceResimSliceEnd
	{
		/** Suspended: the slot the next slice rewinds to, the one the slice's last step recaptured, or the slot it began from when it ran no step. */
		uint64 ResumeFrame = 0;
		ECadenceResimSliceStop Stop = ECadenceResimSliceStop::None;
		int32 StepsRun = 0;
		uint64 FramesRun = 0;
		int32 Stage = 1;
		/** The wall seconds the steps took, without the rewind and the restores around them. */
		double StepWallSeconds = 0.0;
	};

	/** Why the ResimSpread in flight cannot carry on; None while it can. */
	enum class ECadenceResimSpreadEnd : uint8
	{
		None,
		/** The history it ran in was started over, so its targets name frames that no longer exist. */
		HistoryStartedOver,
		TurnedOff,
		ResimsForcedToSkip,
		FrameModelChanged,
		ResumeSlotLeftHistory,
		ResumeSlotNotFresh,
		/** A later slice's rewind to the resume slot restored no tracked object, though some are tracked. */
		ResumeSlotRestoredNothing,
		/** Everything it tracked was unregistered under it. */
		NothingLeftTracked,
	};

	/** A ResimSpread in flight: what the next slice needs to carry on from the last one. */
	struct FCadenceResimSpread
	{
		/** The slot the next slice rewinds to. */
		uint64 ResumeFrame = 0;
		/** The slot the first slice rewound to and the slot its resim began from, for the report. */
		uint64 FirstRewindFrame = 0;
		uint64 FirstResimFrame = 0;
		/** The divergences it serves: the first slice's and those that joined since. */
		TArray<FCadenceGTResimTarget> Targets;
		int32 NumTargets = 0;
		/** The objects whose divergences behind the resume slot were left on the queue, each counted once. */
		TArray<TWeakObjectPtr<UObject>, TInlineAllocator<8>> HeldObjects;
		/** Engine frames it has used, held ones included, and the most it may use. */
		int32 FramesUsed = 0;
		int32 SlicesAllowed = 1;
		/** Slices that ran a rewind, for the report. */
		int32 SlicesRun = 0;
		/** When its first slice began, what cadence.Resim.ResimSpread.MaxMs counts from; and the frame deltas since, the clock where the delta is simulated (cadence.Debug.BaseFrameFromDelta). */
		uint64 StartCycles = 0;
		double ElapsedFrameSeconds = 0.0;
		/** The frames from the resume slot to the head when the last tick began: a tick that leaves no fewer has not gained on the head, and the slice after it is the last. */
		uint64 FramesLeftAtLastTick = 0;
		ECadenceResimSpreadFinish Finish = ECadenceResimSpreadFinish::Planned;
		/** The state cache's history generation it started under, and the frame model. */
		uint32 HistoryGeneration = 0;
		ECadenceFrameModel FrameModel = ECadenceFrameModel::FixedSubTick;
		/** The coalescing stage reached, never lowered between slices. */
		int32 Stage = 0;
		int32 StepsDone = 0;
		uint64 FramesResimulated = 0;
		double WallSeconds = 0.0;
		double MaxSliceWallSeconds = 0.0;
		/** The first slice's start for the report's cost, and its aligned error at the rewind slot. */
		uint64 ReportStartCycles = 0;
		double RewindErrorCm = -1.0;
		/** The slice that ran, or runs next, is the last: its finish is counted once. */
		bool bLastSliceCounted = false;
		/** The one tick a flight is given after a first slice that ran the frame in parts alone has been used. */
		bool bFrameInPartsTickGiven = false;
	};
	TOptional<FCadenceResimSpread> ResimSpread;
	/** A ResimSpread was dropped with its corrections put back on the queue and no resim has begun on the queue since: the head is not corrected for them, and the misprediction timeout does not judge it before one has. */
	bool bDroppedResimSpreadUnserved = false;

	/** Resim FirstFrame .. head with no physics step (empty when FirstFrame is past the head), coalescing against Allowance (none: the frame's own time times cadence.Resim.Coalescing.BudgetMultiplier); anything but ReachedHead ended short of the head, its frames left to a later tick, and OutSliceEnd says what ran. */
	ECadenceResimOutcome ResimGameThreadToHead(const FCadenceGameThreadResimContext& ResimContext, uint64 FirstFrame, const FCadenceResimAllowance& Allowance, FCadenceResimSliceEnd& OutSliceEnd, FCadenceFromClientStateCompare* Judge = nullptr);

	/** What cuts a resim's groups short, fixed for the resim: a recorded frame's length and the local player's input edges in a span, the caps, the cuts a forced group keeps, and the stage's rule for those edges. */
	struct FCadenceResimGroupCuts
	{
		TFunctionRef<double(uint64)> FrameDtOf;
		TFunctionRef<int32(uint64, uint64)> CountLocalEdges;
		bool bForcedGroups = false;
		int32 MaxGroupFrames = 0;
		double MaxStepSeconds = 0.0;
		bool bAtTimeCap = true;
		bool bAtBoundaries = true;
		bool bAtTimeouts = true;
		bool bAtLocalEdges = true;
		int32 MaxFoldedEdgeFrames = 0;
	};
	/** Shortens the group Frame..InOutLastFrame to the first stop inside it (the frame and time caps, a landed state, a timeout, a local input edge, and for a slice about to end the last capture it passed), counts the cut, and returns its letter for the budget log, Reason when nothing cut it. */
	TCHAR CutResimGroupAtStops(const FCadenceGameThreadResimContext& ResimContext, const FCadenceResimGroupCuts& Cuts, bool bEndsOnCapture, uint64 Frame, uint64& InOutLastFrame, TCHAR Reason);

	/** What a slice of a ResimSpread runs under, read at the drive: the wall allowance (a fraction of the frame's own time), the slices left and the whole steps a later slice pays, one at least: an allowance that pays for nothing never takes slices away. */
	FCadenceResimAllowance MakeSliceAllowance(UWorld* World, uint64 FramesLeft, int32 SlicesLeft);
	/** The time since the ResimSpread's first slice began, what its time limit counts: the clock's, or the frame deltas' where the delta is simulated (cadence.Debug.BaseFrameFromDelta). */
	double ResimSpreadElapsedSeconds(const FCadenceResimSpread& Spread) const;
	/** Takes off the ResimSpread every target whose object the slice's rewind left out and puts it back on the queue, held for a resim of its own once the ResimSpread is done, as a target that lands behind the resume slot is: no slice from that slot restores the object, so none serves its correction. */
	void RequeueTargetsLeftOutOfSlice(UCadenceStateCacheSubsystem& StateCache, const FCadenceGameThreadResimContext& ResimContext);
	/** What stops the ResimSpread in flight from carrying on, None when nothing does: its resume slot is still held and fresh, the history is the one it started in, and no setting it runs under changed. */
	ECadenceResimSpreadEnd FindResimSpreadEnd(const UCadenceStateCacheSubsystem& StateCache) const;
	/** Forgets the ResimSpread in flight and what the driver stats say of it. */
	void ClearResimSpread();
	/** Drops the ResimSpread in flight. Unless its history was started over, its targets go back on the queue at their objects' newest states, never to be skipped, since the history behind the resume slot is corrected and the head is not; the next frame serves them, or ages out those the history no longer holds. */
	void AbortResimSpread(UCadenceStateCacheSubsystem& StateCache, ECadenceResimSpreadEnd Why);
	/** Runs the next slice of the ResimSpread in flight; its last slice always runs, to the head. NewTargets are the divergences queued since the last slice. */
	void ContinueResimSpread(UWorld* World, UCadenceStateCacheSubsystem& StateCache, TArray<FCadenceGTResimTarget>& NewTargets);
	/** Ends a slice short of the head: every tracked object goes back on what the forward pass left at the head, and the slice's totals are kept for the next. */
	void SuspendResimSlice(UCadenceStateCacheSubsystem& StateCache, uint64 LiveSlotFrame, const FCadenceResimSliceEnd& SliceEnd, uint64 SliceStartCycles);
	/** Adds a slice's work to the ResimSpread's totals and the driver's slice stats, and returns its wall seconds. HeadRestoreSeconds is what of them the slice spent putting the head back, 0 for one that reached it. */
	double AccountResimSlice(const FCadenceResimSliceEnd& SliceEnd, uint64 SliceStartCycles, double HeadRestoreSeconds = 0.0);
	/** Whether resimulating FirstFrame..LastFrame in the slices Allowance leaves beats running them in this frame (cadence.Resim.ResimSpread.OnlyWhenCheaper); AccurateHeadFramesLeft are the accurate head frames no step has run yet. */
	bool IsResimSpreadWorthIt(const UCadenceStateCacheSubsystem& StateCache, uint64 FirstFrame, uint64 LastFrame, const FCadenceResimAllowance& Allowance, int32 AccurateHeadFramesLeft) const;

	/** Close a game-thread replay at head: refresh the overlaps the restores and recaptures suppressed. */
	void EndGameThreadResim(const FCadenceGameThreadResimContext& ResimContext);

	/** The replay a frame belongs to, which the input re-fire at the head of the predicted step needs. */
	struct FCadenceActiveResim
	{
		const FCadenceGameThreadResimContext* Context = nullptr;
		uint64 ResimFrame = 0;
		/** The last recorded frame this step stands for; ResimFrame itself unless the resim coalesced frames. */
		uint64 LastResimFrame = 0;
		TConstArrayView<FCadenceResimPlayer> ResimPlayers;
		/** The step folds over the local player's edges: a release its span ends on is raised after the step instead of before it. */
		bool bEndEventsAfterStep = false;
		/** A trace scope of this frame is open and ends with the frame. */
		bool bTraceScopeOpen = false;
		/** FromClientState alignment: the parts of this step run so far, and where the running part lies in the step's span, 0 its start and 1 its end. */
		int32 FramePart = 0;
		double PartStartAlpha = 0.0;
		double PartEndAlpha = 1.0;
		/** The server instant, in steps, the running part ends at; negative when the step's span is unknown. */
		double PartEndInstant = -1.0;
		/** FromClientState alignment: a later part of the step follows the running one. */
		bool bHasLaterPart = false;
		/** FromClientState alignment: the objects that took the server's state at the instant the running part starts from. */
		TConstArrayView<UObject*> PartAppliedObjects;
	};

	/** The skip judge of a FromClientState resim: each target's received state compared with the client's own at the server's instant, and what the step that ends in the judged capture left with the prediction recorded there. */
	struct FCadenceFromClientStateCompare
	{
		/** The capture whose received states are judged, and the targets there still to judge. */
		uint64 JudgeFrame = TNumericLimits<uint64>::Max();
		TArray<UObject*, TInlineAllocator<16>> Pending;
		/** False when something the judge cannot compare needs the resim: a corrected input, a timeout correction, a state past the rewind slot. */
		bool bJudgeable = true;
		bool bMatches = true;
		bool bMeasured = false;
		double MaxPosErr = 0.0;
		/** Set by the step that ended in JudgeFrame's capture and found every target's state matching there as at its instant: it recaptured nothing. */
		bool bSkipped = false;
		/** The judge's second question: once every target's state agreed with the server's at its instant and the step that ends in JudgeFrame's capture has run on, asked before its recapture whether what the step left matches the prediction recorded there. */
		TFunction<bool()> MatchesAtCapture;

		bool Skips() const
		{
			return bJudgeable && bMatches && Pending.IsEmpty();
		}
	};

	/** The span of step instants the step over FirstFrame..LastFrame covers, from the frames' clocks; false without a stamped clock for FirstFrame. */
	bool ResolveResimStepSpan(const UCadenceStateCacheSubsystem& StateCache, uint64 FirstFrame, uint64 LastFrame, double StepSeconds, FCadenceStepSpan& OutSpan) const;
	/** FromClientState alignment: runs Resim's step of StepDeltaTime in parts, one up to the instant of each server state received in it: the predicted step up to the instant, the judge when one is given, the state applied, and on. */
	void RunFromClientStateResimStep(const FCadenceGameThreadResimContext& ResimContext, FCadenceActiveResim& Resim, double StepDeltaTime, FCadenceFromClientStateCompare* Judge);
	/** FromClientState alignment: compares the live state of each of Landed's objects Judge still waits for with the server's state its capture received. */
	void CompareLandedStates(UCadenceStateCacheSubsystem& StateCache, TConstArrayView<FCadenceLandedState> Landed, FCadenceFromClientStateCompare& Judge) const;
	/** FromClientState alignment: compares each state Judge waits for with the client's own at the server's instant, read between BeforeFrame's capture and the one that received it; nothing is rewound or run. */
	void CompareLandedStatesInHistory(UCadenceStateCacheSubsystem& StateCache, uint64 BeforeFrame, FCadenceFromClientStateCompare& Judge) const;
	/** FromClientState alignment: Object's pose on the client and on the server at one instant, held to the cadence.Resim.Skip* tolerances. */
	void ComparePoseAtServerInstant(const FCadenceAuthoritativeSlot& Slot, const UObject* Object, const FCadenceBodyState& Client, const FCadenceBodyState& Server, FCadenceFromClientStateCompare& Judge) const;

	/** The phase of the local input re-fire under way; see GetResimInputPhase. */
	mutable ECadenceSpanInputPhase ResimInputPhase = ECadenceSpanInputPhase::All;
	/** Set by a resim for its steps: the groups fold over the local player's edges (cadence.Resim.Coalescing.Stage 2). */
	bool bResimFoldsLocalEdges = false;

	/** Replayed frame: re-fire the frame's input at the head of its PrePhysics slice, where the forward frame had it. */
	void RefireResimInput(const FCadenceActiveResim& Resim);
	/** Other players' input over the step that stands for FirstFrame..LastFrame: one span of step instants under sub-step input, else once per physics step the frames start. */
	void FireRemoteResimInputOverFrames(const FCadenceActiveResim& Resim, uint64 FirstFrame, uint64 LastFrame, double StepSeconds, ECadenceRemoteInputOrder Order);

	/** Variable frame, client: the listeners of the other players with an id above the local player's are owed for this forward frame until the local player's input has been raised. */
	struct FCadenceRemoteInputAfterLocal
	{
		bool bPending = false;
		bool bHasSpan = false;
		uint64 Frame = 0;
		FCadenceStepSpan Span;
	};
	FCadenceRemoteInputAfterLocal RemoteInputAfterLocal;
	/** The id the other players are ordered against, as the last forward frame found it: the local player's whose input a recorder dispatches, INDEX_NONE without one, where every other player fires before the local input. */
	int32 InputOrderLocalPlayerId = INDEX_NONE;
	int32 FindLocalPlayerIdForInputOrder(const UWorld* World) const;
	/** A forward frame's input of the other players: all of it now, or under the order by player id what belongs before the local input now and the rest in FireRemoteInputAfterLocal. */
	void FireForwardRemoteInput(UCadenceInputSubsystem& InputBuffer, uint64 Frame, const FCadenceStepSpan* Span);
	/** Fires what FireForwardRemoteInput left owed: called when the local recorder has dispatched, and after the world tick for a frame it did not dispatch in. */
	void FireRemoteInputAfterLocal();

	/** Tell solver which bodies Cadence re-derives on game thread during replay (FullResim, not ResimAsFollower from object state); MUST call before body records history (once per outer frame, not at rewind time). */
	void DeclareGameThreadDrivenBodies(UWorld* World, Chaos::FPhysicsSolver* Solver);

	/** Release the bodies of ResimObjects (as tracked sources name them) from the forward producer buffer's dirty set so replay can marshal them (call after game-thread rewind, before first replayed frame). */
	void DetachTrackedProxiesFromForwardProducer(Chaos::FPhysicsSolver* Solver, const UCadenceStateCacheSubsystem* StateCache, const TArray<UObject*>& ResimObjects);

	/** Force every replayed source's current pose onto its bodies so the step overlay wins over recorded push data, adding to the context's re-assert totals (call each replayed frame, before EndStepMarshalling_External). */
	void MarkResimBodiesDirtyForMarshalling(FCadenceGameThreadResimContext& ResimContext);

	/** The players a resim re-fires, one entry each: drivers of ResimObjects, owners of a rewound pawn, and every player when physics was rewound; empty when cadence.Input is off. */
	void GatherResimPlayers(UWorld* World, UCadenceStateCacheSubsystem* StateCache, const TArray<UObject*>& ResimObjects, bool bPhysicsRewound, TArray<FCadenceResimPlayer>& OutPlayers) const;

	/** Whether the bodies an input dispatch dirties are worth noting: only the fixed tick's game-thread-driven physics resim, re-firing input into them, reads the observed frames. */
	bool WantsObservedInputBodies() const;
	/** Snapshot which bodies already carry a pending force before an input dispatch, so EndInputDispatchCapture sees only what the dispatch added. */
	void BeginInputDispatchCapture();

	/** Record every body the dispatch since BeginInputDispatchCapture gave a force or torque, as input-driven at Frame. */
	void EndInputDispatchCapture(uint64 Frame);

	void HandleClientCircuitBreakerChanged(const UWorld* World);
	void HandleRecorderBeginDispatch(const UCadencePlayerInput& PlayerInput, uint64 Frame);
	void HandleRecorderEndDispatch(const UCadencePlayerInput& PlayerInput, uint64 Frame);

	/** Release the bodies observed as input-driven in [FirstFrame, LastFrame] from the forward producer, as DetachTrackedProxiesFromForwardProducer does for tracked actors. */
	void DetachObservedInputBodiesFromForwardProducer(Chaos::FPhysicsSolver* Solver, uint64 FirstFrame, uint64 LastFrame);

	/** Put the bodies observed as input-driven at Frame in the replayed step's overlay, so their recorded forces never outlive a corrected input. */
	void MarkObservedInputBodiesDirtyForMarshalling(Chaos::FPhysicsSolver* Solver, uint64 Frame);

	/** Visit the proxy of every observed input-driven body in [FirstFrame, LastFrame] that still exists. */
	void ForEachLiveObservedInputBody(Chaos::FPhysicsSolver* Solver, uint64 FirstFrame, uint64 LastFrame, TFunctionRef<void(IPhysicsProxyBase&)> Visit) const;

	/** Replay ONE frame on game thread: point CadenceFrameNumber at it, re-fire buffered input, run the predicted step, re-capture corrected state; shared by standalone GT resim and physics-interleaved path. */
	void ResimGameThreadFrame(const FCadenceGameThreadResimContext& ResimContext, uint64 ResimFrame, TConstArrayView<FCadenceResimPlayer> ResimPlayers);
	/** The recorded frames ResimFrame to LastResimFrame as one step with their summed dt and every frame's input re-fired in order; the captures inside the group are marked stale and the one after it is recaptured. A FromClientState resim hands the frames before its target capture a Judge, and a step it skips at recaptures nothing. */
	void ResimGameThreadFrames(const FCadenceGameThreadResimContext& ResimContext, uint64 ResimFrame, uint64 LastResimFrame, TConstArrayView<FCadenceResimPlayer> ResimPlayers, FCadenceFromClientStateCompare* Judge = nullptr);

	/** Point every local player's CadenceInput recorder at this subsystem for frame numbers, bound record buffer to resim reach; called once per outer frame (input object created lazily). */
	void EnsureInputRecordersConfigured(UWorld* World);

	/** Bracket resim on every local CadenceInput recorder (Begin/EndResimulation); replay rewinds CadenceFrameNumber so recorders need to know not to discard buffer. */
	void SetInputRecordersResimulating(UWorld* World, bool bResimulating);

	void SubscribeGameModeEvents();
	void UnsubscribeGameModeEvents();
	void OnGameModePostLogin(AGameModeBase* GameMode, APlayerController* NewPlayer);
	void OnGameModeLogout(AGameModeBase* GameMode, AController* Exiting);
	/** Server: ensure a manager exists for the PC's parent connection (dedups split-screen / re-login). */
	void EnsureManagerForController(APlayerController* PC);
	/** Resolve a PC's parent UNetConnection (a UChildConnection dedups to its parent). Null for the local player. */
	static UNetConnection* ResolveParentConnection(APlayerController* PC);
	/** Server: whether Parent is kept off Cadence for carrying splitscreen players; the first time, destroys its manager, which returns its client to the stock tick. */
	bool ExcludeIfSplitScreenConnection(UNetConnection& Parent);

	/** Destroy the manager OWNED by PC, returning whether one was found; the teardown that still works after OnNetCleanup nulled the PC's connection, when connection-keyed lookup finds nothing. */
	bool DestroyManagerOwnedBy(const APlayerController* PC);

	/** Drop SpawnedManagers entries whose connection or manager has died without a Logout. See its definition. */
	void ReconcileSpawnedManagers();

	/** Ensure a manager exists for every PlayerController already on this (non-client) world; run on begin-play AND the cadence.Enable false->true transition, since no PostLogin fires for an already-logged-in player. */
	void SweepExistingPlayerControllers();

	/** Wall-clock time (seconds) accumulated but not yet consumed by a fixed sub-tick. */
	double UnspentTime = 0.0;

	/** Per-world simulation-frame counter: mirrored from the solver before the sub-ticks, incremented once per sub-tick after the first (every sub-tick with no solver), left at the last simulated frame after the loop. */
	uint64 CadenceFrameNumber = 0;

	/** The subscribers OnPredictedStep hands out. */
	FCadencePredictedStep PredictedStep;

	/** True for the duration of one resimulated frame; what IsResimulatingFrame reports. */
	bool bResimulatingFrame = false;

	/** Variable frame: the stamp of the frame a replay or the alignment step is running, what the driver reports as the simulation frame in place of the live physics clock; INDEX_NONE outside one. */
	int64 ResimulatedFrameStamp = INDEX_NONE;
	double ResimulatedPartEndInstant = -1.0;

	/** Frame of the last cadence.Debug.ForceResimInterval resim. */
	uint64 DebugLastForcedResimFrame = 0;

	/** A body by the solver's own particle index; valid only while the solver still maps UniqueIdx to that same particle, so a destroyed body is never dereferenced. */
	struct FCadenceObservedBody
	{
		Chaos::FUniqueIdx UniqueIdx;
		const Chaos::FGeometryParticle* Particle = nullptr;
	};

	/** Bodies an input dispatch gave a force or torque on one frame. */
	struct FCadenceObservedInputFrame
	{
		uint64 Frame = TNumericLimits<uint64>::Max();
		TArray<FCadenceObservedBody> Bodies;
	};

	/** Ring indexed by frame, deep enough for any resim reach-back (same depth as the input ring). */
	TArray<FCadenceObservedInputFrame> ObservedInputFrames;

	/** Bodies that already carried a pending force when the open dispatch began. */
	TSet<const Chaos::FGeometryParticle*> InputDispatchPreDirtyBodies;
	bool bInputDispatchCaptureOpen = false;

	/** Begin/End calls may nest (a dispatch inside a predicted tick); only the outermost pair captures. */
	int32 InputDispatchCaptureDepth = 0;

	FDelegateHandle ClientCircuitBreakerChangedHandle;
	FDelegateHandle RecorderBeginDispatchHandle;
	FDelegateHandle RecorderEndDispatchHandle;

	/** Set by DrivePhysicsResim when it interleaved game-thread replay with physics steps; cleared by DriveGameThreadResim so replay happens exactly once per outer frame. */
	bool bGameThreadResimDrivenByPhysicsThisFrame = false;

	/** Set when that interleaved replay re-queued divergences older than its start, so DriveGameThreadResim still services them this frame instead of letting them starve. */
	bool bGameThreadResimOwedAfterPhysics = false;

	/** True while either resim driver is running (re-entrancy check); waiting on PT task pumps GT tasks while waiting. */
	bool bInResimDrive = false;

	/** Frame-model self-check state (armed on first frame solver advances, enforced from frame after); FrameModelPreArmFrames reported once when arming. */
	bool bFrameModelCheckArmed = false;
	int32 FrameModelPreArmFrames = 0;
	bool bFrameModelEnsureFired = false;

	/** What one sub-tick did to the counters the frame model pairs, plus the marshalling timestamp that separates "never dispatched" from "dispatched but not executed here". */
	struct FCadenceSubTickTrace
	{
		uint64 GFrame = 0;
		int32 SolverFrameAfterTick = 0;
		int32 ExternalTimestampAfterTick = 0;
	};

	/** Per-sub-tick trace, so a broken frame model names the sub-tick that lost its step; a member so the loop does not allocate. */
	TArray<FCadenceSubTickTrace> SubTickTraceScratch;

	/** cadence.Debug.Reports storage a resim report reuses; exists from the first resim that finds reports on until one finds them off. */
	TUniquePtr<struct FCadenceResimReportScratch> ResimReportScratch;

	/** Full-resim body set last pushed to solver, and the solver it was pushed to; compared to avoid redundant physics-thread dispatch. */
	TArray<Chaos::FConstPhysicsObjectHandle> DeclaredFullResimObjects;
	const Chaos::FPhysicsSolver* DeclaredFullResimSolver = nullptr;

	/** Time-dilation multiplier applied to accumulator's wall-clock budget; modulates sub-tick COUNT, never per-step dt; fed by server ack; stays 1.0 on server and until first ack. */
	float CurrentDilation = 1.0f;

	/** See FCadenceDriverStats. Written by RunFixedTicks and the resim drivers, read by CSV / on-screen / DumpState. */
	FCadenceDriverStats DriverStats;

	/** See GetPerfCounters: the sibling subsystems and the local recorders time their phases into it. */
	UE::Cadence::FCadencePerfCounters PerfCounters;

	/** See GetHistoryBudget; latched in TryEngage from the model and step it engages with, again by RelatchHistoryBudget when the fixed step changes while running. */
	UE::Cadence::FCadenceHistoryBudget HistoryBudget;
	/** Latches the budget for StepSeconds under the engaged model and tells the subsystems; the observed input frames start over with it. */
	void RelatchHistoryBudget(double StepSeconds);
	/** The depth the budget is computed for: the server's on a client, cadence.History.MaxResimDepthTime elsewhere. */
	double BudgetDepthSeconds() const;
	/** Warns when the fixed tick's state captures, one per step, stop at cadence.History.MaxStateCaptures short of the depth. */
	void WarnIfStateCapturesCapped() const;
	/** Whether Cadence turned the solver's rewind capture on, so a relatch may size it again. */
	bool bRewindCaptureEnabledByCadence = false;
	/** Whether that rewind history was started for the engagement and budget now running; false after an engage or a relatch until the next frame starts it over. */
	bool bRewindCaptureFresh = false;
	/** The network physics tick offset the previous variable frame ran with; a change shifts the held frame clocks. */
	TOptional<int32> LastFrameNetOffset;

	/** Server: one manager per parent UNetConnection. */
	UPROPERTY(Transient)
	TMap<TObjectPtr<UNetConnection>, TObjectPtr<ACadenceClientManager>> SpawnedManagers;

	/** Server: parent connections that carried splitscreen players. Under cadence.AllowSplitScreen 0 they get no manager until they close, even after the extra players leave. */
	TSet<TWeakObjectPtr<UNetConnection>> SplitScreenConnections;

	/** Server: the local player's manager (listen server / standalone; null connection). */
	TWeakObjectPtr<ACadenceClientManager> LocalPlayerManager;

	/** Client: the manager replicated to this client. */
	TWeakObjectPtr<ACadenceClientManager> LocalManager;

	/** GameMode login/logout subscriptions (server only). */
	FDelegateHandle PostLoginHandle;
	FDelegateHandle LogoutHandle;
	bool bSubscribedToGameModeEvents = false;

	/** Client: per-connection offset published by the local ACadenceClientManager (0/unassigned on server). */
	int32 CurrentTickOffset = 0;
	bool bTickOffsetAssigned = false;
	double TickOffsetLastAssignedTime = 0.0;

	/** Client: the newest server frame any message reported run; the engagement's own timeline, reset with it. */
	uint64 NewestServerFrameHeard = TNumericLimits<uint64>::Max();
};

/** IWorldTickDriver implementation: Cadence's fixed-tick loop; installed for every gameplay world (cadence.Enable is runtime toggle); owned by UCadenceSubsystem. */
class FCadenceWorldTickDriver : public IWorldTickDriver
{
public:
	CADENCE_API virtual void TickWorld(UWorld* World, ELevelTick TickType, float DeltaSeconds) override;
	CADENCE_API virtual bool WantsToDriveWorld(const UWorld* World) const override;
	CADENCE_API virtual FString GetDriverName() const override;

	/** Where latched engagement changes land for this world, running or idle: the engine asks it before every tick of the world, so a harness that ticks worlds through TickWorldForContext needs no engine frame delegate. */
	CADENCE_API virtual void BeginWorldFrame(UWorld* World) override;

	/** Unset unless Cadence is actually running this world, so a world it is installed-but-idle on still reports the engine frame. */
	CADENCE_API virtual TOptional<uint64> GetSimulationFrame(const UWorld* World) const override;

	CADENCE_API virtual bool IsResimulatingFrame(const UWorld* World) const override;
};
