// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceReports.h"

#include "CadenceLog.h"
#include "CadenceMemory.h"
#include "Cadence/CadenceSubsystem.h"
#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceActorStateSource.h"
#include "GameFramework/Actor.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Math/UnrealMathUtility.h"
#include "Algo/Sort.h"
#include "DrawDebugHelpers.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "Net/ReplicatedMovementHandler.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CadenceStateCacheSubsystem)

namespace
{
	/** Whether the server sent the state stamped Stamp after the one stamped Than: the 32 bits a slot keeps of a stamp are compared as serial numbers, so the order holds when the stamp grows past them. */
	static bool IsServerStampAfter(int32 Stamp, int32 Than)
	{
		return static_cast<int32>(static_cast<uint32>(Stamp) - static_cast<uint32>(Than)) > 0;
	}

	/** The 32 bits a slot keeps of a server stamp, INDEX_NONE for a landing that named none; a stamp whose low bits spell INDEX_NONE is kept one lower, which costs its order nothing. */
	static int32 ToStoredServerStamp(int64 ServerStamp)
	{
		const int32 Stored = static_cast<int32>(ServerStamp);
		return (ServerStamp <= 0) ? static_cast<int32>(INDEX_NONE) : ((Stored == INDEX_NONE) ? Stored - 1 : Stored);
	}

	int32 GCadenceStateCacheTrackPredictedReads = 1;
	FAutoConsoleVariableRef CVarCadenceStateCacheTrackPredictedReads(
		TEXT("cadence.StateCache.TrackPredictedReads"),
		GCadenceStateCacheTrackPredictedReads,
		TEXT("Client: a predicted read of an object's state registers it for tracking, with what its state depends on (IReplicatedMovementHandler::TrackPredictedState).\n")
		TEXT("0 = only predicted writes register; a rewind then leaves what predicted code merely reads where it stands."),
		ECVF_Default);

	float GCadenceTransformWaitsForPayloadSeconds = 0.25f;
	FAutoConsoleVariableRef CVarCadenceTransformWaitsForPayloadSeconds(
		TEXT("cadence.VariableFrame.TransformWaitsForPayloadSeconds"),
		GCadenceTransformWaitsForPayloadSeconds,
		TEXT("Variable frame, client: how long the <predicts> payload stream may stay silent before a replicated transform that waits for it is queued on its own.\n")
		TEXT("While payloads keep arriving the transform waits for the stream to reach its frame, for twice this long from its own arrival at most. Default 0.25; at 0 it is queued on the frame after it arrives."),
		ECVF_Default);

	int32 GCadenceStateCacheRestoreDependentTransforms = 1;
	FAutoConsoleVariableRef CVarCadenceStateCacheRestoreDependentTransforms(
		TEXT("cadence.StateCache.RestoreDependentTransforms"),
		GCadenceStateCacheRestoreDependentTransforms,
		TEXT("Client: a replay hands each source the dependent transform its captures recorded, what the source's state was relative to in that frame (ICadenceStateSource::RestoreDependentTransform_GameThread).\n")
		TEXT("0 = the captures still record it and a replay hands nothing back, so every frame is read against the dependent in place."),
		ECVF_Default);

	int32 GCadenceDebugLogStateCache = 0;
	FAutoConsoleVariableRef CVarCadenceDebugLogStateCache(
		TEXT("cadence.Debug.LogStateCache"),
		GCadenceDebugLogStateCache,
		TEXT("When non-zero, logs the Cadence state cache: per-frame capture counts and each detected mispredict\n")
		TEXT("(server frame, local frame, per-axis error vs threshold)."),
		ECVF_Default);

	int32 GCadenceStateForceMispredict = 0;
	FAutoConsoleVariableRef CVarCadenceStateForceMispredict(
		TEXT("cadence.StateCache.Debug.ForceMispredict"),
		GCadenceStateForceMispredict,
		TEXT("Client dev override: treat every received authoritative state for a tracked actor as a mispredict, so the\n")
		TEXT("GT compare -> resim-request -> Cadence-driven resim path is exercised deterministically."),
		ECVF_Cheat);

	int32 GCadenceStateMispredictTimeoutEnable = 1;
	FAutoConsoleVariableRef CVarCadenceStateMispredictTimeoutEnable(
		TEXT("cadence.StateCache.MispredictTimeout.Enable"),
		GCadenceStateMispredictTimeoutEnable,
		TEXT("Client: the misprediction timeout. While the server stays silent about a source the client predicts, past the source's time limit, and the prediction has differed from the last state the server sent the whole time,\n")
		TEXT("the server never made that change (transforms and <predicts> vars replicate only on change): that state is delivered again as a received one would be, at the newest capture the server is known past, and resimulated from there.\n")
		TEXT("The time limit is the source's delivery lag plus the waited intervals plus the margin, never past the server's known progress and never longer than the history. 1 (default) on, 0 off."),
		ECVF_Default);

	float GCadenceStateMispredictTimeoutMarginMs = 50.0f;
	FAutoConsoleVariableRef CVarCadenceStateMispredictTimeoutMarginMs(
		TEXT("cadence.StateCache.MispredictTimeout.MarginMs"),
		GCadenceStateMispredictTimeoutMarginMs,
		TEXT("Misprediction timeout: milliseconds added to a source's measured delivery lag and waited intervals before its silence counts as a timeout; the jitter a late arrival may have without being taken for silence. Default 50."),
		ECVF_Default);

	float GCadenceStateMispredictTimeoutMinGapMs = 50.0f;
	FAutoConsoleVariableRef CVarCadenceStateMispredictTimeoutMinGapMs(
		TEXT("cadence.StateCache.MispredictTimeout.MinGapMs"),
		GCadenceStateMispredictTimeoutMinGapMs,
		TEXT("Misprediction timeout: floor, in milliseconds, for a source's interval between arrivals, the measured one or cadence.StateCache.MispredictTimeout.UnheardGapMs. Default 50."),
		ECVF_Default);

	float GCadenceStateMispredictTimeoutUnheardGapMs = 250.0f;
	FAutoConsoleVariableRef CVarCadenceStateMispredictTimeoutUnheardGapMs(
		TEXT("cadence.StateCache.MispredictTimeout.UnheardGapMs"),
		GCadenceStateMispredictTimeoutUnheardGapMs,
		TEXT("Misprediction timeout: the interval, in milliseconds, of a channel heard less than twice, which has shown none of its own; long enough for a confirmation a lost packet held up to arrive first. Default 250."),
		ECVF_Default);

	float GCadenceStateMispredictTimeoutMaxGapMs = 500.0f;
	FAutoConsoleVariableRef CVarCadenceStateMispredictTimeoutMaxGapMs(
		TEXT("cadence.StateCache.MispredictTimeout.MaxGapMs"),
		GCadenceStateMispredictTimeoutMaxGapMs,
		TEXT("Misprediction timeout: cap, in milliseconds, on a measured interval between two arrivals; a longer one is a silence the source came back from, not how often it sends. Default 500."),
		ECVF_Default);

	int32 GCadenceStateNewestServerStateWins = 1;
	FAutoConsoleVariableRef CVarCadenceStateNewestServerStateWins(
		TEXT("cadence.StateCache.NewestServerStateWins"),
		GCadenceStateNewestServerStateWins,
		TEXT("Client: 1 (default) = a transform or <predicts> state the server sent later than one already landed in a later capture, as happens after a move of the\n")
		TEXT("network physics tick offset, takes that capture back to its prediction and becomes the source's newest real state, so the client ends on\n")
		TEXT("what the server sent last. 0 = states stand where they landed, whatever order the server sent them in."),
		ECVF_Default);

	int32 GCadenceStateMispredictTimeoutIntervalsWaited = 2;
	FAutoConsoleVariableRef CVarCadenceStateMispredictTimeoutIntervalsWaited(
		TEXT("cadence.StateCache.MispredictTimeout.IntervalsWaited"),
		GCadenceStateMispredictTimeoutIntervalsWaited,
		TEXT("Misprediction timeout: how many of a source's intervals between arrivals its silence must last, as many as a lost update and the one after it take. Default 2."),
		ECVF_Default);

	int32 GCadenceStateMispredictTimeoutWarnAfterCorrections = 4;
	FAutoConsoleVariableRef CVarCadenceStateMispredictTimeoutWarnAfterCorrections(
		TEXT("cadence.StateCache.MispredictTimeout.WarnAfterCorrections"),
		GCadenceStateMispredictTimeoutWarnAfterCorrections,
		TEXT("Misprediction timeout: a source corrected this many times in a row with no state from the server in between gets one warning\n")
		TEXT("that names it and what differed: it is written by predicted code the server does not run. 0 never warns. Default 4."),
		ECVF_Default);

	int32 GCadenceResimCoalescingInterpolatedOpaque = 3;
	FAutoConsoleVariableRef CVarCadenceResimCoalescingInterpolatedOpaque(
		TEXT("cadence.Resim.Coalescing.InterpolatedOpaque"),
		GCadenceResimCoalescingInterpolatedOpaque,
		TEXT("Client, variable frame: the opaque state (vars, handler state) of a capture a coalesced step passed over and wrote an interpolated prediction into. 2: the capture keeps the opaque state the forward pass recorded at that frame where the resim agrees with it (the source entered the step on the forward pass's own state, not one the resim corrected, and the step ended on the opaque state the forward pass had there; or the capture already holds the step's start or end state while the step changed it), and takes the state the step started from otherwise, so a capture never keeps a value a correction replaced. 3 (default): as 2, and where 2 takes the state the step started from, a source that can blend its state (the <predicts> var source: its floats) also keeps its state between the step's start and end at the capture's instant beside it, which a later landing there is judged against instead of the step's start; a rewind still restores the start. 0 every such capture keeps the forward pass's opaque state. 1 every such capture takes the opaque state the step started from."),
		ECVF_Default);

	/** cadence.Resim.Coalescing.InterpolatedOpaque 2 or 3: a capture keeps the forward pass's opaque state only where the resim agrees with it. */
	bool KeepsAgreedForwardOpaque()
	{
		return GCadenceResimCoalescingInterpolatedOpaque == 2 || GCadenceResimCoalescingInterpolatedOpaque == 3;
	}

	float GCadenceStatePastHistoryWarnSeconds = 10.0f;
	FAutoConsoleVariableRef CVarCadenceStatePastHistoryWarnSeconds(
		TEXT("cadence.StateCache.PastHistoryWarnSeconds"),
		GCadenceStatePastHistoryWarnSeconds,
		TEXT("Client: while server states keep arriving for frames older than the history (the head takes them, nothing resims), warn again this often with their count and how far past the oldest capture they landed, in frames and server steps; 0 warns once per engagement."),
		ECVF_Default);

	float GCadenceStatePosThreshold = 5.0f;
	/** Thresholds (above FRepMovement quantization) to avoid resinning on every packet; rotation/angular in degrees. */
	FAutoConsoleVariableRef CVarCadenceStatePosThreshold(
		TEXT("cadence.StateCache.PosThresholdCm"), GCadenceStatePosThreshold, TEXT("Position divergence (cm) that triggers a resim."), ECVF_Default);
	float GCadenceStateRotThreshold = 3.0f;
	FAutoConsoleVariableRef CVarCadenceStateRotThreshold(
		TEXT("cadence.StateCache.RotThresholdDeg"), GCadenceStateRotThreshold, TEXT("Rotation divergence (degrees) that triggers a resim."), ECVF_Default);
	float GCadenceStateScaleThreshold = 0.01f;
	FAutoConsoleVariableRef CVarCadenceStateScaleThreshold(
		TEXT("cadence.StateCache.ScaleThreshold"), GCadenceStateScaleThreshold, TEXT("Scale divergence (the largest difference on one axis) that triggers a resim. An absolute difference, not a ratio: content far from unit scale needs its own value."), ECVF_Default);
	float GCadenceStateLinVelThreshold = 15.0f;
	FAutoConsoleVariableRef CVarCadenceStateLinVelThreshold(
		TEXT("cadence.StateCache.LinVelThresholdCmS"), GCadenceStateLinVelThreshold, TEXT("Linear-velocity divergence (cm/s) that triggers a resim."), ECVF_Default);
	float GCadenceStateAngVelThreshold = 10.0f;
	FAutoConsoleVariableRef CVarCadenceStateAngVelThreshold(
		TEXT("cadence.StateCache.AngVelThresholdDegS"), GCadenceStateAngVelThreshold, TEXT("Angular-velocity divergence (deg/s) that triggers a resim."), ECVF_Default);

	/** Cache and interface both carry radians/s; thresholds are degrees/s. */
	constexpr double RadToDeg = 180.0 / 3.141592653589793;

	int32 GCadenceRenderSmoothingEnable = 1;
	/** Render smoothing of game-thread corrections: the counterpart of p.RenderInterp.ErrorCorrection* for Chaos bodies, for the objects the state cache rewinds. */
	FAutoConsoleVariableRef CVarCadenceRenderSmoothingEnable(
		TEXT("cadence.RenderSmoothing.Enable"),
		GCadenceRenderSmoothingEnable,
		TEXT("Client: when a game-thread correction moves a tracked object, show the pre-correction pose plus a render-only offset that\n")
		TEXT("fades out, instead of snapping. Transform only; what follows the object, as an entity's children do, is shown with it; the simulation state is corrected at once."),
		ECVF_Default);
	float GCadenceRenderSmoothingHalfLife = 0.12f;
	FAutoConsoleVariableRef CVarCadenceRenderSmoothingHalfLife(
		TEXT("cadence.RenderSmoothing.HalfLife"), GCadenceRenderSmoothingHalfLife, TEXT("Seconds for the shown positional correction to halve."), ECVF_Default);
	float GCadenceRenderSmoothingAngularHalfLife = 0.1f;
	FAutoConsoleVariableRef CVarCadenceRenderSmoothingAngularHalfLife(
		TEXT("cadence.RenderSmoothing.AngularHalfLife"), GCadenceRenderSmoothingAngularHalfLife, TEXT("Seconds for the shown rotational correction to halve."), ECVF_Default);
	float GCadenceRenderSmoothingMinErrorCm = 0.5f;
	FAutoConsoleVariableRef CVarCadenceRenderSmoothingMinErrorCm(
		TEXT("cadence.RenderSmoothing.MinErrorCm"), GCadenceRenderSmoothingMinErrorCm, TEXT("A correction smaller than this (and than MinErrorDeg) is shown at once; a fading offset below it clears."), ECVF_Default);
	float GCadenceRenderSmoothingMinErrorDeg = 0.5f;
	FAutoConsoleVariableRef CVarCadenceRenderSmoothingMinErrorDeg(
		TEXT("cadence.RenderSmoothing.MinErrorDeg"), GCadenceRenderSmoothingMinErrorDeg, TEXT("Rotation counterpart of MinErrorCm, in degrees."), ECVF_Default);
	float GCadenceRenderSmoothingMaxErrorCm = 500.0f;
	FAutoConsoleVariableRef CVarCadenceRenderSmoothingMaxErrorCm(
		TEXT("cadence.RenderSmoothing.MaxErrorCm"), GCadenceRenderSmoothingMaxErrorCm, TEXT("A correction larger than this snaps: fading it would show the object gliding across the map. 0 or less never snaps."), ECVF_Default);
	float GCadenceRenderSmoothingMinErrorScale = 0.001f;
	FAutoConsoleVariableRef CVarCadenceRenderSmoothingMinErrorScale(
		TEXT("cadence.RenderSmoothing.MinErrorScale"), GCadenceRenderSmoothingMinErrorScale, TEXT("Scale counterpart of MinErrorCm: the largest difference on one axis, an absolute difference as cadence.StateCache.ScaleThreshold is."), ECVF_Default);
	int32 GCadenceDebugLogRenderSmoothing = 0;
	FAutoConsoleVariableRef CVarCadenceDebugLogRenderSmoothing(
		TEXT("cadence.Debug.LogRenderSmoothing"), GCadenceDebugLogRenderSmoothing, TEXT("1 = log every correction the render smoothing takes over (the jump, what was still fading, the offset shown) and every snap; 2 = also log every frame of the fade."), ECVF_Default);
	int32 GCadenceRenderSmoothingDebugDraw = 0;
	FAutoConsoleVariableRef CVarCadenceRenderSmoothingDebugDraw(
		TEXT("cadence.RenderSmoothing.Debug.Draw"), GCadenceRenderSmoothingDebugDraw, TEXT("Draw the smoothing like p.RenderInterp.DebugDraw: yellow box at the simulated pose, green box at the rendered pose, blue arrow for the offset; a red box at the simulated pose a correction landed on with a red arrow to where the mesh is still shown, standing for the fade; a red box alone on a snap."), ECVF_Default);
	float GCadenceRenderSmoothingDebugDrawZOffset = 0.0f;
	FAutoConsoleVariableRef CVarCadenceRenderSmoothingDebugDrawZOffset(
		TEXT("cadence.RenderSmoothing.Debug.DrawZOffset"), GCadenceRenderSmoothingDebugDrawZOffset, TEXT("Vertical offset of the debug draw, to lift it out of the mesh."), ECVF_Default);
	float GCadenceRenderSmoothingDebugDrawSeconds = 3.0f;
	FAutoConsoleVariableRef CVarCadenceRenderSmoothingDebugDrawSeconds(
		TEXT("cadence.RenderSmoothing.Debug.DrawSeconds"), GCadenceRenderSmoothingDebugDrawSeconds, TEXT("Seconds every debug draw element stays, so the fade leaves a trail of poses to read."), ECVF_Default);

	/** Fraction of a correction still shown Age seconds after it: each part halves by its own half-life. */
	double VisualErrorRemaining(double Age, bool bAngular)
	{
		const float HalfLifeSetting = bAngular ? GCadenceRenderSmoothingAngularHalfLife : GCadenceRenderSmoothingHalfLife;
		const double HalfLife = FMath::Max(static_cast<double>(HalfLifeSetting), 0.001);
		return FMath::Pow(0.5, Age / HalfLife);
	}

	/** The shortest rotation angle in degrees. */
	double QuatAngleDegrees(const FQuat& Rotation)
	{
		return FMath::RadiansToDegrees(2.0 * FMath::Acos(FMath::Clamp(FMath::Abs(Rotation.W), 0.0, 1.0)));
	}
}

UCadenceStateCacheSubsystem* UCadenceStateCacheSubsystem::GetActiveFor(const UWorld* World)
{
	/** Only when Cadence is running; capture/compare require the fixed-tick frame clock. */
	if (World == nullptr || !UCadenceSubsystem::IsRunning(World))
	{
		return nullptr;
	}
	return World->GetSubsystem<UCadenceStateCacheSubsystem>();
}

bool UCadenceStateCacheSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	/** Gameplay worlds only, mirrors UCadenceSubsystem. */
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

void UCadenceStateCacheSubsystem::PostInitialize()
{
	LLM_SCOPE_BYTAG(Cadence_StateCache);
	Super::PostInitialize();

	UWorld* World = GetWorld();
	if (UCadenceSubsystem* Cadence = World ? World->GetSubsystem<UCadenceSubsystem>() : nullptr)
	{
		EngagementSource = Cadence;
		EngagementChangedHandle = Cadence->OnEngagementChanged().AddUObject(this, &UCadenceStateCacheSubsystem::HandleCadenceEngagementChanged);
		HistoryBudgetChangedHandle = Cadence->OnHistoryBudgetChanged().AddUObject(this, &UCadenceStateCacheSubsystem::HandleHistoryBudgetChanged);
		PerfCounters = &Cadence->GetPerfCountersMutable();
		RefreshCapacities(*Cadence);
	}
}

void UCadenceStateCacheSubsystem::HandleCadenceEngagementChanged(bool bRunning)
{
	if (bRunning)
	{
		bWarnedAgedOut = false;
		bWarnedOfNegativeStateFrame = false;
		PastHistoryArrivalsSinceWarn = 0;
		PastHistoryMaxAgeFrames = 0;
		PastHistoryMaxAgeSteps = 0;
		PastHistoryWarnedAtSeconds = -1.0;
		if (const UCadenceSubsystem* Cadence = EngagementSource.Get())
		{
			RefreshCapacities(*Cadence);
		}
	}
	else
	{
		/** Nothing ages the offsets once the driver stops, so none may stay on a mesh. */
		ClearVisualOffsets();
		DeliverQueuedCorrectionsAtLiveState();
		WithdrawUnconfirmedPredictions();
		UntrackProviderObjects(nullptr, TEXT("Cadence disengaged"));

		/** The history's stamps belong to the precision this run latched, and the next engage may latch another, so it starts from empty slots. */
		ResetHistoryRings();
		DiscardPendingGTResims();
		/** The frames received are stamps as well, and so are the transforms kept aside for the payload stream, each the object's newest server transform: applied through its source first, since the captures they would land in went with the history. */
		ApplyTransformsAwaitingPayloadThroughSource();
		NewestReceivedServerFrame.Reset();
		NewestPayloadServerFrame = INDEX_NONE;
		NewestPayloadLandingFrame = TNumericLimits<uint64>::Max();
		NewestPayloadSeconds = 0.0;
		/** The baselines and arrival statistics belong to the run that ends; the next run judges silence from its own real states. */
		for (TPair<int32, FRegisteredSource>& Pair : Sources)
		{
			Pair.Value.LastRealSummary.Reset();
			Pair.Value.LastRealSummaryFrame = TNumericLimits<uint64>::Max();
			Pair.Value.LastRealSummaryServerFrame = INDEX_NONE;
			Pair.Value.LastRealOpaque.Reset();
			Pair.Value.LastRealOpaqueFrame = TNumericLimits<uint64>::Max();
			Pair.Value.LastRealOpaqueServerFrame = INDEX_NONE;
			Pair.Value.LastTimeoutCorrectionSummaryFrame = TNumericLimits<uint64>::Max();
			Pair.Value.LastTimeoutCorrectionOpaqueFrame = TNumericLimits<uint64>::Max();
			Pair.Value.TimeoutCorrections = 0;
			Pair.Value.SummaryArrivals = FRegisteredSource::FArrivalStats();
			Pair.Value.OpaqueArrivals = FRegisteredSource::FArrivalStats();
		}
		/** A write kept for a registration belongs to the run that ends too, so the next run's first write reads the state before it; an add stays, the object being the client's own. */
		for (TMap<TObjectKey<const UObject>, FPredictedWriteBeforeRegistration>::TIterator It = PredictedWritesBeforeRegistration.CreateIterator(); It; ++It)
		{
			It.Value().StateBefore.Reset();
			if (It.Value().AddFrame == TNumericLimits<uint64>::Max())
			{
				It.RemoveCurrent();
			}
		}
		NewestRealSummaryFrame = TNumericLimits<uint64>::Max();
		NewestRealOpaqueFrame = TNumericLimits<uint64>::Max();
		WorldSummaryLagSeconds = 0.0;
		WorldOpaqueLagSeconds = 0.0;
		SummaryCoverageTrail = FCoverageTrail();
		OpaqueCoverageTrail = FCoverageTrail();
		HeardFrameMapped = TNumericLimits<uint64>::Max();
		HeardLocalFrame = TNumericLimits<uint64>::Max();
	}
}

void UCadenceStateCacheSubsystem::DeliverQueuedCorrectionsAtLiveState()
{
	/** A world being torn down hands nothing over to the stock path. */
	const UWorld* World = GetWorld();
	if (World == nullptr || World->bIsTearingDown)
	{
		return;
	}
	/** Copied before any restore: one runs gameplay code that can queue a resim or unregister a source. */
	const TArray<FCadenceGTResimTarget> Queued = PendingGTResims;
	TArray<UObject*, TInlineAllocator<16>> Delivered;
	for (const FCadenceGTResimTarget& Target : Queued)
	{
		/** A resim queued to record captures has no state behind it that disagreed with the prediction. */
		const FRegisteredSource* Reg = Target.bRecordsCaptures ? nullptr : FindSource(Target.Object.Get());
		if (Reg == nullptr)
		{
			continue;
		}
		const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
		if (!Source.IsValid() || !Source->IsValid_GameThread() || Source->IsAttached_GameThread())
		{
			continue;
		}
		/** As the age-out: a state kept from before the first predicted write (frame 0) is no state the server sent. */
		const TOptional<FCadenceBodyState> Summary = (Reg->LastRealSummaryFrame != 0) ? Reg->LastRealSummary : TOptional<FCadenceBodyState>();
		const TArray<uint8> Opaque = (Reg->LastRealOpaqueFrame != 0) ? Reg->LastRealOpaque : TArray<uint8>();
		const bool bSummaryRestored = Summary.IsSet() && Source->RestoreState_GameThread(Summary.GetValue());
		if (!Opaque.IsEmpty())
		{
			Source->LoadOpaqueState_GameThread(Opaque);
		}
		if (bSummaryRestored || !Opaque.IsEmpty())
		{
			Source->OnRewound_GameThread();
			Delivered.Add(Target.Object.Get());
		}
	}
	if (!Delivered.IsEmpty())
	{
		RefreshOverlaps(Delivered);
		UE_CADENCE_LOG(Log, "[statecache] Cadence disengaged with %d correction(s) queued: %d source(s) took the last state the server sent for them.", Queued.Num(), Delivered.Num());
	}
}

void UCadenceStateCacheSubsystem::WithdrawUnconfirmedPredictions()
{
	const UWorld* World = GetWorld();
	/** As the timeout: with client prediction off no last real state follows the server, so none may be put back. */
	if (GCadenceStateMispredictTimeoutEnable == 0 || !UCadenceSubsystem::IsClientPredictionEnabled() || World == nullptr || World->bIsTearingDown
		|| World->GetNetMode() != NM_Client)
	{
		return;
	}
	/** Ids, not entries: a restore runs gameplay code that can register or unregister a source. */
	TArray<int32> SourceIds;
	Sources.GetKeys(SourceIds);
	int32 NumWithdrawn = 0;
	TArray<UObject*, TInlineAllocator<16>> Withdrawn;
	for (const int32 SourceId : SourceIds)
	{
		for (const bool bOpaque : { false, true })
		{
			const FRegisteredSource* Reg = Sources.Find(SourceId);
			if (Reg == nullptr)
			{
				continue;
			}
			const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
			/** The conditions CorrectTimedOutPredictions puts on a channel, less its wait: a state the server sent (no frame: the default state of an object predicted code created), a source the server sends on change, and for a summary a predicted write since that state. */
			const uint64 RealFrame = bOpaque ? Reg->LastRealOpaqueFrame : Reg->LastRealSummaryFrame;
			/** A transform that waits for the payload stream is applied through its source right after this. */
			if (!bOpaque && HasTransformAwaitingPayload(TrackedObjectsById.FindRef(SourceId).Get()))
			{
				continue;
			}
			if (!Source.IsValid() || RealFrame == TNumericLimits<uint64>::Max() || (bOpaque ? Reg->LastRealOpaque.IsEmpty() : !Reg->LastRealSummary.IsSet())
				|| !Source->IsValid_GameThread() || Source->IsAttached_GameThread() || Source->IsServerStateInFlight_GameThread() || (!bOpaque && !Source->HasPredictedWriteSince_GameThread(RealFrame)))
			{
				continue;
			}
			const ECadenceServerSends ServerSends = Source->GetServerSends_GameThread();
			const bool bHeardTwice = (bOpaque ? Reg->OpaqueArrivals : Reg->SummaryArrivals).Count >= 2;
			if (ServerSends == ECadenceServerSends::Never || (ServerSends == ECadenceServerSends::Unknown && !bHeardTwice))
			{
				continue;
			}
			if (bOpaque)
			{
				const TArray<uint8> Real = Reg->LastRealOpaque;
				TArray<uint8> Live;
				Source->SaveOpaqueState_GameThread(Live);
				if (Source->OpaqueStatesMatch_GameThread(Live, Real))
				{
					continue;
				}
				Source->LoadOpaqueState_GameThread(Real);
			}
			else
			{
				const FCadenceBodyState Real = Reg->LastRealSummary.GetValue();
				FCadenceBodyState Live;
				if (!Source->ReadState_GameThread(Live) || !SummaryLeftBaseline(*Source, Live, Real) || !Source->RestoreState_GameThread(Real))
				{
					continue;
				}
			}
			Source->OnRewound_GameThread();
			++NumWithdrawn;
			Withdrawn.AddUnique(TrackedObjectsById.FindRef(SourceId).Get());
		}
	}
	Withdrawn.Remove(nullptr);
	RefreshOverlaps(Withdrawn);
	if (NumWithdrawn > 0)
	{
		UE_CADENCE_LOG(Log, "[statecache] Cadence disengaged: %d predicted state(s) the server had not confirmed were put back on the last state it sent.", NumWithdrawn);
	}
}

void UCadenceStateCacheSubsystem::ResetHistoryRings()
{
	for (TPair<int32, FRegisteredSource>& Pair : Sources)
	{
		Pair.Value.Ring.Slots.Empty();
		Pair.Value.Ring.DependentTransforms.Empty();
		Pair.Value.Ring.bHasLandedSummary = false;
	}
	FrameMetas.Empty();
	CapturePoints.Empty();
	MappedServerFrame = INDEX_NONE;
	HeardFrameMapped = TNumericLimits<uint64>::Max();
	HeardLocalFrame = TNumericLimits<uint64>::Max();
	++HistoryGeneration;
}

void UCadenceStateCacheSubsystem::SetVisualErrorActive(FRegisteredSource& Reg, bool bActive)
{
	if (Reg.bVisualErrorActive != bActive)
	{
		NumVisualOffsetsActive += bActive ? 1 : -1;
		Reg.bVisualErrorActive = bActive;
	}
}

void UCadenceStateCacheSubsystem::ClearVisualOffset(FRegisteredSource& Reg)
{
	if (!Reg.bVisualErrorActive)
	{
		return;
	}
	SetVisualErrorActive(Reg, false);
	Reg.VisualBeforeCorrection.Reset();
	if (Reg.Source.IsValid() && Reg.Source->IsValid_GameThread())
	{
		Reg.Source->SetVisualOffset_GameThread(nullptr, nullptr, nullptr);
	}
}

void UCadenceStateCacheSubsystem::ClearVisualOffsets()
{
	for (TPair<int32, FRegisteredSource>& Pair : Sources)
	{
		ClearVisualOffset(Pair.Value);
	}
}

void UCadenceStateCacheSubsystem::Deinitialize()
{
	if (UCadenceSubsystem* Cadence = EngagementSource.Get())
	{
		Cadence->OnEngagementChanged().Remove(EngagementChangedHandle);
		Cadence->OnHistoryBudgetChanged().Remove(HistoryBudgetChangedHandle);
	}
	EngagementSource.Reset();
	EngagementChangedHandle.Reset();
	HistoryBudgetChangedHandle.Reset();
	PerfCounters = nullptr;
	TrackingProviders.Reset();
	ProviderTrackedObjects.Reset();

	ClearVisualOffsets();
	Sources.Reset();
	++RegistryGeneration;
	CapturePoints.Empty();
	ObjectToSourceId.Reset();
	TrackedObjectsById.Reset();
	PendingGTResims.Reset();
	PendingGTResimIndex.Reset();
	PendingRegistrations.Reset();
	PendingUnregistrations.Reset();
	bResimInProgress = false;

	Super::Deinitialize();
}

int32 UCadenceStateCacheSubsystem::GetRingCapacity() const
{
	return CachedRingCapacity;
}

int32 UCadenceStateCacheSubsystem::GetFrameRecordCapacity() const
{
	return CachedFrameRecordCapacity;
}

void UCadenceStateCacheSubsystem::HandleHistoryBudgetChanged()
{
	if (const UCadenceSubsystem* Cadence = EngagementSource.Get())
	{
		RefreshCapacities(*Cadence);
	}
	/** The held captures were spaced and stamped for the step that was latched, and a capacity left equal would keep them: the history starts over with the budget. */
	ResetHistoryRings();
	bWarnedAgedOut = false;
	PastHistoryArrivalsSinceWarn = 0;
	PastHistoryMaxAgeFrames = 0;
	PastHistoryMaxAgeSteps = 0;
	PastHistoryWarnedAtSeconds = -1.0;
}

void UCadenceStateCacheSubsystem::RefreshCapacities(const UCadenceSubsystem& Cadence)
{
	const UE::Cadence::FCadenceHistoryBudget& Budget = Cadence.GetHistoryBudget();
	CachedRingCapacity = FMath::Min(Budget.StateSlots, Budget.FrameRecords);
	CachedFrameRecordCapacity = Budget.FrameRecords;
	CachedCaptureSpacingSeconds = Budget.CaptureSpacingSeconds;
}

double UCadenceStateCacheSubsystem::GetHistoryHeldSeconds() const
{
	if (!FrameMetas.HasAny())
	{
		return 0.0;
	}
	const FCadenceFrameMeta* Newest = FrameMetas.Find(FrameMetas.Newest());
	/** From the oldest frame a rewind can restore, whichever ring bounds it; its slot may already hold the live frame's stamp, so the one after it is the oldest clock then. */
	const uint64 OldestRestorable = GetOldestRestorableFrame(FrameMetas.Newest());
	const FCadenceFrameMeta* Oldest = FrameMetas.Find(OldestRestorable);
	if (Oldest == nullptr)
	{
		Oldest = FrameMetas.Find(OldestRestorable + 1);
	}
	return (Newest != nullptr && Oldest != nullptr) ? FMath::Max(0.0, Newest->TimeSeconds - Oldest->TimeSeconds) : 0.0;
}

int32 UCadenceStateCacheSubsystem::RegisterSource(TSharedRef<ICadenceStateSource> Source, UObject* Object)
{
	LLM_SCOPE_BYTAG(Cadence_StateCache);
	check(IsInGameThread());

	/** Refuse attached sources: a source restored against a parent it does not rewind with fights the parent instead of converging. */
	if (Source->IsAttached_GameThread())
	{
		UE_CADENCE_LOG(Warning, "[statecache] REFUSED to track '%ls': it is attached to a parent it is not rewound with, so it cannot be restored coherently. Detach it, or track the parent instead.",
			*Source->GetDebugName());
		return INDEX_NONE;
	}

	/** An explicit registration replaces a provider's one for the same object; SyncTrackedObjects then leaves the object alone. */
	if (Object != nullptr)
	{
		FProviderTrackedObject ProviderTracked;
		if (ProviderTrackedObjects.RemoveAndCopyValue(TObjectKey<const UObject>(Object), ProviderTracked) && ProviderTracked.SourceId != INDEX_NONE)
		{
			UnregisterSource(ProviderTracked.SourceId);
		}

		/** Registering an already-tracked object replaces its source, so it is never captured and rewound twice. */
		const int32 ExistingSourceId = FindSourceIdForObject(Object);
		if (ExistingSourceId != INDEX_NONE)
		{
			UnregisterSource(ExistingSourceId);
		}
	}

	const int32 SourceId = NextSourceId++;
	if (bResimInProgress)
	{
		/** The replace rule also covers a registration still queued from earlier in this resim. */
		if (Object != nullptr)
		{
			PendingRegistrations.RemoveAll([Object](const FPendingRegistration& Queued)
			{
				return Queued.bHasObject && Queued.Object.Get() == Object;
			});
		}

		FPendingRegistration& Pending = PendingRegistrations.AddDefaulted_GetRef();
		Pending.SourceId = SourceId;
		Pending.Source = Source;
		Pending.Object = Object;
		Pending.bHasObject = (Object != nullptr);
		return SourceId;
	}

	AddSource(SourceId, Source, Object);
	return SourceId;
}

void UCadenceStateCacheSubsystem::AddSource(int32 SourceId, const TSharedRef<ICadenceStateSource>& Source, UObject* Object)
{
	LLM_SCOPE_BYTAG(Cadence_StateCache);
	FRegisteredSource& Reg = Sources.Add(SourceId);
	++RegistryGeneration;
	Reg.Source = Source;
	bOrderedSourcesDirty = true;
	if (Object != nullptr)
	{
		Reg.bTracked = true;
		ObjectToSourceId.Add(TObjectKey<const UObject>(Object), SourceId);
		TrackedObjectsById.Add(SourceId, Object);

		FPredictedWriteBeforeRegistration Kept;
		const bool bWrittenBeforeRegistration = PredictedWritesBeforeRegistration.RemoveAndCopyValue(TObjectKey<const UObject>(Object), Kept);
		if (bWrittenBeforeRegistration)
		{
			Source->MarkWrittenByPrediction_GameThread(Kept.Frame);
			if (Kept.AddFrame != TNumericLimits<uint64>::Max())
			{
				/** The server holds no state for an object it has not added: a timeout correction falls back on the default state the object read as before the add. */
				Reg.LastRealSummary = FCadenceBodyState();
				if (CapturePoints.HasAny())
				{
					/**
					 * The captures after the add were taken before this registration, with no source to read:
					 * they take what the object holds now, read as a capture reads it.
					 * Into locals, not the capture's scratch members: a source's callout during a capture can register a source.
					 */
					FCadenceBodyState Summary;
					TArray<uint8> Opaque;
					const bool bRead = CapturePoints.NewestFrame() > Kept.AddFrame && Source->ReadState_GameThread(Summary);
					if (bRead)
					{
						Source->SaveOpaqueState_GameThread(Opaque);
					}
					/** Looked up again: the source's callouts may have registered or unregistered sources, which moves or frees the slot. */
					if (FRegisteredSource* Current = Sources.Find(SourceId))
					{
						/** Before the add the object read as the default state: a rewind to a capture up to the add frame restores it. */
						for (int64 Ordinal = CapturePoints.Oldest(); Ordinal <= CapturePoints.Newest(); ++Ordinal)
						{
							const uint64 Frame = CapturePoints.PointAt(Ordinal)->Frame;
							if (Frame <= Kept.AddFrame)
							{
								WriteSlotAtOrdinal(Current->Ring, Ordinal, Frame, FCadenceBodyState(), TArray<uint8>());
							}
							else if (bRead)
							{
								WriteSlotAtOrdinal(Current->Ring, Ordinal, Frame, Summary, Opaque);
							}
						}
						/**
						 * Written again before this registration, the object went through states the one read here cannot stand for:
						 * a replay from the capture at or before the add records each frame's own.
						 * Nothing disagreed with the prediction, so that replay corrects nothing if it ages out, and the fill stands.
						 */
						const uint64 RecordFromFrame = FreshFrameAtOrBefore(Kept.AddFrame);
						if (bRead && Kept.bWrittenAfterAdd && RecordFromFrame != TNumericLimits<uint64>::Max())
						{
							FCadenceGTResimTarget Recording;
							Recording.Object = Object;
							Recording.LocalFrame = RecordFromFrame;
							Recording.bResimsInput = true;
							Recording.bRecordsCaptures = true;
							QueueGTResim(Recording);
						}
					}
				}
			}
		}
		SeedServerState(SourceId, bWrittenBeforeRegistration ? &Kept : nullptr);
	}
}

void UCadenceStateCacheSubsystem::SeedServerState(int32 SourceId, const FPredictedWriteBeforeRegistration* Kept)
{
	const UWorld* World = GetWorld();
	const FRegisteredSource* Reg = Sources.Find(SourceId);
	/** An object a predicted add created has the default state for its last real one, set where it registers. */
	if (World == nullptr || World->GetNetMode() != NM_Client || Reg == nullptr || !Reg->Source.IsValid() || (Kept != nullptr && Kept->AddFrame != TNumericLimits<uint64>::Max()))
	{
		return;
	}
	/** Held by value: the source's code can edit the registry. */
	const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
	if (Source->GetServerSends_GameThread() != ECadenceServerSends::OnChange)
	{
		return;
	}
	TOptional<FCadenceBodyState> Summary;
	TArray<uint8> Opaque;
	Source->ReadServerState_GameThread(Summary, Opaque);
	/** A write came before this registration: what the source holds now is that prediction, and only the state kept from before it is the server's. */
	if (Kept != nullptr)
	{
		Summary = (Source->GetComparedFields() != ECadenceStateFields::None) ? Kept->StateBefore : TOptional<FCadenceBodyState>();
	}
	if (FRegisteredSource* Current = Sources.Find(SourceId))
	{
		/** Frame 0: any state the server sends is newer and takes its place, and predicted code has written the source since from its first write on. */
		if (Summary.IsSet() && !Current->LastRealSummary.IsSet())
		{
			Current->LastRealSummary = Summary;
			Current->LastRealSummaryFrame = 0;
			Current->LastRealSummaryServerFrame = INDEX_NONE;
		}
		if (!Opaque.IsEmpty() && Current->LastRealOpaque.IsEmpty())
		{
			Current->LastRealOpaque = MoveTemp(Opaque);
			Current->LastRealOpaqueFrame = 0;
			Current->LastRealOpaqueServerFrame = INDEX_NONE;
		}
	}
}

int32 UCadenceStateCacheSubsystem::RegisterActorSource(AActor* Actor)
{
	LLM_SCOPE_BYTAG(Cadence_StateCache);
	/** The owner of an autonomous actor gets no replicated movement and Cadence sends no state itself, so the built-in source would leave it uncorrected. */
	if (Actor != nullptr && Actor->GetLocalRole() == ROLE_AutonomousProxy)
	{
		UE_CADENCE_LOG(Warning, "[statecache] RegisterActorSource refused %ls: its owning client receives no state for it. Register a source with RegisterSource and hand its server states to TryConsumeAuthoritativeState.", *GetNameSafe(Actor));
		return INDEX_NONE;
	}
	return RegisterSource(MakeShared<FCadenceActorStateSource>(Actor), Actor);
}

void UCadenceStateCacheSubsystem::UnregisterSource(int32 SourceId)
{
	check(IsInGameThread());

	if (bResimInProgress)
	{
		const int32 NumPendingRemoved = PendingRegistrations.RemoveAll([SourceId](const FPendingRegistration& Pending) { return Pending.SourceId == SourceId; });
		if (NumPendingRemoved == 0)
		{
			LLM_SCOPE_BYTAG(Cadence_StateCache);
			PendingUnregistrations.AddUnique(SourceId);
		}
		return;
	}

	RemoveSource(SourceId);
}

void UCadenceStateCacheSubsystem::AddTrackingProvider(ICadenceTrackingProvider* Provider)
{
	LLM_SCOPE_BYTAG(Cadence_StateCache);
	check(IsInGameThread());
	if (Provider != nullptr)
	{
		TrackingProviders.AddUnique(Provider);
	}
}

void UCadenceStateCacheSubsystem::RemoveTrackingProvider(ICadenceTrackingProvider* Provider)
{
	check(IsInGameThread());
	if (Provider != nullptr && TrackingProviders.Remove(Provider) > 0)
	{
		UntrackProviderObjects(Provider, TEXT("provider removed"));
	}
}

bool UCadenceStateCacheSubsystem::TrackPredictedState(UObject* Object, IReplicatedMovementHandler::EPredictedAccess Access)
{
	check(IsInGameThread());
	if (Object == nullptr)
	{
		return false;
	}

	/**
	 * A handler scanning many entities would track them all,
	 * a ring each: the reads can be turned off, the writes always count.
	 */
	if (Access == IReplicatedMovementHandler::EPredictedAccess::Read && GCadenceStateCacheTrackPredictedReads == 0)
	{
		return false;
	}

	/** An add is a write too, the one that created the object. */
	const bool bAdd = Access == IReplicatedMovementHandler::EPredictedAccess::Add;
	if (bAdd || Access == IReplicatedMovementHandler::EPredictedAccess::Write)
	{
		const uint64 Frame = UCadenceSubsystem::GetCadenceFrameNumber(GetWorld());
		if (FRegisteredSource* Reg = FindSource(Object))
		{
			Reg->Source->MarkWrittenByPrediction_GameThread(Frame);
		}
		else
		{
			/**
			 * The write that gets an object tracked lands before its source exists:
			 * kept for the registration a provider's next gather brings.
			 */
			LLM_SCOPE_BYTAG(Cadence_StateCache);
			const TObjectKey<const UObject> Key(Object);
			bTrackingSyncRequested |= !PredictedWritesBeforeRegistration.Contains(Key);
			/** The first write to an object that was there before finds it as the server left it: read now, before the write lands. */
			TOptional<FCadenceBodyState> StateBefore;
			if (!bAdd && !PredictedWritesBeforeRegistration.Contains(Key))
			{
				const TArray<ICadenceTrackingProvider*, TInlineAllocator<4>> ReadProviders(TrackingProviders);
				FCadenceBodyState Read;
				for (const ICadenceTrackingProvider* Provider : ReadProviders)
				{
					if (Provider->ReadUntrackedState_GameThread(*Object, Read))
					{
						StateBefore = Read;
						break;
					}
				}
			}
			FPredictedWriteBeforeRegistration& Kept = PredictedWritesBeforeRegistration.FindOrAdd(Key);
			Kept.Frame = FMath::Max(Kept.Frame, Frame);
			if (StateBefore.IsSet())
			{
				Kept.StateBefore = StateBefore;
			}
			if (bAdd)
			{
				Kept.AddFrame = Frame;
			}
			else if (Kept.AddFrame != TNumericLimits<uint64>::Max())
			{
				Kept.bWrittenAfterAdd = true;
			}
		}
	}

	/** Copied: a provider callout may add or remove providers. */
	const TArray<ICadenceTrackingProvider*, TInlineAllocator<4>> Providers(TrackingProviders);
	for (ICadenceTrackingProvider* Provider : Providers)
	{
		Provider->TrackPredictedState_GameThread(*Object);
	}

	return true;
}

void UCadenceStateCacheSubsystem::UntrackProviderObjects(const ICadenceTrackingProvider* Provider, const TCHAR* Reason)
{
	const bool bLog = GCadenceDebugLogStateCache != 0;
	for (TMap<TObjectKey<const UObject>, FProviderTrackedObject>::TIterator It = ProviderTrackedObjects.CreateIterator(); It; ++It)
	{
		if (Provider == nullptr || It.Value().Provider == Provider)
		{
			if (bLog)
			{
				UE_CADENCE_LOG(Log, "[statecache] auto-tracking of '%ls' ended (source %d): %ls", *GetNameSafe(It.Key().ResolveObjectPtr()), It.Value().SourceId, Reason);
			}
			if (It.Value().SourceId != INDEX_NONE)
			{
				UnregisterSource(It.Value().SourceId);
			}
			It.RemoveCurrent();
		}
	}
}

void UCadenceStateCacheSubsystem::RequestTrackingSync()
{
	bTrackingSyncRequested = true;
}

void UCadenceStateCacheSubsystem::SyncTrackedObjectsIfRequested()
{
	if (bTrackingSyncRequested)
	{
		SyncTrackedObjects();
	}
}

void UCadenceStateCacheSubsystem::SyncTrackedObjects()
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope SyncScope(PerfCounters, UE::Cadence::EPerfPhase::SyncTracked);

	/** Registry changes mid-replay are deferred anyway; the next outer frame re-diffs. */
	if (bResimInProgress)
	{
		return;
	}
	bTrackingSyncRequested = false;

	LLM_SCOPE_BYTAG(Cadence_StateCache);
	const bool bLog = GCadenceDebugLogStateCache != 0;
	UWorld* World = GetWorld();

	/** A write to an object no provider offers stays pending no longer than the history it could have marked. */
	const uint64 HeadFrame = UCadenceSubsystem::GetCadenceFrameNumber(World);
	for (TMap<TObjectKey<const UObject>, FPredictedWriteBeforeRegistration>::TIterator It = PredictedWritesBeforeRegistration.CreateIterator(); It; ++It)
	{
		if (HeadFrame > It.Value().Frame + static_cast<uint64>(GetFrameRecordCapacity()))
		{
			It.RemoveCurrent();
		}
	}

	TSet<TObjectKey<const UObject>>& Offered = SyncOffered;
	TArray<FCadenceTrackedCandidate>& Candidates = SyncCandidates;
	Offered.Reset();
	Candidates.Reset();
	if (World != nullptr)
	{
		/** Copied: a provider callout may add or remove providers. */
		const TArray<ICadenceTrackingProvider*> Providers = TrackingProviders;
		for (ICadenceTrackingProvider* Provider : Providers)
		{
			Candidates.Reset();
			Provider->GatherTracked_GameThread(*World, Candidates);

			for (FCadenceTrackedCandidate& Candidate : Candidates)
			{
				UObject* Object = Candidate.CorrelationObject;
				if (Object == nullptr || !Candidate.MakeSource)
				{
					continue;
				}

				const TObjectKey<const UObject> Key(Object);
				bool bAlreadyOffered = false;
				Offered.Add(Key, &bAlreadyOffered);

				/** Already ours, offered twice this frame, or explicitly registered by its owner. */
				if (bAlreadyOffered || ProviderTrackedObjects.Contains(Key) || IsTracked(Object))
				{
					continue;
				}

				const TSharedRef<ICadenceStateSource> Source = Candidate.MakeSource();
				FProviderTrackedObject Tracked;
				Tracked.Provider = Provider;
				Tracked.SourceId = RegisterSource(Source, Object);
				ProviderTrackedObjects.Add(Key, Tracked);
				if (bLog)
				{
					UE_CADENCE_LOG(Log, "[statecache] auto-tracking '%ls' (source %d)", *Source->GetDebugName(), Tracked.SourceId);
				}
			}
		}
	}

	for (TMap<TObjectKey<const UObject>, FProviderTrackedObject>::TIterator It = ProviderTrackedObjects.CreateIterator(); It; ++It)
	{
		if (Offered.Contains(It.Key()))
		{
			continue;
		}
		if (bLog)
		{
			UE_CADENCE_LOG(Log, "[statecache] auto-tracking of '%ls' ended (source %d): no longer offered", *GetNameSafe(It.Key().ResolveObjectPtr()), It.Value().SourceId);
		}
		if (It.Value().SourceId != INDEX_NONE)
		{
			UnregisterSource(It.Value().SourceId);
		}
		It.RemoveCurrent();
	}
}

void UCadenceStateCacheSubsystem::SetResimInProgress(bool bInProgress)
{
	check(IsInGameThread());
	ensureMsgf(bResimInProgress != bInProgress, TEXT("Cadence state cache resim bracket %s twice"), bInProgress ? TEXT("opened") : TEXT("closed"));
	bResimInProgress = bInProgress;
	if (bResimInProgress)
	{
		return;
	}

	/**
	 * A replay that ended short of the present left its sources on a capture's dependent: each takes its own back.
	 * Ids first, as a source taking one back can edit the registry.
	 */
	TArray<int32, TInlineAllocator<16>> RestoredSourceIds;
	for (const TPair<int32, FRegisteredSource>& Pair : Sources)
	{
		if (Pair.Value.bDependentTransformRestored)
		{
			RestoredSourceIds.Add(Pair.Key);
		}
	}
	for (const int32 SourceId : RestoredSourceIds)
	{
		RestoreLiveDependentTransform(SourceId);
	}

	/** Registrations first, in request order, so an add-then-remove requested during the resim nets out. */
	TArray<FPendingRegistration> Registrations = MoveTemp(PendingRegistrations);
	PendingRegistrations.Reset();
	for (const FPendingRegistration& Pending : Registrations)
	{
		UObject* Object = Pending.Object.Get();
		if (Pending.Source.IsValid() && (!Pending.bHasObject || Object != nullptr))
		{
			AddSource(Pending.SourceId, Pending.Source.ToSharedRef(), Object);
		}
	}

	TArray<int32> Unregistrations = MoveTemp(PendingUnregistrations);
	PendingUnregistrations.Reset();
	for (const int32 SourceId : Unregistrations)
	{
		RemoveSource(SourceId);
	}
}

void UCadenceStateCacheSubsystem::RemoveSource(int32 SourceId)
{
	/** A render offset must not outlive the registration that ages it. */
	if (FRegisteredSource* Reg = Sources.Find(SourceId))
	{
		ClearVisualOffset(*Reg);
	}

	/** Resolve object before unregistering to drop any queued GT resim (unregistered-source rewind would corrupt its state). */
	if (const TWeakObjectPtr<UObject>* TrackedObject = TrackedObjectsById.Find(SourceId))
	{
		const UObject* RemovedObject = TrackedObject->Get();
		/** A transform kept aside for the payload stream is the object's newest server transform: applied while the source is still here, so the object does not stay at the write before it; the resim it waits for is dropped below. */
		if (RemovedObject != nullptr)
		{
			ApplyTransformsAwaitingPayloadThroughSource(RemovedObject);
		}
		/**
		 * A correction dropped here never reaches the object,
		 * which keeps its local state until replication delivers that write or a later one.
		 * The frame it landed still counts as received, lifetime not being handled yet,
		 * and goes on ordering later payload copies.
		 */
		if (PendingGTResims.RemoveAll([RemovedObject](const FCadenceGTResimTarget& Target)
		{
			/** Also drops entries whose object already died (Get() == nullptr on both sides). */
			return Target.Object.Get() == RemovedObject;
		}) > 0)
		{
			RebuildPendingGTResimIndex();
		}
	}

	Sources.Remove(SourceId);
	++RegistryGeneration;
	TrackedObjectsById.Remove(SourceId);
	bOrderedSourcesDirty = true;
	for (TMap<TObjectKey<const UObject>, int32>::TIterator It = ObjectToSourceId.CreateIterator(); It; ++It)
	{
		if (It.Value() == SourceId)
		{
			It.RemoveCurrent();
		}
	}
}

bool UCadenceStateCacheSubsystem::HoldsSlotAtFrame(const UObject* Object, uint64 Frame) const
{
	check(IsInGameThread());
	const int32 SourceId = FindSourceIdForObject(Object);
	const FRegisteredSource* Reg = Sources.Find(SourceId);
	if (Reg == nullptr || !Reg->bTracked || !Reg->Source.IsValid())
	{
		return false;
	}
	/** The sources RewindAllToFrame restores: one that went invalid or was attached since its slot was written is left alone there. Looked up again after the callouts, which can edit the registry. */
	const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
	if (!Source->IsValid_GameThread() || Source->IsAttached_GameThread())
	{
		return false;
	}
	Reg = Sources.Find(SourceId);
	if (Reg == nullptr)
	{
		return false;
	}
	/** As RewindAllToFrame looks a slot up: a played-back source starts from its latest landed state at or before the frame. */
	FSourceRing& Ring = const_cast<FSourceRing&>(Reg->Ring);
	return (IsPlayedBack(*Reg) ? FindPlaybackSlot(Ring, Frame) : FindSlot(Ring, Frame)) != nullptr;
}

bool UCadenceStateCacheSubsystem::IsTracked(const UObject* Object) const
{
	return Object != nullptr && ObjectToSourceId.Contains(TObjectKey<const UObject>(Object));
}

bool UCadenceStateCacheSubsystem::IsTrackedBy(const UObject* Object, const ICadenceStateSource& Source) const
{
	const FRegisteredSource* Reg = Sources.Find(FindSourceIdForObject(Object));
	return Reg != nullptr && Reg->Source.Get() == &Source;
}

UCadenceStateCacheSubsystem::FSourceRing* UCadenceStateCacheSubsystem::FindRing(int32 SourceId)
{
	if (FRegisteredSource* Reg = Sources.Find(SourceId))
	{
		return &Reg->Ring;
	}
	return nullptr;
}

UCadenceStateCacheSubsystem::FStateFrameEntry* UCadenceStateCacheSubsystem::SlotAtOrdinal(FSourceRing& Ring, int64 Ordinal, uint64 Frame)
{
	if (Ordinal == INDEX_NONE || Ring.Slots.IsEmpty())
	{
		return nullptr;
	}
	FStateFrameEntry& Slot = Ring.Slots[Ordinal % static_cast<int64>(Ring.Slots.Num())];
	return (Slot.Frame == Frame) ? &Slot : nullptr;
}

const FCadenceSourceState* UCadenceStateCacheSubsystem::ReadEntry(const FSourceRing& Ring, uint64 Frame) const
{
	const FStateFrameEntry* Slot = FindLandingSlot(Ring, Frame);
	return Slot ? &Slot->State : nullptr;
}

UCadenceStateCacheSubsystem::FStateFrameEntry* UCadenceStateCacheSubsystem::FindSlot(FSourceRing& Ring, uint64 Frame) const
{
	return SlotAtOrdinal(Ring, CapturePoints.FindOrdinal(Frame), Frame);
}

const UCadenceStateCacheSubsystem::FStateFrameEntry* UCadenceStateCacheSubsystem::FindSlot(const FSourceRing& Ring, uint64 Frame) const
{
	return SlotAtOrdinal(const_cast<FSourceRing&>(Ring), CapturePoints.FindOrdinal(Frame), Frame);
}

const UCadenceStateCacheSubsystem::FStateFrameEntry* UCadenceStateCacheSubsystem::FindLandingSlot(const FSourceRing& Ring, uint64 Frame) const
{
	const int64 Ordinal = CapturePoints.FindLandingOrdinal(Frame);
	return (Ordinal != INDEX_NONE) ? SlotAtOrdinal(const_cast<FSourceRing&>(Ring), Ordinal, CapturePoints.PointAt(Ordinal)->Frame) : nullptr;
}

const UCadenceStateCacheSubsystem::FStateFrameEntry* UCadenceStateCacheSubsystem::FindPlaybackSlot(FSourceRing& Ring, uint64 Frame) const
{
	const int64 Ordinal = CapturePoints.FindOrdinal(Frame);
	const FStateFrameEntry* Slot = SlotAtOrdinal(Ring, Ordinal, Frame);
	if (Slot == nullptr || IsLandedSlot(*Slot) || !Ring.bHasLandedSummary)
	{
		return Slot;
	}
	/** Nothing in the replay produces this state: the server's latest landed state at or before Frame stands for it, held across the captures it did not land in. */
	for (int64 Earlier = Ordinal - 1; Earlier != INDEX_NONE && Earlier >= CapturePoints.Oldest(); --Earlier)
	{
		const FStateFrameEntry* Landed = SlotAtOrdinal(Ring, Earlier, CapturePoints.PointAt(Earlier)->Frame);
		if (Landed != nullptr && IsLandedSlot(*Landed))
		{
			return Landed;
		}
	}
	return Slot;
}

uint64 UCadenceStateCacheSubsystem::OldestRestorableFrameHeld() const
{
	const uint64 Newest = CapturePoints.NewestFrame();
	return (Newest == TNumericLimits<uint64>::Max()) ? 0 : GetOldestRestorableFrame(Newest);
}

bool UCadenceStateCacheSubsystem::IsPlayedBack(const FRegisteredSource& Reg) const
{
	/** Any predicted write within the held captures makes the source the replay's, the frames it did not write included. */
	return !Reg.Source->HasPredictedWriteSince_GameThread(OldestRestorableFrameHeld());
}

void UCadenceStateCacheSubsystem::WriteSlotAtOrdinal(FSourceRing& Ring, int64 Ordinal, uint64 Frame, const FCadenceBodyState& Summary, const TArray<uint8>& Opaque)
{
	if (Ordinal == INDEX_NONE)
	{
		return;
	}
	if (Ring.Slots.Num() != CapturePoints.Capacity())
	{
		Ring.Slots.Reset();
		Ring.Slots.SetNum(CapturePoints.Capacity());
	}
	FStateFrameEntry& Slot = Ring.Slots[Ordinal % static_cast<int64>(Ring.Slots.Num())];
	Slot.Frame = Frame;
	Slot.State.Summary = Summary;
	Slot.State.Opaque = Opaque;
	Slot.SummaryProvenance = ECadenceProvenance::Predicted;
	Slot.bSummaryDiverged = false;
	Slot.OpaqueProvenance = ECadenceProvenance::Predicted;
	Slot.PredictedSummary.Reset();
	Slot.PredictedOpaque.Reset();
	Slot.bPredictedSummaryCorrected = false;
	Slot.bPredictedOpaqueCorrected = false;
	Slot.SummaryCarried = ECadenceStateFields::None;
	Slot.bSummaryBeforeSpan = false;
	Slot.FoldedJudgeOpaque.Reset();
	Slot.bOpaqueMatched = true;
	Slot.AuthoritativeStamp = INDEX_NONE;
	Slot.SummaryServerFrame = INDEX_NONE;
	Slot.OpaqueServerFrame = INDEX_NONE;
}

void UCadenceStateCacheSubsystem::WriteDependentTransform(FSourceRing& Ring, int64 Ordinal, uint64 Frame, const FCadenceDependentTransform* Dependent)
{
	/** A source that never named a dependent keeps no entries. */
	if (Ordinal == INDEX_NONE || (Dependent == nullptr && Ring.DependentTransforms.IsEmpty()))
	{
		return;
	}
	if (Ring.DependentTransforms.Num() != CapturePoints.Capacity())
	{
		const bool bFirstNamed = Ring.DependentTransforms.IsEmpty();
		Ring.DependentTransforms.Reset();
		Ring.DependentTransforms.SetNum(CapturePoints.Capacity());
		/** The source named none at the captures it holds from before: a replay behind this one hands it that. */
		for (int64 Earlier = CapturePoints.Oldest(); bFirstNamed && Earlier <= CapturePoints.Newest(); ++Earlier)
		{
			const uint64 EarlierFrame = CapturePoints.PointAt(Earlier)->Frame;
			if (SlotAtOrdinal(Ring, Earlier, EarlierFrame) != nullptr)
			{
				Ring.DependentTransforms[Earlier % static_cast<int64>(Ring.DependentTransforms.Num())].Frame = EarlierFrame;
			}
		}
	}
	FDependentTransform& Entry = Ring.DependentTransforms[Ordinal % static_cast<int64>(Ring.DependentTransforms.Num())];
	Entry.Frame = Frame;
	Entry.bNamed = Dependent != nullptr;
	if (Dependent != nullptr)
	{
		static_cast<FCadenceDependentTransform&>(Entry) = *Dependent;
	}
}

const UCadenceStateCacheSubsystem::FDependentTransform* UCadenceStateCacheSubsystem::FindDependentTransform(const FSourceRing& Ring, int64 Ordinal, uint64 Frame)
{
	if (Ordinal == INDEX_NONE || Ring.DependentTransforms.IsEmpty())
	{
		return nullptr;
	}
	const FDependentTransform& Entry = Ring.DependentTransforms[Ordinal % static_cast<int64>(Ring.DependentTransforms.Num())];
	return (Entry.Frame == Frame) ? &Entry : nullptr;
}

void UCadenceStateCacheSubsystem::RestoreDependentTransform(int32 SourceId, int64 Ordinal, uint64 Frame, uint64 LiveSlotFrame)
{
	/** The live slot is the present: the source's own dependent, whatever the newest capture recorded. */
	if (Frame == LiveSlotFrame)
	{
		RestoreLiveDependentTransform(SourceId);
		return;
	}
	FRegisteredSource* Reg = Sources.Find(SourceId);
	if (Reg == nullptr || GCadenceStateCacheRestoreDependentTransforms == 0 || !Reg->Source.IsValid())
	{
		return;
	}
	const FDependentTransform* Recorded = FindDependentTransform(Reg->Ring, Ordinal, Frame);
	if (Recorded == nullptr)
	{
		return;
	}
	Reg->bDependentTransformRestored = true;
	/** Copied before the callout: handing a dependent back can run gameplay that edits the registry. */
	const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
	const bool bNamed = Recorded->bNamed;
	const FCadenceDependentTransform RecordedDependent = *Recorded;
	Source->RestoreDependentTransform_GameThread(bNamed ? &RecordedDependent : nullptr);
}

void UCadenceStateCacheSubsystem::RestoreLiveDependentTransform(int32 SourceId)
{
	FRegisteredSource* Reg = Sources.Find(SourceId);
	if (Reg == nullptr || !Reg->bDependentTransformRestored)
	{
		return;
	}
	Reg->bDependentTransformRestored = false;
	/** Copied before the callout, as in RestoreDependentTransform. */
	const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
	if (Source.IsValid() && Source->IsValid_GameThread())
	{
		Source->RestoreLiveDependentTransform_GameThread();
	}
}

void UCadenceStateCacheSubsystem::MoveDependentTransforms(int32 SourceId, int64 Ordinal)
{
	FRegisteredSource* Reg = Sources.Find(SourceId);
	if (Reg == nullptr || !Reg->Source.IsValid())
	{
		return;
	}
	/** A source that has named no dependent yet named none at every capture it holds: the capture at Ordinal is judged as such. */
	const FDependentTransform* Recorded = nullptr;
	while (!Reg->Ring.DependentTransforms.IsEmpty() && Ordinal <= CapturePoints.Newest())
	{
		Recorded = FindDependentTransform(Reg->Ring, Ordinal, CapturePoints.PointAt(Ordinal)->Frame);
		if (Recorded != nullptr)
		{
			break;
		}
		/** The source was first captured after this capture: its first one is judged. */
		++Ordinal;
	}
	if (Recorded == nullptr && !Reg->Ring.DependentTransforms.IsEmpty())
	{
		return;
	}
	const bool bRecordedNamed = Recorded != nullptr && Recorded->bNamed;
	const uint32 RecordedTag = bRecordedNamed ? Recorded->Tag : 0;
	/** Copied before the callout and the registration looked up again after it: the source's read can register or unregister sources. */
	const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
	FCadenceDependentTransform InPlace;
	const bool bInPlaceNamed = Source->ReadDependentTransform_GameThread(InPlace);
	Reg = Sources.Find(SourceId);
	if (Reg != nullptr && (bInPlaceNamed != bRecordedNamed || (bInPlaceNamed && InPlace.Tag != RecordedTag)))
	{
		for (int64 Later = Ordinal; Later <= CapturePoints.Newest(); ++Later)
		{
			WriteDependentTransform(Reg->Ring, Later, CapturePoints.PointAt(Later)->Frame, bInPlaceNamed ? &InPlace : nullptr);
		}
	}
}

void UCadenceStateCacheSubsystem::ConsumeAuthoritativeDependentChange(const UObject* Object, int32 ServerFrame)
{
	check(IsInGameThread());
	const int32 SourceId = FindSourceIdForObject(Object);
	FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
	uint64 LocalFrame = 0;
	if (Reg == nullptr || !Reg->Source.IsValid() || !Reg->Source->IsValid_GameThread() || !MapServerFrameToLocal(ServerFrame, LocalFrame))
	{
		return;
	}
	/** A change from before the oldest capture held changed what every one of them is relative to. */
	const int64 Ordinal = IsOlderThanHistory(LocalFrame) ? CapturePoints.Oldest() : CapturePoints.FindLandingOrdinal(LocalFrame);
	UE_CLOGF(GCadenceDebugLogStateCache != 0, LogCadence, Log, "[statecache] recv %ls sf=%d lf=%llu: a change of what its state is relative to", *GetNameSafe(Object), ServerFrame, (unsigned long long)LocalFrame);
	if (Ordinal != INDEX_NONE)
	{
		MoveDependentTransforms(SourceId, Ordinal);
	}
}

UCadenceStateCacheSubsystem::FStateFrameEntry* UCadenceStateCacheSubsystem::WriteSlotSummaryOnlyAtOrdinal(FSourceRing& Ring, int64 Ordinal, uint64 Frame,
	const FCadenceBodyState& Summary, ECadenceProvenance Provenance)
{
	if (Ordinal == INDEX_NONE)
	{
		return nullptr;
	}
	if (Ring.Slots.Num() != CapturePoints.Capacity())
	{
		LLM_SCOPE_BYTAG(Cadence_StateCache);
		Ring.Slots.Reset();
		Ring.Slots.SetNum(CapturePoints.Capacity());
	}
	FStateFrameEntry& Slot = Ring.Slots[Ordinal % static_cast<int64>(Ring.Slots.Num())];

	/** If slot held a different frame, drop its opaque blob; if this frame, keep the source's own record. */
	if (Slot.Frame != Frame)
	{
		Slot.State.Opaque.Reset();
		Slot.OpaqueProvenance = ECadenceProvenance::Predicted;
		Slot.bOpaqueMatched = true;
		Slot.PredictedSummary.Reset();
		Slot.PredictedOpaque.Reset();
		Slot.bPredictedSummaryCorrected = false;
		Slot.bPredictedOpaqueCorrected = false;
		Slot.SummaryCarried = ECadenceStateFields::None;
		Slot.bSummaryBeforeSpan = false;
		Slot.FoldedJudgeOpaque.Reset();
		Slot.AuthoritativeStamp = INDEX_NONE;
		Slot.SummaryServerFrame = INDEX_NONE;
		Slot.OpaqueServerFrame = INDEX_NONE;
		Slot.bSummaryDiverged = false;
		Slot.Frame = Frame;
	}
	else if (Slot.SummaryProvenance == ECadenceProvenance::Predicted && !CapturePoints.IsStaleAt(Ordinal))
	{
		/** A prediction a coalesced resim never recomputed is none to judge the server against: it stays unset. */
		Slot.PredictedSummary = Slot.State.Summary;
	}

	/** The summary takes its new provenance alone: the opaque blob keeps its own. */
	Slot.State.Summary = Summary;
	Slot.SummaryProvenance = Provenance;
	if (Provenance != ECadenceProvenance::Predicted && Provenance != ECadenceProvenance::TimeoutCorrected)
	{
		Ring.bHasLandedSummary = true;
	}

	/** A state landing in the provisional capture keeps it: the next frame opens a new one. */
	CapturePoints.CommitAt(Ordinal);
	return &Slot;
}

uint64 UCadenceStateCacheSubsystem::SnapToCaptureFrame(uint64 LocalFrame) const
{
	const int64 Ordinal = CapturePoints.FindLandingOrdinal(LocalFrame);
	return (Ordinal != INDEX_NONE) ? CapturePoints.PointAt(Ordinal)->Frame : LocalFrame;
}

uint64 UCadenceStateCacheSubsystem::FirstBoundaryFrameAfter(uint64 FromFrame, uint64 ToFrame) const
{
	return CapturePoints.FirstBoundaryFrameAfter(FromFrame, ToFrame);
}

uint64 UCadenceStateCacheSubsystem::FirstTimeoutBoundaryFrameAfter(uint64 FromFrame, uint64 ToFrame) const
{
	return CapturePoints.FirstTimeoutBoundaryFrameAfter(FromFrame, ToFrame);
}

bool UCadenceStateCacheSubsystem::IsCaptureStale(uint64 Frame) const
{
	return CapturePoints.IsStaleAt(CapturePoints.FindOrdinal(Frame));
}

uint64 UCadenceStateCacheSubsystem::FreshFrameAtOrBefore(uint64 Frame) const
{
	check(IsInGameThread());
	const int64 Ordinal = FreshOrdinalAtOrBefore(CapturePoints.FindOrdinalAtOrBefore(Frame));
	return (Ordinal != INDEX_NONE) ? CapturePoints.PointAt(Ordinal)->Frame : TNumericLimits<uint64>::Max();
}

bool UCadenceStateCacheSubsystem::IsResumableFrame(uint64 Frame) const
{
	check(IsInGameThread());
	const int64 Ordinal = CapturePoints.FindOrdinal(Frame);
	return Ordinal != INDEX_NONE && !CapturePoints.IsStaleAt(Ordinal);
}

uint64 UCadenceStateCacheSubsystem::CaptureFrameAtOrBefore(uint64 Frame) const
{
	check(IsInGameThread());
	const UE::Cadence::FCadenceCaptureRing::FPoint* Point = CapturePoints.PointAt(CapturePoints.FindOrdinalAtOrBefore(Frame));
	return (Point != nullptr) ? Point->Frame : TNumericLimits<uint64>::Max();
}

void UCadenceStateCacheSubsystem::MarkInputEdgeFrame(uint64 Frame, int32 SourcePlayerId)
{
	check(IsInGameThread());
	/** Only the variable frame's resims coalesce; the fixed tick keeps no marks. */
	if (!UCadenceSubsystem::IsVariableFrame(GetWorld()))
	{
		return;
	}
	FCadenceInputEdgeMarks* Marks = nullptr;
	if (FCadenceFrameMeta* Meta = FrameMetas.Find(Frame))
	{
		Marks = &Meta->InputEdges;
	}
	else
	{
		/** The frame's clock is written at the end of its tick; the mark waits for it. Marks older than the held clocks are dropped first, then the oldest, so the set stays small whatever the clocks hold. */
		if (PendingInputEdges.Num() >= 16)
		{
			const uint64 Oldest = FrameMetas.HasAny() ? FrameMetas.OldestHeld() : 0;
			for (auto It = PendingInputEdges.CreateIterator(); It; ++It)
			{
				if (It->Key < Oldest)
				{
					It.RemoveCurrent();
				}
			}
			while (PendingInputEdges.Num() >= 16)
			{
				uint64 OldestKey = TNumericLimits<uint64>::Max();
				for (const TPair<uint64, FCadenceInputEdgeMarks>& Pair : PendingInputEdges)
				{
					OldestKey = FMath::Min(OldestKey, Pair.Key);
				}
				PendingInputEdges.Remove(OldestKey);
			}
		}
		Marks = &PendingInputEdges.FindOrAdd(Frame);
	}
	if (Marks->Add(SourcePlayerId))
	{
		++Counters.NumInputEdgeBoundaries;
	}
}

uint64 UCadenceStateCacheSubsystem::FirstInputEdgeFrameAfter(uint64 FromFrame, uint64 ToFrame, bool bOwnerResimulated, TConstArrayView<int32> ResimulatedRemoteIds) const
{
	/** An empty range holds no edge; this also keeps FromFrame + 1 from wrapping at the largest frame. */
	if (FromFrame >= ToFrame)
	{
		return TNumericLimits<uint64>::Max();
	}
	for (uint64 Frame = FromFrame + 1; Frame <= ToFrame; ++Frame)
	{
		const FCadenceFrameMeta* Meta = FrameMetas.Find(Frame);
		if (Meta != nullptr && Meta->InputEdges.Cuts(bOwnerResimulated, ResimulatedRemoteIds))
		{
			return Frame;
		}
	}
	return TNumericLimits<uint64>::Max();
}

void UCadenceStateCacheSubsystem::MarkCapturesStale(uint64 FirstFrame, uint64 LastFrame)
{
	check(IsInGameThread());
	for (int64 Ordinal = CapturePoints.FindOrdinalAtOrPast(FirstFrame); Ordinal != INDEX_NONE && Ordinal <= CapturePoints.Newest(); ++Ordinal)
	{
		if (CapturePoints.PointAt(Ordinal)->Frame > LastFrame)
		{
			break;
		}
		Counters.NumBoundaryCapturesMarkedStale += CapturePoints.PointAt(Ordinal)->bResimBoundary ? 1 : 0;
		CapturePoints.MarkStaleAt(Ordinal, true);
	}
}

void UCadenceStateCacheSubsystem::NoteLandingLag(uint64 LandingFrame)
{
	const uint64 Newest = CapturePoints.NewestFrame();
	LandingLagMaxCurrent = FMath::Max(LandingLagMaxCurrent, (Newest > LandingFrame) ? Newest - LandingFrame : 0);
}

int64 UCadenceStateCacheSubsystem::FreshOrdinalAtOrBefore(int64 Ordinal) const
{
	/** A capture a coalesced resim stepped over holds the forward pass's prediction: a resim starts from the recomputed one before it, or nowhere when every older capture is such a one. */
	while (Ordinal != INDEX_NONE && Ordinal >= CapturePoints.Oldest() && CapturePoints.IsStaleAt(Ordinal))
	{
		--Ordinal;
	}
	return (Ordinal != INDEX_NONE && Ordinal >= CapturePoints.Oldest()) ? Ordinal : INDEX_NONE;
}

FCadenceBodyState UCadenceStateCacheSubsystem::InterpolateBodyState(const FCadenceBodyState& Start, const FCadenceBodyState& End, double Alpha)
{
	const double T = FMath::Clamp(Alpha, 0.0, 1.0);
	FCadenceBodyState Result;
	Result.X = FMath::Lerp(Start.X, End.X, T);
	Result.R = FQuat::Slerp(Start.R, End.R, T);
	Result.S = FMath::Lerp(Start.S, End.S, T);
	Result.V = FMath::Lerp(Start.V, End.V, T);
	Result.W = FMath::Lerp(Start.W, End.W, T);
	Result.bSleeping = Start.bSleeping;
	return Result;
}

void UCadenceStateCacheSubsystem::BeginFoldedGroup(const TArray<UObject*>& Objects, uint64 FirstFrame, uint64 EndCaptureFrame)
{
	check(IsInGameThread());
	FoldedStarts.Reset();
	FoldedPlayedBack.Reset();
	FoldedUnread.Reset();
	FoldedStaleBefore.Reset();
	/** The captures the step will pass over that an earlier step left stale: only a step that accounts for every tracked source in them makes those usable. */
	for (int64 Ordinal = CapturePoints.FindOrdinalAtOrPast(FirstFrame + 1); Ordinal != INDEX_NONE && Ordinal <= CapturePoints.Newest(); ++Ordinal)
	{
		if (CapturePoints.PointAt(Ordinal)->Frame >= EndCaptureFrame)
		{
			break;
		}
		if (CapturePoints.IsStaleAt(Ordinal))
		{
			FoldedStaleBefore.Add(Ordinal);
		}
	}
	const int64 EndOrdinal = KeepsAgreedForwardOpaque() ? CapturePoints.FindOrdinal(EndCaptureFrame) : static_cast<int64>(INDEX_NONE);
	const uint64 OldestRestorable = OldestRestorableFrameHeld();
	for (UObject* Object : Objects)
	{
		const int32 SourceId = FindSourceIdForObject(Object);
		FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
		if (Reg == nullptr || !Reg->bTracked || !Reg->Source.IsValid() || !Reg->Source->IsValid_GameThread())
		{
			continue;
		}
		/** Held by value: the source's code can edit the registry. */
		const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
		FFoldedStart Start;
		Start.SourceId = SourceId;
		/** Read before the callouts below: what the capture the step ends in holds now, which the recapture replaces. */
		const FStateFrameEntry* EndSlot = (EndOrdinal != INDEX_NONE) ? SlotAtOrdinal(Reg->Ring, EndOrdinal, EndCaptureFrame) : nullptr;
		if (EndSlot != nullptr && EndSlot->OpaqueProvenance == ECadenceProvenance::Predicted)
		{
			Start.ForwardEndOpaque = EndSlot->State.Opaque;
		}
		/** A source the resim plays back keeps its ring as it is, as RecaptureFrame leaves it: nothing of it is interpolated. */
		if (!Source->HasPredictedWriteSince_GameThread(OldestRestorable))
		{
			FoldedPlayedBack.Add(SourceId);
			continue;
		}
		if (Source->ReadState_GameThread(Start.Summary))
		{
			if (GCadenceResimCoalescingInterpolatedOpaque != 0)
			{
				Source->SaveOpaqueState_GameThread(Start.Opaque);
			}
			FoldedStarts.Add(MoveTemp(Start));
		}
		else
		{
			/** Nothing to interpolate from: the source's slots in the captures the step passes over stay what no resim recomputed. */
			FoldedUnread.Add(SourceId);
		}
	}
}

void UCadenceStateCacheSubsystem::InterpolateFoldedCaptures(uint64 FirstFrame, uint64 LastFrame, TFunctionRef<double(uint64)> FrameDtOf)
{
	check(IsInGameThread());
	if ((FoldedStarts.IsEmpty() && FoldedPlayedBack.IsEmpty()) || LastFrame <= FirstFrame)
	{
		FoldedStarts.Reset();
		FoldedPlayedBack.Reset();
		FoldedUnread.Reset();
		FoldedStaleBefore.Reset();
		return;
	}

	/** Each object's state now is the interpolation's end: what the step left, read before the recapture at the group's end restores any server state there. */
	TArray<FCadenceBodyState, TInlineAllocator<16>> Ends;
	TArray<bool, TInlineAllocator<16>> HasEnd;
	Ends.SetNum(FoldedStarts.Num());
	HasEnd.SetNumZeroed(FoldedStarts.Num());
	TArray<TArray<uint8>, TInlineAllocator<16>> EndOpaques;
	TArray<bool, TInlineAllocator<16>> bReproducedForward;
	TArray<bool, TInlineAllocator<16>> bOpaqueUnchanged;
	EndOpaques.SetNum(FoldedStarts.Num());
	bReproducedForward.SetNumZeroed(FoldedStarts.Num());
	bOpaqueUnchanged.SetNumZeroed(FoldedStarts.Num());
	for (int32 Index = 0; Index < FoldedStarts.Num(); ++Index)
	{
		const FFoldedStart& Start = FoldedStarts[Index];
		const FRegisteredSource* Reg = Sources.Find(Start.SourceId);
		if (Reg != nullptr && Reg->bTracked && Reg->Source.IsValid() && Reg->Source->IsValid_GameThread())
		{
			const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
			HasEnd[Index] = Source->ReadState_GameThread(Ends[Index]);
			if (KeepsAgreedForwardOpaque() && HasEnd[Index])
			{
				TArray<uint8>& EndOpaque = EndOpaques[Index];
				Source->SaveOpaqueState_GameThread(EndOpaque);
				/** The forward pass's opaque state stands in between only for a source that entered the step on the forward pass's own state and left it on the state the forward pass had there; a step that changed nothing opaque gives every capture that one state. */
				const bool bEndsOnForwardPass = Start.ForwardEndOpaque.IsSet() && Source->OpaqueStatesMatch_GameThread(*Start.ForwardEndOpaque, EndOpaque);
				bReproducedForward[Index] = bEndsOnForwardPass && !SourcesOffForwardPass.Contains(Start.SourceId);
				bOpaqueUnchanged[Index] = Source->OpaqueStatesMatch_GameThread(Start.Opaque, EndOpaque);
				/** Where this step ended is where the resim's next one starts. */
				if (bEndsOnForwardPass)
				{
					SourcesOffForwardPass.Remove(Start.SourceId);
				}
				else
				{
					SourcesOffForwardPass.Add(Start.SourceId);
				}
			}
		}
	}

	/** Sources the step recomputed without an interpolation for them: one that could not be read at its start, and one that was played back then and has taken a predicted write since. A predicted slot of theirs leaves its capture stale. */
	TArray<int32, TInlineAllocator<8>> Unsettled(FoldedUnread);
	const uint64 OldestRestorable = OldestRestorableFrameHeld();
	for (const int32 SourceId : FoldedPlayedBack)
	{
		const FRegisteredSource* Reg = Sources.Find(SourceId);
		if (Reg != nullptr && Reg->Source.IsValid() && Reg->Source->HasPredictedWriteSince_GameThread(OldestRestorable))
		{
			Unsettled.Add(SourceId);
		}
	}

	/** Tracked sources the step neither interpolates nor plays back, looked for only in the captures that were stale before it. */
	TArray<int32, TInlineAllocator<8>> LeftOut;
	if (!FoldedStaleBefore.IsEmpty())
	{
		TSet<int32, DefaultKeyFuncs<int32>, TInlineSetAllocator<64>> Accounted;
		for (const FFoldedStart& Start : FoldedStarts)
		{
			Accounted.Add(Start.SourceId);
		}
		for (const int32 SourceId : FoldedPlayedBack)
		{
			Accounted.Add(SourceId);
		}
		for (const TPair<int32, FRegisteredSource>& Pair : Sources)
		{
			if (Pair.Value.bTracked && !Accounted.Contains(Pair.Key))
			{
				LeftOut.Add(Pair.Key);
			}
		}
	}

	double TotalSeconds = 0.0;
	for (uint64 Frame = FirstFrame; Frame <= LastFrame; ++Frame)
	{
		TotalSeconds += FMath::Max(FrameDtOf(Frame), 0.0);
	}

	TArray<uint8> InterpolatedOpaque;
	/** A capture at frame K holds the state entering K: the recorded time from the group's start up to K places it between the ends. */
	double ElapsedSeconds = 0.0;
	uint64 ElapsedThroughFrame = FirstFrame;
	for (int64 Ordinal = CapturePoints.FindOrdinalAtOrPast(FirstFrame + 1); Ordinal != INDEX_NONE && Ordinal <= CapturePoints.Newest(); ++Ordinal)
	{
		const uint64 Frame = CapturePoints.PointAt(Ordinal)->Frame;
		if (Frame > LastFrame)
		{
			break;
		}
		for (; ElapsedThroughFrame < Frame; ++ElapsedThroughFrame)
		{
			ElapsedSeconds += FMath::Max(FrameDtOf(ElapsedThroughFrame), 0.0);
		}
		const double Alpha = (TotalSeconds > 0.0) ? ElapsedSeconds / TotalSeconds : 1.0;

		bool bEverySlotSettled = true;
		for (int32 Index = 0; Index < FoldedStarts.Num(); ++Index)
		{
			const FFoldedStart& Start = FoldedStarts[Index];
			FRegisteredSource* Reg = Sources.Find(Start.SourceId);
			if (Reg == nullptr)
			{
				continue;
			}
			FStateFrameEntry* Slot = SlotAtOrdinal(Reg->Ring, Ordinal, Frame);
			if (Slot == nullptr)
			{
				continue;
			}
			/** A channel that holds a landed state stands as the server's; a channel that holds a prediction is the step's to rewrite, whatever the other holds. */
			const bool bSummaryPredicted = Slot->SummaryProvenance == ECadenceProvenance::Predicted;
			const bool bOpaquePredicted = Slot->OpaqueProvenance == ECadenceProvenance::Predicted;
			if (!bSummaryPredicted && !bOpaquePredicted)
			{
				continue;
			}
			if (!HasEnd[Index])
			{
				bEverySlotSettled = false;
				continue;
			}
			bool bTakeStartOpaque = bOpaquePredicted && GCadenceResimCoalescingInterpolatedOpaque == 1;
			if (bOpaquePredicted && KeepsAgreedForwardOpaque() && !bReproducedForward[Index] && Reg->Source.IsValid())
			{
				/** The step did not run on the forward pass's own states: the capture keeps its opaque state only if that is already the step's start or end state while the step changed it. */
				const bool bHoldsAnEnd = Reg->Source->OpaqueStatesMatch_GameThread(Slot->State.Opaque, Start.Opaque) || Reg->Source->OpaqueStatesMatch_GameThread(Slot->State.Opaque, EndOpaques[Index]);
				bTakeStartOpaque = bOpaqueUnchanged[Index] || !bHoldsAnEnd;
			}
			/** Whether the capture took the start or already held the start or end, it is not the prediction at its instant unless the forward pass's state stands; what it holds keeps its discrete values. */
			const TArray<uint8>& KeptOpaque = bTakeStartOpaque ? Start.Opaque : Slot->State.Opaque;
			const bool bBlendsForJudge = bOpaquePredicted && GCadenceResimCoalescingInterpolatedOpaque == 3 && !bReproducedForward[Index] && !bOpaqueUnchanged[Index] && Reg->Source.IsValid() && Reg->Source->InterpolateOpaqueState_GameThread(KeptOpaque, Start.Opaque, EndOpaques[Index], Alpha, InterpolatedOpaque);
			if (bSummaryPredicted && bTakeStartOpaque)
			{
				WriteSlotAtOrdinal(Reg->Ring, Ordinal, Frame, InterpolateBodyState(Start.Summary, Ends[Index], Alpha), Start.Opaque);
			}
			else if (bSummaryPredicted)
			{
				/** The summary alone: the opaque state beside it stays, the forward pass's or the server's. */
				WriteSlotSummaryOnlyAtOrdinal(Reg->Ring, Ordinal, Frame, InterpolateBodyState(Start.Summary, Ends[Index], Alpha), ECadenceProvenance::Predicted);
			}
			else if (bTakeStartOpaque)
			{
				/** The opaque state alone, beside a summary the server landed. */
				Slot->State.Opaque = Start.Opaque;
			}
			if (bOpaquePredicted)
			{
				if (FStateFrameEntry* Written = SlotAtOrdinal(Reg->Ring, Ordinal, Frame))
				{
					if (!bBlendsForJudge)
					{
						Written->FoldedJudgeOpaque.Reset();
					}
					else if (Written->FoldedJudgeOpaque.IsSet())
					{
						Written->FoldedJudgeOpaque.GetValue() = InterpolatedOpaque;
					}
					else
					{
						Written->FoldedJudgeOpaque.Emplace(InterpolatedOpaque);
					}
				}
			}
			Counters.NumSlotsInterpolated += bSummaryPredicted ? 1 : 0;
		}
		for (int32 Index = 0; bEverySlotSettled && Index < Unsettled.Num(); ++Index)
		{
			FRegisteredSource* Reg = Sources.Find(Unsettled[Index]);
			const FStateFrameEntry* Slot = (Reg != nullptr && Reg->bTracked) ? SlotAtOrdinal(Reg->Ring, Ordinal, Frame) : nullptr;
			bEverySlotSettled = Slot == nullptr || (Slot->SummaryProvenance != ECadenceProvenance::Predicted && Slot->OpaqueProvenance != ECadenceProvenance::Predicted);
		}
		/** A capture that was stale before the step stays so while a tracked source the step left out has a slot in it: nothing recomputed that one, as RecaptureFrame judges. */
		if (bEverySlotSettled && FoldedStaleBefore.Contains(Ordinal))
		{
			for (const int32 SourceId : LeftOut)
			{
				FRegisteredSource* Reg = Sources.Find(SourceId);
				if (Reg != nullptr && Reg->bTracked && SlotAtOrdinal(Reg->Ring, Ordinal, Frame) != nullptr)
				{
					bEverySlotSettled = false;
					break;
				}
			}
		}
		/** Usable again only when every slot the step answers for was rewritten or stands as the server's: one that could not be read leaves the capture stale. */
		if (bEverySlotSettled)
		{
			CapturePoints.MarkStaleAt(Ordinal, false);
			++Counters.NumCapturesInterpolated;
		}
	}
	FoldedStarts.Reset();
	FoldedPlayedBack.Reset();
	FoldedUnread.Reset();
	FoldedStaleBefore.Reset();
}

void UCadenceStateCacheSubsystem::BeginCoalescedResim(TConstArrayView<FCadenceGTResimTarget> Targets, uint64 RewindFrame, uint64 HeadFrame, TArray<uint64, TInlineAllocator<8>>& OutNewestLandedFrames, bool bContinues)
{
	check(IsInGameThread());
	OutNewestLandedFrames.Reset();
	/** The objects the resim corrects enter it off the forward pass's states: no folded capture keeps their forward opaque state on the strength of where a step ended alone. A later slice of a ResimSpread resumes where the last one's steps left each object: what they took off the forward pass stays off it, what a folded group of theirs put back on it stays on it, and only an object whose divergence joined since enters off it. */
	if (!bContinues)
	{
		SourcesOffForwardPass.Reset();
	}
	for (const FCadenceGTResimTarget& Target : Targets)
	{
		if (bContinues && !Target.bJoinedSinceLastSlice)
		{
			continue;
		}
		if (const int32 SourceId = FindSourceIdForObject(Target.Object.Get()); SourceId != INDEX_NONE)
		{
			SourcesOffForwardPass.Add(SourceId);
		}
	}
	/** The captures past the rewind slot that anything landed in, newest first: a target's newest state can be in no other. */
	TArray<int64, TInlineAllocator<16>> LandedOrdinals;
	for (int64 Ordinal = CapturePoints.FindOrdinalAtOrBefore(HeadFrame); Ordinal != INDEX_NONE && Ordinal >= CapturePoints.Oldest(); --Ordinal)
	{
		const UE::Cadence::FCadenceCaptureRing::FPoint* Point = CapturePoints.PointAt(Ordinal);
		if (Point == nullptr || Point->Frame <= RewindFrame)
		{
			break;
		}
		if (Point->bResimBoundary)
		{
			LandedOrdinals.Add(Ordinal);
		}
	}
	for (const FCadenceGTResimTarget& Target : Targets)
	{
		/** Every landed capture is a cut already: no further target can add one. */
		if (OutNewestLandedFrames.Num() == LandedOrdinals.Num())
		{
			break;
		}
		/** A target queued for a corrected input is left out, though it may stand for landed states of its object too: ending a group before a re-fired object's newest state measured a deeper pull-back for a remote pawn at its release and no gain anywhere, so its states reach it at the rewind slot and at its next landing. */
		FRegisteredSource* Reg = Target.bResimsInput ? nullptr : FindSource(Target.Object.Get());
		if (Reg == nullptr)
		{
			continue;
		}
		bool bSummaryFound = false;
		bool bOpaqueFound = false;
		for (const int64 Ordinal : LandedOrdinals)
		{
			const uint64 Frame = CapturePoints.PointAt(Ordinal)->Frame;
			const FStateFrameEntry* Slot = SlotAtOrdinal(Reg->Ring, Ordinal, Frame);
			if (Slot == nullptr)
			{
				continue;
			}
			const bool bSummary = Slot->SummaryProvenance != ECadenceProvenance::Predicted;
			const bool bOpaque = Slot->OpaqueProvenance != ECadenceProvenance::Predicted;
			if ((bSummary && !bSummaryFound) || (bOpaque && !bOpaqueFound))
			{
				OutNewestLandedFrames.AddUnique(Frame);
			}
			bSummaryFound |= bSummary;
			bOpaqueFound |= bOpaque;
			if (bSummaryFound && bOpaqueFound)
			{
				break;
			}
		}
	}
	OutNewestLandedFrames.Sort();
}

int32 UCadenceStateCacheSubsystem::FindSourceIdForObject(const UObject* Object) const
{
	if (Object == nullptr)
	{
		return INDEX_NONE;
	}
	const int32* SourceId = ObjectToSourceId.Find(TObjectKey<const UObject>(Object));
	return SourceId ? *SourceId : INDEX_NONE;
}

UCadenceStateCacheSubsystem::FRegisteredSource* UCadenceStateCacheSubsystem::FindSource(const UObject* Object)
{
	const int32 SourceId = FindSourceIdForObject(Object);
	if (SourceId == INDEX_NONE || !TrackedObjectsById.Contains(SourceId))
	{
		return nullptr;
	}
	FRegisteredSource* Reg = Sources.Find(SourceId);
	return (Reg != nullptr && Reg->Source.IsValid() && Reg->Source->IsValid_GameThread()) ? Reg : nullptr;
}

const TArray<UCadenceStateCacheSubsystem::FOrderedSource>& UCadenceStateCacheSubsystem::GetOrderedSources()
{
	/** The depths are read again every time, a source can be re-parented at runtime; the sort runs only when the registry changed or two neighbours swapped. */
	bool bOrdered = !bOrderedSourcesDirty;
	int32 PreviousDepth = TNumericLimits<int32>::Min();
	for (int32 Index = 0; bOrdered && Index < OrderedSources.Num(); ++Index)
	{
		FOrderedSource& Entry = OrderedSources[Index];
		const FRegisteredSource* Reg = Sources.Find(Entry.SourceId);
		if (Reg == nullptr || !Reg->Source.IsValid())
		{
			bOrdered = false;
			break;
		}
		Entry.Depth = Reg->Source->GetAttachmentDepth_GameThread();
		bOrdered = Entry.Depth >= PreviousDepth;
		PreviousDepth = Entry.Depth;
	}
	if (bOrdered)
	{
		return OrderedSources;
	}

	OrderedSources.Reset(TrackedObjectsById.Num());
	for (const TPair<int32, TWeakObjectPtr<UObject>>& Pair : TrackedObjectsById)
	{
		const FRegisteredSource* Reg = Sources.Find(Pair.Key);
		if (Pair.Value.IsValid() && Reg != nullptr && Reg->Source.IsValid())
		{
			FOrderedSource& Entry = OrderedSources.AddDefaulted_GetRef();
			Entry.Object = Pair.Value;
			Entry.SourceId = Pair.Key;
			Entry.Depth = Reg->Source->GetAttachmentDepth_GameThread();
		}
	}
	/** Parents before children: a child restores against a parent state about to change otherwise; registration order keeps it stable. */
	Algo::Sort(OrderedSources, [](const FOrderedSource& A, const FOrderedSource& B)
	{
		if (A.Depth != B.Depth)
		{
			return A.Depth < B.Depth;
		}
		return A.SourceId < B.SourceId;
	});
	bOrderedSourcesDirty = false;
	return OrderedSources;
}

void UCadenceStateCacheSubsystem::QueueGTResim(UObject* Object, uint64 LocalFrame, bool bResimsInput, bool bLandsLater, bool bAlwaysResims)
{
	FCadenceGTResimTarget Target;
	Target.Object = Object;
	Target.LocalFrame = LocalFrame;
	Target.bResimsInput = bResimsInput;
	Target.bLandsLater = bLandsLater;
	Target.bAlwaysResims = bAlwaysResims;
	QueueGTResim(Target);
}

void UCadenceStateCacheSubsystem::QueueGTResim(const FCadenceGTResimTarget& Target)
{
	/** Coalesce per object onto EARLIEST diverged frame: ONE replay from oldest divergence; later server states are not lost, they already sit in their slots. */
	const UObject* Object = Target.Object.Get();
	const TObjectKey<const UObject> Key(Object);
	const int32* Index = PendingGTResimIndex.Find(Key);
	if (Index != nullptr && PendingGTResims.IsValidIndex(*Index) && PendingGTResims[*Index].Object.Get() == Object)
	{
		FCadenceGTResimTarget& Existing = PendingGTResims[*Index];
		/** A second landing at another frame merges onto the earliest and stays judgeable by the aligned skip: forcing a full resim across a hitch frame instead measured worse than the skip (note 55 section 9); a per-landing threshold flag for the skip judge is the follow-up. */
		Existing.LocalFrame = FMath::Min(Existing.LocalFrame, Target.LocalFrame);
		Existing.bResimsInput |= Target.bResimsInput;
		Existing.bLandsLater |= Target.bLandsLater;
		Existing.bAlwaysResims |= Target.bAlwaysResims;
		/** A request with a state behind it makes the merged one correct at the head when it ages out. */
		Existing.bRecordsCaptures &= Target.bRecordsCaptures;
		Existing.bWaitedForResimSpread |= Target.bWaitedForResimSpread;
		return;
	}

	LLM_SCOPE_BYTAG(Cadence_StateCache);
	PendingGTResimIndex.Add(Key, PendingGTResims.Num());
	PendingGTResims.Add(Target);
}

void UCadenceStateCacheSubsystem::RebuildPendingGTResimIndex()
{
	PendingGTResimIndex.Reset();
	for (int32 Index = 0; Index < PendingGTResims.Num(); ++Index)
	{
		if (const UObject* Object = PendingGTResims[Index].Object.Get())
		{
			PendingGTResimIndex.Add(TObjectKey<const UObject>(Object), Index);
		}
	}
}

void UCadenceStateCacheSubsystem::CaptureFrame(uint64 CadenceFrame, double SlotInstantSeconds)
{
	LLM_SCOPE_BYTAG(Cadence_StateCache);
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope CaptureScope(PerfCounters, UE::Cadence::EPerfPhase::Capture);

	/** The capture point first: the provisional one while the spacing since the last committed capture has not passed, a new one after; every source then writes its slot at that ordinal. */
	if (CapturePoints.Capacity() != GetRingCapacity())
	{
		CapturePoints.Reset(GetRingCapacity(), CachedCaptureSpacingSeconds);
	}
	const int64 CaptureOrdinal = CapturePoints.Open(CadenceFrame, SlotInstantSeconds);
	/** The landing lag windows turn over every 64 frames, the estimate the larger of the two; a frame number going back starts them over. */
	if (CadenceFrame >= LandingLagWindowStartFrame + 64 || CadenceFrame < LandingLagWindowStartFrame)
	{
		LandingLagMaxPrevious = (CadenceFrame < LandingLagWindowStartFrame) ? 0 : LandingLagMaxCurrent;
		LandingLagMaxCurrent = 0;
		LandingLagWindowStartFrame = CadenceFrame;
	}

	/** The record of the newest frames received outlives tracking, so dead objects leave it on a slow cadence. */
	if ((CadenceFrame % 512) == 0)
	{
		for (TMap<TObjectKey<const UObject>, FCadenceReceivedFrame>::TIterator It(NewestReceivedServerFrame); It; ++It)
		{
			if (It.Key().ResolveObjectPtr() == nullptr)
			{
				It.RemoveCurrent();
			}
		}
	}

	const bool bLog = GCadenceDebugLogStateCache != 0;
	int32 NumCaptured = 0;

	/** Iterated directly while the registry is unchanged; falls back to remaining pre-existing keys if a callout mutates Sources. */
	ForEachRegisteredSource(/*bTrackedOnly*/ false, [this, CaptureOrdinal, CadenceFrame, &NumCaptured](int32 SourceId, FRegisteredSource* Reg)
	{
		if (Reg == nullptr || !Reg->Source.IsValid())
		{
			return;
		}

		uint64 SavedGeneration = RegistryGeneration;
		const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
		if (!Source->IsValid_GameThread())
		{
			return;
		}

		/** Sources attach at runtime, so check per-capture: attached frames corrupt rewind by conflating parent and source motion. */
		if (Reg->bTracked)
		{
			const bool bAttached = Source->IsAttached_GameThread();
			/** The callout may have edited the registry. */
			Reg = RefreshSource(Reg, SourceId, SavedGeneration);
			SavedGeneration = RegistryGeneration;
			if (Reg == nullptr)
			{
				return;
			}
			if (bAttached != Reg->bSkippedForAttachment)
			{
				Reg->bSkippedForAttachment = bAttached;
				UE_CADENCE_LOG(Warning, "[statecache] '%ls' %ls tracking: it %ls attached to a parent it is not rewound with.",
					*Source->GetDebugName(),
					bAttached ? TEXT("DROPPED OUT OF") : TEXT("RESUMED"),
					bAttached ? TEXT("became") : TEXT("is no longer"));
			}
			if (bAttached)
			{
				return;
			}
		}

		/** A fresh state for each read: a source that writes no scale or velocity must not keep the previous source's. */
		ScratchSummary = FCadenceBodyState();
		if (!Source->ReadState_GameThread(ScratchSummary))
		{
			return;
		}

		/** Source's own state alongside summary; empty for transform-only sources (default, no allocation). */
		ScratchOpaque.Reset();
		Source->SaveOpaqueState_GameThread(ScratchOpaque);

		/** What the state is relative to, for a source that names it: a replay hands it back with this capture. */
		FCadenceDependentTransform Dependent;
		const bool bNamesDependent = Source->ReadDependentTransform_GameThread(Dependent);

		/** Looked up again if the registry changed: the source's callouts may have registered or unregistered sources, which moves or frees the slot. */
		if (FRegisteredSource* Current = RefreshSource(Reg, SourceId, SavedGeneration))
		{
			WriteSlotAtOrdinal(Current->Ring, CaptureOrdinal, CadenceFrame, ScratchSummary, ScratchOpaque);
			WriteDependentTransform(Current->Ring, CaptureOrdinal, CadenceFrame, bNamesDependent ? &Dependent : nullptr);
			++NumCaptured;
		}
	});

	if (bLog && NumCaptured > 0)
	{
		UE_CADENCE_LOG(Verbose, "[statecache] captured %d source(s) @ frame %llu", NumCaptured, CadenceFrame);
	}
}

namespace
{
	/** The steps from stamp From to stamp To on the server's clock, fractions included. */
	double StampStepsFromTo(int64 From, int64 To)
	{
		int64 FromStep = 0;
		double FromFraction = 0.0;
		int64 ToStep = 0;
		double ToFraction = 0.0;
		UCadenceSubsystem::DecodeStamp(From, FromStep, FromFraction);
		UCadenceSubsystem::DecodeStamp(To, ToStep, ToFraction);
		return static_cast<double>(ToStep - FromStep) + ToFraction - FromFraction;
	}

	/** The server steps between two landings' stamps, one at least, and one where either is unstamped: the scale of a per-step move. */
	double StepsBetweenLandings(int64 StampA, int64 StampB)
	{
		return (StampA == INDEX_NONE || StampB == INDEX_NONE) ? 1.0 : FMath::Max(1.0, FMath::Abs(StampStepsFromTo(StampA, StampB)));
	}

	/** The distances between a held state and an arriving one, each in the unit its threshold is in. */
	struct FStateDivergence
	{
		double PosErrCm = 0.0;
		double RotErrDeg = 0.0;
		double ScaleErr = 0.0;
		double LinVelErr = 0.0;
		double AngVelErrDeg = 0.0;
	};

	/**
	 * Whether Arrived differs from Held past the state cache's thresholds,
	 * on the fields the source is judged on (ComparedFields) that the channel carried:
	 * a source is not judged on data nobody sent.
	 * The distances measured come back in OutDivergence either way.
	 */
	bool DivergesPastThresholds(const FCadenceBodyState& Held, const FCadenceBodyState& Arrived, bool bScaleCarried, bool bLinearVelocityCarried, bool bAngularVelocityCarried, ECadenceStateFields ComparedFields, FStateDivergence& OutDivergence)
	{
		OutDivergence.PosErrCm = FVector::Dist(Held.X, Arrived.X);
		OutDivergence.RotErrDeg = FMath::RadiansToDegrees(Held.R.AngularDistance(Arrived.R));
		OutDivergence.ScaleErr = (Held.S - Arrived.S).GetAbsMax();
		OutDivergence.LinVelErr = FVector::Dist(Held.V, Arrived.V);
		OutDivergence.AngVelErrDeg = FVector::Dist(Held.W, Arrived.W) * RadToDeg;
		return (EnumHasAnyFlags(ComparedFields, ECadenceStateFields::Position) && OutDivergence.PosErrCm > GCadenceStatePosThreshold)
			|| (EnumHasAnyFlags(ComparedFields, ECadenceStateFields::Rotation) && OutDivergence.RotErrDeg > GCadenceStateRotThreshold)
			|| (bScaleCarried && EnumHasAnyFlags(ComparedFields, ECadenceStateFields::Scale) && OutDivergence.ScaleErr > GCadenceStateScaleThreshold)
			|| (bLinearVelocityCarried && EnumHasAnyFlags(ComparedFields, ECadenceStateFields::LinearVelocity) && OutDivergence.LinVelErr > GCadenceStateLinVelThreshold)
			|| (bAngularVelocityCarried && EnumHasAnyFlags(ComparedFields, ECadenceStateFields::AngularVelocity) && OutDivergence.AngVelErrDeg > GCadenceStateAngVelThreshold);
	}
}

bool UCadenceStateCacheSubsystem::TryConsumeAuthoritativeState(const UObject* Object, int32 ServerFrame, const FVector& Location, const FQuat& Rotation,
	const FVector* Scale, const FVector* LinearVelocity, const FVector* AngularVelocity, const bool* bSleeping, IReplicatedMovementHandler::EChannel Channel)
{
	const ECadenceProvenance Provenance = (Channel == IReplicatedMovementHandler::EChannel::Payload) ? ECadenceProvenance::Payload : ECadenceProvenance::Replication;
	return ConsumeAuthoritativeState(Object, ServerFrame, Location, Rotation, Scale, LinearVelocity, AngularVelocity, bSleeping, Provenance);
}

bool UCadenceStateCacheSubsystem::ConsumeAuthoritativeState(const UObject* Object, int32 ServerFrame, const FVector& Location, const FQuat& Rotation,
	const FVector* Scale, const FVector* LinearVelocity, const FVector* AngularVelocity, const bool* bSleeping, ECadenceProvenance Provenance)
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope ReceiveScope(PerfCounters, UE::Cadence::EPerfPhase::Receive);
	/** The landing frame and the arrival serial a transform out of its wait hands in are this call's alone: an arrival one of its reports nests is its own. */
	const TOptional<uint64> KeptPayloadFrame = KeptTransformPayloadFrame;
	const uint64 KeptArrivalSerial = KeptTransformArrivalSerial;
	TGuardValue<TOptional<uint64>> OwnLandingGuard(KeptTransformPayloadFrame, TOptional<uint64>());

	if (Object == nullptr)
	{
		return false;
	}

	/** Unstamped packets (ServerFrame <= 0) cannot be mapped to history; stock path must handle them. */
	if (ServerFrame <= 0)
	{
		/** Zero and INDEX_NONE are what a sender with no frame says; any other negative frame is a variable-frame stamp that left the int32 it travels in, which the server stops short of (UCadenceSubsystem::StopBeforeStampRangeEnds). */
		if (ServerFrame < INDEX_NONE && !bWarnedOfNegativeStateFrame && UCadenceSubsystem::IsVariableFrame(GetWorld()))
		{
			bWarnedOfNegativeStateFrame = true;
			UE_CADENCE_LOG(Warning, "A state of '%ls' arrived with the negative frame %d: its stamp did not fit the int32 it is sent in. States stamped like that go to the stock path and this client corrects nothing from them.",
				*GetNameSafe(Object), ServerFrame);
		}
		UE_CLOGF(GCadenceDebugLogStateCache != 0, LogCadence, Log, "[statecache] recv %ls unstamped: the stock path applies it", *GetNameSafe(Object));
		return false;
	}

	/** A payload copy marks the payload stream's position, whichever object it is for. */
	if (Provenance == ECadenceProvenance::Payload)
	{
		NotePayloadServerFrame(ServerFrame);
	}

	const bool bLog = GCadenceDebugLogStateCache != 0;

	/**
	 * A payload copy older than a frame the object already holds arrived late,
	 * as a stalled <predicts> payload delivers one behind the Iris update of a later write.
	 * Where a slot judges the arrival, an earlier slot takes it as history and a slot holding a newer write drops it.
	 * Where none can, it is dropped, so it never moves the object past the newer value.
	 * Replication is never such a copy: it sends the newest state and its packets apply in order,
	 * so a lower stamp than a payload's is the same write, the payload's stamp being the frame of its pass.
	 * A frame counts once the object holds its state, landed here or applied by the caller of a declined one.
	 * Recorded whatever the replication switch says: an ordering fact, not a history one.
	 */
	const TObjectKey<const UObject> Key(Object);
	const FCadenceReceivedFrame* NewestReceived = NewestReceivedServerFrame.Find(Key);
	const FCadenceReceivedFrame HeldReceived = NewestReceived ? *NewestReceived : FCadenceReceivedFrame();
	const int32 NewestReceivedFrame = HeldReceived.ServerFrame;
	/**
	 * A payload copy of the frame replication already delivered is behind it.
	 * Replication reads a frame's last state and sends again when that changes.
	 */
	const bool bBehindReplication = Provenance == ECadenceProvenance::Payload && HeldReceived.Provenance == ECadenceProvenance::Replication
		&& ServerFrame == NewestReceivedFrame;
	const bool bOlderThanReceived = Provenance != ECadenceProvenance::Replication && NewestReceivedFrame != INDEX_NONE
		&& (ServerFrame < NewestReceivedFrame || bBehindReplication);
	auto NoteReceived = [this, Key, ServerFrame, Provenance]()
	{
		FCadenceReceivedFrame& Newest = NewestReceivedServerFrame.FindOrAdd(Key);
		/** At an equal frame replication's copy is the one the object ends on, so the record takes its name. */
		if (ServerFrame > Newest.ServerFrame || (ServerFrame == Newest.ServerFrame && Provenance == ECadenceProvenance::Replication))
		{
			Newest.ServerFrame = ServerFrame;
			Newest.Provenance = Provenance;
		}
	};
	auto Decline = [&NoteReceived]()
	{
		NoteReceived();
		return false;
	};
	/** The state the channel carried, the fields it left out taken from the state it is held against. */
	auto ArrivedOver = [&Location, &Rotation, Scale, LinearVelocity, AngularVelocity, bSleeping](const FCadenceBodyState& Held)
	{
		FCadenceBodyState Arrived = Held;
		Arrived.X = Location;
		Arrived.R = Rotation;
		Arrived.S = Scale ? *Scale : Held.S;
		Arrived.V = LinearVelocity ? *LinearVelocity : Held.V;
		Arrived.W = AngularVelocity ? *AngularVelocity : Held.W;
		Arrived.bSleeping = bSleeping ? *bSleeping : Held.bSleeping;
		return Arrived;
	};
	/** A state turned away with no slot to land in is still the server's newest, and the stock path applies it: the source's last real state follows it. */
	auto DeclineUnlanded = [this, Object, &Decline, &ArrivedOver, &KeptPayloadFrame]()
	{
		if (!KeptPayloadFrame.IsSet())
		{
			NoteUnlandedServerSummary(Object, ArrivedOver);
		}
		return Decline();
	};
	auto DropOlder = [this, Object, ServerFrame, bLog](const TCHAR* Where, int32 NewerFrame)
	{
		UE_CLOGF(bLog, LogCadence, Log, "[statecache] recv %ls sf=%d: behind frame %d, dropped: %ls", *GetNameSafe(Object), ServerFrame, NewerFrame, Where);
		if (UE::Cadence::Reports::IsEnabled())
		{
			FCadenceCorrectionReport Older;
			Older.World = GetWorld();
			Older.Object = Object;
			Older.ServerFrame = ServerFrame;
			Older.Dropped = ECadenceDroppedArrival::Older;
			UE::Cadence::Reports::BroadcastCorrection(Older);
		}
		return true;
	};

	/** Taking a state from the stock path requires a correction: the resim that would apply it must be running. */
	if (!UCadenceSubsystem::IsClientPredictionEnabled())
	{
		UE_CLOGF(bLog, LogCadence, Log, "[statecache] recv %ls sf=%d: client prediction off, the stock path applies it", *GetNameSafe(Object), ServerFrame);
		return bOlderThanReceived ? DropOlder(TEXT("client prediction off"), NewestReceivedFrame) : DeclineUnlanded();
	}

	const int32 SourceId = FindSourceIdForObject(Object);
	FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
	if (Reg == nullptr || !Reg->Source.IsValid())
	{
		return bOlderThanReceived ? DropOlder(TEXT("untracked"), NewestReceivedFrame) : DeclineUnlanded();
	}

	/** An invalid or attached source is never rewound, so claiming its state would swallow the correction. */
	if (!Reg->Source->IsValid_GameThread() || Reg->Source->IsAttached_GameThread())
	{
		UE_CLOGF(bLog, LogCadence, Log, "[statecache] recv %ls sf=%d: source invalid or attached, the stock path applies it", *GetNameSafe(Object), ServerFrame);
		return bOlderThanReceived ? DropOlder(TEXT("source invalid or attached"), NewestReceivedFrame) : DeclineUnlanded();
	}

	const TWeakObjectPtr<UObject>* TrackedObject = TrackedObjectsById.Find(SourceId);
	if (TrackedObject == nullptr)
	{
		UE_CLOGF(bLog, LogCadence, Log, "[statecache] recv %ls sf=%d: not tracked, the stock path applies it", *GetNameSafe(Object), ServerFrame);
		return bOlderThanReceived ? DropOlder(TEXT("not tracked"), NewestReceivedFrame) : DeclineUnlanded();
	}


	/** No mapping yet (offset unassigned, or a frame before this client's history): stock handles it. */
	uint64 LocalFrame = 0;
	if (!MapServerFrameToLocal(ServerFrame, LocalFrame))
	{
		UE_CLOGF(bLog, LogCadence, Log, "[statecache] recv %ls sf=%d: no frame mapping yet, deferring to the stock path", *GetNameSafe(Object), ServerFrame);
		return bOlderThanReceived ? DropOlder(TEXT("no frame mapping"), NewestReceivedFrame) : DeclineUnlanded();
	}

	/**
	 * A replicated transform of a predicted object whose summary also travels along the <predicts> payload, under the variable frame:
	 * the payload decides where a resim starts, so a replicated transform never starts one before the newest payload, nor on its own ahead of it.
	 * Later than the payload stream, it is kept aside and lands once the stream is past its frame (QueueTransformsThePayloadReached).
	 * Older, it lands in the newest payload's slot, once its own slot is known not to hold it already.
	 */
	const bool bResimsWithPayload = Provenance == ECadenceProvenance::Replication && Reg->bArrivesAlongPayload
		&& NewestPayloadServerFrame != INDEX_NONE && UCadenceSubsystem::IsVariableFrame(GetWorld()) && !IsPlayedBack(*Reg);
	/** One at the stream's own frame waits as well: the payload of that stamp may be the pass before its write. */
	const bool bLaterThanPayload = bResimsWithPayload && !KeptPayloadFrame.IsSet() && ServerFrame >= NewestPayloadServerFrame;

	/** The fields the source is judged on. */
	const ECadenceStateFields ComparedFields = Reg->Source->GetComparedFields();

	/** A frame between two captures lands in the capture after it; the alignment step bridges the rest. */
	int64 Ordinal = CapturePoints.FindLandingOrdinal(LocalFrame);
	if (Ordinal != INDEX_NONE)
	{
		LocalFrame = CapturePoints.PointAt(Ordinal)->Frame;
	}
	else if (IsOlderThanHistory(LocalFrame))
	{
		if (bOlderThanReceived)
		{
			return DropOlder(TEXT("older than the history"), NewestReceivedFrame);
		}
		/** Older than every held capture: nothing to compare with or rewind to, so the head takes it as the newest real state, as an aged-out correction does; what the server left out keeps the last real value, or the head's own prediction before any real state. */
		const FStateFrameEntry* HeadSlot = FindSlot(Reg->Ring, CapturePoints.NewestFrame());
		const FCadenceBodyState Real = ArrivedOver(Reg->LastRealSummary.IsSet() ? Reg->LastRealSummary.GetValue() : ((HeadSlot != nullptr) ? HeadSlot->State.Summary : FCadenceBodyState()));
		if (!CorrectPastHistory(SourceId, *Reg, LocalFrame, ServerFrame, &Real, TConstArrayView<uint8>()))
		{
			return Decline();
		}
		NoteReceived();
		return true;
	}
	/**
	 * A source nothing in the replay writes: the stock path applies what lands,
	 * so a repeat the head never saw is declined, not claimed.
	 */
	const bool bPlayedBack = IsPlayedBack(*Reg);
	/**
	 * The slot already holds a real state of this instant.
	 * From a newer write: this arrival is an older write of the same instant,
	 * dropped whatever it says, the slot keeping the later one.
	 * From the same write's frame, one the compare cannot tell from this:
	 * the same server write arriving a second time, as a transform a <predicts> handler wrote does
	 * once through the Verse payload and once through Iris
	 * when the write was made in the last step before the replication pass.
	 * A write from an earlier catch-up step, or a pass delayed by Verse.Predicts.ReplicationDelaySeconds,
	 * gives the payload a later frame than Iris's stamp, and that copy lands in its own slot and is judged there.
	 * The stamp alone is not the write: two writes in one frame reach a client under one stamp
	 * when the server runs more engine frames than Cadence frames,
	 * and a second the compare tells from the first must land,
	 * unless it is a payload copy of a frame replication already holds.
	 * Nothing new here for the history or the head, and no arrival to count:
	 * claimed on a predicted source, so the stock path leaves the object where it is.
	 * The reports channel names the repeat.
	 */
	FStateFrameEntry* LandedSlot = SlotAtOrdinal(Reg->Ring, Ordinal, LocalFrame);
	/** A real state already in the capture: a repeat when it is this one, and one a transform out of the wait leaves alone when a later replicated write of its stamp put it there. */
	const bool bSlotHoldsReal = LandedSlot != nullptr && IsLandedSlot(*LandedSlot) && LandedSlot->SummaryServerFrame != INDEX_NONE;
	if (bSlotHoldsReal && LandedSlot->SummaryServerFrame > ServerFrame)
	{
		/** On a source nothing predicts the stock path applies what arrives at the head: only the record of the frames received calls one older there. */
		if (!bPlayedBack || bOlderThanReceived)
		{
			return DropOlder(TEXT("a newer write holds the slot"), LandedSlot->SummaryServerFrame);
		}
	}
	FStateDivergence RepeatDivergence;
	const bool bLaterWriteOfStampLanded = KeptPayloadFrame.IsSet() && bSlotHoldsReal && LandedSlot->SummaryProvenance == ECadenceProvenance::Replication && LandedSlot->SummaryArrivalSerial > KeptArrivalSerial;
	if (bSlotHoldsReal && LandedSlot->SummaryServerFrame == ServerFrame
		&& (bLaterWriteOfStampLanded || !DivergesPastThresholds(LandedSlot->State.Summary, ArrivedOver(LandedSlot->State.Summary), Scale != nullptr, LinearVelocity != nullptr, AngularVelocity != nullptr, ComparedFields, RepeatDivergence)))
	{
		/**
		 * Replication repeating a landed state takes the frame over, in the slot and in the record,
		 * so a later payload copy is behind.
		 */
		if (Provenance == ECadenceProvenance::Replication)
		{
			LandedSlot->SummaryProvenance = ECadenceProvenance::Replication;
			/** A new arrival that repeats the slot is the server's later word of this stamp: a write kept before it is behind it. */
			if (!KeptPayloadFrame.IsSet())
			{
				LandedSlot->SummaryArrivalSerial = NextSummaryArrivalSerial++;
			}
			FCadenceReceivedFrame* Received = NewestReceivedServerFrame.Find(Key);
			if (Received != nullptr && Received->ServerFrame == ServerFrame)
			{
				Received->Provenance = ECadenceProvenance::Replication;
			}
		}
		/** The payload carries this source's summary: from here its replicated copies may wait for the payload's. */
		if (Provenance == ECadenceProvenance::Payload)
		{
			Reg->bArrivesAlongPayload = true;
		}
		UE_CLOGF(bLog, LogCadence, Log, "[statecache] recv %ls sf=%d lf=%llu: a real state of frame %d already holds the slot: a repeat", *GetNameSafe(Object), ServerFrame, (unsigned long long)LocalFrame, LandedSlot->SummaryServerFrame);
		if (UE::Cadence::Reports::IsEnabled())
		{
			FCadenceCorrectionReport Repeat;
			Repeat.World = GetWorld();
			Repeat.Object = Object;
			Repeat.LocalFrame = LocalFrame;
			Repeat.ServerFrame = ServerFrame;
			Repeat.Dropped = ECadenceDroppedArrival::Repeat;
			UE::Cadence::Reports::BroadcastCorrection(Repeat);
		}
		/** On a source nothing predicts the head is the stock path's: declined, so the stock path applies it, unless it is older than a frame the object holds. */
		if (bPlayedBack)
		{
			return bOlderThanReceived ? true : Decline();
		}
		return true;
	}
	/**
	 * A payload copy of the frame replication delivered is behind it,
	 * whatever it says: dropped before it can replace that state.
	 * The record knows the copy the stock path applied, the slot the one that landed here.
	 */
	const bool bSlotHoldsReplication = bSlotHoldsReal && LandedSlot->SummaryServerFrame == ServerFrame
		&& LandedSlot->SummaryProvenance == ECadenceProvenance::Replication;
	if (bBehindReplication || (Provenance == ECadenceProvenance::Payload && bSlotHoldsReplication))
	{
		return DropOlder(TEXT("replication holds the frame"), ServerFrame);
	}
	/**
	 * No slot of this instant to judge it against:
	 * an arrival older than the newest frame received is dropped before anything notes it.
	 */
	if (bOlderThanReceived && LandedSlot == nullptr)
	{
		return DropOlder(TEXT("no cached prediction"), NewestReceivedFrame);
	}
	/** The payload carries this source's summary: from here its replicated copies may wait for the payload's, whichever copy of a write came first. */
	if (Provenance == ECadenceProvenance::Payload)
	{
		Reg->bArrivesAlongPayload = true;
	}
	/** Ahead of the payload stream it stays out of the history, so nothing is stamped, written or made a boundary before the vars it was written from arrive. */
	if (bLaterThanPayload && LandedSlot != nullptr)
	{
		FLeftToPayloadState Arrived;
		Arrived.ServerFrame = ServerFrame;
		Arrived.Location = Location;
		Arrived.Rotation = Rotation;
		Arrived.Scale = (Scale != nullptr) ? TOptional<FVector>(*Scale) : TOptional<FVector>();
		Arrived.LinearVelocity = (LinearVelocity != nullptr) ? TOptional<FVector>(*LinearVelocity) : TOptional<FVector>();
		Arrived.AngularVelocity = (AngularVelocity != nullptr) ? TOptional<FVector>(*AngularVelocity) : TOptional<FVector>();
		Arrived.bSleeping = (bSleeping != nullptr) ? TOptional<bool>(*bSleeping) : TOptional<bool>();
		const FCadenceBodyState PredictedHere = LandedSlot->State.Summary;
		const bool bDivergedPastOwnChange = DivergesPastOwnChange(*Reg, Ordinal, LocalFrame, PredictedHere, ArrivedOver(PredictedHere), Scale != nullptr);
		UE_CLOGF(bLog, LogCadence, Log, "[statecache] recv %ls sf=%d lf=%llu: kept aside for the payload stream, at sf=%d", *GetNameSafe(Object), ServerFrame, static_cast<unsigned long long>(LocalFrame), NewestPayloadServerFrame);
		KeepTransformAsideForPayload(Object, SourceId, Ordinal, LocalFrame, Arrived, bDivergedPastOwnChange);
		return true;
	}
	/**
	 * No resim starts before the payload a replicated transform is queued with: the newest for one that arrives older than it,
	 * the one that reached its frame for one that waited. A transform in an earlier capture than that payload's
	 * lands in the payload's slot under its own stamp, which the alignment step integrates from.
	 * A newer transform of the object in that slot supersedes it.
	 */
	bool bLandsInPayloadSlot = false;
	const uint64 PayloadLandingFrame = KeptPayloadFrame.Get(NewestPayloadLandingFrame);
	/** Snapped to its capture again: a label taken while that capture was still open may name none by now. */
	const int64 PayloadOrdinal = (bResimsWithPayload && !bLaterThanPayload && PayloadLandingFrame != TNumericLimits<uint64>::Max()) ? CapturePoints.FindLandingOrdinal(PayloadLandingFrame) : INDEX_NONE;
	const uint64 PayloadCaptureFrame = (PayloadOrdinal != INDEX_NONE) ? CapturePoints.PointAt(PayloadOrdinal)->Frame : TNumericLimits<uint64>::Max();
	if (PayloadOrdinal != INDEX_NONE && LocalFrame < PayloadCaptureFrame)
	{
		const FStateFrameEntry* PayloadSlot = SlotAtOrdinal(Reg->Ring, PayloadOrdinal, PayloadCaptureFrame);
		if (PayloadSlot != nullptr && IsLandedSlot(*PayloadSlot) && PayloadSlot->SummaryServerFrame != INDEX_NONE)
		{
			/** A second write under the stamp the slot holds lands when the compare tells it from the first, as in its own slot. */
			FStateDivergence SameStampDivergence;
			if (PayloadSlot->SummaryServerFrame > ServerFrame || (PayloadSlot->SummaryServerFrame == ServerFrame
				&& ((KeptPayloadFrame.IsSet() && PayloadSlot->SummaryProvenance == ECadenceProvenance::Replication && PayloadSlot->SummaryArrivalSerial > KeptArrivalSerial) || !DivergesPastThresholds(PayloadSlot->State.Summary, ArrivedOver(PayloadSlot->State.Summary), Scale != nullptr, LinearVelocity != nullptr, AngularVelocity != nullptr, ComparedFields, SameStampDivergence))))
			{
				return DropOlder(TEXT("a newer write holds the payload's slot"), PayloadSlot->SummaryServerFrame);
			}
		}
		Ordinal = PayloadOrdinal;
		LocalFrame = PayloadCaptureFrame;
		bLandsInPayloadSlot = true;
	}
	/** The frame of a payload's slot keeps the payload's stamp, the slot written below carrying this state's own; a payload that landed nothing there left the frame without one, which the alignment step needs. */
	const FCadenceFrameMeta* PayloadFrameMeta = bLandsInPayloadSlot ? FrameMetas.Find(LocalFrame) : nullptr;
	if (!bLandsInPayloadSlot || PayloadFrameMeta == nullptr || PayloadFrameMeta->AuthoritativeStamp == INDEX_NONE)
	{
		NoteAuthoritativeStamp(LocalFrame, ServerFrame);
	}
	/** A transform that waited was counted as an arrival when it came. */
	const FStateFrameEntry* PredictedSlot = SlotAtOrdinal(Reg->Ring, Ordinal, LocalFrame);
	/** With no slot to resim from, taking back a later slot's older state would replay its prediction over the state the stock path applies now. */
	const int64 TakeBackFrame = (PredictedSlot != nullptr) ? static_cast<int64>(ServerFrame) : static_cast<int64>(INDEX_NONE);
	/** A transform that waited was counted as an arrival when it came: only the states the server sent before it are taken back now. */
	const uint64 OldestClearedTimeoutCorrection = KeptPayloadFrame.IsSet() ? TakeBackStatesAfter(*Reg, LocalFrame, /*bOpaque*/ false, TakeBackFrame, /*bTimeoutCorrections*/ false) : NoteRealArrival(*Reg, LocalFrame, /*bOpaque*/ false, TakeBackFrame);
	const bool bClearedTimeoutCorrection = OldestClearedTimeoutCorrection != TNumericLimits<uint64>::Max();

	const FCadenceSourceState* PredictedEntry = PredictedSlot ? &PredictedSlot->State : nullptr;
	if (PredictedEntry == nullptr)
	{
		/** No cached prediction (warm-up or evicted): do not suppress; stock path snaps (visible correction, not drift). The state is still the newest real one a later silence is judged against. */
		if (IsNewestRealSummary(*Reg, LocalFrame, ServerFrame))
		{
			Reg->LastRealSummary = ArrivedOver(Reg->LastRealSummary.Get(FCadenceBodyState()));
			Reg->LastRealSummaryFrame = LocalFrame;
			Reg->LastRealSummaryServerFrame = ServerFrame;
		}
		/** A timeout correction this state cleared had moved the object onto the baseline; with no slot of this frame to resim from, the resim starts at the oldest restored prediction, and no aligned compare may skip it. */
		if (bClearedTimeoutCorrection)
		{
			if (UObject* Tracked = TrackedObject->Get())
			{
				QueueGTResim(Tracked, OldestClearedTimeoutCorrection, /*bResimsInput*/ false, /*bLandsLater*/ false, /*bAlwaysResims*/ true);
			}
		}
		if (bLog)
		{
			UE_CADENCE_LOG(Log, "[statecache] recv %ls sf=%d lf=%llu: no cached prediction, deferring to the stock path", *GetNameSafe(Object), ServerFrame, LocalFrame);
		}
		return Decline();
	}
	/** The state lands in its slot below, so the frame counts from here. */
	NoteReceived();

	/** Copied: the stomp below overwrites the slot this was read from. */
	const FCadenceBodyState Predicted = PredictedEntry->Summary;
	/** The slot held a timeout correction, which the head was built on: a state that differs from it is applied by a resim, whatever the prediction kept from before the correction says. */
	const bool bReplacesTimeoutCorrection = PredictedSlot->SummaryProvenance == ECadenceProvenance::TimeoutCorrected;

	/** Fields the channel did not carry keep the prediction's value, since this state is written into the slot; in a capture a coalesced resim stepped over that prediction is the forward pass's, so they come from the recomputed capture before it. */
	const int64 MergeOrdinal = CapturePoints.IsStaleAt(Ordinal) ? FreshOrdinalAtOrBefore(Ordinal) : Ordinal;
	const FStateFrameEntry* MergeSlot = (MergeOrdinal != INDEX_NONE && MergeOrdinal != Ordinal) ? SlotAtOrdinal(Reg->Ring, MergeOrdinal, CapturePoints.PointAt(MergeOrdinal)->Frame) : PredictedSlot;
	const FCadenceBodyState Merge = (MergeSlot != nullptr) ? MergeSlot->State.Summary : Predicted;
	/** What earlier states carried into this slot stands only while the merge is over the slot itself and its summary is a landed state: merged over another capture, or under a prediction or a timeout correction, their fields are no longer in the summary. */
	const ECadenceStateFields KeptCarried = (MergeSlot == PredictedSlot && IsLandedSlot(*PredictedSlot)) ? PredictedSlot->SummaryCarried : ECadenceStateFields::None;
	const FCadenceBodyState Target = ArrivedOver(Merge);

	/** The baseline a later silence is judged against: the newest real state, whatever slot it landed in; not a copy behind a frame the object already received. */
	if (!bOlderThanReceived && IsNewestRealSummary(*Reg, LocalFrame, ServerFrame))
	{
		Reg->LastRealSummary = Target;
		Reg->LastRealSummaryFrame = LocalFrame;
		Reg->LastRealSummaryServerFrame = ServerFrame;
	}

	/** Thresholded only on fields the source declares meaningful AND the channel carried: a source is not judged on data nobody sent. */
	FStateDivergence Divergence;
	bool bDiverged = DivergesPastThresholds(Predicted, Target, Scale != nullptr, LinearVelocity != nullptr, AngularVelocity != nullptr, ComparedFields, Divergence);

	const bool bPastThreshold = bDiverged;
	/** A timeout correction this state clears had moved the object onto the baseline; the resim from here puts it back on the restored prediction. */
	bDiverged |= bClearedTimeoutCorrection;
	/** A prediction a coalesced resim stepped over is the forward pass's, not the resim's: the state is applied as diverged and not counted as a compare. */
	const bool bStale = CapturePoints.IsStaleAt(Ordinal);
	bDiverged |= bStale;

	/** A slot already holding real state compares the server with itself, not with a prediction. */
	if (!bPlayedBack && PredictedSlot->SummaryProvenance == ECadenceProvenance::Predicted && !bStale)
	{
		++Counters.NumCompares;
		Counters.NumAboveThreshold += bPastThreshold ? 1 : 0;
		if (EnumHasAnyFlags(ComparedFields, ECadenceStateFields::Position))
		{
			++Counters.NumPositionCompares;
			Counters.SumPosErrCm += Divergence.PosErrCm;
			Counters.MaxPosErrCm = FMath::Max(Counters.MaxPosErrCm, Divergence.PosErrCm);
		}
	}

	/**
	 * Broadcast once this function is done with Reg and TrackedObject, so a listener may change the registry.
	 * A played-back source reports no correction: there was no prediction to judge.
	 */
	TOptional<FCadenceCorrectionReport> Report;
	if (UE::Cadence::Reports::IsEnabled() && !bPlayedBack)
	{
		Report.Emplace();
		Report->World = GetWorld();
		Report->Object = Object;
		Report->LocalFrame = LocalFrame;
		Report->ServerFrame = ServerFrame;
		Report->PosErrCm = Divergence.PosErrCm;
		Report->RotErrDeg = Divergence.RotErrDeg;
		Report->ScaleErr = Divergence.ScaleErr;
		Report->bAboveThreshold = bDiverged;
	}
	ON_SCOPE_EXIT
	{
		if (Report.IsSet())
		{
			UE::Cadence::Reports::BroadcastCorrection(*Report);
		}
	};

	if (GCadenceStateForceMispredict != 0)
	{
		bDiverged = true;
	}

	/** Per-frame prediction compares a slot up to a frame away from the server's instant, so the variable frame replays every state rather than trusting the thresholds. */
	if (UCadenceSubsystem::IsVariableFrame(GetWorld()) && UCadenceSubsystem::IsVariableFrameResimAlways(GetWorld()))
	{
		bDiverged = true;
	}

	/**
	 * A replicated state that lands under another dependent than its capture recorded is relative to the dependent in place,
	 * and so is every capture taken since.
	 * Replication alone: it is what tells a client what a state follows, and a payload copy of the frame knows nothing of it.
	 * Not a transform that lands out of its wait: it lands after its batch, where the dependent in place may be a later frame's, and they were moved in the batch it arrived in.
	 */
	if (Provenance == ECadenceProvenance::Replication && !KeptPayloadFrame.IsSet() && Ordinal != INDEX_NONE)
	{
		MoveDependentTransforms(SourceId, Ordinal);
		/** Looked up again: the source read its dependent, a callout that can register or unregister sources. */
		Reg = Sources.Find(SourceId);
		TrackedObject = TrackedObjectsById.Find(SourceId);
		if (Reg == nullptr || !Reg->Source.IsValid() || TrackedObject == nullptr)
		{
			return bOlderThanReceived ? DropOlder(TEXT("untracked"), NewestReceivedFrame) : Decline();
		}
	}

	/** Every server state lands in its slot, diverged or not, so any later rewind that reads this frame starts from server state. */
	if (FStateFrameEntry* Written = WriteSlotSummaryOnlyAtOrdinal(Reg->Ring, Ordinal, LocalFrame, Target, Provenance))
	{
		Written->AuthoritativeStamp = ServerFrame;
		Written->bSummaryBeforeSpan = bLandsInPayloadSlot;
		Written->SummaryServerFrame = ServerFrame;
		Written->SummaryArrivalSerial = KeptPayloadFrame.IsSet() ? KeptArrivalSerial : NextSummaryArrivalSerial++;
		Written->bSummaryDiverged |= bDiverged;
	}
	/** A landed summary is a resim boundary: only the recapture after the frame before it restores the server's state, so a coalesced group ends before it unless it folds over landed states; its lag behind the newest capture is noted for the stats. */
	if (Ordinal != INDEX_NONE)
	{
		CapturePoints.CommitBoundaryAt(Ordinal);
		NoteLandingLag(CapturePoints.PointAt(Ordinal)->Frame);
	}
	/** What the channel carried, for a FromClientState step that applies the state at the server's instant and leaves the other fields as the resim has them. */
	if (FStateFrameEntry* Carrying = SlotAtOrdinal(Reg->Ring, Ordinal, LocalFrame))
	{
		Carrying->SummaryCarried = KeptCarried | ECadenceStateFields::Position | ECadenceStateFields::Rotation | ((Scale != nullptr) ? ECadenceStateFields::Scale : ECadenceStateFields::None)
			| ((LinearVelocity != nullptr) ? ECadenceStateFields::LinearVelocity : ECadenceStateFields::None) | ((AngularVelocity != nullptr) ? ECadenceStateFields::AngularVelocity : ECadenceStateFields::None);
	}

	/**
	 * A source nothing in the replay writes, server driven
	 * or driven by local code outside the replay, is no prediction to judge:
	 * its slot keeps the server's state for the frames a replay plays back, and the stock path applies it at head.
	 * Returning false leaves the received value in the object.
	 * Older than a frame the object already holds, it is history alone: claimed, so the head keeps the newer value.
	 */
	if (bPlayedBack)
	{
		return bOlderThanReceived;
	}

	/** Below the thresholds the prediction stands and the slot keeps the server state for a later resim to start from, as under ResimAlways 0 and the fixed model; the compare is raw, so an error the alignment gap hides waits for the next state. */
	if (!bDiverged)
	{
		return true;
	}

	if (UObject* Tracked = TrackedObject->Get())
	{
		/** A state in a capture a coalesced resim stepped over rewinds from the recomputed capture before it, where the other objects' slots are the resim's; with none held, or none this source has a slot at, it waits in its slot for the next state. */
		uint64 RewindFrame = LocalFrame;
		if (bStale)
		{
			const int64 FreshOrdinal = FreshOrdinalAtOrBefore(Ordinal);
			if (FreshOrdinal == INDEX_NONE || SlotAtOrdinal(Reg->Ring, FreshOrdinal, CapturePoints.PointAt(FreshOrdinal)->Frame) == nullptr)
			{
				/** Nothing to resim from: declined, so the stock write applies the state at the head now, while the slot keeps it for the next state. */
				++Counters.NumRewindsSkippedStaleHistory;
				return false;
			}
			RewindFrame = CapturePoints.PointAt(FreshOrdinal)->Frame;
		}
		/** A state that withdrew a timeout correction past it, or replaced one in its own slot, is resimulated whatever the aligned compare finds: the head was built on that correction, and a state that agrees with the prediction at its own frame says nothing of the frames after it. */
		QueueGTResim(Tracked, RewindFrame, /*bResimsInput*/ false, /*bLandsLater*/ bStale, /*bAlwaysResims*/ bClearedTimeoutCorrection || bReplacesTimeoutCorrection);
		if (bLog)
		{
			UE_CADENCE_LOG(Log, "[statecache] MISPREDICT %ls sf=%d lf=%llu pos=%.2f rotDeg=%.2f scale=%.3f linV=%.2f angVdeg=%.2f -> GT resim queued",
				*Reg->Source->GetDebugName(), ServerFrame, LocalFrame, Divergence.PosErrCm, Divergence.RotErrDeg, Divergence.ScaleErr, Divergence.LinVelErr, Divergence.AngVelErrDeg);
		}
	}
	return true;
}

void UCadenceStateCacheSubsystem::ReadTrackedStates(TArray<FCadenceTrackedState>& OutStates) const
{
	check(IsInGameThread());
	OutStates.Reset();

	for (const TPair<int32, TWeakObjectPtr<UObject>>& Pair : TrackedObjectsById)
	{
		UObject* Object = Pair.Value.Get();
		const FRegisteredSource* Reg = Sources.Find(Pair.Key);
		if (Object == nullptr || Reg == nullptr || !Reg->Source.IsValid() || !Reg->Source->IsValid_GameThread() || Reg->Source->IsAttached_GameThread())
		{
			continue;
		}

		FCadenceBodyState State;
		if (!Reg->Source->ReadState_GameThread(State))
		{
			continue;
		}

		FCadenceTrackedState& Tracked = OutStates.AddDefaulted_GetRef();
		Tracked.Object = Object;
		Tracked.State = State;
	}
}

int32 UCadenceStateCacheSubsystem::PeekEarliestPendingGTResimFrame() const
{
	check(IsInGameThread());

	int32 Earliest = INDEX_NONE;
	for (const FCadenceGTResimTarget& Target : PendingGTResims)
	{
		if (!Target.Object.IsValid())
		{
			continue;
		}

		const int32 Frame = static_cast<int32>(Target.LocalFrame);
		if (Earliest == INDEX_NONE || Frame < Earliest)
		{
			Earliest = Frame;
		}
	}

	return Earliest;
}

void UCadenceStateCacheSubsystem::RequeuePendingGTResims(TConstArrayView<FCadenceGTResimTarget> Targets)
{
	check(IsInGameThread());

	/** Coalesce unhonorable targets per object onto earliest divergence frame. */
	for (const FCadenceGTResimTarget& Target : Targets)
	{
		if (Target.Object.IsValid())
		{
			QueueGTResim(Target);
		}
	}
}

void UCadenceStateCacheSubsystem::RequeueGTResimsAtFreshCaptures(TConstArrayView<FCadenceGTResimTarget> Targets)
{
	check(IsInGameThread());
	for (FCadenceGTResimTarget Target : Targets)
	{
		const int64 Ordinal = CapturePoints.FindOrdinal(Target.LocalFrame);
		if (Ordinal != INDEX_NONE && CapturePoints.IsStaleAt(Ordinal))
		{
			/** As a state landing in a stepped-over capture: from the recomputed capture before it, where the other objects' slots are a resim's, or not at all when the source has no slot there. */
			const int64 FreshOrdinal = FreshOrdinalAtOrBefore(Ordinal);
			FRegisteredSource* Reg = FindSource(Target.Object.Get());
			if (FreshOrdinal == INDEX_NONE || Reg == nullptr || SlotAtOrdinal(Reg->Ring, FreshOrdinal, CapturePoints.PointAt(FreshOrdinal)->Frame) == nullptr)
			{
				++Counters.NumRewindsSkippedStaleHistory;
				continue;
			}
			Target.LocalFrame = CapturePoints.PointAt(FreshOrdinal)->Frame;
			Target.bLandsLater = true;
		}
		if (Target.Object.IsValid())
		{
			QueueGTResim(Target);
		}
	}
}

bool UCadenceStateCacheSubsystem::IsOlderThanHistory(uint64 LocalFrame) const
{
	return CapturePoints.HasAny() && LocalFrame < CapturePoints.OldestFrame();
}

bool UCadenceStateCacheSubsystem::CorrectPastHistory(int32 SourceId, FRegisteredSource& Reg, uint64 LocalFrame, int64 ServerStamp, const FCadenceBodyState* Summary, TConstArrayView<uint8> Opaque)
{
	const bool bOpaque = (Summary == nullptr);
	NoteRealArrival(Reg, LocalFrame, bOpaque);
	if (!bOpaque && IsNewestRealSummary(Reg, LocalFrame, static_cast<int32>(ServerStamp)))
	{
		Reg.LastRealSummary = *Summary;
		Reg.LastRealSummaryFrame = LocalFrame;
		Reg.LastRealSummaryServerFrame = (ServerStamp > 0) ? static_cast<int32>(ServerStamp) : static_cast<int32>(INDEX_NONE);
	}
	else if (bOpaque)
	{
		NoteNewestRealOpaque(Reg, LocalFrame, ServerStamp, Opaque);
	}
	/** The newest capture is the head the drive restores at the frame's end: the frame's own while a state arrives during the tick, the next frame's once it was captured. */
	const uint64 HeadSlot = CapturePoints.NewestFrame();
	const bool bStomped = ApplyMispredictTimeoutCorrection(SourceId, bOpaque, HeadSlot, TEXT("older than the history"));
	/** A state from before the first capture the ring ever held lost nothing to the depth: an engagement's first server states name frames its captures start after. */
	if (CapturePoints.Oldest() == 0)
	{
		UE_CADENCE_LOG(Verbose, "[statecache] a %ls state for lf=%llu is from before the first capture (lf=%llu): %ls",
			bOpaque ? TEXT("opaque") : TEXT("summary"), (unsigned long long)LocalFrame, (unsigned long long)CapturePoints.OldestFrame(),
			bStomped ? TEXT("the head takes the newest real state and nothing replays.") : TEXT("the stock path applies it."));
		return bStomped;
	}
	NotePastHistoryArrival(LocalFrame, ServerStamp, bOpaque, bStomped);
	return bStomped;
}

void UCadenceStateCacheSubsystem::NotePastHistoryArrival(uint64 LocalFrame, int64 ServerStamp, bool bOpaque, bool bStomped)
{
	++Counters.NumPastHistoryArrivals;
	Counters.NumPastHistoryOpaqueArrivals += bOpaque ? 1 : 0;
	++PastHistoryArrivalsSinceWarn;
	const uint64 OldestFrame = CapturePoints.OldestFrame();
	const uint64 AgeFrames = (OldestFrame != TNumericLimits<uint64>::Max() && OldestFrame > LocalFrame) ? OldestFrame - LocalFrame : 0;
	PastHistoryMaxAgeFrames = FMath::Max(PastHistoryMaxAgeFrames, AgeFrames);
	/** The oldest capture's clock against the state's own stamp where the caller had one (its step under the variable frame, its frame under the fixed tick), else against its frame's meta while that is held: the age in the server's steps tells late data (the stamps are far apart) from a mapping that moved (they are not). */
	const FCadenceFrameMeta* OldestMeta = FrameMetas.Find(OldestFrame);
	const FCadenceFrameMeta* ArrivalMeta = FrameMetas.Find(LocalFrame);
	int64 ArrivalStep = INDEX_NONE;
	if (ServerStamp > 0)
	{
		ArrivalStep = ServerStamp;
		if (UCadenceSubsystem::IsVariableFrame(GetWorld()))
		{
			double ArrivalFraction = 0.0;
			UCadenceSubsystem::DecodeStamp(ServerStamp, ArrivalStep, ArrivalFraction);
		}
	}
	else if (ArrivalMeta != nullptr)
	{
		ArrivalStep = ArrivalMeta->ServerStamp;
	}
	if (OldestMeta != nullptr && OldestMeta->ServerStamp != INDEX_NONE && ArrivalStep != INDEX_NONE)
	{
		PastHistoryMaxAgeSteps = FMath::Max(PastHistoryMaxAgeSteps, OldestMeta->ServerStamp - ArrivalStep);
	}

	const UWorld* World = GetWorld();
	const double Now = World ? World->GetRealTimeSeconds() : 0.0;
	/** The first one at once (the aged-out warning's flag is not this one's); the rest summarised every interval while they keep coming, so a stream that stays past the history shows in the log without flooding it. */
	const bool bFirst = PastHistoryWarnedAtSeconds < 0.0;
	const bool bDue = GCadenceStatePastHistoryWarnSeconds > 0.0f && PastHistoryWarnedAtSeconds >= 0.0 && Now - PastHistoryWarnedAtSeconds >= GCadenceStatePastHistoryWarnSeconds;
	if (!bFirst && !bDue)
	{
		return;
	}
	if (bFirst)
	{
		UE_CADENCE_LOG(Warning, "[statecache] a %ls state for lf=%llu is older than lf=%llu, the oldest capture held: %ls",
			bOpaque ? TEXT("opaque") : TEXT("summary"), (unsigned long long)LocalFrame, (unsigned long long)OldestFrame,
			bStomped ? TEXT("the head takes the newest real state and nothing replays.") : TEXT("the stock path applies it."));
	}
	else
	{
		UE_CADENCE_LOG(Warning, "[statecache] %d more server states older than the history in the last %.0f s, up to %llu frames and %lld server steps past the oldest capture held (now lf=%llu, head lf=%llu): the head takes each and nothing resims; the server's data is arriving late, or this client's clocks moved past it.",
			PastHistoryArrivalsSinceWarn, Now - PastHistoryWarnedAtSeconds, (unsigned long long)PastHistoryMaxAgeFrames, (long long)PastHistoryMaxAgeSteps, (unsigned long long)OldestFrame, (unsigned long long)CapturePoints.NewestFrame());
	}
	PastHistoryWarnedAtSeconds = Now;
	PastHistoryArrivalsSinceWarn = 0;
	PastHistoryMaxAgeFrames = 0;
	PastHistoryMaxAgeSteps = 0;
}

int32 UCadenceStateCacheSubsystem::AgeOutPendingGTResims(uint64 OldestRestorableFrame, uint64 LiveFrame)
{
	check(IsInGameThread());

	const int32 NumDead = PendingGTResims.RemoveAll([](const FCadenceGTResimTarget& Target) { return !Target.Object.IsValid(); });
	TArray<FCadenceGTResimTarget, TInlineAllocator<4>> TooOld;
	for (int32 Index = PendingGTResims.Num() - 1; Index >= 0; --Index)
	{
		if (PendingGTResims[Index].LocalFrame < OldestRestorableFrame)
		{
			TooOld.Add(PendingGTResims[Index]);
			PendingGTResims.RemoveAtSwap(Index, EAllowShrinking::No);
		}
	}
	if (NumDead > 0 || !TooOld.IsEmpty())
	{
		RebuildPendingGTResimIndex();
	}
	if (TooOld.IsEmpty())
	{
		return 0;
	}
	Counters.NumAgedOutCorrections += TooOld.Num();

	/** A state too old to rewind to still disagreed with the prediction: the source's last real state is a better head than that prediction. */
	int32 NumStomped = 0;
	for (const FCadenceGTResimTarget& Target : TooOld)
	{
		/** A resim queued to record captures has no state behind it that disagreed with the prediction: the source keeps its head. */
		if (Target.bRecordsCaptures)
		{
			continue;
		}
		const int32 SourceId = FindSourceIdForObject(Target.Object.Get());
		const FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
		if (Reg == nullptr)
		{
			continue;
		}
		/** A state still kept from before the first predicted write (frame 0) is no state that disagreed with the prediction: it is left to the misprediction timeout. */
		const bool bLandsSummary = Reg->LastRealSummaryFrame != 0 && !HasTransformAwaitingPayload(Target.Object.Get());
		const bool bLandsOpaque = Reg->LastRealOpaqueFrame != 0;
		const bool bSummaryStomped = bLandsSummary && ApplyMispredictTimeoutCorrection(SourceId, /*bOpaque*/ false, LiveFrame, TEXT("aged out of the history"));
		const bool bOpaqueStomped = bLandsOpaque && ApplyMispredictTimeoutCorrection(SourceId, /*bOpaque*/ true, LiveFrame, TEXT("aged out of the history"));
		NumStomped += (bSummaryStomped || bOpaqueStomped) ? 1 : 0;
	}
	/** Warned once per engagement: corrections that keep arriving past the history would repeat it every frame. */
	if (bWarnedAgedOut)
	{
		return TooOld.Num();
	}
	bWarnedAgedOut = true;
	UE_CADENCE_LOG(Warning, "[statecache] %d queued resim(s) older than lf=%llu, the oldest the state rings can restore: %d corrected at the head from the last real state, %d dropped, keeping their state until the next server state for them.",
		TooOld.Num(), (unsigned long long)OldestRestorableFrame, NumStomped, TooOld.Num() - NumStomped);
	return TooOld.Num();
}

bool UCadenceStateCacheSubsystem::IsNewestRealSummary(const FRegisteredSource& Reg, uint64 LocalFrame, int32 ServerFrame) const
{
	if (Reg.LastRealSummaryFrame == TNumericLimits<uint64>::Max())
	{
		return true;
	}
	/** With both frames known the server's own order decides, whichever slots the tick offset put the two states in. */
	if (GCadenceStateNewestServerStateWins != 0 && ServerFrame > 0 && Reg.LastRealSummaryServerFrame != INDEX_NONE)
	{
		return ServerFrame >= Reg.LastRealSummaryServerFrame;
	}
	return LocalFrame >= Reg.LastRealSummaryFrame;
}

bool UCadenceStateCacheSubsystem::IsNewestRealOpaque(const FRegisteredSource& Reg, uint64 LocalFrame, int64 ServerStamp) const
{
	if (Reg.LastRealOpaqueFrame == TNumericLimits<uint64>::Max())
	{
		return true;
	}
	/** With both stamps known the server's own order decides, whichever slots the tick offset put the two states in. */
	if (GCadenceStateNewestServerStateWins != 0 && ServerStamp > 0 && Reg.LastRealOpaqueServerFrame != INDEX_NONE)
	{
		return ServerStamp >= Reg.LastRealOpaqueServerFrame;
	}
	return LocalFrame >= Reg.LastRealOpaqueFrame;
}

void UCadenceStateCacheSubsystem::NoteNewestRealOpaque(FRegisteredSource& Reg, uint64 LocalFrame, int64 ServerStamp, TConstArrayView<uint8> Bytes)
{
	if (!IsNewestRealOpaque(Reg, LocalFrame, ServerStamp))
	{
		return;
	}
	Reg.LastRealOpaque.Reset();
	Reg.LastRealOpaque.Append(Bytes.GetData(), Bytes.Num());
	/** The slot the newest state sits in, also where a move of the tick offset put it before the one it replaces: the timeout judges predictions from there. */
	Reg.LastRealOpaqueFrame = LocalFrame;
	Reg.LastRealOpaqueServerFrame = (ServerStamp > 0) ? ServerStamp : static_cast<int64>(INDEX_NONE);
}

uint64 UCadenceStateCacheSubsystem::NoteRealArrival(FRegisteredSource& Reg, uint64 LocalFrame, bool bOpaque, int64 ServerStamp)
{
	/** A maximum that eases towards smaller samples by an eighth of the difference: a hitch widens the window, a run of regular arrivals narrows it back within a few. */
	auto EaseMaximum = [](double Estimate, double Sample) -> double
	{
		return (Sample >= Estimate) ? Sample : Estimate - (Estimate - Sample) / 8.0;
	};
	FRegisteredSource::FArrivalStats& Arrivals = bOpaque ? Reg.OpaqueArrivals : Reg.SummaryArrivals;
	if (CapturePoints.HasAny())
	{
		/** In seconds of capture instants, so a change of frame rate does not rescale them: the delivery lag is the newest capture's instant minus the landing capture's. */
		const double NowSeconds = CapturePoints.PointAt(CapturePoints.Newest())->InstantSeconds;
		const int64 LandingOrdinal = CapturePoints.FindOrdinalAtOrBefore(LocalFrame);
		/** A state older than the history says nothing of how long delivery takes, only that it took longer than the history is deep: the lag keeps what the states inside it showed. */
		if (LandingOrdinal != INDEX_NONE)
		{
			const double LagSeconds = FMath::Max(NowSeconds - CapturePoints.PointAt(LandingOrdinal)->InstantSeconds, 0.0);
			Arrivals.LagSeconds = EaseMaximum(Arrivals.LagSeconds, LagSeconds);
			/** Every source's lag, for the channels that have shown none of their own. */
			double& WorldLagSeconds = bOpaque ? WorldOpaqueLagSeconds : WorldSummaryLagSeconds;
			WorldLagSeconds = EaseMaximum(WorldLagSeconds, LagSeconds);
		}
		if (Arrivals.LastArrivalSeconds >= 0.0 && NowSeconds > Arrivals.LastArrivalSeconds)
		{
			/** A gap past the cap is a silence the source came back from, not how often it sends. */
			const double MaxGapSeconds = FMath::Max(static_cast<double>(GCadenceStateMispredictTimeoutMaxGapMs), 0.0) / 1000.0;
			Arrivals.GapSeconds = EaseMaximum(Arrivals.GapSeconds, FMath::Min(NowSeconds - Arrivals.LastArrivalSeconds, MaxGapSeconds));
		}
		Arrivals.LastArrivalSeconds = NowSeconds;
	}
	++Arrivals.Count;
	Reg.TimeoutCorrections = 0;
	uint64& NewestReal = bOpaque ? NewestRealOpaqueFrame : NewestRealSummaryFrame;
	NewestReal = (NewestReal == TNumericLimits<uint64>::Max()) ? LocalFrame : FMath::Max(NewestReal, LocalFrame);

	/** Real data always wins: a timeout correction of this channel about a later slot is forgotten and the resim from this slot decides. */
	uint64& LastTimeoutCorrection = bOpaque ? Reg.LastTimeoutCorrectionOpaqueFrame : Reg.LastTimeoutCorrectionSummaryFrame;
	if (LastTimeoutCorrection != TNumericLimits<uint64>::Max() && LastTimeoutCorrection > LocalFrame)
	{
		LastTimeoutCorrection = TNumericLimits<uint64>::Max();
	}
	return TakeBackStatesAfter(Reg, LocalFrame, bOpaque, ServerStamp, /*bTimeoutCorrections*/ true);
}

uint64 UCadenceStateCacheSubsystem::TakeBackStatesAfter(FRegisteredSource& Reg, uint64 LocalFrame, bool bOpaque, int64 ServerStamp, bool bTimeoutCorrections)
{
	uint64 OldestCleared = TNumericLimits<uint64>::Max();
	if (!CapturePoints.HasAny())
	{
		return OldestCleared;
	}
	/** A move of the tick offset can put a state the server sent later in an earlier slot than one it sent before: the later slots holding such an older state go back to their prediction too. */
	const bool bTakesBackOlderStates = GCadenceStateNewestServerStateWins != 0 && ServerStamp > 0;
	/** The captures after the arrival, oldest first; an arrival older than the ring starts at the oldest capture still held. */
	for (int64 Ordinal = CapturePoints.FindOrdinalAtOrPast(LocalFrame + 1); Ordinal != INDEX_NONE && Ordinal <= CapturePoints.Newest(); ++Ordinal)
	{
		const uint64 Frame = CapturePoints.PointAt(Ordinal)->Frame;
		FStateFrameEntry* Slot = SlotAtOrdinal(Reg.Ring, Ordinal, Frame);
		if (Slot == nullptr)
		{
			continue;
		}
		const bool bOlderOpaque = bOpaque && Slot->OpaqueProvenance == ECadenceProvenance::Payload && Slot->OpaqueServerFrame != INDEX_NONE && IsServerStampAfter(ToStoredServerStamp(ServerStamp), Slot->OpaqueServerFrame);
		/** By the frame the state itself carries, whichever slot holds it: a transform in a payload's slot is older than that slot, and still newer than one sent before it. */
		const bool bOlderSummary = !bOpaque && IsLandedSlot(*Slot) && Slot->SummaryServerFrame != INDEX_NONE && static_cast<int64>(Slot->SummaryServerFrame) < ServerStamp;
		const bool bOlderState = bTakesBackOlderStates && (bOlderOpaque || bOlderSummary);
		const bool bTimeoutCorrection = bTimeoutCorrections && (bOpaque ? Slot->OpaqueProvenance : Slot->SummaryProvenance) == ECadenceProvenance::TimeoutCorrected;
		if (!bTimeoutCorrection && !bOlderState)
		{
			continue;
		}
		OldestCleared = FMath::Min(OldestCleared, Frame);
		/** The arriving channel's timeout correction alone is forgotten; the other channel keeps its own until its data arrives. */
		if (bOpaque)
		{
			if (Slot->PredictedOpaque.IsSet())
			{
				Slot->State.Opaque = MoveTemp(Slot->PredictedOpaque.GetValue());
				Slot->PredictedOpaque.Reset();
			}
			Slot->OpaqueProvenance = ECadenceProvenance::Predicted;
			Slot->bOpaqueMatched = true;
			Slot->bPredictedOpaqueCorrected = bOlderState ? false : Slot->bPredictedOpaqueCorrected;
			Slot->OpaqueServerFrame = INDEX_NONE;
		}
		else
		{
			if (Slot->PredictedSummary.IsSet())
			{
				Slot->State.Summary = Slot->PredictedSummary.GetValue();
				Slot->PredictedSummary.Reset();
			}
			Slot->SummaryProvenance = ECadenceProvenance::Predicted;
			Slot->bPredictedSummaryCorrected = bOlderState ? false : Slot->bPredictedSummaryCorrected;
			Slot->SummaryCarried = ECadenceStateFields::None;
			Slot->bSummaryBeforeSpan = false;
			Slot->bSummaryDiverged = false;
			Slot->AuthoritativeStamp = INDEX_NONE;
			Slot->SummaryServerFrame = INDEX_NONE;
		}
	}
	return OldestCleared;
}

bool UCadenceStateCacheSubsystem::SummaryLeftBaseline(const ICadenceStateSource& Source, const FCadenceBodyState& Summary, const FCadenceBodyState& Baseline)
{
	const ECadenceStateFields ComparedFields = Source.GetComparedFields();
	/** Squared distances against squared thresholds, and the rotation through the quaternion dot (an angle past the threshold is a dot under the cosine of half of it): the same verdicts without square roots or arc cosines. */
	const bool bPosition = EnumHasAnyFlags(ComparedFields, ECadenceStateFields::Position) && FVector::DistSquared(Summary.X, Baseline.X) > FMath::Square(static_cast<double>(GCadenceStatePosThreshold));
	const bool bRotation = EnumHasAnyFlags(ComparedFields, ECadenceStateFields::Rotation) && FMath::Abs(Summary.R | Baseline.R) < FMath::Cos(0.5 * FMath::DegreesToRadians(static_cast<double>(GCadenceStateRotThreshold)));
	const bool bScale = EnumHasAnyFlags(ComparedFields, ECadenceStateFields::Scale) && (Summary.S - Baseline.S).GetAbsMax() > GCadenceStateScaleThreshold;
	const bool bLinVel = EnumHasAnyFlags(ComparedFields, ECadenceStateFields::LinearVelocity) && FVector::DistSquared(Summary.V, Baseline.V) > FMath::Square(static_cast<double>(GCadenceStateLinVelThreshold));
	const bool bAngVel = EnumHasAnyFlags(ComparedFields, ECadenceStateFields::AngularVelocity) && FVector::DistSquared(Summary.W, Baseline.W) > FMath::Square(FMath::DegreesToRadians(static_cast<double>(GCadenceStateAngVelThreshold)));
	return bPosition || bRotation || bScale || bLinVel || bAngVel;
}

bool UCadenceStateCacheSubsystem::ApplyMispredictTimeoutCorrection(int32 SourceId, bool bOpaque, uint64 Frame, const TCHAR* Why)
{
	FRegisteredSource* Reg = Sources.Find(SourceId);
	const TWeakObjectPtr<UObject>* Tracked = TrackedObjectsById.Find(SourceId);
	UObject* Object = Tracked ? Tracked->Get() : nullptr;
	if (Reg == nullptr || Object == nullptr || !Reg->Source.IsValid() || (bOpaque ? Reg->LastRealOpaque.IsEmpty() : !Reg->LastRealSummary.IsSet()))
	{
		return false;
	}
	/** The newest capture is the live slot, the head the drive restores with nothing to resim. */
	const uint64 LiveFrame = CapturePoints.NewestFrame();
	const int64 Ordinal = CapturePoints.FindOrdinal(Frame);
	const FStateFrameEntry* Live = FindSlot(Reg->Ring, LiveFrame);
	if (Ordinal == INDEX_NONE || Live == nullptr)
	{
		return false;
	}
	/** Read before the write below can take the live slot. */
	const double PosErr = bOpaque ? 0.0 : FVector::Dist(Live->State.Summary.X, Reg->LastRealSummary->X);
	const double RotErrDeg = bOpaque ? 0.0 : FMath::RadiansToDegrees(Live->State.Summary.R.AngularDistance(Reg->LastRealSummary->R));
	const double ScaleErr = bOpaque ? 0.0 : (Live->State.Summary.S - Reg->LastRealSummary->S).GetAbsMax();
	/** This correction completes a run long enough to say so, once per source. */
	const bool bWarnsOfRun = GCadenceStateMispredictTimeoutWarnAfterCorrections > 0 && !Reg->bWarnedOfTimeoutCorrectionRun && Reg->TimeoutCorrections + 1 >= GCadenceStateMispredictTimeoutWarnAfterCorrections;
	FString RunDifferences;
	if (bOpaque)
	{
		FStateFrameEntry* Slot = SlotAtOrdinal(Reg->Ring, Ordinal, Frame);
		if (Slot == nullptr)
		{
			return false;
		}
		if (bWarnsOfRun)
		{
			Reg->Source->JudgeAlignedOpaqueState_GameThread(Slot->PredictedOpaque.IsSet() ? Slot->PredictedOpaque.GetValue() : Slot->State.Opaque, Reg->LastRealOpaque, Reg->LastRealOpaque, TConstArrayView<uint8>(), 1.0, 0.0, &RunDifferences);
		}
		/** The prediction's bytes are kept as the summary's are, so a real arrival that clears the timeout correction gives the slot its prediction back. */
		if (!Slot->PredictedOpaque.IsSet())
		{
			Slot->PredictedOpaque = Slot->State.Opaque;
		}
		Slot->State.Opaque = Reg->LastRealOpaque;
		Slot->OpaqueProvenance = ECadenceProvenance::TimeoutCorrected;
		Slot->bOpaqueMatched = false;
		/** Beside a predicted summary the slot's instant is the state's stamp, as for a timeout-corrected summary; a real summary keeps its own. */
		if (Slot->SummaryProvenance == ECadenceProvenance::Predicted)
		{
			Slot->AuthoritativeStamp = SlotOwnStamp(Frame);
		}
	}
	else
	{
		FStateFrameEntry* Slot = WriteSlotSummaryOnlyAtOrdinal(Reg->Ring, Ordinal, Frame, Reg->LastRealSummary.GetValue(), ECadenceProvenance::TimeoutCorrected);
		if (Slot == nullptr)
		{
			return false;
		}
		/** The last real state replaced the prediction and queues a correction: a diverged landing to the deferred-target advance, as a received state that differed is. */
		Slot->bSummaryDiverged = true;
		/** Stamped at the slot's own instant: the state was never at another, so nothing aligns it and a resim's edges fire from the slot. */
		Slot->AuthoritativeStamp = SlotOwnStamp(Frame);
	}
	/** A timeout-corrected state is a resim boundary a coalesced group never folds over: only its recapture restores the correction. */
	CapturePoints.CommitTimeoutBoundaryAt(Ordinal);
	/** A landing in the history is the frame the channel's state is known through. One in the live slot is not: should a drive lose it, its capture holds the state until the time limit has passed it, and the correction is made again then. */
	if (Frame < LiveFrame)
	{
		(bOpaque ? Reg->LastTimeoutCorrectionOpaqueFrame : Reg->LastTimeoutCorrectionSummaryFrame) = Frame;
	}
	/** Always resimulated: the aligned compare skips nothing, also once another landing of the object merges the target onto an earlier frame. */
	QueueGTResim(Object, Frame, /*bResimsInput*/ false, /*bLandsLater*/ false, /*bAlwaysResims*/ true);
	++Reg->TimeoutCorrections;
	if (bWarnsOfRun)
	{
		Reg->bWarnedOfTimeoutCorrectionRun = true;
		if (!bOpaque)
		{
			RunDifferences = FString::Printf(TEXT("transform %.1f cm, %.1f deg, scale %.3f off"), PosErr, RotErrDeg, ScaleErr);
		}
		/** A source that names no difference of its state leaves the detail out. */
		const FString RunDetail = RunDifferences.IsEmpty() ? FString() : FString::Printf(TEXT(" (%s)"), *RunDifferences);
		UE_CADENCE_LOG(Warning, "[statecache] %ls was put back on the server's last state %d times in a row with no state received in between%ls. Predicted code the server does not run keeps writing it: a branch on data that is not <predicts>, or a handler the server no longer has.",
			*Reg->Source->GetDebugName(), Reg->TimeoutCorrections, *RunDetail);
	}

	/** Read before the report goes out: a listener runs gameplay code that can unregister the source. */
	const uint64 BaselineFrame = bOpaque ? Reg->LastRealOpaqueFrame : Reg->LastRealSummaryFrame;
	const int32 TimeoutCorrections = Reg->TimeoutCorrections;
	if (GCadenceDebugLogStateCache != 0)
	{
		UE_CADENCE_LOG(Log, "[statecache] MISPREDICT TIMEOUT %ls lands at lf=%llu for the head at lf=%llu (%ls): the last real state (%ls lf=%llu) stands in for the prediction, pos=%.2f rotDeg=%.2f scale=%.3f, %d timed out since the last arrival",
			*Reg->Source->GetDebugName(), (unsigned long long)Frame, (unsigned long long)LiveFrame, Why, bOpaque ? TEXT("opaque") : TEXT("summary"), (unsigned long long)BaselineFrame, PosErr, RotErrDeg, ScaleErr, TimeoutCorrections);
	}
	if (UE::Cadence::Reports::IsEnabled())
	{
		FCadenceCorrectionReport Report;
		Report.World = GetWorld();
		Report.Object = Object;
		Report.LocalFrame = Frame;
		Report.ServerFrame = static_cast<int32>(BaselineFrame);
		Report.PosErrCm = PosErr;
		Report.RotErrDeg = RotErrDeg;
		Report.ScaleErr = ScaleErr;
		Report.bOpaque = bOpaque;
		Report.bOpaqueMatched = false;
		Report.bAboveThreshold = true;
		Report.bTimeoutCorrected = true;
		UE::Cadence::Reports::BroadcastCorrection(Report);
	}
	return true;
}

int64 UCadenceStateCacheSubsystem::SlotOwnStamp(uint64 Frame) const
{
	/** The variable frame's slot instant as a stamp, its step and carry; the fixed tick aligns nothing and notes none. */
	if (!UCadenceSubsystem::IsVariableFrame(GetWorld()))
	{
		return INDEX_NONE;
	}
	const FCadenceFrameMeta* Meta = FrameMetas.Find(Frame);
	const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(GetWorld());
	if (Meta == nullptr || Meta->ServerStamp == INDEX_NONE || StepSeconds <= 0.0)
	{
		return INDEX_NONE;
	}
	return UCadenceSubsystem::EncodeStamp(Meta->ServerStamp, Meta->CarrySeconds / StepSeconds);
}

int64 UCadenceStateCacheSubsystem::FindOrdinalAtOrBeforeInstant(double Seconds) const
{
	/** Walked from the newest, not halved: the ring keeps its points when its clock starts over, so the instants are not sorted for certain. */
	for (int64 Ordinal = CapturePoints.Newest(); Ordinal != INDEX_NONE && Ordinal >= CapturePoints.Oldest(); --Ordinal)
	{
		if (CapturePoints.PointAt(Ordinal)->InstantSeconds <= Seconds)
		{
			return Ordinal;
		}
	}
	return INDEX_NONE;
}

void UCadenceStateCacheSubsystem::NoteUnlandedServerSummary(const UObject* Object, TFunctionRef<FCadenceBodyState(const FCadenceBodyState&)> ArrivedOver)
{
	const int32 SourceId = FindSourceIdForObject(Object);
	if (FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr)
	{
		/** A source with no state yet takes this one as it takes its first at registration: only where the server sends on change, and at frame 0, which any landed state replaces. */
		const bool bHasState = Reg->LastRealSummary.IsSet();
		if (!bHasState && (!Reg->Source.IsValid() || Reg->Source->GetServerSends_GameThread() != ECadenceServerSends::OnChange))
		{
			return;
		}
		Reg->LastRealSummary = ArrivedOver(Reg->LastRealSummary.Get(FCadenceBodyState()));
		Reg->LastRealSummaryFrame = bHasState ? Reg->LastRealSummaryFrame : 0;
		Reg->LastRealSummaryServerFrame = INDEX_NONE;
		Reg->LastTimeoutCorrectionSummaryFrame = UnlandedKnownThroughFrame(Reg->LastTimeoutCorrectionSummaryFrame);
	}
	else if (FPredictedWriteBeforeRegistration* Kept = PredictedWritesBeforeRegistration.Find(TObjectKey<const UObject>(Object)); Kept != nullptr && Kept->StateBefore.IsSet())
	{
		Kept->StateBefore = ArrivedOver(Kept->StateBefore.GetValue());
	}
}

void UCadenceStateCacheSubsystem::NoteUnlandedServerState(const UObject* Object, const FCadenceBodyState* Summary, TConstArrayView<uint8> Opaque)
{
	check(IsInGameThread());
	if (Summary != nullptr)
	{
		NoteUnlandedServerSummary(Object, [Summary](const FCadenceBodyState&) { return *Summary; });
	}
	const int32 SourceId = FindSourceIdForObject(Object);
	FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
	/** As for a summary: a channel with no state yet takes this one only where the server sends on change, at frame 0. */
	const bool bHasState = Reg != nullptr && !Reg->LastRealOpaque.IsEmpty();
	if (Reg == nullptr || Opaque.IsEmpty() || (!bHasState && (!Reg->Source.IsValid() || Reg->Source->GetServerSends_GameThread() != ECadenceServerSends::OnChange)))
	{
		return;
	}
	Reg->LastRealOpaque.Reset();
	Reg->LastRealOpaque.Append(Opaque.GetData(), Opaque.Num());
	Reg->LastRealOpaqueFrame = bHasState ? Reg->LastRealOpaqueFrame : 0;
	Reg->LastRealOpaqueServerFrame = INDEX_NONE;
	Reg->LastTimeoutCorrectionOpaqueFrame = UnlandedKnownThroughFrame(Reg->LastTimeoutCorrectionOpaqueFrame);
}

uint64 UCadenceStateCacheSubsystem::UnlandedKnownThroughFrame(uint64 KnownThroughFrame) const
{
	/** The state has no slot, so its own frame is not known: the server's state is known through the head it arrived at, and a change predicted after that gets a whole time limit. */
	return CapturePoints.HasAny() ? CapturePoints.NewestFrame() : KnownThroughFrame;
}

int32 UCadenceStateCacheSubsystem::CorrectTimedOutPredictions(uint64 HeadFrame)
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope JudgeScope(PerfCounters, UE::Cadence::EPerfPhase::Judge);
	const UWorld* World = GetWorld();
	/** With client prediction off every server state is turned away before the cache knows its object, so no last real state follows the server and none may be delivered again. */
	if (GCadenceStateMispredictTimeoutEnable == 0 || !UCadenceSubsystem::IsClientPredictionEnabled() || World == nullptr || World->GetNetMode() != NM_Client)
	{
		return 0;
	}

	const uint64 LiveFrame = HeadFrame + 1;
	const int64 LiveOrdinal = CapturePoints.FindOrdinal(LiveFrame);
	if (LiveOrdinal == INDEX_NONE)
	{
		return 0;
	}
	/** The time limit is in seconds of capture instants: now is the live capture's. */
	const double NowSeconds = CapturePoints.PointAt(LiveOrdinal)->InstantSeconds;
	/** The time a full history spans, which no time limit may exceed; one still filling grows until it can hold the limit. */
	const bool bHistoryFull = CapturePoints.Newest() - CapturePoints.Oldest() + 1 >= static_cast<int64>(CapturePoints.Capacity());
	/** A ring whose clock started over holds older points with later instants: taken as still filling until they are gone, so no limit is cut by a span that is not one. */
	const double OldestSeconds = CapturePoints.PointAt(CapturePoints.Oldest())->InstantSeconds;
	const double HeldSeconds = (bHistoryFull && OldestSeconds < NowSeconds) ? NowSeconds - OldestSeconds : TNumericLimits<double>::Max();
	const double MarginSeconds = FMath::Max(static_cast<double>(GCadenceStateMispredictTimeoutMarginMs), 0.0) / 1000.0;
	const double MinGapSeconds = FMath::Max(static_cast<double>(GCadenceStateMispredictTimeoutMinGapMs), 0.0) / 1000.0;
	const double UnheardGapSeconds = FMath::Max(static_cast<double>(GCadenceStateMispredictTimeoutUnheardGapMs), 0.0) / 1000.0;
	const double IntervalsWaited = static_cast<double>(FMath::Max(GCadenceStateMispredictTimeoutIntervalsWaited, 1));

	/** The server's own progress as a slot, the newest frame it reported run (input heartbeats, tick offset acks): a change at an instant before it would have been sent, so a silence is dated with no other source's state; mapped once, when a source first needs it. */
	const UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>();
	const bool bVariableFrame = UCadenceSubsystem::IsVariableFrame(World);
	TOptional<uint64> HeardLocal;
	auto Coverage = [this, Cadence, bVariableFrame, &HeardLocal](uint64 NewestReal) -> uint64
	{
		if (!HeardLocal.IsSet())
		{
			const uint64 Heard = (Cadence != nullptr) ? Cadence->GetNewestServerFrameHeard() : TNumericLimits<uint64>::Max();
			/** Mapped once per heard frame under the variable frame while it lands inside the recorded clocks, which never move (older than the history it would otherwise drift forward with the oldest clock); at or past the newest clock it maps again each judge, since the clocks the client records next can still be at or before it; the fixed tick's mapping follows the tick offset and is redone every time. */
			if (Heard == TNumericLimits<uint64>::Max())
			{
				/** Nothing heard: no slot, whatever was mapped before. */
				HeardFrameMapped = TNumericLimits<uint64>::Max();
				HeardLocalFrame = TNumericLimits<uint64>::Max();
			}
			else if (!bVariableFrame || Heard != HeardFrameMapped)
			{
				uint64 Mapped = TNumericLimits<uint64>::Max();
				/** The heard frame is a step, mapped to the newest capture at or before it (the server is known past that instant and no further): the variable frame maps stamps (a step and a fraction), the fixed tick maps the frame as is. */
				const int64 HeardStamp = bVariableFrame ? UCadenceSubsystem::EncodeStamp(static_cast<int64>(Heard), 0.0) : static_cast<int64>(Heard);
				if (!MapServerFrameToLocal(HeardStamp, Mapped, /*bAtOrBefore*/ true))
				{
					Mapped = TNumericLimits<uint64>::Max();
				}
				const bool bInsideClocks = Mapped != TNumericLimits<uint64>::Max() && FrameMetas.HasAny() && Mapped < FrameMetas.Newest();
				HeardFrameMapped = bInsideClocks ? Heard : TNumericLimits<uint64>::Max();
				HeardLocalFrame = Mapped;
			}
			HeardLocal = HeardLocalFrame;
		}
		/** A real state lands in the first capture at or past its instant, so the server is known past the capture before its landing; the landing itself stands only when it is the oldest held. */
		uint64 Proven = NewestReal;
		if (NewestReal != TNumericLimits<uint64>::Max())
		{
			const int64 LandingOrdinal = CapturePoints.FindOrdinal(NewestReal);
			if (LandingOrdinal != INDEX_NONE && LandingOrdinal > CapturePoints.Oldest())
			{
				Proven = CapturePoints.PointAt(LandingOrdinal - 1)->Frame;
			}
		}
		/** The newer of the two clocks; an unset one (Max) leaves the other. */
		if (Proven == TNumericLimits<uint64>::Max() || HeardLocal.GetValue() == TNumericLimits<uint64>::Max())
		{
			return FMath::Min(Proven, HeardLocal.GetValue());
		}
		return FMath::Max(Proven, HeardLocal.GetValue());
	};
	const uint64 OldestRestorable = OldestRestorableFrameHeld();

	/** Sampled on the frames the server's known progress advances, so a silence, where nothing advances, adds nothing. */
	auto SampleCoverageTrail = [this, &Coverage, LiveFrame, NowSeconds](bool bOpaque)
	{
		FCoverageTrail& Trail = bOpaque ? OpaqueCoverageTrail : SummaryCoverageTrail;
		const uint64 CoverageFrame = Coverage(bOpaque ? NewestRealOpaqueFrame : NewestRealSummaryFrame);
		if (CoverageFrame == TNumericLimits<uint64>::Max() || (Trail.FrameSampled != TNumericLimits<uint64>::Max() && CoverageFrame <= Trail.FrameSampled))
		{
			return;
		}
		const int64 CoverageOrdinal = CapturePoints.FindOrdinalAtOrBefore(FMath::Min(CoverageFrame, LiveFrame));
		if (CoverageOrdinal == INDEX_NONE)
		{
			return;
		}
		Trail.FrameSampled = CoverageFrame;
		Trail.Seconds[Trail.NumSampled++ % FCoverageTrail::NumKept] = FMath::Max(NowSeconds - CapturePoints.PointAt(CoverageOrdinal)->InstantSeconds, 0.0);
		Trail.NumSampled = (Trail.NumSampled >= 2 * FCoverageTrail::NumKept) ? FCoverageTrail::NumKept : Trail.NumSampled;
	};
	SampleCoverageTrail(/*bOpaque*/ false);
	SampleCoverageTrail(/*bOpaque*/ true);
	/** The server being heard is a newer frame of its progress or a newer state of the channel arriving since the last judging; the first judging after a reset has nothing to compare and says no. */
	auto HeardSinceLastJudging = [this, Cadence](bool bOpaque)
	{
		FCoverageTrail& Trail = bOpaque ? OpaqueCoverageTrail : SummaryCoverageTrail;
		const uint64 Heard = (Cadence != nullptr) ? Cadence->GetNewestServerFrameHeard() : TNumericLimits<uint64>::Max();
		const uint64 Real = bOpaque ? NewestRealOpaqueFrame : NewestRealSummaryFrame;
		auto IsNewer = [](uint64 Now, uint64 Before) { return Now != TNumericLimits<uint64>::Max() && Before != TNumericLimits<uint64>::Max() && Now > Before; };
		const bool bHeard = IsNewer(Heard, Trail.HeardJudged) || IsNewer(Real, Trail.RealJudged);
		Trail.HeardJudged = Heard;
		Trail.RealJudged = Real;
		return bHeard;
	};
	/** Only a history that holds its full span can be too short for a limit: one still filling, or whose clock started over, has held a prediction no longer than the session ran. */
	const bool bHistoryHoldsItsSpan = HeldSeconds < TNumericLimits<double>::Max();
	const bool bSummaryHeardPastFullHistory = HeardSinceLastJudging(/*bOpaque*/ false) && bHistoryHoldsItsSpan;
	const bool bOpaqueHeardPastFullHistory = HeardSinceLastJudging(/*bOpaque*/ true) && bHistoryHoldsItsSpan;

	/** A source with a change waiting for its time limit stays offered for tracking: dropped before the limit, it would be tracked again later with the mispredicted state taken for the server's. */
	auto KeepTracked = [this](int32 SourceId)
	{
		if (UObject* Object = TrackedObjectsById.FindRef(SourceId).Get())
		{
			/** Copied: a provider callout may add or remove providers. */
			const TArray<ICadenceTrackingProvider*, TInlineAllocator<4>> Providers(TrackingProviders);
			for (ICadenceTrackingProvider* Provider : Providers)
			{
				Provider->TrackPredictedState_GameThread(*Object);
			}
		}
	};

	/** One channel of one source: whether its last real state was delivered again this frame. Caller ensures Reg is valid and holds a baseline frame for the channel. */
	auto&& JudgeChannel = [this, &Coverage, &KeepTracked, LiveFrame, LiveOrdinal, HeadFrame, NowSeconds, HeldSeconds, MarginSeconds, MinGapSeconds, UnheardGapSeconds, IntervalsWaited, OldestRestorable, bSummaryHeardPastFullHistory, bOpaqueHeardPastFullHistory](int32 SourceId, FRegisteredSource* Reg, bool bOpaque) -> bool
	{
		const uint64 RealFrame = bOpaque ? Reg->LastRealOpaqueFrame : Reg->LastRealSummaryFrame;
		/** A transform that waits for the payload stream is the newest real state while the object still shows its prediction: its own resim settles that, not a timeout correction to the state that waits. */
		if (!bOpaque && !NumAwaitingPayloadOf.IsEmpty() && HasTransformAwaitingPayload(TrackedObjectsById.FindRef(SourceId).Get()))
		{
			return false;
		}
		const ICadenceStateSource& Source = *Reg->Source;
		auto Differs = [Reg, &Source, bOpaque](const FStateFrameEntry& Slot)
		{
			return bOpaque ? !Source.OpaqueStatesMatch_GameThread(Slot.State.Opaque, Reg->LastRealOpaque) : SummaryLeftBaseline(Source, Slot.State.Summary, Reg->LastRealSummary.GetValue());
		};
		/** In step with the server, as nearly every source is every frame: the live prediction holds the last real state, or already a state the server sent. */
		const FStateFrameEntry* Live = SlotAtOrdinal(Reg->Ring, LiveOrdinal, LiveFrame);
		if (Live == nullptr || (bOpaque ? Live->OpaqueProvenance : Live->SummaryProvenance) != ECadenceProvenance::Predicted || !Differs(*Live))
		{
			return false;
		}
		/** The server's state is received, or taken as unchanged, through here. */
		const uint64 CorrectionFrame = bOpaque ? Reg->LastTimeoutCorrectionOpaqueFrame : Reg->LastTimeoutCorrectionSummaryFrame;
		const uint64 KnownFrame = (CorrectionFrame != TNumericLimits<uint64>::Max() && CorrectionFrame > RealFrame) ? CorrectionFrame : RealFrame;
		/** The time limit: the channel's delivery lag, as many of its intervals as a lost update and the one after it take, and the margin; a channel heard less than twice has shown neither and takes every source's lag and cadence.StateCache.MispredictTimeout.UnheardGapMs. */
		const FRegisteredSource::FArrivalStats& Arrivals = bOpaque ? Reg->OpaqueArrivals : Reg->SummaryArrivals;
		const bool bHeardTwice = Arrivals.Count >= 2;
		const double WorldLagSeconds = bOpaque ? WorldOpaqueLagSeconds : WorldSummaryLagSeconds;
		/** No limit is longer than the history, the lag's part included: a lag as deep as the history would put the overdue instant before every capture held, and the change would never fall due. */
		const double LagHeldSeconds = FMath::Max(HeldSeconds - 3.0 * MarginSeconds, 0.0);
		const double LagSeconds = FMath::Min((bHeardTwice && Arrivals.LagSeconds > 0.0) ? Arrivals.LagSeconds : FMath::Max(Arrivals.LagSeconds, WorldLagSeconds), LagHeldSeconds);
		/** The wait is cut to what a full history holds past the slowest delivery heard and an allowance for the server's progress: twice the margin (the capture it is proven at, and jitter), or what its route is slower than that delivery plus one margin. */
		const double SlowestLagSeconds = FMath::Max(LagSeconds, FMath::Min(WorldLagSeconds, LagHeldSeconds));
		const double ProgressAllowanceSeconds = FMath::Max(2.0 * MarginSeconds, ((bOpaque ? OpaqueCoverageTrail : SummaryCoverageTrail).Smallest() - SlowestLagSeconds) + MarginSeconds);
		const double WaitHeldSeconds = FMath::Max(HeldSeconds - SlowestLagSeconds - ProgressAllowanceSeconds, MarginSeconds);
		const double WaitSeconds = FMath::Min(FMath::Max(bHeardTwice ? Arrivals.GapSeconds : UnheardGapSeconds, MinGapSeconds) * IntervalsWaited + MarginSeconds, WaitHeldSeconds);
		/** Heard from, or corrected, within the limit: nothing after that can be overdue yet, which is every source the server keeps confirming, every frame. */
		const int64 KnownOrdinal = CapturePoints.FindOrdinalAtOrBefore(KnownFrame);
		if (KnownOrdinal != INDEX_NONE && CapturePoints.PointAt(KnownOrdinal)->InstantSeconds >= NowSeconds - LagSeconds - WaitSeconds)
		{
			/** A change of the client's own is waiting on this source: it stays tracked through the wait, however many frames that is. */
			if (bOpaque || Source.HasPredictedWriteSince_GameThread(RealFrame))
			{
				KeepTracked(SourceId);
			}
			return false;
		}
		/** A summary moves for other reasons than a prediction (a movement component, the stock path), so only one predicted code wrote since the server's last word is the client's to lose; an opaque state changes on a client through predicted code alone. */
		if ((!bOpaque && !Source.HasPredictedWriteSince_GameThread(RealFrame)) || !Source.IsValid_GameThread() || Source.IsAttached_GameThread() || Source.IsServerStateInFlight_GameThread())
		{
			return false;
		}
		/** And only where the server would have sent a change: a source that cannot tell is believed once it was heard twice. */
		const ECadenceServerSends ServerSends = Source.GetServerSends_GameThread();
		if (ServerSends == ECadenceServerSends::Never || (ServerSends == ECadenceServerSends::Unknown && !bHeardTwice))
		{
			return false;
		}

		/** Overdue once the prediction has differed from the last real state at every capture from the limit to now: one that held it in between came back by itself, and the change showing is younger than the limit. A capture a coalesced resim stepped over says nothing. */
		auto FreshSlotAt = [this, Reg](int64 Ordinal) -> const FStateFrameEntry*
		{
			return CapturePoints.IsStaleAt(Ordinal) ? nullptr : SlotAtOrdinal(Reg->Ring, Ordinal, CapturePoints.PointAt(Ordinal)->Frame);
		};
		auto DiffersFromCaptureOn = [this, &FreshSlotAt, &Differs, KnownFrame, LiveOrdinal](int64 FromOrdinal)
		{
			const FStateFrameEntry* FromSlot = (FromOrdinal != INDEX_NONE && FromOrdinal >= CapturePoints.Oldest()) ? FreshSlotAt(FromOrdinal) : nullptr;
			bool bDiffers = FromSlot != nullptr && FromSlot->Frame > KnownFrame;
			for (int64 Ordinal = FromOrdinal; bDiffers && Ordinal < LiveOrdinal; ++Ordinal)
			{
				const FStateFrameEntry* Slot = FreshSlotAt(Ordinal);
				bDiffers = Slot == nullptr || Differs(*Slot);
			}
			return bDiffers;
		};
		/** The oldest held capture, which stands for an overdue instant the history no longer reaches: a source with no slot there has held its change for less than the history and is not due. */
		auto OldestHeldOrdinal = [this, LiveOrdinal]()
		{
			int64 Ordinal = CapturePoints.Oldest();
			while (Ordinal < LiveOrdinal && CapturePoints.IsStaleAt(Ordinal))
			{
				++Ordinal;
			}
			return Ordinal;
		};
		const bool bHeardPastFullHistory = bOpaque ? bOpaqueHeardPastFullHistory : bSummaryHeardPastFullHistory;

		/** Never past the instant the server is known to have reached. */
		const uint64 CoverageFrame = Coverage(bOpaque ? NewestRealOpaqueFrame : NewestRealSummaryFrame);
		const int64 CoverageOrdinal = (CoverageFrame != TNumericLimits<uint64>::Max()) ? CapturePoints.FindOrdinalAtOrBefore(FMath::Min(CoverageFrame, LiveFrame)) : INDEX_NONE;
		if (CoverageOrdinal == INDEX_NONE)
		{
			/** The server's progress is older than every held capture and still arriving: a change that differed at every one of them is corrected at the head, as a state older than the history is applied there. */
			if (bHeardPastFullHistory && CoverageFrame != TNumericLimits<uint64>::Max() && DiffersFromCaptureOn(OldestHeldOrdinal()))
			{
				return ApplyMispredictTimeoutCorrection(SourceId, bOpaque, LiveFrame, TEXT("unconfirmed change, the server known only before the history"));
			}
			KeepTracked(SourceId);
			return false;
		}
		const double OverdueSeconds = FMath::Min(NowSeconds - LagSeconds, CapturePoints.PointAt(CoverageOrdinal)->InstantSeconds) - WaitSeconds;

		int64 OverdueOrdinal = FindOrdinalAtOrBeforeInstant(OverdueSeconds);
		/** The server is heard and the limit reaches back past a full history: the wait is cut to what the history has, down to nothing, so the correction is made early and not lost. */
		if (bHeardPastFullHistory && (OverdueOrdinal == INDEX_NONE || OverdueOrdinal < CapturePoints.Oldest()))
		{
			OverdueOrdinal = OldestHeldOrdinal();
		}
		while (OverdueOrdinal != INDEX_NONE && OverdueOrdinal >= CapturePoints.Oldest() && FreshSlotAt(OverdueOrdinal) == nullptr)
		{
			--OverdueOrdinal;
		}
		const bool bOverdue = DiffersFromCaptureOn(OverdueOrdinal);
		if (!bOverdue)
		{
			if (GCadenceDebugLogStateCache != 0)
			{
				UE_CADENCE_LOG(Log, "[statecache] unconfirmed %ls (%ls): known through lf=%llu, server known past lf=%lld, lag %.3f s wait %.3f s, overdue at %.3f s of %.3f s: waiting",
					*Source.GetDebugName(), bOpaque ? TEXT("opaque") : TEXT("summary"), (unsigned long long)KnownFrame, (long long)CoverageFrame, LagSeconds, WaitSeconds, OverdueSeconds, NowSeconds);
			}
			KeepTracked(SourceId);
			return false;
		}

		/** Delivered as a received state would be: a source a resim plays back takes it at the head, the stock path's; any other at the newest capture the server is known past, the head frame's at the latest, and is resimulated from there. */
		if (IsPlayedBack(*Reg))
		{
			return ApplyMispredictTimeoutCorrection(SourceId, bOpaque, LiveFrame, TEXT("unconfirmed change of a played-back source"));
		}
		int64 LandingOrdinal = CapturePoints.FindOrdinalAtOrBefore(FMath::Min(CoverageFrame, HeadFrame));
		if (LandingOrdinal != INDEX_NONE && CapturePoints.IsStaleAt(LandingOrdinal))
		{
			LandingOrdinal = FreshOrdinalAtOrBefore(LandingOrdinal);
		}
		const uint64 LandingFrame = (LandingOrdinal != INDEX_NONE) ? CapturePoints.PointAt(LandingOrdinal)->Frame : TNumericLimits<uint64>::Max();
		/** No capture past the frame the state is known through, within the restorable history and captured by this source: nothing lands this frame, and the next capture is one spacing away. */
		if (LandingFrame == TNumericLimits<uint64>::Max() || LandingFrame <= KnownFrame || LandingFrame < OldestRestorable || FindSlot(Reg->Ring, LandingFrame) == nullptr)
		{
			KeepTracked(SourceId);
			return false;
		}
		return ApplyMispredictTimeoutCorrection(SourceId, bOpaque, LandingFrame, TEXT("unconfirmed change"));
	};

	/** Iterated directly while the registry is unchanged; falls back to remaining pre-existing tracked keys if a correction report mutates Sources. */
	int32 NumCorrected = 0;
	ForEachRegisteredSource(/*bTrackedOnly*/ true, [this, &JudgeChannel, &NumCorrected](int32 SourceId, FRegisteredSource* Reg)
	{
		if (Reg == nullptr || !Reg->bTracked || !Reg->Source.IsValid())
		{
			return;
		}

		const uint64 SavedGeneration = RegistryGeneration;
		if (Reg->LastRealSummary.IsSet() && Reg->LastRealSummaryFrame != TNumericLimits<uint64>::Max())
		{
			NumCorrected += JudgeChannel(SourceId, Reg, /*bOpaque*/ false) ? 1 : 0;
			Reg = RefreshSource(Reg, SourceId, SavedGeneration);
			if (Reg == nullptr || !Reg->Source.IsValid())
			{
				return;
			}
		}

		if (!Reg->LastRealOpaque.IsEmpty() && Reg->LastRealOpaqueFrame != TNumericLimits<uint64>::Max())
		{
			NumCorrected += JudgeChannel(SourceId, Reg, /*bOpaque*/ true) ? 1 : 0;
		}
	});
	return NumCorrected;
}

void UCadenceStateCacheSubsystem::TakePendingGTResims(TArray<FCadenceGTResimTarget>& OutTargets)
{
	check(IsInGameThread());
	QueueTransformsThePayloadReached();
	OutTargets = MoveTemp(PendingGTResims);
	PendingGTResims.Reset();
	PendingGTResimIndex.Reset();
}

void UCadenceStateCacheSubsystem::GetTrackedObjects(TArray<UObject*>& OutObjects) const
{
	OutObjects.Reset();
	for (const TPair<int32, TWeakObjectPtr<UObject>>& Pair : TrackedObjectsById)
	{
		if (UObject* Object = Pair.Value.Get())
		{
			OutObjects.Add(Object);
		}
	}
}

#if WITH_CHAOS_VISUAL_DEBUGGER
void UCadenceStateCacheSubsystem::ForEachTrackedSourceForVD(TFunctionRef<void(const ICadenceStateSource& Source, const UObject& Object)> Visit) const
{
	check(IsInGameThread());
	for (const TPair<int32, TWeakObjectPtr<UObject>>& Pair : TrackedObjectsById)
	{
		const UObject* Object = Pair.Value.Get();
		const FRegisteredSource* Reg = Sources.Find(Pair.Key);
		if (Object == nullptr || Reg == nullptr || !Reg->Source.IsValid() || !Reg->Source->IsValid_GameThread() || Reg->Source->IsAttached_GameThread())
		{
			continue;
		}
		Visit(*Reg->Source, *Object);
	}
}
#endif

void UCadenceStateCacheSubsystem::DiscardPendingGTResims()
{
	check(IsInGameThread());
	PendingGTResims.Reset();
	PendingGTResimIndex.Reset();
	/**
	 * A transform that waits for the payload stream was claimed when it arrived, and the resim it was left to will not run: its source takes it.
	 * One older than the object's newest received frame is dropped: applied, it would take the object back behind a write that came after it.
	 */
	for (int32 Index = TransformsAwaitingPayload.Num() - 1; Index >= 0; --Index)
	{
		const FCadenceReceivedFrame* Newest = NewestReceivedServerFrame.Find(TransformsAwaitingPayload[Index].Object);
		if (Newest != nullptr && Newest->ServerFrame > TransformsAwaitingPayload[Index].State.ServerFrame)
		{
			RemoveTransformAwaitingPayloadAt(Index);
		}
	}
	ApplyTransformsAwaitingPayloadThroughSource();
}

uint64 UCadenceStateCacheSubsystem::GetOldestRestorableFrame(uint64 HeadFrame) const
{
	/** The oldest capture still held, and under the variable frame no older than the oldest clock still held; before any capture, the ring's depth back from the head. */
	uint64 Oldest = CapturePoints.OldestFrame();
	if (Oldest == TNumericLimits<uint64>::Max())
	{
		const uint64 Depth = static_cast<uint64>(GetRingCapacity()) - 1;
		Oldest = (HeadFrame > Depth) ? (HeadFrame - Depth) : 0;
	}
	if (FrameMetas.HasAny())
	{
		Oldest = FMath::Max(Oldest, FrameMetas.OldestHeld() + 1);
	}
	return Oldest;
}

void UCadenceStateCacheSubsystem::RewindAllToFrame(uint64 RewindFrame, TArray<UObject*>& OutRestored, TArray<UObject*>& OutSkipped, uint64 LiveSlotFrame, ECadenceCaptureView View)
{
	check(IsInGameThread());
	LandedPlacements.Reset();
	UE::Cadence::FCadencePerfScope RewindScope(PerfCounters, UE::Cadence::EPerfPhase::Rewind);
	OutRestored.Reset();
	OutSkipped.Reset();
	NumRestoresRefusedByLastRewind = 0;

	/** Snapshotted: a restore can run gameplay that edits the registry and so the order. */
	RewindScratch = GetOrderedSources();
	const int64 RewindOrdinal = CapturePoints.FindOrdinal(RewindFrame);
	const uint64 OldestRestorable = OldestRestorableFrameHeld();

	for (const FOrderedSource& Entry : RewindScratch)
	{
		UObject* Object = Entry.Object.Get();
		FRegisteredSource* Reg = (Object != nullptr) ? Sources.Find(Entry.SourceId) : nullptr;
		if (Reg == nullptr || !Reg->bTracked || !Reg->Source.IsValid() || !Reg->Source->IsValid_GameThread())
		{
			continue;
		}
		const TSharedPtr<ICadenceStateSource> Source = Reg->Source;

		/** Skip attached sources: attached-since-recorded state cannot restore coherently, and the ring stopped being written. */
		if (Source->IsAttached_GameThread())
		{
			OutSkipped.Add(Object);
			continue;
		}

		/**
		 * The slot is the server's state where one landed, else the object's own prediction.
		 * A source nothing in the replay writes starts from the latest landed state at or before the rewind frame
		 * and is played forward from it.
		 * Any of them keeps the world coherent.
		 */
		const bool bPlayedBack = !Source->HasPredictedWriteSince_GameThread(OldestRestorable);
		Reg->bPlayedBackAtRewind = bPlayedBack;
		/** The live slot is the stock path's: a played-back source keeps what the head frame left on it. */
		const FStateFrameEntry* StoredEntry = (bPlayedBack && RewindFrame != LiveSlotFrame) ? FindPlaybackSlot(Reg->Ring, RewindFrame) : SlotAtOrdinal(Reg->Ring, RewindOrdinal, RewindFrame);
		Reg->PlaybackLandedFrame = (bPlayedBack && StoredEntry != nullptr && IsLandedSlot(*StoredEntry)) ? StoredEntry->Frame : TNumericLimits<uint64>::Max();
		if (StoredEntry == nullptr)
		{
			OutSkipped.Add(Object);
			continue;
		}
		/** Copied before the callouts: a restore can run gameplay that edits the registry and moves the slot. */
		ScratchSummary = StoredEntry->State.Summary;
		ScratchOpaque = StoredEntry->State.Opaque;
		/** The client's own state at the capture's instant stands in for a received one, which the resim applies at the server's instant. */
		if (View == ECadenceCaptureView::ClientAtCapture && !bPlayedBack)
		{
			if (IsLandedSlot(*StoredEntry) && StoredEntry->PredictedSummary.IsSet() && !StoredEntry->bPredictedSummaryCorrected)
			{
				ScratchSummary = StoredEntry->PredictedSummary.GetValue();
			}
			if (IsOpaquePlacedAtInstant(*Source, *StoredEntry) && StoredEntry->PredictedOpaque.IsSet() && !StoredEntry->bPredictedOpaqueCorrected)
			{
				ScratchOpaque = StoredEntry->PredictedOpaque.GetValue();
			}
		}

		/** The dependent of the rewind frame's own capture first: the state is relative to it. */
		RestoreDependentTransform(Entry.SourceId, RewindOrdinal, RewindFrame, LiveSlotFrame);

		if (!Source->RestoreState_GameThread(ScratchSummary))
		{
			++NumRestoresRefusedByLastRewind;
			OutSkipped.Add(Object);
			continue;
		}

		/** Opaque after the transform: a correction carries position, not model state. */
		Source->LoadOpaqueState_GameThread(ScratchOpaque);
		Source->OnRewound_GameThread();
		OutRestored.Add(Object);
	}
}

bool UCadenceStateCacheSubsystem::TryConsumeAuthoritativeOpaqueState(const UObject* Object, uint64 LocalFrame, TConstArrayView<uint8> Bytes, int64 ServerStamp)
{
	LLM_SCOPE_BYTAG(Cadence_StateCache);
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope ReceiveScope(PerfCounters, UE::Cadence::EPerfPhase::Receive);

	/** Taking a state from the stock path requires a correction: the resim that would apply a claimed state must be running. */
	if (!UCadenceSubsystem::IsClientPredictionEnabled())
	{
		return false;
	}

	const int32 SourceId = FindSourceIdForObject(Object);
	FRegisteredSource* Reg = FindSource(Object);
	if (Reg == nullptr)
	{
		return false;
	}
	const int64 Ordinal = CapturePoints.FindLandingOrdinal(LocalFrame);
	if (Ordinal != INDEX_NONE)
	{
		LocalFrame = CapturePoints.PointAt(Ordinal)->Frame;
	}
	else if (IsOlderThanHistory(LocalFrame))
	{
		return CorrectPastHistory(SourceId, *Reg, LocalFrame, ServerStamp, nullptr, Bytes);
	}
	FStateFrameEntry* Slot = SlotAtOrdinal(Reg->Ring, Ordinal, LocalFrame);
	if (Slot == nullptr)
	{
		/** No cached prediction (warm-up or evicted): the stock path applies it, and it is still the newest real state a later silence is judged against. */
		const uint64 OldestClearedTimeoutCorrection = NoteRealArrival(*Reg, LocalFrame, /*bOpaque*/ true);
		/** The arrival above names no stamp: with no slot to resim from, taking back a later slot's older state would replay its prediction over the bytes the stock path applies now. */
		NoteNewestRealOpaque(*Reg, LocalFrame, ServerStamp, Bytes);
		/** A timeout correction this state cleared had moved the object onto the baseline; with no slot of this frame to resim from, the resim starts at the oldest restored prediction. */
		if (OldestClearedTimeoutCorrection != TNumericLimits<uint64>::Max())
		{
			if (UObject* Tracked = TrackedObjectsById.FindRef(SourceId).Get())
			{
				QueueGTResim(Tracked, OldestClearedTimeoutCorrection, /*bResimsInput*/ false, /*bLandsLater*/ false, /*bAlwaysResims*/ true);
			}
		}
		return false;
	}

	/** A prediction a coalesced resim stepped over is the forward pass's, not the resim's: the state is applied as a mismatch and not counted as a compare. */
	const bool bStale = CapturePoints.IsStaleAt(Ordinal);
	const bool bJudgesBlend = Slot->OpaqueProvenance == ECadenceProvenance::Predicted && GCadenceResimCoalescingInterpolatedOpaque == 3 && Slot->FoldedJudgeOpaque.IsSet();
	const bool bMatches = !bStale && Reg->Source->OpaqueStatesMatch_GameThread(bJudgesBlend ? Slot->FoldedJudgeOpaque.GetValue() : Slot->State.Opaque, Bytes);
	/** A repeat of real bytes compares the server with itself, not with the prediction they replaced. */
	if (Slot->OpaqueProvenance == ECadenceProvenance::Predicted && !bStale)
	{
		++Counters.NumOpaqueCompares;
		Counters.NumOpaqueMismatches += bMatches ? 0 : 1;
	}
	const bool bClearedTimeoutCorrection = NoteRealArrival(*Reg, LocalFrame, /*bOpaque*/ true, ServerStamp) != TNumericLimits<uint64>::Max();
	NoteNewestRealOpaque(*Reg, LocalFrame, ServerStamp, Bytes);
	/** Broadcast once this function is done with Reg and Slot, so a listener may change the registry. */
	TOptional<FCadenceCorrectionReport> Report;
	if (UE::Cadence::Reports::IsEnabled())
	{
		Report.Emplace();
		Report->World = GetWorld();
		Report->Object = Object;
		Report->LocalFrame = LocalFrame;
		Report->bOpaque = true;
		Report->bOpaqueMatched = bMatches;
		Report->bAboveThreshold = !bMatches;
	}
	ON_SCOPE_EXIT
	{
		if (Report.IsSet())
		{
			UE::Cadence::Reports::BroadcastCorrection(*Report);
		}
	};
	/** A mismatch already recorded for the slot stands until a resim consumes it: a repeat of the same server state compares equal to itself, not to the prediction it replaced. */
	const bool bMismatchStands = Slot->OpaqueProvenance != ECadenceProvenance::Predicted && !Slot->bOpaqueMatched;
	const bool bReplacesTimeoutCorrection = Slot->OpaqueProvenance == ECadenceProvenance::TimeoutCorrected;
	LLM_SCOPE_BYTAG(Cadence_StateCache);
	/** The prediction the server's bytes replace is kept for the judge after alignment and the restore on a skip; a later landing on the slot keeps the first. A timeout correction's kept prediction goes: the head was rebuilt from the baseline since, so a match with it would skip the resim that puts the head on the real state. */
	if (Slot->OpaqueProvenance == ECadenceProvenance::Predicted && !Slot->PredictedOpaque.IsSet())
	{
		Slot->PredictedOpaque = Slot->State.Opaque;
	}
	else if (Slot->OpaqueProvenance == ECadenceProvenance::TimeoutCorrected)
	{
		Slot->PredictedOpaque.Reset();
		Slot->FoldedJudgeOpaque.Reset();
	}
	Slot->State.Opaque.Reset();
	Slot->State.Opaque.Append(Bytes.GetData(), Bytes.Num());
	/** The opaque state reaches a client with the <predicts> payload alone. */
	Slot->OpaqueProvenance = ECadenceProvenance::Payload;
	Slot->OpaqueServerFrame = ToStoredServerStamp(ServerStamp);
	Slot->bOpaqueMatched = bMatches && !bMismatchStands;
	/** The payload stream's position, for a replicated transform waiting on the payload's copy of its write. */
	NotePayloadServerFrame(ServerStamp);
	CapturePoints.CommitBoundaryAt(Ordinal);
	NoteLandingLag(CapturePoints.PointAt(Ordinal)->Frame);

	if (GCadenceDebugLogStateCache != 0)
	{
		UE_CADENCE_LOG(Log, "[statecache] %ls opaque state for '%ls' at lf=%llu", bMatches ? TEXT("CONFIRMED") : TEXT("MISPREDICT"), *Reg->Source->GetDebugName(), LocalFrame);
	}

	const bool bResimAlways = UCadenceSubsystem::IsVariableFrame(GetWorld()) && UCadenceSubsystem::IsVariableFrameResimAlways(GetWorld());
	/** A timeout correction this state clears had moved the object onto the baseline; the resim from here puts it back on the restored prediction. */
	if (!bMatches || bResimAlways || GCadenceStateForceMispredict != 0 || bClearedTimeoutCorrection)
	{
		if (UObject* Tracked = TrackedObjectsById.FindRef(SourceId).Get())
		{
			/** A payload in a capture a coalesced resim stepped over rewinds from the recomputed capture before it; with none held, or none this source has a slot at, it waits in its slot for the next. */
			uint64 RewindFrame = LocalFrame;
			if (bStale)
			{
				const int64 FreshOrdinal = FreshOrdinalAtOrBefore(Ordinal);
				if (FreshOrdinal == INDEX_NONE || SlotAtOrdinal(Reg->Ring, FreshOrdinal, CapturePoints.PointAt(FreshOrdinal)->Frame) == nullptr)
				{
					/** Nothing to resim from: declined, so the stock write applies the bytes at the head now, while the slot keeps them for the next state. */
					++Counters.NumRewindsSkippedStaleHistory;
					return false;
				}
				RewindFrame = CapturePoints.PointAt(FreshOrdinal)->Frame;
			}
			/** As for a summary: a state that withdrew a timeout correction past it, or replaced one in its own slot, is resimulated whatever the aligned compare finds. */
			QueueGTResim(Tracked, RewindFrame, /*bResimsInput*/ false, /*bLandsLater*/ bStale, /*bAlwaysResims*/ bClearedTimeoutCorrection || bReplacesTimeoutCorrection);
		}
	}
	return true;
}

void UCadenceStateCacheSubsystem::NotePayloadServerFrame(int64 ServerFrame)
{
	check(IsInGameThread());
	/** Any payload shows the stream alive, also one that stamps a frame the stream already reached. */
	const UWorld* World = GetWorld();
	if (ServerFrame > 0 && World != nullptr)
	{
		NewestPayloadSeconds = World->GetRealTimeSeconds();
		bPayloadSinceLastPass = true;
	}
	if (ServerFrame > 0 && ServerFrame > static_cast<int64>(NewestPayloadServerFrame))
	{
		NewestPayloadServerFrame = static_cast<int32>(ServerFrame);
		/** The capture a state of that frame lands in, as the payload's own vars do. */
		uint64 LocalFrame = 0;
		if (MapServerFrameToLocal(ServerFrame, LocalFrame))
		{
			const int64 Ordinal = CapturePoints.FindLandingOrdinal(LocalFrame);
			NewestPayloadLandingFrame = (Ordinal != INDEX_NONE) ? CapturePoints.PointAt(Ordinal)->Frame : LocalFrame;
		}
		/** The first payload past a waiting transform's frame is the one it is queued with, whatever payload follows before the driver takes its targets. */
		for (FTransformAwaitingPayload& Awaiting : TransformsAwaitingPayload)
		{
			if (Awaiting.ReachedLandingFrame == TNumericLimits<uint64>::Max() && Awaiting.IsReachedBy(NewestPayloadServerFrame))
			{
				Awaiting.ReachedLandingFrame = NewestPayloadLandingFrame;
			}
		}
	}
}

void UCadenceStateCacheSubsystem::QueueTransformsThePayloadReached()
{
	check(IsInGameThread());
	const UWorld* World = GetWorld();
	/** Every pass, also with nothing waiting: a payload is stamped by the first pass after it, not by one that finds a transform long after the stream went silent. */
	if (World != nullptr && bPayloadSinceLastPass)
	{
		NewestPayloadSeconds = World->GetRealTimeSeconds();
		bPayloadSinceLastPass = false;
	}
	/** A listener of a landing can drive this pass again: the due list is the outer pass's, so the inner one waits for the next frame. */
	if (TransformsAwaitingPayload.IsEmpty() || World == nullptr || bLandingDueTransforms)
	{
		return;
	}
	TGuardValue<bool> PassGuard(bLandingDueTransforms, true);
	const double WaitSeconds = static_cast<double>(GCadenceTransformWaitsForPayloadSeconds);
	/** Real time: not dilated, and running while the world is paused. */
	const double NowSeconds = World->GetRealTimeSeconds();

	/** The newest per object among those due that one payload capture reached, or whose wait ran out, the later arrival under one stamp: it supersedes an older one, whose slot would start the resim before that payload. */
	TArray<FTransformAwaitingPayload, TInlineAllocator<4>>& Due = DueTransforms;
	Due.Reset();
	/** Where each object's due transform of one payload capture sits in Due. */
	TMap<TPair<TObjectKey<const UObject>, uint64>, int32, TInlineSetAllocator<4>> DueIndex;
	/** One pass, however many are due: the ones that stay move down over the ones taken off, and the list is cut once. */
	int32 NumKept = 0;
	for (int32 Index = 0; Index < TransformsAwaitingPayload.Num(); ++Index)
	{
		FTransformAwaitingPayload& Awaiting = TransformsAwaitingPayload[Index];
		if (Awaiting.ArrivedAtRealSeconds < 0.0)
		{
			Awaiting.ArrivedAtRealSeconds = NowSeconds;
		}
		const bool bReached = Awaiting.IsReachedBy(NewestPayloadServerFrame);
		/**
		 * While payloads keep arriving the stream will reach its frame, so only the stream's silence ends the wait, counted from the transform's arrival at the earliest.
		 * A frame no payload reaches is judged then, as a move made outside <predicts> code on a server that sends no payload is.
		 */
		const bool bStreamSilent = NowSeconds - FMath::Max(Awaiting.ArrivedAtRealSeconds, NewestPayloadSeconds) > WaitSeconds;
		/** Payloads that never reach its frame do not hold it for ever: twice the wait from its own arrival ends it, whatever the stream does. */
		const bool bWaitedOut = NowSeconds - Awaiting.ArrivedAtRealSeconds > 2.0 * WaitSeconds;
		if (!bReached && !bStreamSilent && !bWaitedOut)
		{
			if (NumKept != Index)
			{
				TransformsAwaitingPayload[NumKept] = Awaiting;
			}
			++NumKept;
			continue;
		}
		UncountTransformAwaitingPayload(Awaiting);
		int32& DueAt = DueIndex.FindOrAdd(TPair<TObjectKey<const UObject>, uint64>(Awaiting.Object, Awaiting.ReachedLandingFrame), INDEX_NONE);
		if (DueAt == INDEX_NONE)
		{
			DueAt = Due.Add(Awaiting);
		}
		else if (Awaiting.State.ServerFrame >= Due[DueAt].State.ServerFrame)
		{
			Due[DueAt] = Awaiting;
		}
	}
	TransformsAwaitingPayload.SetNum(NumKept, EAllowShrinking::No);

	const bool bLog = GCadenceDebugLogStateCache != 0;
	/** Read once: the driver aged its requests out against it before it took them, and a request queued here is not aged out again. */
	const uint64 OldestRestorable = OldestRestorableFrameHeld();
	for (int32 DuePos = 0; DuePos < Due.Num(); ++DuePos)
	{
		/** Copied: a landing's listeners can remove a source, which marks that object's entries here. */
		const FTransformAwaitingPayload Awaiting = Due[DuePos];
		const UObject* Object = Awaiting.Object.ResolveObjectPtr();
		if (Object == nullptr || Awaiting.bTakenBySource)
		{
			continue;
		}
		Due[DuePos].bTakenBySource = true;
		const FLeftToPayloadState& State = Awaiting.State;
		Counters.NumReplicationQueuedAfterPayloadWait += Awaiting.IsReachedBy(NewestPayloadServerFrame) ? 0 : 1;
		const int32 SourceId = FindSourceIdForObject(Object);
		FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
		UObject* Tracked = (SourceId != INDEX_NONE) ? TrackedObjectsById.FindRef(SourceId).Get() : nullptr;
		/** The capture it is queued from: its payload's when that is a later one than its own. */
		const bool bLandsInPayloadCapture = Awaiting.ReachedLandingFrame != TNumericLimits<uint64>::Max() && Awaiting.ReachedLandingFrame > Awaiting.LocalFrame;
		const uint64 LandingFrame = bLandsInPayloadCapture ? Awaiting.ReachedLandingFrame : Awaiting.LocalFrame;
		/** Nothing resimulates it any more: it was claimed when it arrived, so the source takes it here. */
		if (Reg == nullptr || !Reg->Source.IsValid() || Tracked == nullptr || IsOlderThanHistory(Awaiting.LocalFrame) || LandingFrame < OldestRestorable || IsPlayedBack(*Reg))
		{
			ApplyAwaitingTransformThroughSource(Object, State, Awaiting.LocalFrame);
			continue;
		}
		/** It lands now, for the first time, and its resim starts at the landing. */
		UE_CLOGF(bLog, LogCadence, Log, "[statecache] recv %ls sf=%d: the wait is over for its capture lf=%llu, landing it at lf=%llu, kept aside until now", *GetNameSafe(Object), State.ServerFrame, static_cast<unsigned long long>(Awaiting.LocalFrame), static_cast<unsigned long long>(LandingFrame));
		/** One that differs for real, landing past the object's request: the compare at that request's capture does not see it, so the request is not to be skipped. */
		const int32* RequestBefore = Awaiting.bDivergedPastOwnChange ? PendingGTResimIndex.Find(TObjectKey<const UObject>(Tracked)) : nullptr;
		const bool bHadRequest = RequestBefore != nullptr && PendingGTResims.IsValidIndex(*RequestBefore) && PendingGTResims[*RequestBefore].Object.Get() == Tracked;
		const uint64 RequestFrameBefore = bHadRequest ? PendingGTResims[*RequestBefore].LocalFrame : TNumericLimits<uint64>::Max();
		TGuardValue<TOptional<uint64>> LandingGuard(KeptTransformPayloadFrame, TOptional<uint64>(Awaiting.ReachedLandingFrame));
		TGuardValue<uint64> SerialGuard(KeptTransformArrivalSerial, Awaiting.ArrivalSerial);
		if (!ConsumeAuthoritativeState(Object, State.ServerFrame, State.Location, State.Rotation, State.Scale.GetPtrOrNull(), State.LinearVelocity.GetPtrOrNull(), State.AngularVelocity.GetPtrOrNull(), State.bSleeping.GetPtrOrNull(), ECadenceProvenance::Replication))
		{
			ApplyAwaitingTransformThroughSource(Object, State, Awaiting.LocalFrame);
		}
		else if (bHadRequest)
		{
			/** Only a landing a slot holds, and at the capture it really took: one dropped behind a newer write leaves the object's request as it was. */
			const FRegisteredSource* Landed = Sources.Find(SourceId);
			const FStateFrameEntry* LandedSlot = (Landed != nullptr) ? FindLandingSlot(Landed->Ring, LandingFrame) : nullptr;
			if (LandedSlot != nullptr && LandedSlot->SummaryServerFrame == State.ServerFrame && RequestFrameBefore < LandedSlot->Frame)
			{
				QueueGTResim(Tracked, LandedSlot->Frame, /*bResimsInput*/ false, /*bLandsLater*/ true);
			}
		}
	}
	Due.Reset();
}

void UCadenceStateCacheSubsystem::ApplyTransformsAwaitingPayloadThroughSource(const UObject* Object)
{
	const TObjectKey<const UObject> Key(Object);
	const FTransformAwaitingPayload* Newest = nullptr;
	/** The server's later word: the newer stamp, and under one stamp the later arrival. */
	auto IsLaterWrite = [](const FTransformAwaitingPayload& Write, const FTransformAwaitingPayload& Than)
	{
		return Write.State.ServerFrame > Than.State.ServerFrame || (Write.State.ServerFrame == Than.State.ServerFrame && Write.ArrivalSerial > Than.ArrivalSerial);
	};
	/** Those the pass in progress took off the list and has not landed yet are this object's as well. */
	for (FTransformAwaitingPayload& Awaiting : DueTransforms)
	{
		if (Awaiting.Object == Key && !Awaiting.bTakenBySource)
		{
			Awaiting.bTakenBySource = true;
			Newest = (Newest == nullptr || IsLaterWrite(Awaiting, *Newest)) ? &Awaiting : Newest;
		}
	}
	for (const FTransformAwaitingPayload& Awaiting : TransformsAwaitingPayload)
	{
		if (Awaiting.Object == Key && (Newest == nullptr || IsLaterWrite(Awaiting, *Newest)))
		{
			Newest = &Awaiting;
		}
	}
	if (Newest == nullptr)
	{
		return;
	}
	FLeftToPayloadState State = Newest->State;
	const uint64 NewestLocalFrame = Newest->LocalFrame;
	const uint64 NewestArrivalSerial = Newest->ArrivalSerial;
	for (int32 Index = TransformsAwaitingPayload.Num() - 1; Index >= 0; --Index)
	{
		if (TransformsAwaitingPayload[Index].Object == Key)
		{
			RemoveTransformAwaitingPayloadAt(Index);
		}
	}
	/** A replicated write of its stamp that arrived after it holds its capture: that one is the server's last word, and nothing replays it once the source is gone, so the object takes it in place of the waiting one. */
	const int32 SourceId = FindSourceIdForObject(Object);
	FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
	const FStateFrameEntry* Landed = (Reg != nullptr) ? FindSlot(Reg->Ring, NewestLocalFrame) : nullptr;
	if (Landed != nullptr && IsLandedSlot(*Landed) && Landed->SummaryServerFrame == State.ServerFrame && Landed->SummaryProvenance == ECadenceProvenance::Replication && Landed->SummaryArrivalSerial > NewestArrivalSerial)
	{
		State.Location = Landed->State.Summary.X;
		State.Rotation = Landed->State.Summary.R;
		State.Scale = Landed->State.Summary.S;
		State.LinearVelocity = Landed->State.Summary.V;
		State.AngularVelocity = Landed->State.Summary.W;
		State.bSleeping = Landed->State.Summary.bSleeping;
	}
	ApplyAwaitingTransformThroughSource(Object, State, NewestLocalFrame);
}

void UCadenceStateCacheSubsystem::ApplyAwaitingTransformThroughSource(const UObject* Object, const FLeftToPayloadState& State, uint64 LocalFrame)
{
	const FCadenceReceivedFrame* Newest = NewestReceivedServerFrame.Find(TObjectKey<const UObject>(Object));
	if (Newest != nullptr && Newest->ServerFrame > State.ServerFrame)
	{
		return;
	}
	/** Only what the source took is on the object: an attached or invalid source keeps what it has, and nothing is recorded for it. */
	if (!ApplyKeptStateThroughSource(Object, State))
	{
		return;
	}
	/** The object shows it now and no slot holds it: it is the last real state a later silence is judged against, as any server state the cache has no slot for. */
	NoteUnlandedServerSummary(Object, [&State](const FCadenceBodyState& Before)
	{
		FCadenceBodyState After = Before;
		After.X = State.Location;
		After.R = State.Rotation;
		After.S = State.Scale.Get(After.S);
		After.V = State.LinearVelocity.Get(After.V);
		After.W = State.AngularVelocity.Get(After.W);
		After.bSleeping = State.bSleeping.Get(After.bSleeping);
		return After;
	});
	/** The object ends on it at its own capture: an older payload copy that arrives later is behind it and does not become the last real state again. */
	FCadenceReceivedFrame& Received = NewestReceivedServerFrame.FindOrAdd(TObjectKey<const UObject>(Object));
	if (State.ServerFrame >= Received.ServerFrame)
	{
		Received.ServerFrame = State.ServerFrame;
		Received.Provenance = ECadenceProvenance::Replication;
	}
	const int32 SourceId = FindSourceIdForObject(Object);
	FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
	if (Reg != nullptr && Reg->LastRealSummary.IsSet() && (Reg->LastRealSummaryFrame == TNumericLimits<uint64>::Max() || LocalFrame > Reg->LastRealSummaryFrame))
	{
		Reg->LastRealSummaryFrame = LocalFrame;
	}
	/** The live capture was taken before this state reached the object: it follows, so a slice of a ResimSpread that puts the head back on that capture keeps the state. */
	const TSharedPtr<ICadenceStateSource> Source = (Reg != nullptr && FindSlot(Reg->Ring, CapturePoints.NewestFrame()) != nullptr) ? Reg->Source : nullptr;
	FCadenceBodyState Applied;
	if (Source.IsValid() && Source->ReadState_GameThread(Applied))
	{
		/** Looked up after the read: the source's callout may have registered or unregistered sources, which moves or frees the slot. */
		FRegisteredSource* Current = Sources.Find(SourceId);
		FStateFrameEntry* Live = (Current != nullptr && Current->Source == Source) ? FindSlot(Current->Ring, CapturePoints.NewestFrame()) : nullptr;
		if (Live != nullptr)
		{
			(IsLandedSlot(*Live) && Live->PredictedSummary.IsSet() ? Live->PredictedSummary.GetValue() : Live->State.Summary) = Applied;
		}
	}
}

void UCadenceStateCacheSubsystem::KeepTransformAsideForPayload(const UObject* Object, int32 SourceId, int64 Ordinal, uint64 LocalFrame, const FLeftToPayloadState& Arrived, bool bDivergedPastOwnChange)
{
	LLM_SCOPE_BYTAG(Cadence_StateCache);
	const TObjectKey<const UObject> Key(Object);
	const UWorld* World = GetWorld();
	FTransformAwaitingPayload& Awaiting = AddTransformAwaitingPayload(Key, LocalFrame);
	Awaiting.State = Arrived;
	Awaiting.bDivergedPastOwnChange = bDivergedPastOwnChange;
	Awaiting.ArrivalSerial = NextSummaryArrivalSerial++;
	++Counters.NumReplicationAwaitingPayload;

	/** The server spoke about this source now, so the wait is no silence to the timeout judge; a timeout correction the arrival clears is resimulated from, as for a state with no slot. */
	if (FRegisteredSource* Reg = Sources.Find(SourceId))
	{
		const uint64 OldestClearedTimeoutCorrection = NoteRealArrival(*Reg, LocalFrame, /*bOpaque*/ false);
		UObject* Tracked = TrackedObjectsById.FindRef(SourceId).Get();
		if (OldestClearedTimeoutCorrection != TNumericLimits<uint64>::Max() && Tracked != nullptr)
		{
			QueueGTResim(Tracked, OldestClearedTimeoutCorrection, /*bResimsInput*/ false, /*bLandsLater*/ false, /*bAlwaysResims*/ true);
		}
	}

	/** In the batch it arrived in the dependent in place is its frame's; when it lands that may be a later frame's. */
	MoveDependentTransforms(SourceId, Ordinal);

	/** Last: a listener may change the registry. */
	if (UE::Cadence::Reports::IsEnabled())
	{
		FCadenceCorrectionReport Left;
		Left.World = World;
		Left.Object = Object;
		Left.LocalFrame = LocalFrame;
		Left.ServerFrame = Arrived.ServerFrame;
		Left.Dropped = ECadenceDroppedArrival::LeftToPayload;
		UE::Cadence::Reports::BroadcastCorrection(Left);
	}
}

bool UCadenceStateCacheSubsystem::DivergesPastOwnChange(FRegisteredSource& Reg, int64 Ordinal, uint64 LocalFrame, const FCadenceBodyState& Predicted, const FCadenceBodyState& Target, bool bScaleCarried)
{
	/** The compare at a landing is up to a frame apart in time, so a right prediction differs from the server's state by as much as it changed itself since the capture before. */
	const ECadenceStateFields ComparedFields = Reg.Source->GetComparedFields();
	const FStateFrameEntry* CaptureSlot = SlotAtOrdinal(Reg.Ring, Ordinal, LocalFrame);
	const FStateFrameEntry* CaptureBefore = (Ordinal != INDEX_NONE && Ordinal > CapturePoints.Oldest()) ? SlotAtOrdinal(Reg.Ring, Ordinal - 1, CapturePoints.PointAt(Ordinal - 1)->Frame) : nullptr;
	const FCadenceBodyState PredictedHere = (CaptureSlot != nullptr) ? CaptureSlot->PredictedSummary.Get(Predicted) : Predicted;
	FStateDivergence FromPrediction;
	DivergesPastThresholds(PredictedHere, Target, bScaleCarried, /*bLinearVelocityCarried*/ false, /*bAngularVelocityCarried*/ false, ComparedFields, FromPrediction);
	FStateDivergence OwnChange;
	if (CaptureBefore != nullptr)
	{
		DivergesPastThresholds(CaptureBefore->PredictedSummary.Get(CaptureBefore->State.Summary), PredictedHere, bScaleCarried, /*bLinearVelocityCarried*/ false, /*bAngularVelocityCarried*/ false, ComparedFields, OwnChange);
	}
	return (EnumHasAnyFlags(ComparedFields, ECadenceStateFields::Position) && FromPrediction.PosErrCm > OwnChange.PosErrCm + GCadenceStatePosThreshold)
		|| (EnumHasAnyFlags(ComparedFields, ECadenceStateFields::Rotation) && FromPrediction.RotErrDeg > OwnChange.RotErrDeg + GCadenceStateRotThreshold)
		|| (bScaleCarried && EnumHasAnyFlags(ComparedFields, ECadenceStateFields::Scale) && FromPrediction.ScaleErr > OwnChange.ScaleErr + GCadenceStateScaleThreshold);
}

void UCadenceStateCacheSubsystem::ApplyTransformsAwaitingPayloadThroughSource()
{
	while (!TransformsAwaitingPayload.IsEmpty())
	{
		if (const UObject* Object = TransformsAwaitingPayload.Last().Object.ResolveObjectPtr())
		{
			ApplyTransformsAwaitingPayloadThroughSource(Object);
		}
		else
		{
			RemoveTransformAwaitingPayloadAt(TransformsAwaitingPayload.Num() - 1);
		}
	}
}

bool UCadenceStateCacheSubsystem::HasTransformAwaitingPayload(const UObject* Object) const
{
	return Object != nullptr && NumAwaitingPayloadOf.Contains(TObjectKey<const UObject>(Object));
}

UCadenceStateCacheSubsystem::FTransformAwaitingPayload& UCadenceStateCacheSubsystem::AddTransformAwaitingPayload(const TObjectKey<const UObject>& Object, uint64 LocalFrame)
{
	++NumAwaitingPayloadOf.FindOrAdd(Object);
	FTransformAwaitingPayload& Awaiting = TransformsAwaitingPayload.AddDefaulted_GetRef();
	Awaiting.Object = Object;
	Awaiting.LocalFrame = LocalFrame;
	return Awaiting;
}

void UCadenceStateCacheSubsystem::UncountTransformAwaitingPayload(const FTransformAwaitingPayload& Awaiting)
{
	if (--NumAwaitingPayloadOf.FindChecked(Awaiting.Object) == 0)
	{
		NumAwaitingPayloadOf.Remove(Awaiting.Object);
	}
}

void UCadenceStateCacheSubsystem::RemoveTransformAwaitingPayloadAt(int32 Index)
{
	UncountTransformAwaitingPayload(TransformsAwaitingPayload[Index]);
	TransformsAwaitingPayload.RemoveAt(Index, EAllowShrinking::No);
}

bool UCadenceStateCacheSubsystem::ApplyKeptStateThroughSource(const UObject* Object, const FLeftToPayloadState& Kept)
{
	/** An attached or invalid source is the stock path's alone and keeps what it has. */
	const FRegisteredSource* Reg = FindSource(Object);
	const TSharedPtr<ICadenceStateSource> Source = (Reg != nullptr) ? Reg->Source : nullptr;
	FCadenceBodyState State;
	if (!Source.IsValid() || !Source->IsValid_GameThread() || Source->IsAttached_GameThread() || !Source->ReadState_GameThread(State))
	{
		return false;
	}
	State.X = Kept.Location;
	State.R = Kept.Rotation;
	State.S = Kept.Scale.Get(State.S);
	State.V = Kept.LinearVelocity.Get(State.V);
	State.W = Kept.AngularVelocity.Get(State.W);
	State.bSleeping = Kept.bSleeping.Get(State.bSleeping);
	if (!Source->RestoreState_GameThread(State))
	{
		return false;
	}
	Source->OnRewound_GameThread();
	return true;
}

bool UCadenceStateCacheSubsystem::MapServerFrameToLocal(int64 ServerFrame, uint64& OutLocalFrame, bool bAtOrBefore) const
{
	check(IsInGameThread());

	if (ServerFrame <= 0)
	{
		return false;
	}

	if (UCadenceSubsystem::IsVariableFrame(GetWorld()))
	{
		if (!FrameMetas.HasAny())
		{
			return false;
		}
		/** The same frame mapped again under the same clocks, as a batch of states from one server frame is: the last answer stands; the at-or-before mapping, asked once per judge, is not kept. */
		if (!bAtOrBefore && ServerFrame == MappedServerFrame && FrameMetas.Newest() == MappedNewestClock)
		{
			OutLocalFrame = MappedLocalFrame;
			return true;
		}

		/** The server's instant in steps: its step plus the fraction of the next step its game thread had run. */
		int64 ServerStep = 0;
		double ServerFraction = 0.0;
		UCadenceSubsystem::DecodeStamp(ServerFrame, ServerStep, ServerFraction);
		if (ServerStep <= 0)
		{
			return false;
		}
		const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(GetWorld());
		const double ServerInstant = static_cast<double>(ServerStep) + ServerFraction;

		/** The earliest slot at or past the server's instant, found by bisection since slot instants grow with the frame; a slot without a stamp counts as before the instant. */
		const uint64 Newest = FrameMetas.Newest();
		auto Answer = [this, ServerFrame, bAtOrBefore](uint64 LocalFrame, uint64& Out)
		{
			if (bAtOrBefore)
			{
				Out = LocalFrame;
				return true;
			}
			return RememberMapping(ServerFrame, LocalFrame, Out);
		};
		auto InstantOf = [this, StepSeconds](uint64 Frame, double& OutInstant)
		{
			const FCadenceFrameMeta* Meta = FrameMetas.Find(Frame);
			if (Meta == nullptr || Meta->ServerStamp == INDEX_NONE)
			{
				return false;
			}
			OutInstant = static_cast<double>(Meta->ServerStamp) + ((StepSeconds <= 0.0) ? 0.0 : Meta->CarrySeconds / StepSeconds);
			return true;
		};
		uint64 Low = FrameMetas.OldestHeld();
		uint64 High = Newest + 1;
		while (Low < High)
		{
			const uint64 Mid = Low + (High - Low) / 2;
			double MidInstant = 0.0;
			if (InstantOf(Mid, MidInstant) && MidInstant >= ServerInstant)
			{
				High = Mid;
			}
			else
			{
				Low = Mid + 1;
			}
		}
		double FoundInstant = 0.0;
		if (Low <= Newest && InstantOf(Low, FoundInstant) && FoundInstant >= ServerInstant)
		{
			/** At or before: the newest clock not past the instant, the frame before the one found when a clock is held for it, the one found when it sits at the instant itself. */
			if (bAtOrBefore && FoundInstant > ServerInstant)
			{
				double HeldInstant = 0.0;
				if (Low == 0 || !InstantOf(Low - 1, HeldInstant))
				{
					return false;
				}
				OutLocalFrame = Low - 1;
				return true;
			}
			/** The oldest stamped clock answers for the frame before it alone: an instant further back than that frame's length belongs to a frame no longer held, which lands nowhere and corrects the head. */
			double BeforeInstant = 0.0;
			const bool bFirstStamped = (Low == 0) || !InstantOf(Low - 1, BeforeInstant);
			const FCadenceFrameMeta* FirstMeta = bFirstStamped ? FrameMetas.Find(Low) : nullptr;
			const double FrameSteps = (FirstMeta != nullptr && StepSeconds > 0.0) ? FirstMeta->FrameDt / StepSeconds : 0.0;
			if (bFirstStamped && FoundInstant - ServerInstant > FrameSteps)
			{
				/** No clock places it: the frame before the oldest clock, which lands in the first capture the alignment step has a clock for, or corrects the head below every capture. */
				if (Low == 0)
				{
					return false;
				}
				return Answer(Low - 1, OutLocalFrame);
			}
			/** Frames that share the instant (a dispatch cap left them no time) hold the same state: the oldest of them, the first whose clock reached the instant, answers, so the later ones stay inside the resim rather than at the head slot. */
			return Answer(Low, OutLocalFrame);
		}
		/** Past every recorded slot: the live one is the first that can hold it, once the clocks carry stamps at all. */
		double NewestInstant = 0.0;
		if (InstantOf(Newest, NewestInstant))
		{
			return Answer(bAtOrBefore ? Newest : Newest + 1, OutLocalFrame);
		}
		return false;
	}

	/** Unset offset != offset of 0: pre-handshake has no server-to-local mapping. */
	const TOptional<int32> Offset = UE::Cadence::GetTickOffset(GetWorld());
	if (!Offset.IsSet())
	{
		return false;
	}

	const int64 LocalFrame64 = ServerFrame - static_cast<int64>(Offset.GetValue());
	if (LocalFrame64 < 0)
	{
		return false;
	}
	OutLocalFrame = static_cast<uint64>(LocalFrame64);
	return true;
}

bool UCadenceStateCacheSubsystem::RememberMapping(int64 ServerFrame, uint64 LocalFrame, uint64& OutLocalFrame) const
{
	MappedServerFrame = ServerFrame;
	MappedLocalFrame = LocalFrame;
	MappedNewestClock = FrameMetas.Newest();
	OutLocalFrame = LocalFrame;
	return true;
}

const FCadenceFrameMeta* UCadenceStateCacheSubsystem::FindFrameMeta(uint64 Frame) const
{
	return FrameMetas.Find(Frame);
}

void UCadenceStateCacheSubsystem::SetFrameMeta(uint64 Frame, const FCadenceFrameMeta& InMeta)
{
	check(IsInGameThread());

	{
		LLM_SCOPE_BYTAG(Cadence_StateCache);
		FrameMetas.SetCapacity(GetFrameRecordCapacity());
	}

	/** A state consumed, or an input edge noted, before the frame's clock was written stays noted. */
	const FCadenceFrameMeta* Held = FrameMetas.Find(Frame);
	const int64 KeptAuthoritativeStamp = Held ? Held->AuthoritativeStamp : static_cast<int64>(INDEX_NONE);
	const FCadenceInputEdgeMarks KeptInputEdges = Held != nullptr ? Held->InputEdges : FCadenceInputEdgeMarks();
	FCadenceFrameMeta& Meta = FrameMetas.Claim(Frame);
	Meta = InMeta;
	Meta.Frame = Frame;
	Meta.AuthoritativeStamp = KeptAuthoritativeStamp;
	Meta.InputEdges = KeptInputEdges;
	if (const FCadenceInputEdgeMarks* Pending = PendingInputEdges.Find(Frame))
	{
		Meta.InputEdges.Merge(*Pending);
		PendingInputEdges.Remove(Frame);
	}
}

void UCadenceStateCacheSubsystem::ShiftFrameStamps(int64 Delta)
{
	check(IsInGameThread());
	if (Delta == 0)
	{
		return;
	}
	MappedServerFrame = INDEX_NONE;
	/** The heard frame's slot was mapped under the clocks before the shift: it maps again under the new ones, and the trails sampled under the old ones start over. */
	HeardFrameMapped = TNumericLimits<uint64>::Max();
	HeardLocalFrame = TNumericLimits<uint64>::Max();
	SummaryCoverageTrail = FCoverageTrail();
	OpaqueCoverageTrail = FCoverageTrail();
	/** The offset re-labels the local timeline: the clocks and the stamps noted on it move together, so what was recorded keeps its relations and only a new arrival maps by the new offset. */
	auto Shifted = [Delta](int64 Encoded)
	{
		int64 Step = 0;
		double Fraction = 0.0;
		UCadenceSubsystem::DecodeStamp(Encoded, Step, Fraction);
		return UCadenceSubsystem::EncodeStamp(Step + Delta, Fraction);
	};
	for (FCadenceFrameMeta& Meta : FrameMetas.GetSlots())
	{
		if (Meta.Frame == TNumericLimits<uint64>::Max())
		{
			continue;
		}
		if (Meta.ServerStamp != INDEX_NONE)
		{
			Meta.ServerStamp += Delta;
		}
		if (Meta.AuthoritativeStamp != INDEX_NONE)
		{
			Meta.AuthoritativeStamp = Shifted(Meta.AuthoritativeStamp);
		}
	}
	for (TPair<int32, FRegisteredSource>& Pair : Sources)
	{
		for (FStateFrameEntry& Slot : Pair.Value.Ring.Slots)
		{
			if (Slot.AuthoritativeStamp != INDEX_NONE)
			{
				Slot.AuthoritativeStamp = Shifted(Slot.AuthoritativeStamp);
			}
		}
	}
}

void UCadenceStateCacheSubsystem::NoteAuthoritativeStamp(uint64 LocalFrame, int64 ServerFrame)
{
	check(IsInGameThread());

	{
		LLM_SCOPE_BYTAG(Cadence_StateCache);
		FrameMetas.SetCapacity(GetFrameRecordCapacity());
	}

	/** A slot ahead of the recorded clocks (the live one) gets an entry holding only the stamp, not counted as the newest clock; SetFrameMeta fills the rest when its frame ends. */
	FCadenceFrameMeta& Meta = FrameMetas.SlotFor(LocalFrame);
	if (Meta.Frame != LocalFrame)
	{
		if (Meta.Frame != TNumericLimits<uint64>::Max() && Meta.Frame > LocalFrame)
		{
			return;
		}
		Meta = FCadenceFrameMeta();
		Meta.Frame = LocalFrame;
	}
	Meta.AuthoritativeStamp = ServerFrame;
}

void UCadenceStateCacheSubsystem::NoteAuthoritativeStamp(const UObject* Object, uint64 LocalFrame, int64 ServerFrame)
{
	check(IsInGameThread());
	/** The stamp belongs to the capture the frame lands in, where its state is compared and aligned. */
	const int64 Ordinal = CapturePoints.FindLandingOrdinal(LocalFrame);
	const uint64 CaptureFrame = (Ordinal != INDEX_NONE) ? CapturePoints.PointAt(Ordinal)->Frame : LocalFrame;
	NoteAuthoritativeStamp(CaptureFrame, ServerFrame);
	FRegisteredSource* Reg = FindSource(Object);
	if (FStateFrameEntry* Slot = Reg ? SlotAtOrdinal(Reg->Ring, Ordinal, CaptureFrame) : nullptr)
	{
		Slot->AuthoritativeStamp = ServerFrame;
	}
}

void UCadenceStateCacheSubsystem::GetAuthoritativeObjectsAtFrame(uint64 Frame, TArray<UObject*>& OutObjects, TArray<int64>* OutStamps, TArray<bool>* OutAlignsNothing) const
{
	check(IsInGameThread());
	OutObjects.Reset();
	if (OutStamps != nullptr)
	{
		OutStamps->Reset();
	}
	if (OutAlignsNothing != nullptr)
	{
		OutAlignsNothing->Reset();
	}
	const int64 Ordinal = CapturePoints.FindOrdinal(Frame);
	if (Ordinal == INDEX_NONE)
	{
		return;
	}

	for (const TPair<int32, TWeakObjectPtr<UObject>>& Pair : TrackedObjectsById)
	{
		UObject* Object = Pair.Value.Get();
		const FRegisteredSource* Reg = Sources.Find(Pair.Key);
		if (Object == nullptr || Reg == nullptr)
		{
			continue;
		}

		const FStateFrameEntry* Slot = SlotAtOrdinal(const_cast<FSourceRing&>(Reg->Ring), Ordinal, Frame);
		if (Slot != nullptr && (Slot->SummaryProvenance != ECadenceProvenance::Predicted || Slot->OpaqueProvenance != ECadenceProvenance::Predicted))
		{
			OutObjects.Add(Object);
			if (OutStamps != nullptr)
			{
				OutStamps->Add(Slot->AuthoritativeStamp);
			}
			if (OutAlignsNothing != nullptr)
			{
				/** A timeout-corrected summary, or a timeout-corrected opaque state beside a predicted summary, was written at the slot's instant: no server instant to align from; a source of flags and counts alone beside a predicted summary has nothing the step integrates. */
				OutAlignsNothing->Add(Slot->SummaryProvenance == ECadenceProvenance::TimeoutCorrected || (Slot->SummaryProvenance == ECadenceProvenance::Predicted && Slot->OpaqueProvenance == ECadenceProvenance::TimeoutCorrected)
					|| (Slot->SummaryProvenance == ECadenceProvenance::Predicted && Reg->Source.IsValid() && !Reg->Source->HasStateToAlign_GameThread(Slot->State.Opaque)));
			}
		}
	}
}

void UCadenceStateCacheSubsystem::SavePredictedOpaqueForAlignment(uint64 Frame, TConstArrayView<UObject*> MovedObjects)
{
	LLM_SCOPE_BYTAG(Cadence_StateCache);
	check(IsInGameThread());
	AlignedOpaques.Reset();
	const int64 Ordinal = CapturePoints.FindOrdinal(Frame);
	if (Ordinal == INDEX_NONE)
	{
		return;
	}
	const uint64 OldestRestorable = OldestRestorableFrameHeld();
	for (UObject* Object : MovedObjects)
	{
		const int32 SourceId = FindSourceIdForObject(Object);
		const FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
		if (Reg == nullptr || !Reg->bTracked)
		{
			continue;
		}
		const FStateFrameEntry* SlotPtr = SlotAtOrdinal(const_cast<FSourceRing&>(Reg->Ring), Ordinal, Frame);
		if (SlotPtr == nullptr)
		{
			continue;
		}
		const FStateFrameEntry& Slot = *SlotPtr;
		/** The rewind left an attached source where it was, so nothing of the slot goes back onto it. */
		if (Reg->Source.IsValid() && Reg->Source->IsAttached_GameThread())
		{
			continue;
		}
		/**
		 * A played-back source holds its landed history, which the step never writes:
		 * the slot's own capture stays off it.
		 */
		if (Reg->Source.IsValid() && !Reg->Source->HasPredictedWriteSince_GameThread(OldestRestorable))
		{
			continue;
		}
		/** After the rewind the object holds the slot, which is the client's prediction wherever the server sent nothing; a timeout-corrected state stands at the slot's instant as the prediction does, so both go back after the step and only a received state is moved by it. */
		FAlignedOpaque Kept;
		Kept.Object = Object;
		if (!IsLandedSlot(Slot))
		{
			Kept.Summary = Slot.State.Summary;
		}
		if ((Slot.OpaqueProvenance == ECadenceProvenance::Predicted || Slot.OpaqueProvenance == ECadenceProvenance::TimeoutCorrected) && !Slot.State.Opaque.IsEmpty())
		{
			Kept.Opaque = Slot.State.Opaque;
		}
		if (Kept.Summary.IsSet() || Kept.Opaque.IsSet())
		{
			AlignedOpaques.Add(MoveTemp(Kept));
		}
	}
}

void UCadenceStateCacheSubsystem::RestorePredictedOpaqueAfterAlignment()
{
	check(IsInGameThread());
	for (const FAlignedOpaque& Aligned : AlignedOpaques)
	{
		/** Copied before the callouts: a restore can run gameplay that edits the registry. */
		const FRegisteredSource* Reg = FindSource(Aligned.Object.Get());
		const TSharedPtr<ICadenceStateSource> Source = Reg ? Reg->Source : nullptr;
		if (!Source.IsValid())
		{
			continue;
		}
		if (Aligned.Summary.IsSet())
		{
			Source->RestoreState_GameThread(Aligned.Summary.GetValue());
		}
		if (Aligned.Opaque.IsSet())
		{
			Source->LoadOpaqueState_GameThread(Aligned.Opaque.GetValue());
		}
	}
	AlignedOpaques.Reset();
}

void UCadenceStateCacheSubsystem::SaveLiveStates(TConstArrayView<UObject*> Objects, TArray<FCadenceLiveState>& OutStates) const
{
	check(IsInGameThread());
	OutStates.Reset();
	for (UObject* Object : Objects)
	{
		const FRegisteredSource* Reg = Sources.Find(FindSourceIdForObject(Object));
		if (Reg == nullptr || !Reg->Source.IsValid() || !Reg->Source->IsValid_GameThread())
		{
			continue;
		}
		FCadenceLiveState& State = OutStates.AddDefaulted_GetRef();
		State.Object = Object;
		FCadenceBodyState Summary;
		if (Reg->Source->ReadState_GameThread(Summary))
		{
			State.Summary = Summary;
		}
		Reg->Source->SaveOpaqueState_GameThread(State.Opaque);
	}
}

void UCadenceStateCacheSubsystem::RestoreLiveStates(TConstArrayView<FCadenceLiveState> States)
{
	check(IsInGameThread());
	for (const FCadenceLiveState& State : States)
	{
		/** Copied before the callouts: a restore can run gameplay that edits the registry. */
		const FRegisteredSource* Reg = FindSource(State.Object.Get());
		const TSharedPtr<ICadenceStateSource> Source = (Reg != nullptr) ? Reg->Source : nullptr;
		if (!Source.IsValid())
		{
			continue;
		}
		if (State.Summary.IsSet())
		{
			Source->RestoreState_GameThread(State.Summary.GetValue());
		}
		if (!State.Opaque.IsEmpty())
		{
			Source->LoadOpaqueState_GameThread(State.Opaque);
		}
	}
}

void UCadenceStateCacheSubsystem::RestoreLiveStatesAtHead(TConstArrayView<FCadenceLiveState> States)
{
	TArray<UObject*, TInlineAllocator<16>> Objects;
	for (const FCadenceLiveState& State : States)
	{
		UObject* Object = State.Object.Get();
		const FRegisteredSource* Reg = FindSource(Object);
		const TSharedPtr<ICadenceStateSource> Source = (Reg != nullptr) ? Reg->Source : nullptr;
		/** One the resim attached follows what it is attached to: its saved state is no longer in its space. */
		if (!Source.IsValid() || Source->IsAttached_GameThread())
		{
			continue;
		}
		RestoreLiveStates(MakeArrayView(&State, 1));
		/** Put back from where the resim left it: a jump, not motion to derive a velocity from. */
		Source->OnRewound_GameThread();
		Objects.Add(Object);
	}
	RefreshOverlaps(Objects);
}

bool UCadenceStateCacheSubsystem::ReadAuthoritativeSlot(const UObject* Object, uint64 Frame, FCadenceAuthoritativeSlot& OutSlot) const
{
	check(IsInGameThread());
	const int32 SourceId = FindSourceIdForObject(Object);
	const FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
	const FStateFrameEntry* SlotPtr = Reg ? FindLandingSlot(Reg->Ring, Frame) : nullptr;
	if (SlotPtr == nullptr)
	{
		return false;
	}
	const FStateFrameEntry& Slot = *SlotPtr;
	OutSlot.bSummaryAuthoritative = Slot.SummaryProvenance != ECadenceProvenance::Predicted;
	OutSlot.bSummaryDiverged = Slot.bSummaryDiverged;
	OutSlot.bOpaqueAuthoritative = Slot.OpaqueProvenance != ECadenceProvenance::Predicted;
	OutSlot.bOpaqueMatched = Slot.bOpaqueMatched;
	OutSlot.PredictedSummary = Slot.PredictedSummary;
	OutSlot.bPlacedAtInstant = IsLandedSlot(Slot) || (Reg->Source.IsValid() && IsOpaquePlacedAtInstant(*Reg->Source, Slot));
	OutSlot.AuthoritativeStamp = Slot.AuthoritativeStamp;
	OutSlot.bTimeoutCorrected = Slot.SummaryProvenance == ECadenceProvenance::TimeoutCorrected || Slot.OpaqueProvenance == ECadenceProvenance::TimeoutCorrected;
	OutSlot.ComparedFields = Reg->Source.IsValid() ? Reg->Source->GetComparedFields() : ECadenceStateFields::None;
	OutSlot.bServerSendsSummary = Reg->LastRealSummaryFrame != TNumericLimits<uint64>::Max();
	OutSlot.bServerSendsOpaque = Reg->LastRealOpaqueFrame != TNumericLimits<uint64>::Max();
	/** The server's move per step since its previous landing, whatever lies between the two: a state that stopped moving gets no later landing to correct what a skip leaves. */
	OutSlot.ServerMovedCm = -1.0;
	if (OutSlot.bSummaryAuthoritative)
	{
		for (int64 Earlier = CapturePoints.FindLandingOrdinal(Frame) - 1; Earlier != INDEX_NONE && Earlier >= CapturePoints.Oldest(); --Earlier)
		{
			const FStateFrameEntry* EarlierSlot = SlotAtOrdinal(const_cast<FSourceRing&>(Reg->Ring), Earlier, CapturePoints.PointAt(Earlier)->Frame);
			if (EarlierSlot != nullptr && EarlierSlot->SummaryProvenance != ECadenceProvenance::Predicted)
			{
				OutSlot.ServerMovedCm = FVector::Dist(Slot.State.Summary.X, EarlierSlot->State.Summary.X) / StepsBetweenLandings(Slot.SummaryServerFrame, EarlierSlot->SummaryServerFrame);
				break;
			}
		}
	}
	return true;
}

bool UCadenceStateCacheSubsystem::ForcesMispredicts()
{
	return GCadenceStateForceMispredict != 0;
}

TOptional<bool> UCadenceStateCacheSubsystem::JudgeAlignedOpaqueState(const UObject* Object, uint64 Frame, double FractionTolerance, FString* OutDifferences)
{
	check(IsInGameThread());
	FRegisteredSource* Reg = FindSource(Object);
	const int64 Ordinal = CapturePoints.FindLandingOrdinal(Frame);
	FStateFrameEntry* Slot = (Reg != nullptr && Ordinal != INDEX_NONE) ? SlotAtOrdinal(Reg->Ring, Ordinal, CapturePoints.PointAt(Ordinal)->Frame) : nullptr;
	if (Slot == nullptr || Slot->OpaqueProvenance != ECadenceProvenance::Payload || !Slot->PredictedOpaque.IsSet() || !Reg->Source.IsValid() || !Reg->Source->CanJudgeAlignedOpaqueState_GameThread())
	{
		return TOptional<bool>();
	}
	/** Copied before the callouts: a source may edit the registry. */
	const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
	TArray<uint8> Aligned;
	Source->SaveOpaqueState_GameThread(Aligned);
	if (Aligned.IsEmpty())
	{
		return TOptional<bool>();
	}
	/** The server's previous landing for the object: what its state moved by per step since then is the scale a difference is judged against. */
	TConstArrayView<uint8> PreviousLanded;
	double StepsSincePreviousLanded = 1.0;
	for (int64 Earlier = Ordinal - 1; Earlier != INDEX_NONE && Earlier >= CapturePoints.Oldest(); --Earlier)
	{
		const FStateFrameEntry* EarlierSlot = SlotAtOrdinal(Reg->Ring, Earlier, CapturePoints.PointAt(Earlier)->Frame);
		if (EarlierSlot != nullptr && EarlierSlot->OpaqueProvenance == ECadenceProvenance::Payload)
		{
			PreviousLanded = EarlierSlot->State.Opaque;
			StepsSincePreviousLanded = StepsBetweenLandings(Slot->AuthoritativeStamp, EarlierSlot->AuthoritativeStamp);
			break;
		}
	}
	const bool bJudgesBlend = GCadenceResimCoalescingInterpolatedOpaque == 3 && Slot->FoldedJudgeOpaque.IsSet();
	if (bJudgesBlend)
	{
		++Counters.NumOpaqueJudgedAgainstBlend;
	}
	const TArray<uint8>& Predicted = bJudgesBlend ? Slot->FoldedJudgeOpaque.GetValue() : Slot->PredictedOpaque.GetValue();
	const bool bMatches = Source->JudgeAlignedOpaqueState_GameThread(Predicted, Aligned, Slot->State.Opaque, PreviousLanded, StepsSincePreviousLanded, FractionTolerance, OutDifferences);
	Reg = FindSource(Object);
	Slot = (Reg != nullptr) ? SlotAtOrdinal(Reg->Ring, Ordinal, CapturePoints.PointAt(Ordinal)->Frame) : nullptr;
	if (Slot != nullptr)
	{
		Slot->bOpaqueMatched = bMatches;
	}
	return bMatches;
}

bool UCadenceStateCacheSubsystem::FrameInstant(uint64 Frame, double& OutInstant) const
{
	const FCadenceFrameMeta* Meta = FrameMetas.Find(Frame);
	const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(GetWorld());
	if (Meta == nullptr || Meta->ServerStamp == INDEX_NONE || StepSeconds <= 0.0)
	{
		return false;
	}
	OutInstant = static_cast<double>(Meta->ServerStamp) + Meta->CarrySeconds / StepSeconds;
	return true;
}

bool UCadenceStateCacheSubsystem::LandedInstant(const FStateFrameEntry& Slot, uint64 CaptureFrame, double& OutInstant) const
{
	int64 Stamp = Slot.AuthoritativeStamp;
	if (Stamp == INDEX_NONE)
	{
		const FCadenceFrameMeta* Meta = FrameMetas.Find(CaptureFrame);
		Stamp = (Meta != nullptr) ? Meta->AuthoritativeStamp : static_cast<int64>(INDEX_NONE);
	}
	if (Stamp <= 0)
	{
		return false;
	}
	int64 Step = 0;
	double Fraction = 0.0;
	UCadenceSubsystem::DecodeStamp(Stamp, Step, Fraction);
	OutInstant = static_cast<double>(Step) + Fraction;
	return true;
}

uint64 UCadenceStateCacheSubsystem::FindFromClientStateResimStartFrame(uint64 TargetFrame, uint64 OldestRestorableFrame, bool& bOutNoCaptureBefore) const
{
	check(IsInGameThread());
	bOutNoCaptureBefore = false;
	const int64 Ordinal = CapturePoints.FindOrdinal(TargetFrame);
	if (Ordinal == INDEX_NONE)
	{
		return TargetFrame;
	}
	/** The server's instant lies in the frames between the capture before and this one: the resim starts there, on the client's own state. */
	const int64 BeforeOrdinal = FreshOrdinalAtOrBefore(Ordinal - 1);
	const UE::Cadence::FCadenceCaptureRing::FPoint* Before = CapturePoints.PointAt(BeforeOrdinal);
	bool bHoldsLanded = false;
	bool bHoldsStateBeforeSpan = false;
	bool bEveryObjectHeldBefore = Before != nullptr && Before->Frame >= OldestRestorableFrame;
	const uint64 OldestHeld = OldestRestorableFrameHeld();
	for (const TPair<int32, FRegisteredSource>& Pair : Sources)
	{
		const FRegisteredSource& Reg = Pair.Value;
		const FStateFrameEntry* Slot = (Reg.bTracked && Reg.Source.IsValid()) ? SlotAtOrdinal(const_cast<FSourceRing&>(Reg.Ring), Ordinal, TargetFrame) : nullptr;
		if (Slot == nullptr)
		{
			continue;
		}
		bHoldsLanded |= (IsLandedSlot(*Slot) || IsOpaquePlacedAtInstant(*Reg.Source, *Slot)) && Reg.Source->HasPredictedWriteSince_GameThread(OldestHeld);
		/** A replicated state older than the frames the capture stands for has no instant in them: the resim starts at the capture, where the alignment step integrates it from its own stamp. */
		bHoldsStateBeforeSpan |= IsLandedSlot(*Slot) && Slot->bSummaryBeforeSpan && Reg.Source->HasPredictedWriteSince_GameThread(OldestHeld);
		/** An object first captured here has no state at the capture before, and one whose received state there lost the prediction kept beside it has none of its own: a rewind to this capture restores both. */
		const FStateFrameEntry* BeforeSlot = (Before != nullptr) ? SlotAtOrdinal(const_cast<FSourceRing&>(Reg.Ring), BeforeOrdinal, Before->Frame) : nullptr;
		const bool bPredicted = Reg.Source->HasPredictedWriteSince_GameThread(OldestHeld);
		/** Nor has one a Fixed Tick resim went on from there: the slot holds the server's state as received and the prediction from before it, neither of them where the object stood at that capture. */
		const bool bOwnSummaryBefore = BeforeSlot != nullptr && (!bPredicted || !IsLandedSlot(*BeforeSlot) || (BeforeSlot->PredictedSummary.IsSet() && !BeforeSlot->bPredictedSummaryCorrected));
		const bool bOwnOpaqueBefore = BeforeSlot != nullptr && (!bPredicted || !IsOpaquePlacedAtInstant(*Reg.Source, *BeforeSlot) || (BeforeSlot->PredictedOpaque.IsSet() && !BeforeSlot->bPredictedOpaqueCorrected));
		bEveryObjectHeldBefore = bEveryObjectHeldBefore && bOwnSummaryBefore && bOwnOpaqueBefore;
	}
	if (!bHoldsLanded)
	{
		return TargetFrame;
	}
	if (Before == nullptr || !bEveryObjectHeldBefore || bHoldsStateBeforeSpan)
	{
		bOutNoCaptureBefore = true;
		return TargetFrame;
	}
	return Before->Frame;
}

void UCadenceStateCacheSubsystem::GetLandedStatesForStep(uint64 FirstFrame, uint64 LastFrame, bool bSpanKnown, double StartInstant, double EndInstant, double MaxGapSteps, TArray<FCadenceLandedState>& OutStates)
{
	check(IsInGameThread());
	OutStates.Reset();
	const int64 Ordinal = CapturePoints.FindLandingOrdinal(LastFrame + 1);
	const UE::Cadence::FCadenceCaptureRing::FPoint* Point = CapturePoints.PointAt(Ordinal);
	if (Point == nullptr)
	{
		return;
	}
	const uint64 CaptureFrame = Point->Frame;
	/** The capture stands for the frames from the capture before it on: a step at either end of them takes the states whose instant lies past that end. */
	const UE::Cadence::FCadenceCaptureRing::FPoint* Before = CapturePoints.PointAt(Ordinal - 1);
	const bool bStartsCapturedSpan = Before == nullptr || FirstFrame <= Before->Frame;
	const bool bEndsCapturedSpan = LastFrame + 1 >= CaptureFrame;
	double CaptureInstant = EndInstant;
	const bool bCaptureInstantKnown = bEndsCapturedSpan || FrameInstant(CaptureFrame, CaptureInstant);
	/** Captures further apart than a frame can run: a state anywhere between the two is placed at its own instant. */
	double BeforeInstant = 0.0;
	const double MaxGap = (bCaptureInstantKnown && Before != nullptr && FrameInstant(Before->Frame, BeforeInstant)) ? FMath::Max(MaxGapSteps, CaptureInstant - BeforeInstant) : MaxGapSteps;

	/** Snapshotted in rewind order, parents before children: a source callout can edit the registry. */
	RewindScratch = GetOrderedSources();
	for (const FOrderedSource& Entry : RewindScratch)
	{
		UObject* Object = Entry.Object.Get();
		const FRegisteredSource* Reg = (Object != nullptr) ? Sources.Find(Entry.SourceId) : nullptr;
		if (Reg == nullptr || !Reg->bTracked || !Reg->Source.IsValid())
		{
			continue;
		}
		const FStateFrameEntry* Slot = SlotAtOrdinal(const_cast<FSourceRing&>(Reg->Ring), Ordinal, CaptureFrame);
		if (Slot == nullptr || (!IsLandedSlot(*Slot) && !IsOpaquePlacedAtInstant(*Reg->Source, *Slot)))
		{
			continue;
		}
		FCadenceLandedState Landed;
		Landed.Object = Object;
		Landed.CaptureFrame = CaptureFrame;
		const bool bStamped = LandedInstant(*Slot, CaptureFrame, Landed.Instant);
		/** A source the rewind found played back has its states played back at their captures until a handler of the resim writes it: from then on they are applied there. */
		Landed.bPlayedBack = Reg->bPlayedBackAtRewind;
		/** A state no clock places (it or the step's frames are unstamped), one past its capture or one further before it than a capture stands for (the stamps disagree) applies at the capture's own instant. */
		const bool bAtCaptureByThisStep = Landed.bPlayedBack || !bStamped || !bSpanKnown || (bCaptureInstantKnown && (Landed.Instant >= CaptureInstant || CaptureInstant - Landed.Instant > MaxGap));
		/** The first step of the resim that sees the state places it and the later steps of its capture keep that: their spans and gap limits differ, and a state each of them placed anew could be applied twice or by none. */
		ELandedPlacement* Placement = Landed.bPlayedBack ? nullptr : &LandedPlacements.FindOrAdd(TPair<int32, uint64>(Entry.SourceId, CaptureFrame), bAtCaptureByThisStep ? ELandedPlacement::AtCapture : ELandedPlacement::AtInstant);
		if (Placement != nullptr && *Placement == ELandedPlacement::Taken)
		{
			continue;
		}
		/** A state placed at its instant waits for its capture's end in a step that has no span. */
		const bool bAtCapture = (Placement != nullptr) ? (*Placement == ELandedPlacement::AtCapture || !bSpanKnown) : bAtCaptureByThisStep;
		if (bAtCapture && !bEndsCapturedSpan)
		{
			continue;
		}
		if (bAtCapture)
		{
			Landed.Instant = bSpanKnown ? EndInstant : Landed.Instant;
			Landed.Alpha = 1.0;
		}
		else
		{
			/** The step that ends the capture takes what no step before it took. */
			if (!bEndsCapturedSpan && ((Landed.Instant <= StartInstant && !bStartsCapturedSpan) || Landed.Instant > EndInstant))
			{
				continue;
			}
			Landed.Alpha = (EndInstant > StartInstant) ? FMath::Clamp((Landed.Instant - StartInstant) / (EndInstant - StartInstant), 0.0, 1.0) : 1.0;
		}
		/** An attached or invalid source is not the resim's to move, as the rewind leaves it where it is. */
		const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
		if (!Source->IsValid_GameThread() || Source->IsAttached_GameThread())
		{
			continue;
		}
		if (Placement != nullptr)
		{
			*Placement = ELandedPlacement::Taken;
		}
		OutStates.Add(MoveTemp(Landed));
	}
	OutStates.StableSort([](const FCadenceLandedState& A, const FCadenceLandedState& B) { return A.Alpha < B.Alpha; });
}

bool UCadenceStateCacheSubsystem::ApplyLandedState(const UObject* Object, uint64 CaptureFrame, uint64 LiveSlotFrame)
{
	check(IsInGameThread());
	const int32 SourceId = FindSourceIdForObject(Object);
	const FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
	const FStateFrameEntry* Slot = (Reg != nullptr) ? FindSlot(Reg->Ring, CaptureFrame) : nullptr;
	/** A source a part of the step attached since the states were gathered, or one still played back, is not the resim's to move. */
	if (Slot == nullptr || !Reg->Source.IsValid() || Reg->Source->IsAttached_GameThread() || !Reg->Source->HasPredictedWriteSince_GameThread(OldestRestorableFrameHeld())
		|| (!IsLandedSlot(*Slot) && !IsOpaquePlacedAtInstant(*Reg->Source, *Slot)))
	{
		return false;
	}
	/** Copied before the callouts: a restore can run gameplay that edits the registry and moves the slot. */
	const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
	const bool bSummary = IsLandedSlot(*Slot);
	const bool bOpaque = IsOpaquePlacedAtInstant(*Source, *Slot);
	FCadenceBodyState Summary = Slot->State.Summary;
	const TArray<uint8> Opaque = bOpaque ? Slot->State.Opaque : TArray<uint8>();
	/** The fields the server did not send stay as the resim has them at this instant: the slot holds the capture's prediction for them, a later value. */
	const ECadenceStateFields Carried = Slot->SummaryCarried;
	FCadenceBodyState Resimulated;
	if (bSummary && Carried != ECadenceStateFields::None && Source->ReadState_GameThread(Resimulated))
	{
		Summary.S = EnumHasAnyFlags(Carried, ECadenceStateFields::Scale) ? Summary.S : Resimulated.S;
		Summary.V = EnumHasAnyFlags(Carried, ECadenceStateFields::LinearVelocity) ? Summary.V : Resimulated.V;
		Summary.W = EnumHasAnyFlags(Carried, ECadenceStateFields::AngularVelocity) ? Summary.W : Resimulated.W;
	}
	if (bSummary)
	{
		/** The dependent of the landing capture first, as a rewind to it restores it: the state is relative to it. */
		RestoreDependentTransform(SourceId, CapturePoints.FindOrdinal(CaptureFrame), CaptureFrame, LiveSlotFrame);
	}
	/** A source that cannot take the summary takes nothing, as a rewind leaves it out. */
	if (bSummary && !Source->RestoreState_GameThread(Summary))
	{
		return false;
	}
	/** Opaque after the transform, as a rewind restores them. */
	if (bOpaque)
	{
		Source->LoadOpaqueState_GameThread(Opaque);
	}
	Source->OnRewound_GameThread();
	return true;
}

double UCadenceStateCacheSubsystem::LandedAlpha(const FStateFrameEntry& Slot, uint64 CaptureFrame, double StartInstant, double EndInstant, double MaxGapSteps) const
{
	double Instant = 0.0;
	if (EndInstant <= StartInstant || !LandedInstant(Slot, CaptureFrame, Instant) || Instant >= EndInstant || EndInstant - Instant > FMath::Max(MaxGapSteps, EndInstant - StartInstant))
	{
		return 1.0;
	}
	return FMath::Clamp((Instant - StartInstant) / (EndInstant - StartInstant), 0.0, 1.0);
}

bool UCadenceStateCacheSubsystem::ReadClientSummaryAtLandedInstant(const UObject* Object, uint64 BeforeFrame, uint64 CaptureFrame, double StartInstant, double EndInstant, double MaxGapSteps, FCadenceBodyState& OutClient) const
{
	check(IsInGameThread());
	const int64 Ordinal = CapturePoints.FindOrdinal(CaptureFrame);
	const int32 SourceId = FindSourceIdForObject(Object);
	const FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
	/** Neighbouring captures alone: with one between them the client's path is not the line from one to the other. */
	if (Reg == nullptr || Ordinal == INDEX_NONE || CapturePoints.FindOrdinal(BeforeFrame) != Ordinal - 1)
	{
		return false;
	}
	const FStateFrameEntry* Slot = SlotAtOrdinal(const_cast<FSourceRing&>(Reg->Ring), Ordinal, CaptureFrame);
	const FStateFrameEntry* Before = SlotAtOrdinal(const_cast<FSourceRing&>(Reg->Ring), Ordinal - 1, BeforeFrame);
	if (Slot == nullptr || Before == nullptr || !IsLandedSlot(*Slot) || !Slot->PredictedSummary.IsSet() || (IsLandedSlot(*Before) && !Before->PredictedSummary.IsSet()))
	{
		return false;
	}
	/** A state older than the frames the capture stands for has no place on the line between the two captures. */
	if (Slot->bSummaryBeforeSpan)
	{
		return false;
	}
	/** A capture a Fixed Tick resim went on from no longer holds where the client stood there: nothing to judge against. */
	if (Slot->bPredictedSummaryCorrected || (IsLandedSlot(*Before) && Before->bPredictedSummaryCorrected))
	{
		return false;
	}
	/** The two states lie on one line only in one space: the same dependent at both captures, or none at either. */
	const FDependentTransform* DependentBefore = FindDependentTransform(Reg->Ring, Ordinal - 1, BeforeFrame);
	const FDependentTransform* DependentAt = FindDependentTransform(Reg->Ring, Ordinal, CaptureFrame);
	const bool bNamedBefore = DependentBefore != nullptr && DependentBefore->bNamed;
	const bool bNamedAt = DependentAt != nullptr && DependentAt->bNamed;
	if (bNamedBefore != bNamedAt || (bNamedAt && (DependentBefore->Tag != DependentAt->Tag || DependentBefore->Object != DependentAt->Object)))
	{
		return false;
	}
	const FCadenceBodyState& BeforeSummary = IsLandedSlot(*Before) ? Before->PredictedSummary.GetValue() : Before->State.Summary;
	OutClient = InterpolateBodyState(BeforeSummary, Slot->PredictedSummary.GetValue(), LandedAlpha(*Slot, CaptureFrame, StartInstant, EndInstant, MaxGapSteps));
	return true;
}

TOptional<bool> UCadenceStateCacheSubsystem::CompareOpaqueAtLandedInstant(const UObject* Object, uint64 BeforeFrame, uint64 CaptureFrame, double StartInstant, double EndInstant, double MaxGapSteps, double FractionTolerance, FString* OutDifferences)
{
	check(IsInGameThread());
	const int64 Ordinal = CapturePoints.FindOrdinal(CaptureFrame);
	const int32 SourceId = FindSourceIdForObject(Object);
	const FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
	if (Reg == nullptr || !Reg->Source.IsValid() || Ordinal == INDEX_NONE || CapturePoints.FindOrdinal(BeforeFrame) != Ordinal - 1)
	{
		return TOptional<bool>();
	}
	const FStateFrameEntry* Slot = SlotAtOrdinal(const_cast<FSourceRing&>(Reg->Ring), Ordinal, CaptureFrame);
	const FStateFrameEntry* Before = SlotAtOrdinal(const_cast<FSourceRing&>(Reg->Ring), Ordinal - 1, BeforeFrame);
	if (Slot == nullptr || Before == nullptr || Slot->OpaqueProvenance != ECadenceProvenance::Payload || !Slot->PredictedOpaque.IsSet() || !Reg->Source->CanJudgeAlignedOpaqueState_GameThread()
		|| (IsLandedOpaque(*Before) && !Before->PredictedOpaque.IsSet()))
	{
		return TOptional<bool>();
	}
	/** A capture a Fixed Tick resim went on from no longer holds the client's vars there: nothing to judge against. */
	if (Slot->bPredictedOpaqueCorrected || (IsLandedOpaque(*Before) && Before->bPredictedOpaqueCorrected))
	{
		return TOptional<bool>();
	}
	/** Copied before the callouts: a source may edit the registry. */
	const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
	const TArray<uint8> Landed = Slot->State.Opaque;
	/** In a capture a coalesced step passed over, the client's vars at its instant are what the step blended there, where it did (cadence.Resim.Coalescing.InterpolatedOpaque 3), as for the aligned judge. */
	const bool bBlendAtCapture = GCadenceResimCoalescingInterpolatedOpaque == 3 && Slot->FoldedJudgeOpaque.IsSet();
	const bool bBlendBefore = GCadenceResimCoalescingInterpolatedOpaque == 3 && Before->OpaqueProvenance != ECadenceProvenance::TimeoutCorrected && Before->FoldedJudgeOpaque.IsSet();
	Counters.NumOpaqueJudgedAgainstBlend += (bBlendAtCapture || bBlendBefore) ? 1 : 0;
	const TArray<uint8> ClientAtCapture = bBlendAtCapture ? Slot->FoldedJudgeOpaque.GetValue() : Slot->PredictedOpaque.GetValue();
	const TArray<uint8> ClientBefore = bBlendBefore ? Before->FoldedJudgeOpaque.GetValue() : (IsLandedOpaque(*Before) ? Before->PredictedOpaque.GetValue() : Before->State.Opaque);
	const double Alpha = LandedAlpha(*Slot, CaptureFrame, StartInstant, EndInstant, MaxGapSteps);
	/** The server's previous landing for the object: what its state moved by per step since then is the scale a difference is judged against. */
	TArray<uint8> PreviousLanded;
	double StepsSincePreviousLanded = 1.0;
	for (int64 Earlier = Ordinal - 1; Earlier != INDEX_NONE && Earlier >= CapturePoints.Oldest(); --Earlier)
	{
		const UE::Cadence::FCadenceCaptureRing::FPoint* EarlierPoint = CapturePoints.PointAt(Earlier);
		const FStateFrameEntry* EarlierSlot = (EarlierPoint != nullptr) ? SlotAtOrdinal(const_cast<FSourceRing&>(Reg->Ring), Earlier, EarlierPoint->Frame) : nullptr;
		if (EarlierSlot != nullptr && EarlierSlot->OpaqueProvenance == ECadenceProvenance::Payload)
		{
			PreviousLanded = EarlierSlot->State.Opaque;
			StepsSincePreviousLanded = StepsBetweenLandings(Slot->AuthoritativeStamp, EarlierSlot->AuthoritativeStamp);
			break;
		}
	}
	/** What the handlers integrate lies between the two captures; a flag, count or reference stands as the later capture has it, as does the whole of a source that blends nothing. */
	TArray<uint8> ClientAtInstant;
	if (!Source->InterpolateOpaqueState_GameThread(ClientAtCapture, ClientBefore, ClientAtCapture, Alpha, ClientAtInstant))
	{
		ClientAtInstant = ClientAtCapture;
	}
	/** The client's state and the server's stand at one instant: nothing is integrated between them, so the tolerance is the server's own move alone. The slot keeps the landing's verdict, which the aligned judge reads. */
	return Source->JudgeAlignedOpaqueState_GameThread(ClientAtInstant, Landed, Landed, PreviousLanded, StepsSincePreviousLanded, FractionTolerance, OutDifferences);
}

TOptional<bool> UCadenceStateCacheSubsystem::CompareOpaqueAtServerInstant(const UObject* Object, uint64 CaptureFrame, double FractionTolerance, FString* OutDifferences)
{
	check(IsInGameThread());
	FRegisteredSource* Reg = FindSource(Object);
	const int64 Ordinal = CapturePoints.FindOrdinal(CaptureFrame);
	FStateFrameEntry* Slot = (Reg != nullptr) ? SlotAtOrdinal(Reg->Ring, Ordinal, CaptureFrame) : nullptr;
	if (Slot == nullptr || !IsLandedOpaque(*Slot) || !Reg->Source.IsValid())
	{
		return TOptional<bool>();
	}
	/** Copied before the callouts: a source may edit the registry. */
	const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
	const TArray<uint8> Landed = Slot->State.Opaque;
	TArray<uint8> Live;
	Source->SaveOpaqueState_GameThread(Live);
	bool bMatches = false;
	if (FractionTolerance > 0.0 && Source->CanJudgeAlignedOpaqueState_GameThread())
	{
		/** The server's previous landing for the object scales what a float may differ by; the live state and the landed one share the server's instant, so nothing was integrated between them. */
		TArray<uint8> PreviousLanded;
		double StepsSincePreviousLanded = 1.0;
		for (int64 Earlier = Ordinal - 1; Earlier != INDEX_NONE && Earlier >= CapturePoints.Oldest(); --Earlier)
		{
			const UE::Cadence::FCadenceCaptureRing::FPoint* EarlierPoint = CapturePoints.PointAt(Earlier);
			const FStateFrameEntry* EarlierSlot = (EarlierPoint != nullptr) ? SlotAtOrdinal(Reg->Ring, Earlier, EarlierPoint->Frame) : nullptr;
			if (EarlierSlot != nullptr && IsLandedOpaque(*EarlierSlot))
			{
				PreviousLanded = EarlierSlot->State.Opaque;
				StepsSincePreviousLanded = StepsBetweenLandings(Slot->AuthoritativeStamp, EarlierSlot->AuthoritativeStamp);
				break;
			}
		}
		bMatches = Source->JudgeAlignedOpaqueState_GameThread(Live, Landed, Landed, PreviousLanded, StepsSincePreviousLanded, FractionTolerance, OutDifferences);
	}
	else
	{
		bMatches = Source->OpaqueStatesMatch_GameThread(Live, Landed);
	}
	Reg = FindSource(Object);
	Slot = (Reg != nullptr) ? SlotAtOrdinal(Reg->Ring, Ordinal, CaptureFrame) : nullptr;
	if (Slot != nullptr)
	{
		Slot->bOpaqueMatched = bMatches;
	}
	return bMatches;
}

bool UCadenceStateCacheSubsystem::ReadCachedState(const UObject* Object, uint64 Frame, FCadenceBodyState& OutState) const
{
	check(IsInGameThread());
	const int32 SourceId = FindSourceIdForObject(Object);
	const FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
	const FStateFrameEntry* SlotPtr = Reg ? FindLandingSlot(Reg->Ring, Frame) : nullptr;
	if (SlotPtr == nullptr)
	{
		return false;
	}
	const FStateFrameEntry& Slot = *SlotPtr;
	OutState = Slot.State.Summary;
	return true;
}

void UCadenceStateCacheSubsystem::GetMemoryFootprint(UE::Cadence::FCadenceMemoryFootprint& OutFootprint) const
{
	uint64 SlotBytes = 0;
	uint64 OpaqueBytes = 0;
	uint64 NumSlots = 0;
	uint64 NumOpaque = 0;
	uint64 RegistryBytes = Sources.GetAllocatedSize() + ObjectToSourceId.GetAllocatedSize() + TrackedObjectsById.GetAllocatedSize()
		+ ProviderTrackedObjects.GetAllocatedSize() + PredictedWritesBeforeRegistration.GetAllocatedSize() + TrackingProviders.GetAllocatedSize();
	for (const TPair<int32, FRegisteredSource>& Pair : Sources)
	{
		const FRegisteredSource& Reg = Pair.Value;
		SlotBytes += Reg.Ring.Slots.GetAllocatedSize() + Reg.Ring.DependentTransforms.GetAllocatedSize();
		NumSlots += Reg.Ring.Slots.Num();
		for (const FStateFrameEntry& Slot : Reg.Ring.Slots)
		{
			const uint64 Bytes = Slot.State.Opaque.GetAllocatedSize() + (Slot.PredictedOpaque.IsSet() ? Slot.PredictedOpaque->GetAllocatedSize() : 0) + (Slot.FoldedJudgeOpaque.IsSet() ? Slot.FoldedJudgeOpaque->GetAllocatedSize() : 0);
			OpaqueBytes += Bytes;
			NumOpaque += (Bytes > 0) ? 1 : 0;
		}
		RegistryBytes += Reg.LastRealOpaque.GetAllocatedSize();
	}
	OutFootprint.Add(TEXT("StateCache.Slots"), SlotBytes, NumSlots);
	OutFootprint.Add(TEXT("StateCache.Opaque"), OpaqueBytes, NumOpaque);
	OutFootprint.Add(TEXT("StateCache.FrameMetas"), FrameMetas.GetAllocatedSize(), FrameMetas.Capacity());
	OutFootprint.Add(TEXT("StateCache.CapturePoints"), static_cast<uint64>(CapturePoints.Capacity()) * sizeof(UE::Cadence::FCadenceCaptureRing::FPoint), CapturePoints.Capacity());
	uint64 PendingBytes = PendingGTResims.GetAllocatedSize() + PendingRegistrations.GetAllocatedSize() + PendingUnregistrations.GetAllocatedSize() + AlignedOpaques.GetAllocatedSize();
	for (const FAlignedOpaque& Aligned : AlignedOpaques)
	{
		PendingBytes += Aligned.Opaque.IsSet() ? Aligned.Opaque->GetAllocatedSize() : 0;
	}
	OutFootprint.Add(TEXT("StateCache.Pending"), PendingBytes, PendingGTResims.Num());
	OutFootprint.Add(TEXT("StateCache.Registry"), RegistryBytes, Sources.Num());
}

bool UCadenceStateCacheSubsystem::ReadCurrentState(const UObject* Object, FCadenceBodyState& OutState) const
{
	check(IsInGameThread());
	const int32 SourceId = FindSourceIdForObject(Object);
	const FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
	if (Reg == nullptr || !Reg->Source.IsValid() || !Reg->Source->IsValid_GameThread())
	{
		return false;
	}
	return Reg->Source->ReadState_GameThread(OutState);
}

void UCadenceStateCacheSubsystem::RestorePredictedAtFrame(uint64 Frame, TConstArrayView<UObject*> Objects)
{
	check(IsInGameThread());
	/** The newest capture is the live slot: the head frame's end opened it before the replay was driven. */
	const uint64 LiveSlotFrame = CapturePoints.NewestFrame();
	const int64 Ordinal = CapturePoints.FindOrdinal(Frame);
	for (UObject* Object : Objects)
	{
		/** The dependent of that frame first, the present's at the live slot: the prediction is relative to it. */
		RestoreDependentTransform(FindSourceIdForObject(Object), Ordinal, Frame, LiveSlotFrame);
		/** Copied before the callouts: a restore can run gameplay that edits the registry. */
		const FRegisteredSource* Reg = FindSource(Object);
		const FStateFrameEntry* Slot = Reg ? FindLandingSlot(Reg->Ring, Frame) : nullptr;
		if (Slot == nullptr)
		{
			continue;
		}
		const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
		const FCadenceBodyState Summary = (Slot->SummaryProvenance != ECadenceProvenance::Predicted && Slot->PredictedSummary.IsSet())
			? Slot->PredictedSummary.GetValue() : Slot->State.Summary;
		/** A landed slot's opaque state goes back through the source: the server's bytes stand at the server's instant, so what the step integrates keeps the prediction and the rest re-syncs. */
		const bool bOpaqueLanded = Slot->OpaqueProvenance != ECadenceProvenance::Predicted && Slot->PredictedOpaque.IsSet();
		const TArray<uint8> Opaque = Slot->State.Opaque;
		const TArray<uint8> PredictedOpaque = bOpaqueLanded ? Slot->PredictedOpaque.GetValue() : TArray<uint8>();
		if (Source->RestoreState_GameThread(Summary))
		{
			if (bOpaqueLanded)
			{
				Source->LoadOpaqueStateAfterSkip_GameThread(PredictedOpaque, Opaque);
			}
			else
			{
				Source->LoadOpaqueState_GameThread(Opaque);
			}
			Source->OnRewound_GameThread();
		}
	}
}

bool UCadenceStateCacheSubsystem::RestoreForwardStateAtFrame(uint64 Frame)
{
	check(IsInGameThread());
	/** Snapshotted: a restore can run gameplay that edits the registry and so the order. */
	RewindScratch = GetOrderedSources();
	const int64 Ordinal = CapturePoints.FindOrdinal(Frame);
	const uint64 OldestRestorable = OldestRestorableFrameHeld();
	/** The newest capture is the live slot: the head frame's end opened it before the resim was driven. */
	const uint64 LiveSlotFrame = CapturePoints.NewestFrame();
	TArray<UObject*> Restored;
	bool bEveryRestoreTaken = true;
	for (const FOrderedSource& Entry : RewindScratch)
	{
		UObject* Object = Entry.Object.Get();
		FRegisteredSource* Reg = (Object != nullptr) ? Sources.Find(Entry.SourceId) : nullptr;
		if (Reg == nullptr || !Reg->bTracked || !Reg->Source.IsValid() || !Reg->Source->IsValid_GameThread())
		{
			continue;
		}
		const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
		/** An attached source's ring stopped being written and no rewind restores it. */
		if (Source->IsAttached_GameThread())
		{
			continue;
		}
		/** The dependent of that frame first, as the rewinds hand it back: the state is relative to it, and the resim left the one of its last step. */
		RestoreDependentTransform(Entry.SourceId, Ordinal, Frame, LiveSlotFrame);
		/** Found again: the callout can edit the registry. */
		Reg = Sources.Find(Entry.SourceId);
		const FStateFrameEntry* Slot = (Reg != nullptr) ? SlotAtOrdinal(Reg->Ring, Ordinal, Frame) : nullptr;
		if (Slot == nullptr)
		{
			/** Nothing to put it back on, a source detached or registered since the capture: it stands where the slice left it. */
			bEveryRestoreTaken = false;
			continue;
		}
		/** A source the resim plays back keeps what its capture holds, as RewindAllToFrame leaves it at the live slot; a predicted one goes back on its prediction where a server state landed. */
		const bool bPlayedBack = !Source->HasPredictedWriteSince_GameThread(OldestRestorable);
		const bool bSummaryLanded = !bPlayedBack && Slot->SummaryProvenance != ECadenceProvenance::Predicted && Slot->PredictedSummary.IsSet();
		const bool bOpaqueLanded = !bPlayedBack && Slot->OpaqueProvenance != ECadenceProvenance::Predicted && Slot->PredictedOpaque.IsSet();
		/** Copied before the callouts: a restore can run gameplay that edits the registry and moves the slot. */
		ScratchSummary = bSummaryLanded ? Slot->PredictedSummary.GetValue() : Slot->State.Summary;
		ScratchOpaque = bOpaqueLanded ? Slot->PredictedOpaque.GetValue() : Slot->State.Opaque;
		if (Source->RestoreState_GameThread(ScratchSummary))
		{
			Source->LoadOpaqueState_GameThread(ScratchOpaque);
			Source->OnRewound_GameThread();
			Restored.Add(Object);
		}
		else
		{
			bEveryRestoreTaken = false;
		}
	}
	/** Restores generate no overlaps: one refresh once every object stands on its head state again, as at the end of a resim. */
	RefreshOverlaps(Restored);
	return bEveryRestoreTaken;
}

void UCadenceStateCacheSubsystem::SaveLiveStatesOfSourcesNotIn(const TSet<const UObject*>& Objects, TArray<FCadenceLiveState>& OutStates) const
{
	check(IsInGameThread());
	/** Ids snapshotted and each source looked up again around its callouts: a source's code can edit the registry. */
	TArray<int32, TInlineAllocator<64>> SourceIds;
	TrackedObjectsById.GenerateKeyArray(SourceIds);
	TArray<UObject*, TInlineAllocator<16>> Others;
	for (const int32 SourceId : SourceIds)
	{
		const TWeakObjectPtr<UObject>* Tracked = TrackedObjectsById.Find(SourceId);
		UObject* Object = (Tracked != nullptr) ? Tracked->Get() : nullptr;
		const FRegisteredSource* Reg = (Object != nullptr && !Objects.Contains(Object)) ? Sources.Find(SourceId) : nullptr;
		if (Reg == nullptr || !Reg->bTracked || !Reg->Source.IsValid())
		{
			continue;
		}
		/** An attached source follows what it is attached to, and no rewind restores it. */
		const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
		if (Source->IsValid_GameThread() && !Source->IsAttached_GameThread())
		{
			Others.Add(Object);
		}
	}
	SaveLiveStates(Others, OutStates);
}

bool UCadenceStateCacheSubsystem::CanRestoreForwardStateAtFrame(uint64 Frame) const
{
	check(IsInGameThread());
	if (CapturePoints.FindOrdinal(Frame) == INDEX_NONE)
	{
		return false;
	}
	/** Ids snapshotted and each source looked up again after its callouts: a source's code can edit the registry. */
	TArray<int32, TInlineAllocator<64>> SourceIds;
	Sources.GenerateKeyArray(SourceIds);
	for (const int32 SourceId : SourceIds)
	{
		const FRegisteredSource* Reg = Sources.Find(SourceId);
		if (Reg == nullptr || !Reg->bTracked || !Reg->Source.IsValid())
		{
			continue;
		}
		/** The sources RestoreForwardStateAtFrame leaves alone need no slot. */
		const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
		if (!Source->IsValid_GameThread() || Source->IsAttached_GameThread())
		{
			continue;
		}
		Reg = Sources.Find(SourceId);
		if (Reg != nullptr && FindSlot(Reg->Ring, Frame) == nullptr)
		{
			return false;
		}
	}
	return true;
}

bool UCadenceStateCacheSubsystem::ReadOpaqueState(const UObject* Object, uint64 LocalFrame, TArray<uint8>& OutBytes) const
{
	check(IsInGameThread());

	const FRegisteredSource* Reg = Sources.Find(FindSourceIdForObject(Object));
	/** A capture a coalesced resim stepped over holds the forward pass's bytes: the recomputed capture before it is the prediction to merge with. */
	uint64 ReadFrame = LocalFrame;
	const int64 Ordinal = CapturePoints.FindLandingOrdinal(LocalFrame);
	if (Ordinal != INDEX_NONE && CapturePoints.IsStaleAt(Ordinal))
	{
		const int64 FreshOrdinal = FreshOrdinalAtOrBefore(Ordinal);
		ReadFrame = (FreshOrdinal != INDEX_NONE) ? CapturePoints.PointAt(FreshOrdinal)->Frame : LocalFrame;
	}
	const FCadenceSourceState* Entry = Reg ? ReadEntry(Reg->Ring, ReadFrame) : nullptr;
	if (Entry == nullptr)
	{
		return false;
	}
	OutBytes = Entry->Opaque;
	return true;
}

bool UCadenceStateCacheSubsystem::ReadRecordedOpaqueState(const UObject* Object, uint64 LocalFrame, TArray<uint8>& OutBytes) const
{
	check(IsInGameThread());

	const FRegisteredSource* Reg = Sources.Find(FindSourceIdForObject(Object));
	const FCadenceSourceState* Entry = Reg ? ReadEntry(Reg->Ring, LocalFrame) : nullptr;
	if (Entry == nullptr)
	{
		return false;
	}
	OutBytes = Entry->Opaque;
	return true;
}

bool UCadenceStateCacheSubsystem::ReadCapturedState(const UObject* Object, uint64 LocalFrame, FCadenceSourceState& OutState) const
{
	check(IsInGameThread());

	const FRegisteredSource* Reg = Sources.Find(FindSourceIdForObject(Object));
	const FCadenceSourceState* Entry = Reg ? ReadEntry(Reg->Ring, LocalFrame) : nullptr;
	if (Entry == nullptr)
	{
		return false;
	}
	OutState = *Entry;
	return true;
}

void UCadenceStateCacheSubsystem::ReviseCapturedStates(const UObject* Object, TFunctionRef<bool(uint64 Frame, FCadenceSourceState& State)> Revise)
{
	check(IsInGameThread());

	const int32 SourceId = FindSourceIdForObject(Object);
	if (!Sources.Contains(SourceId) || !CapturePoints.HasAny())
	{
		return;
	}

	/** Capture by capture from the newest, the slot looked up again after the callout, which can register or drop a source and move it. */
	for (int64 Ordinal = CapturePoints.Newest(); Ordinal != INDEX_NONE && Ordinal >= CapturePoints.Oldest(); --Ordinal)
	{
		const uint64 Frame = CapturePoints.PointAt(Ordinal)->Frame;
		FSourceRing* Ring = FindRing(SourceId);
		FStateFrameEntry* Slot = Ring ? SlotAtOrdinal(*Ring, Ordinal, Frame) : nullptr;
		if (Slot == nullptr)
		{
			continue;
		}

		FCadenceSourceState Revised = Slot->State;
		const bool bContinue = Revise(Frame, Revised);

		Ring = FindRing(SourceId);
		Slot = Ring ? SlotAtOrdinal(*Ring, Ordinal, Frame) : nullptr;
		if (Slot == nullptr)
		{
			return;
		}
		if (Slot->SummaryProvenance == ECadenceProvenance::Predicted)
		{
			Slot->State.Summary = Revised.Summary;
		}
		if (Slot->OpaqueProvenance == ECadenceProvenance::Predicted)
		{
			Slot->State.Opaque = MoveTemp(Revised.Opaque);
			Slot->FoldedJudgeOpaque.Reset();
		}
		if (!bContinue)
		{
			return;
		}
	}
}

void UCadenceStateCacheSubsystem::BeginVisualCorrection()
{
	check(IsInGameThread());

	for (TPair<int32, FRegisteredSource>& Pair : Sources)
	{
		FRegisteredSource& Reg = Pair.Value;
		Reg.VisualBeforeCorrection.Reset();
		Reg.VisualSimBeforeCorrection.Reset();
		FTransform Simulated;
		const UObject* Followed = nullptr;
		if (GCadenceRenderSmoothingEnable == 0 || !Reg.Source.IsValid() || !Reg.Source->IsValid_GameThread() || !Reg.Source->GetVisualLocalTransform_GameThread(Simulated, Followed))
		{
			continue;
		}
		Reg.VisualFollowedBeforeCorrection = TObjectKey<const UObject>(Followed);

		/** What is on screen is the simulated pose plus the remainder of the previous correction. */
		FTransform Shown = Simulated;
		if (Reg.bVisualErrorActive)
		{
			Shown.SetLocation(Simulated.GetLocation() + Reg.VisualErrorTranslation * VisualErrorRemaining(Reg.VisualErrorAge, /*bAngular*/ false));
			Shown.SetRotation((FQuat::Slerp(FQuat::Identity, Reg.VisualErrorRotation, VisualErrorRemaining(Reg.VisualErrorAge, /*bAngular*/ true)) * Simulated.GetRotation()).GetNormalized());
			Shown.SetScale3D(Simulated.GetScale3D() + Reg.VisualErrorScale * VisualErrorRemaining(Reg.VisualErrorAge, /*bAngular*/ false));
		}
		Reg.VisualBeforeCorrection = Shown;
		Reg.VisualSimBeforeCorrection = Simulated;
	}
}

void UCadenceStateCacheSubsystem::EndVisualCorrection()
{
	check(IsInGameThread());

	const double MinErrorCm = GCadenceRenderSmoothingMinErrorCm;
	const double MinErrorDeg = GCadenceRenderSmoothingMinErrorDeg;
	const double MaxErrorCm = GCadenceRenderSmoothingMaxErrorCm;
	const double MinErrorScale = GCadenceRenderSmoothingMinErrorScale;
	const bool bLog = GCadenceDebugLogRenderSmoothing != 0;
	const bool bDraw = GCadenceRenderSmoothingDebugDraw != 0;
	const double FadeSeconds = 3.0 * FMath::Max(GCadenceRenderSmoothingHalfLife, GCadenceRenderSmoothingAngularHalfLife);

	for (TPair<int32, FRegisteredSource>& Pair : Sources)
	{
		FRegisteredSource& Reg = Pair.Value;
		if (!Reg.VisualBeforeCorrection.IsSet() || !Reg.VisualSimBeforeCorrection.IsSet())
		{
			Reg.VisualBeforeCorrection.Reset();
			Reg.VisualSimBeforeCorrection.Reset();
			continue;
		}
		const FTransform Shown = Reg.VisualBeforeCorrection.GetValue();
		const FTransform SimulatedBefore = Reg.VisualSimBeforeCorrection.GetValue();
		Reg.VisualBeforeCorrection.Reset();
		Reg.VisualSimBeforeCorrection.Reset();

		FTransform SimulatedNow;
		const UObject* Followed = nullptr;
		if (!Reg.Source.IsValid() || !Reg.Source->IsValid_GameThread() || !Reg.Source->GetVisualLocalTransform_GameThread(SimulatedNow, Followed))
		{
			continue;
		}

		/**
		 * A correction that changed what the source follows left the poses on either side of it in two spaces: there is no jump to measure.
		 * What was still fading was relative to what it followed before.
		 */
		if (Reg.VisualFollowedBeforeCorrection != TObjectKey<const UObject>(Followed))
		{
			if (Reg.bVisualErrorActive)
			{
				SetVisualErrorActive(Reg, false);
				Reg.Source->SetVisualOffset_GameThread(nullptr, nullptr, nullptr);
			}
			continue;
		}

		/** The jump is what the correction moved the simulation by; the offset to show is that jump plus whatever of the previous correction was still showing. */
		const FVector Jump = SimulatedBefore.GetLocation() - SimulatedNow.GetLocation();
		const double JumpCm = Jump.Size();
		const double JumpDeg = QuatAngleDegrees((SimulatedBefore.GetRotation() * SimulatedNow.GetRotation().Inverse()).GetNormalized());
		const FVector Translation = Shown.GetLocation() - SimulatedNow.GetLocation();
		const FQuat Rotation = (Shown.GetRotation() * SimulatedNow.GetRotation().Inverse()).GetNormalized();
		const double Distance = Translation.Size();
		const double AngleDeg = QuatAngleDegrees(Rotation);
		const double PriorCm = (Shown.GetLocation() - SimulatedBefore.GetLocation()).Size();
		const double JumpScale = (SimulatedBefore.GetScale3D() - SimulatedNow.GetScale3D()).GetAbsMax();
		const FVector Scale = Shown.GetScale3D() - SimulatedNow.GetScale3D();
		const double ScaleDistance = Scale.GetAbsMax();
#if ENABLE_DRAW_DEBUG
		/** The draws below are in the world, where the poses measured above are relative to what the source follows. */
		FTransform Now = SimulatedNow;
		if (bDraw)
		{
			Reg.Source->GetVisualTransform_GameThread(Now);
		}
#endif

		/** A bracket that moved nothing, such as a declined replay, keeps the fade it found rather than restarting it. */
		if (Reg.bVisualErrorActive && JumpCm < MinErrorCm && JumpDeg < MinErrorDeg && JumpScale <= MinErrorScale)
		{
			continue;
		}

		const bool bNegligible = Distance < MinErrorCm && AngleDeg < MinErrorDeg && ScaleDistance <= MinErrorScale;
		const bool bSnap = MaxErrorCm > 0.0 && Distance > MaxErrorCm;
		Counters.NumVisualSnaps += bSnap ? 1 : 0;
		if (bNegligible || bSnap)
		{
			if (Reg.bVisualErrorActive)
			{
				SetVisualErrorActive(Reg, false);
				Reg.Source->SetVisualOffset_GameThread(nullptr, nullptr, nullptr);
			}
			UE_CLOGF(bLog && bSnap, LogCadence, Log, "[%ls] RenderSmoothing '%ls': SNAP, a jump of %.1f cm %.1f deg (with %.1f cm still fading) exceeds MaxErrorCm %.0f",
				*GetNameSafe(GetWorld()), *Reg.Source->GetDebugName(), JumpCm, JumpDeg, PriorCm, MaxErrorCm);
#if ENABLE_DRAW_DEBUG
			if (bDraw && bSnap)
			{
				const FVector ZOffset(0.0, 0.0, GCadenceRenderSmoothingDebugDrawZOffset);
				DrawDebugBox(GetWorld(), ZOffset + Now.GetLocation(), FVector(4.0, 2.0, 2.0), Now.GetRotation(), FColor::Red, false, GCadenceRenderSmoothingDebugDrawSeconds, 0, 0.5f);
			}
#endif
			continue;
		}

		Reg.VisualErrorTranslation = Translation;
		Reg.VisualErrorRotation = Rotation;
		Reg.VisualErrorScale = Scale;
		Reg.VisualErrorAge = 0.0;
		SetVisualErrorActive(Reg, true);
		Reg.Source->SetVisualOffset_GameThread(&Translation, &Rotation, &Scale);
		UE_CLOGF(bLog, LogCadence, Log, "[%ls] RenderSmoothing '%ls': correction jump %.1f cm %.1f deg scale %.3f, added to %.1f cm still fading, now showing an offset of %.1f cm %.1f deg scale %.3f that fades over %.2f s",
			*GetNameSafe(GetWorld()), *Reg.Source->GetDebugName(), JumpCm, JumpDeg, JumpScale, PriorCm, Distance, AngleDeg, ScaleDistance, FadeSeconds);

#if ENABLE_DRAW_DEBUG
		/** Red, as Chaos marks a resimulated state: the simulated pose the correction landed on, with an arrow to where the mesh is still shown, standing for the length of the fade. */
		if (bDraw)
		{
			const FVector ZOffset(0.0, 0.0, GCadenceRenderSmoothingDebugDrawZOffset);
			/**
			 * Where the source is still drawn, the offsets of what it follows included.
			 * One no provider draws follows nothing, and its offset is a world one.
			 */
			FTransform Drawn((Rotation * Now.GetRotation()).GetNormalized(), Now.GetLocation() + Translation);
			GetRenderTransform(TrackedObjectsById.FindRef(Pair.Key).Get(), Drawn);
			DrawDebugBox(GetWorld(), ZOffset + Now.GetLocation(), FVector(4.0, 2.0, 2.0), Now.GetRotation(), FColor::Red, false, GCadenceRenderSmoothingDebugDrawSeconds, 0, 0.5f);
			DrawDebugDirectionalArrow(GetWorld(), ZOffset + Now.GetLocation(), ZOffset + Drawn.GetLocation(), 1.0f, FColor::Red, false, GCadenceRenderSmoothingDebugDrawSeconds, 0, 0.5f);
		}
#endif
	}
}

void UCadenceStateCacheSubsystem::DecayVisualOffsets(float DeltaSeconds)
{
	check(IsInGameThread());

	const bool bEnabled = GCadenceRenderSmoothingEnable != 0;
	const double MinErrorCm = GCadenceRenderSmoothingMinErrorCm;
	const double MinErrorDeg = GCadenceRenderSmoothingMinErrorDeg;
	const double MinErrorScale = GCadenceRenderSmoothingMinErrorScale;
	const bool bLogEveryFrame = GCadenceDebugLogRenderSmoothing >= 2;
	const bool bDraw = GCadenceRenderSmoothingDebugDraw != 0;
	if (NumVisualOffsetsActive <= 0)
	{
		return;
	}

	for (TPair<int32, FRegisteredSource>& Pair : Sources)
	{
		FRegisteredSource& Reg = Pair.Value;
		if (!Reg.bVisualErrorActive)
		{
			continue;
		}
		const bool bSourceValid = Reg.Source.IsValid() && Reg.Source->IsValid_GameThread();

		Reg.VisualErrorAge += FMath::Max(DeltaSeconds, 0.f);
		const double Remaining = VisualErrorRemaining(Reg.VisualErrorAge, /*bAngular*/ false);
		const double RemainingAngular = VisualErrorRemaining(Reg.VisualErrorAge, /*bAngular*/ true);
		const FVector Translation = Reg.VisualErrorTranslation * Remaining;
		const FQuat Rotation = FQuat::Slerp(FQuat::Identity, Reg.VisualErrorRotation, RemainingAngular).GetNormalized();
		const FVector Scale = Reg.VisualErrorScale * Remaining;
		if (!bEnabled || !bSourceValid || (Remaining <= 0.0 && RemainingAngular <= 0.0) || (Translation.Size() < MinErrorCm && QuatAngleDegrees(Rotation) < MinErrorDeg && Scale.GetAbsMax() <= MinErrorScale))
		{
			SetVisualErrorActive(Reg, false);
			if (bSourceValid)
			{
				Reg.Source->SetVisualOffset_GameThread(nullptr, nullptr, nullptr);
			}
			UE_CLOGF(bLogEveryFrame && bSourceValid, LogCadence, Log, "[%ls] RenderSmoothing '%ls': faded out at age %.3f s", *GetNameSafe(GetWorld()), *Reg.Source->GetDebugName(), Reg.VisualErrorAge);
			continue;
		}
		Reg.Source->SetVisualOffset_GameThread(&Translation, &Rotation, &Scale);
		UE_CLOGF(bLogEveryFrame, LogCadence, Log, "[%ls] RenderSmoothing '%ls': age %.3f s remaining %.0f%% (angular %.0f%%) offset %.2f cm %.2f deg scale %.3f",
			*GetNameSafe(GetWorld()), *Reg.Source->GetDebugName(), Reg.VisualErrorAge, Remaining * 100.0, RemainingAngular * 100.0, Translation.Size(), QuatAngleDegrees(Rotation), Scale.GetAbsMax());

#if ENABLE_DRAW_DEBUG
		/** Yellow: the simulated pose. Green: the rendered pose. Blue arrow: the offset between them. The colours of p.RenderInterp.DebugDraw for Chaos bodies. */
		FTransform Simulated;
		if (bDraw && Reg.Source->GetVisualTransform_GameThread(Simulated))
		{
			const FVector ZOffset(0.0, 0.0, GCadenceRenderSmoothingDebugDrawZOffset);
			/**
			 * Where the source is drawn, the offsets of what it follows included.
			 * One no provider draws follows nothing, and its offset is a world one.
			 */
			FTransform Rendered((Rotation * Simulated.GetRotation()).GetNormalized(), Simulated.GetLocation() + Translation);
			GetRenderTransform(TrackedObjectsById.FindRef(Pair.Key).Get(), Rendered);
			DrawDebugBox(GetWorld(), ZOffset + Simulated.GetLocation(), FVector(2.0, 1.0, 1.0), Simulated.GetRotation(), FColor::Yellow, false, GCadenceRenderSmoothingDebugDrawSeconds, 0, 0.5f);
			DrawDebugBox(GetWorld(), ZOffset + Rendered.GetLocation(), FVector(2.0, 1.0, 1.0), Rendered.GetRotation(), FColor::Green, false, GCadenceRenderSmoothingDebugDrawSeconds, 0, 0.5f);
			DrawDebugDirectionalArrow(GetWorld(), ZOffset + Simulated.GetLocation(), ZOffset + Rendered.GetLocation(), 1.0f, FColor::Blue, false, GCadenceRenderSmoothingDebugDrawSeconds, 0, 0.5f);
		}
#endif
	}
}

bool UCadenceStateCacheSubsystem::GetVisualOffset(const UObject* Object, FVector& OutTranslation, FQuat& OutRotation, FVector& OutScale) const
{
	check(IsInGameThread());

	const int32 SourceId = (NumVisualOffsetsActive > 0) ? FindSourceIdForObject(Object) : INDEX_NONE;
	const FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
	if (Reg == nullptr || !Reg->bVisualErrorActive)
	{
		return false;
	}
	OutTranslation = Reg->VisualErrorTranslation * VisualErrorRemaining(Reg->VisualErrorAge, /*bAngular*/ false);
	OutRotation = FQuat::Slerp(FQuat::Identity, Reg->VisualErrorRotation, VisualErrorRemaining(Reg->VisualErrorAge, /*bAngular*/ true)).GetNormalized();
	OutScale = Reg->VisualErrorScale * VisualErrorRemaining(Reg->VisualErrorAge, /*bAngular*/ false);
	return true;
}

bool UCadenceStateCacheSubsystem::GetRenderTransform(const UObject* Object, FTransform& OutWorld) const
{
	check(IsInGameThread());

	/** Whatever draws asks on every frame it does, and most frames nothing fades. */
	if (NumVisualOffsetsActive <= 0 || Object == nullptr)
	{
		return false;
	}
	for (const ICadenceTrackingProvider* Provider : TrackingProviders)
	{
		if (Provider->GetRenderTransform_GameThread(*Object, OutWorld))
		{
			return true;
		}
	}
	return false;
}

void UCadenceStateCacheSubsystem::NoteResimFromLandedSlots(uint64 Frame, TConstArrayView<UObject*> Objects)
{
	check(IsInGameThread());
	const int64 Ordinal = CapturePoints.FindOrdinal(Frame);
	for (const UObject* Object : Objects)
	{
		FRegisteredSource* Reg = FindSource(Object);
		if (FStateFrameEntry* Slot = (Reg != nullptr) ? SlotAtOrdinal(Reg->Ring, Ordinal, Frame) : nullptr)
		{
			Slot->bPredictedSummaryCorrected |= Slot->SummaryProvenance != ECadenceProvenance::Predicted;
			Slot->bPredictedOpaqueCorrected |= Slot->OpaqueProvenance != ECadenceProvenance::Predicted;
		}
	}
}

void UCadenceStateCacheSubsystem::RecaptureFrame(uint64 Frame, const TArray<UObject*>& Objects, uint64 LiveSlotFrame, ECadenceCaptureView View)
{
	LLM_SCOPE_BYTAG(Cadence_StateCache);
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope RecaptureScope(PerfCounters, UE::Cadence::EPerfPhase::Recapture);

	/** The forward pass alone opens captures: a replayed frame between two of them has nothing to recapture into. */
	const int64 Ordinal = CapturePoints.FindOrdinal(Frame);
	if (Ordinal == INDEX_NONE)
	{
		return;
	}
	/** The sources whose slot here the pass below settles: written from the resim's state, kept as the server's, or played back. */
	TSet<int32, DefaultKeyFuncs<int32>, TInlineSetAllocator<64>> SettledSources;
	const uint64 OldestRestorable = OldestRestorableFrameHeld();

	/** Driven by caller's replay set (rewind-restored objects), not every tracked source. */
	for (UObject* Object : Objects)
	{
		const int32 SourceId = FindSourceIdForObject(Object);
		FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
		if (Reg == nullptr || !Reg->bTracked || !Reg->Source.IsValid() || !Reg->Source->IsValid_GameThread())
		{
			continue;
		}

		/** The dependent of the frame's own capture before its state is restored or read, the present's at the live slot. */
		RestoreDependentTransform(SourceId, Ordinal, Frame, LiveSlotFrame);
		/** Looked up again: the callout may have edited the registry. */
		Reg = Sources.Find(SourceId);
		if (Reg == nullptr || !Reg->Source.IsValid())
		{
			continue;
		}

		/** Held by value and the slot re-found after each callout: the source's code can edit the registry. */
		const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
		FStateFrameEntry* Slot = SlotAtOrdinal(Reg->Ring, Ordinal, Frame);

		/**
		 * A source nothing in the replay writes, server driven or driven by local code outside the replay:
		 * play its landed history back and keep the ring as it is.
		 * The replay visits frames in order, so the latest landed frame it passed stands until a later one lands.
		 */
		if (!Source->HasPredictedWriteSince_GameThread(OldestRestorable))
		{
			/** The live slot is the stock path's: a played-back source keeps what the head frame left on it. */
			const FStateFrameEntry* Landed = (Frame == LiveSlotFrame || (Slot != nullptr && IsLandedSlot(*Slot))) ? Slot
				: ((Reg->PlaybackLandedFrame != TNumericLimits<uint64>::Max()) ? FindSlot(Reg->Ring, Reg->PlaybackLandedFrame) : nullptr);
			if (Landed != nullptr && IsLandedSlot(*Landed))
			{
				Reg->PlaybackLandedFrame = Landed->Frame;
			}
			else
			{
				Landed = Slot;
			}
			if (Landed == nullptr)
			{
				continue;
			}
			ScratchSummary = Landed->State.Summary;
			ScratchOpaque = Landed->State.Opaque;
			Source->LoadOpaqueState_GameThread(ScratchOpaque);
			if (Source->RestoreState_GameThread(ScratchSummary))
			{
				Source->OnRewound_GameThread();
				SettledSources.Add(SourceId);
			}
			continue;
		}

		if (View == ECadenceCaptureView::ClientAtCapture && Slot != nullptr && (IsLandedSlot(*Slot) || IsOpaquePlacedAtInstant(*Source, *Slot)))
		{
			/** The resim applied the received state at the server's instant: what it left is the client's own state here, kept beside the server's; a channel that stands at the capture's instant (a timeout correction, the flags and counts of a source with nothing an instant places) goes back onto the object. */
			const bool bSummaryLanded = IsLandedSlot(*Slot);
			const bool bOpaqueLanded = IsOpaquePlacedAtInstant(*Source, *Slot);
			const bool bSummaryStands = Slot->SummaryProvenance == ECadenceProvenance::TimeoutCorrected;
			const bool bOpaqueStands = Slot->OpaqueProvenance != ECadenceProvenance::Predicted && !bOpaqueLanded;
			const FCadenceBodyState StandingSummary = Slot->State.Summary;
			const TArray<uint8> StandingOpaque = bOpaqueStands ? Slot->State.Opaque : TArray<uint8>();
			ScratchSummary = FCadenceBodyState();
			const bool bReadSummary = Source->ReadState_GameThread(ScratchSummary);
			ScratchOpaque.Reset();
			Source->SaveOpaqueState_GameThread(ScratchOpaque);
			FRegisteredSource* Current = Sources.Find(SourceId);
			if (FStateFrameEntry* CurrentSlot = (Current != nullptr) ? SlotAtOrdinal(Current->Ring, Ordinal, Frame) : nullptr)
			{
				if (bReadSummary && bSummaryLanded)
				{
					CurrentSlot->PredictedSummary = ScratchSummary;
					CurrentSlot->bPredictedSummaryCorrected = false;
				}
				else if (bReadSummary && !bSummaryStands)
				{
					CurrentSlot->State.Summary = ScratchSummary;
				}
				if (bOpaqueLanded)
				{
					CurrentSlot->PredictedOpaque = ScratchOpaque;
					CurrentSlot->bPredictedOpaqueCorrected = false;
				}
				else if (!bOpaqueStands)
				{
					CurrentSlot->State.Opaque = ScratchOpaque;
				}
				/** What a coalesced step once blended for this capture is older than the prediction just written. */
				if (bOpaqueLanded || !bOpaqueStands)
				{
					CurrentSlot->FoldedJudgeOpaque.Reset();
				}
			}
			if (bOpaqueStands)
			{
				Source->LoadOpaqueState_GameThread(StandingOpaque);
			}
			const bool bRestoredStanding = bSummaryStands && Source->RestoreState_GameThread(StandingSummary);
			if (bOpaqueStands || bRestoredStanding)
			{
				Source->OnRewound_GameThread();
			}
			if (bReadSummary)
			{
				SettledSources.Add(SourceId);
			}
			continue;
		}

		if (Slot != nullptr && Slot->OpaqueProvenance != ECadenceProvenance::Predicted)
		{
			/** The server's opaque state replaces what the replay derived, so later frames continue from it. A summary the server did not correct is the replay's. */
			const bool bSummaryAuthoritative = Slot->SummaryProvenance != ECadenceProvenance::Predicted;
			const FCadenceBodyState AuthoritativeSummary = Slot->State.Summary;
			ScratchOpaque = Slot->State.Opaque;
			FCadenceBodyState ResimulatedSummary;
			const bool bReadResimulatedSummary = !bSummaryAuthoritative && Source->ReadState_GameThread(ResimulatedSummary);
			if (FRegisteredSource* Current = Sources.Find(SourceId))
			{
				if (FStateFrameEntry* CurrentSlot = SlotAtOrdinal(Current->Ring, Ordinal, Frame); CurrentSlot != nullptr && bReadResimulatedSummary)
				{
					CurrentSlot->State.Summary = ResimulatedSummary;
				}
				/** The object goes on from the server's state here, so the prediction kept at the landing is no longer the client's own state at this capture. */
				if (FStateFrameEntry* CorrectedSlot = SlotAtOrdinal(Current->Ring, Ordinal, Frame))
				{
					CorrectedSlot->bPredictedOpaqueCorrected = true;
					CorrectedSlot->bPredictedSummaryCorrected |= bSummaryAuthoritative;
				}
			}

			Source->LoadOpaqueState_GameThread(ScratchOpaque);
			const bool bRestoredSummary = bSummaryAuthoritative && Source->RestoreState_GameThread(AuthoritativeSummary);
			Source->OnRewound_GameThread();
			/** Settled only by a restore that took: a source that could not take the slot's state leaves the point stale, so a landing there rewinds from a fresh capture. */
			if (bRestoredSummary || bReadResimulatedSummary)
			{
				SettledSources.Add(SourceId);
			}
			continue;
		}

		if (Slot != nullptr && Slot->SummaryProvenance != ECadenceProvenance::Predicted)
		{
			/** The server's summary stays; the replay's own opaque state is kept, as a transform correction knows nothing of it. */
			const FCadenceBodyState Authoritative = Slot->State.Summary;
			ScratchOpaque.Reset();
			Source->SaveOpaqueState_GameThread(ScratchOpaque);
			if (FRegisteredSource* Current = Sources.Find(SourceId))
			{
				if (FStateFrameEntry* CurrentSlot = SlotAtOrdinal(Current->Ring, Ordinal, Frame))
				{
					CurrentSlot->State.Opaque = ScratchOpaque;
					CurrentSlot->FoldedJudgeOpaque.Reset();
					CurrentSlot->bPredictedSummaryCorrected = true;
				}
			}

			if (Source->RestoreState_GameThread(Authoritative))
			{
				Source->OnRewound_GameThread();
				SettledSources.Add(SourceId);
			}
			continue;
		}

		/** Full state (opaque blob): deeper resim must rewind internal state, not original forward-pass state. */
		ScratchSummary = FCadenceBodyState();
		if (Source->ReadState_GameThread(ScratchSummary))
		{
			ScratchOpaque.Reset();
			Source->SaveOpaqueState_GameThread(ScratchOpaque);
			if (FRegisteredSource* Current = Sources.Find(SourceId))
			{
				WriteSlotAtOrdinal(Current->Ring, Ordinal, Frame, ScratchSummary, ScratchOpaque);
				SettledSources.Add(SourceId);
			}
		}
	}

	/** Fresh again only when every tracked source with a slot here was settled: a source the resim set left out, or whose state could not be read, leaves the point stale, so a landing there still rewinds from a fresh capture rather than trusting what no resim recomputed. */
	bool bAllSettled = true;
	for (TPair<int32, FRegisteredSource>& Pair : Sources)
	{
		if (Pair.Value.bTracked && SlotAtOrdinal(Pair.Value.Ring, Ordinal, Frame) != nullptr && !SettledSources.Contains(Pair.Key))
		{
			bAllSettled = false;
			break;
		}
	}
	if (bAllSettled)
	{
		CapturePoints.MarkStaleAt(Ordinal, false);
	}
}

void UCadenceStateCacheSubsystem::RefreshOverlaps(TConstArrayView<UObject*> Objects)
{
	check(IsInGameThread());

	for (const UObject* Object : Objects)
	{
		if (const FRegisteredSource* Reg = FindSource(Object))
		{
			const TSharedPtr<ICadenceStateSource> Source = Reg->Source;
			Source->RefreshOverlaps_GameThread();
		}
	}
}

void UCadenceStateCacheSubsystem::GetDrivingPlayers(TConstArrayView<UObject*> Objects, TArray<const APlayerState*>& OutPlayers) const
{
	OutPlayers.Reset();
	for (const UObject* Object : Objects)
	{
		const int32 SourceId = FindSourceIdForObject(Object);
		const FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
		if (Reg != nullptr && Reg->Source.IsValid())
		{
			Reg->Source->GetDrivingPlayers_GameThread(OutPlayers);
		}
	}
}

void UCadenceStateCacheSubsystem::GetPhysicsBodies(TConstArrayView<UObject*> Objects, TArray<FBodyInstance*>& OutBodies) const
{
	OutBodies.Reset();
	TArray<FBodyInstance*> SourceBodies;
	TSet<FBodyInstance*, DefaultKeyFuncs<FBodyInstance*>, TInlineSetAllocator<64>> Seen;
	for (const UObject* Object : Objects)
	{
		const int32 SourceId = FindSourceIdForObject(Object);
		const FRegisteredSource* Reg = (SourceId != INDEX_NONE) ? Sources.Find(SourceId) : nullptr;
		if (Reg == nullptr || !Reg->bTracked || !Reg->Source.IsValid() || !Reg->Source->IsValid_GameThread())
		{
			continue;
		}

		SourceBodies.Reset();
		Reg->Source->GetPhysicsBodies_GameThread(SourceBodies);
		for (FBodyInstance* Body : SourceBodies)
		{
			bool bAlreadySeen = false;
			if (Body != nullptr)
			{
				Seen.Add(Body, &bAlreadySeen);
			}
			if (Body != nullptr && !bAlreadySeen)
			{
				OutBodies.Add(Body);
			}
		}
	}
}

int32 UCadenceStateCacheSubsystem::PushPhysicsBodies(TConstArrayView<UObject*> Objects)
{
	check(IsInGameThread());

	int32 NumPushed = 0;
	for (const UObject* Object : Objects)
	{
		if (FRegisteredSource* Reg = FindSource(Object))
		{
			const int32 Pushed = Reg->Source->PushPhysicsBodies_GameThread();
			NumPushed += Pushed;
		}
	}
	return NumPushed;
}

int32 UCadenceStateCacheSubsystem::QueueResimForDriver(const APlayerState* Driver, uint64 LocalFrame)
{
	check(IsInGameThread());

	int32 NumQueued = 0;
	if (Driver == nullptr)
	{
		return NumQueued;
	}

	/** The capture at or before the input's frame: the replay from it re-runs that frame with the real input, so a frame between two captures replays from the one before. */
	int64 Ordinal = CapturePoints.FindOrdinalAtOrBefore(LocalFrame);
	if (Ordinal == INDEX_NONE)
	{
		return NumQueued;
	}
	/** A capture a coalesced resim stepped over holds the forward pass's prediction: the resim starts from the recomputed one before it, and the input waits for the next state when none is held. */
	Ordinal = FreshOrdinalAtOrBefore(Ordinal);
	if (Ordinal == INDEX_NONE)
	{
		++Counters.NumRewindsSkippedStaleHistory;
		return NumQueued;
	}
	const uint64 CaptureFrame = CapturePoints.PointAt(Ordinal)->Frame;

	TArray<const APlayerState*> Drivers;
	for (const TPair<int32, TWeakObjectPtr<UObject>>& Pair : TrackedObjectsById)
	{
		UObject* Object = Pair.Value.Get();
		const FRegisteredSource* Reg = Sources.Find(Pair.Key);
		if (Object == nullptr || Reg == nullptr || !Reg->Source.IsValid() || !Reg->Source->IsValid_GameThread() || Reg->Source->IsAttached_GameThread())
		{
			continue;
		}
		Drivers.Reset();
		Reg->Source->GetDrivingPlayers_GameThread(Drivers);
		if (!Drivers.Contains(Driver))
		{
			continue;
		}

		/** The rewind reads whatever the slot holds, and only the input the prediction was built on was wrong. */
		if (FindSlot(Reg->Ring, CaptureFrame) != nullptr)
		{
			QueueGTResim(Object, CaptureFrame, /*bResimsInput*/ true);
			++NumQueued;
		}
	}
	/** The point a replay is queued from has to stay: a provisional newest capture would otherwise be written over by the next frame. */
	if (NumQueued > 0)
	{
		CapturePoints.CommitAt(Ordinal);
	}
	return NumQueued;
}
