// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Templates/UniquePtr.h"
#include "UObject/ObjectKey.h"
#include "UObject/ObjectPtr.h"
#include "UObject/WeakObjectPtr.h"
#include "Subsystems/WorldSubsystem.h"
#include "Cadence/CadenceHistoryBudget.h"
#include "Cadence/CadenceNetInput.h"
#include "Cadence/CadenceTickOffsetBuffer.h"
#include "CadenceInputActionInstance.h"
#include "CadenceInputReplicationComponent.h"
#include "CadencePerfCounters.h"
#include "InputAction.h"
#include "CadenceInputSubsystem.generated.h"

class ACadenceClientManager;
class UCadenceSubsystem;
class APlayerController;
class APlayerState;
class UInputAction;
class APawn;
class UEnhancedInputComponent;

namespace UE::Cadence
{

	/** Most entries one action window of an input batch may carry; the replication window is clamped to it. */
	inline constexpr int32 MaxInputEntriesPerRPC = 128;

	/** Most entries one input batch may carry across all its windows; the sender trims each window's oldest entries to fit, and the receiver rejects a larger batch. */
	inline constexpr int32 MaxInputEntriesPerBatch = 512;

	/** Ring depth per (source, action): must exceed largest reach-back (resim/rewind window, client->server tick offset, cadence.Input.Delay) plus margin; PUBLIC because bound-check must be derived not coincident (aliasing: stride exactly Capacity frames away lands same slot). */
	inline constexpr int32 InputRingCapacity = HistoryFrames;

	/** Exclusive bound on how far a received input stamp may lead or lag the server's current frame: half the capacity, so an accepted stale stamp and an accepted future stamp never share a slot. */
	inline constexpr int64 MaxInputFrameLead = InputRingCapacity / 2;

	/** Sub-step input: most parts one entry may carry (one per client frame in a step); the receiver rejects more. */
	inline constexpr int32 MaxSubStepPartsPerEntry = 16;

	/** Cap on distinct UInputActions per source: each allocates full ring, so untrusted client could allocate unbounded; S->C fan-out multiplies junk to every connection; well above any project's per-pawn action count. */
	inline constexpr int32 MaxInputActionsPerSource = 32;

	/** APlayerState::PlayerId is zero until AGameSession::RegisterPlayer assigns it (ids start at 256), so both 0 and INDEX_NONE mean "not assigned yet". */
	inline bool IsAssignedPlayerId(int32 PlayerId)
	{
		return PlayerId != INDEX_NONE && PlayerId != 0;
	}
}

/** How far a read may reach back when requested frame has no entry: chosen per consumer (frame meaning differs per case); getting it wrong stops input reaching sim proxies. */
enum class ECadenceInputExtrapolation : uint8
{
	/** Exact frame only: local player's ring captured every frame, so miss means frame really was idle. */
	None,

	/** Hold forward within cadence.Input.MaxHeldForwardFrames: valid only where frame and ring keys in same domain (today: server applying client input); ToRingFrame is identity on non-client world, so (requested - found) is staleness. */
	Bounded,

	/** Hold forward as long as ring holds any entry at or before requested frame; SIM-PROXY policy (remote ring keyed in SERVER domain, so the requested frame is one the server has not reached and (requested - found) is tick offset + fan-out latency, not staleness). */
	Unbounded,
};

/** Which machine-side pass an input sink is gathered for: the server applying a remote player, or an observer (sim-proxy forward or resim) applying another player. */
enum class ECadenceInputPass : uint8
{
	Server,
	Observer,
};

/** Which of the other players' input a call fires, against the local player's id, so every machine runs the players' handlers in one order: all of it; before the local player's input, every Enhanced Input sink and the listeners of the players with a lower id; after it, the listeners of the players with a higher id. */
enum class ECadenceRemoteInputOrder : uint8
{
	All,
	BeforeLocal,
	AfterLocal,
};

/** Every Enhanced Input component one player's ring is fired into on this machine. */
using FCadenceInputSinks = TArray<TWeakObjectPtr<UEnhancedInputComponent>, TInlineAllocator<4>>;

/** Variable frame: the physics-step instants one frame spans, [Start, End), as steps with their fraction in the server's frame domain. */
struct FCadenceStepSpan
{
	double Start = 0.0;
	double End = 0.0;
	/** Edges fire from here when it lies before Start: the instants between the last covered span, or the restored server state, and this frame's start; negative uses Start. A replay fires no edge from before the restored state's instant, whose state already carries it. */
	double EdgesFrom = -1.0;

	double EdgesStart() const
	{
		return (EdgesFrom >= 0.0 && EdgesFrom < Start) ? EdgesFrom : Start;
	}
};

/** How a resim re-fires one player's input. */
enum class ECadenceResimInput : uint8
{
	/** Local player whose pawn was rewound: recorder replay of records owned by the pawn, a rewound object, the controller or its PlayerState. */
	LocalFullRecord,

	/** Other local player: recorder replay of records owned by a rewound object, the controller or its PlayerState (covers pushed Verse receivers). */
	LocalControllerRecord,

	/** Remote player: ring re-fire into its input sinks, the pawn sink only when its pawn was rewound. */
	RemoteSinks,
};

/** One player a resim re-fires, resolved at head time; one entry per player keeps the re-fire disjoint. */
struct FCadenceResimPlayer
{
	TWeakObjectPtr<const APlayerState> Player;
	ECadenceResimInput Mode = ECadenceResimInput::LocalControllerRecord;

	/** The player's pawn when this resim restores it (rewound, or an untracked simulating pawn under a physics rewind); null keeps its bindings out of the re-fire. */
	TWeakObjectPtr<APawn> RewoundPawn;

	/** RemoteSinks: the sinks gathered when the resim chose this player, fired into on every resimulated frame; gathered again only if its pawn changed or a sink was lost or re-owned. */
	FCadenceInputSinks Sinks;
	/** RemoteSinks: each sink's owner when it was gathered; a sink another actor has taken since is not this player's any more. */
	TArray<TWeakObjectPtr<const AActor>, TInlineAllocator<4>> SinkOwners;
	bool bSinksGathered = false;
};

/** Reduced, GC-safe snapshot of action's PROCESSED result: value, trigger events, elapsed times gameplay reads; NO UObject refs (unlike FInputActionInstance, whose TObjectPtrs would not be GC-visited and could dangle across mapping-context swap when stored by value in non-UPROPERTY containers); replication unit. */
struct FCadenceInputEntry
{
	FInputActionValue Value;

	/** EVERY trigger event dispatched as bitmask, not single collapsed event (cannot represent same-frame tap; collapsed single event caused Started->Jump to fire nothing because no Triggered binding found); built by OR-ing recorder's delegates, no mapping from internal enum needed, IS the set of fired events, removes bug of no case for StartedTriggeredAndCompleted. */
	ETriggerEvent TriggerEventMask = ETriggerEvent::None;

	float ElapsedProcessedTime = 0.0f;
	float ElapsedTriggeredTime = 0.0f;

	/** Sub-step input only, else 0: for a level action, the fraction of the step where this entry's value took effect. */
	float SubStepFraction = 0.0f;

	/** Sub-step input only, else empty: for a cumulative action each frame's amount at its frame's fraction of the step, for a level each client frame that changed it. */
	struct FSubStepPart
	{
		float Fraction = 0.0f;
		FVector Value = FVector::ZeroVector;
		/** The trigger events of the client frame that made the part, None for a part that came over the wire: the wire carries the step's mask alone. */
		ETriggerEvent Events = ETriggerEvent::None;
		/** The elapsed times of that client frame, read only for a part with events: a later press in the step does not take a release's hold time. */
		float ElapsedProcessedTime = 0.0f;
		float ElapsedTriggeredTime = 0.0f;
	};
	TArray<FSubStepPart, TInlineAllocator<4>> SubStepParts;
};

/** Server: one trigger event of a remote player's input applied at ServerFrame, broadcast after the player's input components fired. */
DECLARE_MULTICAST_DELEGATE_FiveParams(FCadenceServerInputApplied, APlayerController& /*SourcePC*/, const UInputAction* /*Action*/, ETriggerEvent /*TriggerEvent*/, const FCadenceInputEntry& /*Entry*/, uint64 /*ServerFrame*/);

/** Client: one trigger event of another player's input fired at LocalFrame, forward (bResim false, recorded as the prediction) or in a resimulation, for a consumer that binds no Enhanced Input component. */
DECLARE_MULTICAST_DELEGATE_SixParams(FCadenceClientRemoteInputFired, const APlayerState& /*SourcePS*/, const UInputAction* /*Action*/, ETriggerEvent /*TriggerEvent*/, const FCadenceInputEntry& /*Entry*/, uint64 /*LocalFrame*/, bool /*bResim*/);

/** How Cadence raises one of a player's own inputs on the server (UCadenceInputSubsystem::GetOwnerInputRaiseInProgress). */
enum class ECadenceOwnerInputRaiseKind : uint8
{
	/** The input as the owner sent it, raised on its own: one stamped for a frame the server already ran. */
	Whole,
	/** One part of a sub-stepped input: the share of the step a client frame covered. */
	Part,
	/** A held level raised as its time-weighted mean over the server frame (cadence.VariableFrame.SubStepWeightLevels). */
	WeightedMean,
	/** The level the frame ended on, raised after the step. */
	FrameEndLevel,
};

/** Server: one of a player's own inputs Cadence is raising through the player's UCadenceInputReplicationComponent. */
struct FCadenceOwnerInputRaise
{
	/** The component whose raise is in progress. A raise another component reports meanwhile is not Cadence's. */
	const UCadenceInputReplicationComponent* Raiser = nullptr;

	/** Where in the physics step the raise takes effect, 0..1: the part's fraction, or the entry's ServerFrameFraction for a Whole raise. */
	float StepFraction = 0.0f;

	/** How the input is raised. */
	ECadenceOwnerInputRaiseKind Kind = ECadenceOwnerInputRaiseKind::Whole;

	/** The server frame the input is raised for: the step of the part, or the accepted input's frame for a Whole raise. INDEX_NONE when unknown. */
	int32 ServerFrame = INDEX_NONE;
};

/** Client: a resimulation resims FirstFrame..LastFrame for a local player without UCadencePlayerInput; a recorder outside Cadence re-fires what it captured for one frame, or resolves a coalesced group's frames once per action as the server resolves a frame over its span. */
DECLARE_MULTICAST_DELEGATE_FourParams(FCadenceResimLocalInput, const APlayerController& /*PC*/, uint64 /*FirstFrame*/, uint64 /*LastFrame*/, ECadenceResimInput /*Mode*/);

/** Server-authority input hook: may modify InOutEntry before it is stored, applied and echoed; return false to drop the entry. */
DECLARE_DELEGATE_RetVal_FourParams(bool, FCadenceValidateServerInput, int32 /*SourcePlayerId*/, const UInputAction* /*Action*/, uint64 /*ServerFrame*/, FCadenceInputEntry& /*InOutEntry*/);

/** Frame-domain mapping a frame driver binds when its model does not key frames by a constant tick offset: a local frame to the server frame its input is stamped with, and back; unbound or false falls back to the tick offset. */
DECLARE_DELEGATE_RetVal_TwoParams(bool, FCadenceMapLocalToServerFrame, uint64 /*LocalFrame*/, uint64& /*OutServerFrame*/);
DECLARE_DELEGATE_RetVal_TwoParams(bool, FCadenceMapServerToLocalFrame, uint64 /*ServerFrame*/, uint64& /*OutLocalFrame*/);

/** Sub-step input: the fraction of its physics step at which a local frame started; false when unknown. */
DECLARE_DELEGATE_RetVal_TwoParams(bool, FCadenceMapLocalFrameToStepFraction, uint64 /*LocalFrame*/, float& /*OutFraction*/);

/** CLIENT, a recorder outside Cadence: replace what the local player executed for Action near LocalFrame with what the server accepted, or cancel it when the server rejected it (bRejected); true when it changed something, with the frame it changed in OutPatchedFrame, so a resim re-raises it. */
DECLARE_DELEGATE_RetVal_SixParams(bool, FCadencePatchLocalVerseInput, const APlayerController& /*PC*/, uint64 /*LocalFrame*/, const UInputAction* /*Action*/, const FCadenceInputEntry& /*Accepted*/, bool /*bRejected*/, uint64& /*OutPatchedFrame*/);

/** A copy of one world's input diagnostic counters (cadence.Input.DumpState), counted since the last dump. */
struct FCadenceInputDiagnosticCounters
{
	int32 HeldForwardDropped = 0;
	int32 StarvedServerFrames = 0;
	int32 ReconcileOutOfWindow = 0;
	int32 PrunedSources = 0;
	FCadenceInputNetStats NetStats;
};

/** Enhanced Input apply context for one (PlayerId, pawn): system-owned UEnhancedInputComponent carrying REPLAYED Blueprint bindings (built via UInputDelegateBinding like PawnClientRestart); deliberately no player-input object (dispatch needs FInputActionInstance + bindings, not UPlayerInput); used server-side (remote client) and client-side (ROLE_SimulatedProxy). */
USTRUCT()
struct FCadenceApplyContext
{
	GENERATED_BODY()

	/** The input source: APlayerState::GetPlayerId (server-assigned, replicated, unique per connected player). */
	UPROPERTY(Transient)
	int32 SourcePlayerId = INDEX_NONE;

	/** The pawn these bindings were built for, the second half of the key. Weak on purpose - a possession change must not keep the old pawn alive. */
	UPROPERTY(Transient)
	TWeakObjectPtr<APawn> BoundPawn;

	UPROPERTY(Transient)
	TObjectPtr<UEnhancedInputComponent> InputComponent = nullptr;
};

/** Per-world frame-indexed Enhanced Input buffer and NETWORK half of Cadence input: per-source (PlayerId, not per-pawn) per-UInputAction ring of PROCESSED result keyed by Cadence frame; division of labour with CadenceInput plugin (records/replays locally); this owns everything crossing machine boundary (C->S send, S->C land+apply+fan-out); PlayerId (int32) not FUniqueNetIdRepl (server-assigned, replicated, no online subsystem, unique per PIE client); three feed directions (local capture, C->S ingest, S->C ingest); GC-safe entries safe across mapping-context swaps. */
UCLASS(MinimalAPI)
class UCadenceInputSubsystem : public UWorldSubsystem, public ICadenceInputScheduler
{
	GENERATED_BODY()

public:
	//~ Begin USubsystem / UWorldSubsystem interface
	CADENCE_API virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	CADENCE_API virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	CADENCE_API virtual void PostInitialize() override;
	CADENCE_API virtual void Deinitialize() override;
	//~ End interface

	//~ Begin ICadenceInputScheduler interface
	/** Client, while Cadence runs: stores another player's forwarded input in its ring at the input's server frame, for the sim-proxy apply to raise, and checks it against the forward pass's prediction for that frame. */
	CADENCE_API virtual bool ScheduleRemoteInput(const APlayerState& Source, const UInputAction& InputAction, const FVerseReplicatedInputEntry& Input) override;
	/** Client, while Cadence runs with sub-step input: where in its physics step the frame now taking input began. */
	CADENCE_API virtual bool GetLocalInputStepFraction(const UWorld& World, float& OutFraction) override;
	/** Server, variable frame with sub-step input: the owner's input joins its ring at its frame and fraction and is raised through Raiser at the frame's parts. */
	CADENCE_API virtual bool ScheduleOwnerInput(const APlayerState& Source, const UInputAction& InputAction, const FVerseReplicatedInputEntry& Input, UCadenceInputReplicationComponent& Raiser) override;
	/** Client: the server changed or rejected one of the local player's inputs another system raised; its record is patched through PatchLocalVerseInputHook and replayed from the frame patched. */
	CADENCE_API virtual void PatchOwnerInput(const APlayerState& Source, const UInputAction& InputAction, const FVerseReplicatedInputEntry& Input) override;
	//~ End ICadenceInputScheduler interface

	/** cadence.Input.ForwardOnAccept: whether the server forwards a Cadence-recorded entry to the other clients as it accepts it, fanning the applied input out to the owner alone. */
	static CADENCE_API bool ForwardsOnAccept();

	/**
	 * Server: the owner input this subsystem is raising through UCadenceInputReplicationComponent::RaiseScheduledInput, while that raise's
	 * listeners run (such as UVerseReplicatedInputDataComponent::OnServerInputRaised); null outside such a raise.
	 */
	const FCadenceOwnerInputRaise* GetOwnerInputRaiseInProgress() const
	{
		return OwnerInputRaiseInProgress.GetPtrOrNull();
	}

	static CADENCE_API void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

	/** LOCAL CAPTURE + C->S SEND for every locally controlled player: driven once per sub-tick AFTER World->Tick (load-bearing: recorder fills record from firing pass INSIDE tick); nothing in same frame needs ring (gameplay driven by real delegates, ring for later send/resim/echo); runs any world with local players, not only client (listen-server host needs input in ring for S->C fan-out); IDLE FRAMES WRITTEN TOO (gap means "keep last value" until MaxHeldForwardFrames, explicit idle entry makes release stop pawn). */
	CADENCE_API void CaptureAndSendLocalInput(uint64 CadenceFrame);

	/** cadence.Input.Enable: the main gate for capture, replication, apply and resim re-fire. */
	static CADENCE_API bool IsInputEnabled();

	/** Whether PS is a player whose input Cadence carries: registered (assigned PlayerId) and not an AI bot. */
	static CADENCE_API bool IsInputSourcePlayer(const APlayerState* PS);

	/** Whether Cadence sends this local player's input to the server, frame-stamped; a feature with its own input replication must not also send it while this holds. */
	CADENCE_API bool SendsInputFor(const APlayerController* PC) const;

	/** Store processed result at given sim frame, overwrite ring slot, advance newest-frame marker; GT only; called by capture, C->S ingest, S->C ingest; Frame in ring's OWN domain (local for local player, server for remote); use ToRingFrame to convert local frame, never pass raw local frame for remote source. */
	CADENCE_API void IngestEntry(int32 SourcePlayerId, uint64 Frame, const UInputAction* Action, const FCadenceInputEntry& Entry);

	/** SERVER: make an untrusted C->S entry safe to store: false (drop) on non-finite values or implausible elapsed times; otherwise forces the action asset's value type, clamps the value per type and masks unknown event bits. */
	static CADENCE_API bool SanitizeReceivedInput(const UInputAction& Action, FCadenceNetInputEntry& InOutEntry);

	/** Server: the bounds every client entry passes before it is stored, Cadence and Verse flow alike: finite, elapsed within cadence.Input.MaxElapsedSeconds, the asset's value type, each axis within cadence.Input.ActionMaxMagnitude for the action else the global bounds; false rejects the entry. */
	static CADENCE_API bool SanitizeClientInput(const UInputAction& Action, FVector& InOutValue, uint8& InOutTriggerEventMask, float& InOutElapsedProcessedTime, float& InOutElapsedTriggeredTime);

	/** A Boolean action's level: 0 not held, 0.5 held but off for Verse (which reads X > 0.5), 1 held and on; with cadence.Input.BooleanThreeLevels 0, any non-zero value is 1. */
	static CADENCE_API double GetBooleanLevel(const FVector& Value);

	/** SERVER: land a sanitised C->S entry at the server frame the client stamped; the validation hook runs first, and a stamp at or before the source's last applied frame is rejected (its unapplied edges are carried once to the next applied frame). */
	static CADENCE_API void IngestReplicatedServerInput(APlayerController* PC, const UObject* Action, uint64 ServerFrame, const FCadenceNetInputEntry& NetEntry);

	/** SERVER: a sanitised C->S entry stamped older than the input rings hold, as a client sends after a stall longer than the history: nothing is stored at its stamp, and its edges fire once with the next applied frame; false when cadence.Input.ApplyLateInput is off and the caller rejects it. */
	static CADENCE_API bool IngestOverAgeServerInput(APlayerController* PC, const UObject* Action, uint64 ServerFrame, const FCadenceNetInputEntry& NetEntry);

	/** SERVER: whether IngestOverAgeServerInput takes entries (cadence.Input.ApplyLateInput), for the receive bound to turn them away as before when it does not. */
	static CADENCE_API bool TakesOverAgeServerInput();

	/** cadence.Debug.LogInput: whether the capture and send on a client and the receive on the server are logged. */
	static bool LogsInput();

	/** CLIENT: land replicated S->C entry (the owner's applied echo or another player's applied input for sim-proxy); routes by SourcePlayerId; source identity as PlayerId not PlayerController (client has no remote PC for other players). */
	static CADENCE_API void IngestReplicatedClientInput(UWorld* World, int32 SourcePlayerId, const UObject* Action, uint64 ServerFrame, const FCadenceNetInputEntry& NetEntry);

	/** SERVER: once a C->S batch was read, forwards the actions it accepted new frames for to the other clients, as the owner stamped them and before this server applies them (cadence.Input.ForwardOnAccept). */
	static CADENCE_API void ForwardAcceptedInput(APlayerController* PC, int32 SourcePlayerId);

	/** CLIENT: the server has processed SourcePlayerId's input up to NewestProcessedServerFrame and accepted the owner's frames up to NewestAcceptedOwnerFrame (0 = none). */
	static CADENCE_API void IngestReplicatedInputHeartbeat(UWorld* World, int32 SourcePlayerId, uint64 NewestProcessedServerFrame, uint64 NewestAcceptedOwnerFrame = 0);

	/** Buffered result or nullptr if slot doesn't hold Frame (idle/not-yet-captured/evicted); frame-exact public read-API for proxy physics sim / Verse consumer; GT only; Frame in ring's own domain, pass ToRingFrame(SourcePlayerId, LocalFrame) not raw local frame. */
	CADENCE_API const FCadenceInputEntry* ReadEntry(int32 SourcePlayerId, uint64 Frame, const UInputAction* Action) const;

	/** NEWEST-landed result or nullptr; OutFrame receives returned entry's frame; GT only; NOT replay-safe: newest overall can be later than simulated frame, resim using it would consume future info, use ReadNewestEntryAtOrBefore for resim. */
	CADENCE_API const FCadenceInputEntry* ReadNewestEntry(int32 SourcePlayerId, const UInputAction* Action, uint64& OutFrame) const;

	/** Server: the least slack of the input that arrived from SourcePlayerId since the last call, in steps (0 = for the next frame applied, negative = for a frame already applied); false when none arrived. GT only. */
	CADENCE_API bool ConsumeServerInputSlack(int32 SourcePlayerId, int32& OutSlackSteps);

	/** Server: ServerFrame is the newest entry of Action's C->S window just ingested, the frame the client sent it from (FCadenceInputArrivalSlack::NoteWindowHead). GT only. */
	CADENCE_API void NoteServerInputWindowHead(int32 SourcePlayerId, const UInputAction* Action, uint64 ServerFrame);

	/** Newest result at frame <= Frame or nullptr; OutFrame receives entry's source frame (staleness = Frame - OutFrame); GT only; replay-safe (bound prevents consuming input server applied AFTER F). */
	CADENCE_API const FCadenceInputEntry* ReadNewestEntryAtOrBefore(int32 SourcePlayerId, uint64 Frame, const UInputAction* Action, uint64& OutFrame) const;

	/** Server-side apply: for each remote player, resolve what is applied at CadenceFrame once per action (exact entry, else held LEVEL, plus carried late edges), fire it into the player's input sinks, then fan the APPLIED record plus a per-source heartbeat out S->C (gated cadence.Input.ReplicateToSimProxies); authority only, GT only. */
	CADENCE_API void FireServerInputForFrame(uint64 CadenceFrame);

	/** Client-side proxy apply (S->C): fire every other player's replicated input into its input sinks; reads the exact entry if arrived else holds the newest LEVEL forward; without a span once per step (pre-physics), with one (variable frame) every frame: a level as its time-weighted mean over the span, edges at their instants; NM_Client only, GT only. */
	CADENCE_API void FireSimProxyInputForFrame(uint64 ClientFrame, const FCadenceStepSpan* Span = nullptr, ECadenceRemoteInputOrder Order = ECadenceRemoteInputOrder::All, int32 LocalPlayerId = INDEX_NONE);

	/** RESIM apply for one player per its Mode: local players replay the recorder (filtered, see ECadenceResimInput), remote players re-fire from the ring into their sinks with the forward policy, over the replayed frame's span when given; GT only. */
	CADENCE_API void FireResimInputForPlayer(const FCadenceResimPlayer& ResimPlayer, uint64 LocalFrame, TConstArrayView<UObject*> ResimObjects, const FCadenceStepSpan* Span = nullptr, ECadenceRemoteInputOrder Order = ECadenceRemoteInputOrder::All, int32 LocalPlayerId = INDEX_NONE);

	/** Every component PS's ring is fired into on this machine: the pawn apply context when bIncludePawn and the pawn is remote (server: not locally controlled; observer: ROLE_SimulatedProxy), server only the controller's off-stack components, then PS's input receivers. */
	CADENCE_API void GatherInputSinks(const APlayerState& PS, ECadenceInputPass Pass, bool bIncludePawn, FCadenceInputSinks& OutSinks);

	/** A player's INPUT RECEIVERS: Enhanced Input components PS owns that no input stack holds; every machine that does not process that player's input locally gets it fired into them from the ring, so an input-driven thing needs no pawn to be driven on the server and predicted on observers. */
	static CADENCE_API void GatherInputReceivers(const APlayerState* PS, FCadenceInputSinks& OutReceivers);

	/** Client-side S->C ingest; ServerFrame is the server frame the entry was applied at; local player's echo -> reconcile against the recorded prediction; other player's input lands in ring keyed by ServerFrame AS-IS, conversion deferred to read time (see ToRingFrame); GT only. */
	CADENCE_API void OnClientReceivedInput(int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action, const FCadenceInputEntry& Entry);

	/** Client-side heartbeat ingest: advance SourcePlayerId's newest processed server frame and newest accepted owner frame, which date how long a held level is known held; GT only. */
	CADENCE_API void OnClientReceivedHeartbeat(int32 SourcePlayerId, uint64 NewestProcessedServerFrame, uint64 NewestAcceptedOwnerFrame = 0);

	/** Project hook for server-side input authority, consulted by ValidateServerInput for every C->S entry before it is stored. */
	FCadenceValidateServerInput ValidateServerInputHook;

	/** Bound by the variable frame driver: its frames map to physics steps through each frame's recorded stamp. */
	FCadenceMapLocalToServerFrame MapLocalToServerFrameHook;
	FCadenceMapServerToLocalFrame MapServerToLocalFrameHook;

	/** Sub-step input: bound by the variable frame driver. */
	FCadenceMapLocalFrameToStepFraction MapLocalFrameToStepFractionHook;

	/** Server, sub-step input: fires the queued parts due before (EndStep, EndFraction), the frame's end, ahead of its tick. */
	CADENCE_API void FireDueSubStepInput(double FrameStartInstant, int64 EndStep, double EndFraction);

	/** Server, sub-step input: the frame end FireDueSubStepInput last drained to; false before the first frame. */
	bool GetSubStepDrainedInstant(int64& OutStep, double& OutFraction) const
	{
		OutStep = SubStepDrainedStep;
		OutFraction = SubStepDrainedFraction;
		return SubStepDrainedStep != INDEX_NONE;
	}

	/** Server, weighted levels: after the frame's step, the level each weighted action ended on reaches its sinks before any state is captured. */
	CADENCE_API void FireSubStepFrameEndLevels();

	/** For input consumers that bind no Enhanced Input component, such as Verse input on the server. */
	FCadenceServerInputApplied OnServerInputApplied;

	/** Server: how many per-player entries the input heartbeat has carried so far, each sent to every connection. */
	uint64 GetNumHeartbeatEntriesSent() const
	{
		return NumHeartbeatEntriesSent;
	}

	/** Whether PC's input is recorded by UCadencePlayerInput, Cadence's own recorder; without it a local player is replayed through OnResimLocalInput. */
	static CADENCE_API bool HasLocalRecorder(const APlayerController* PC);

	/** Whether Action's value is an amount per frame (cadence.Input.CumulativeActions), summed where a level is averaged. */
	static CADENCE_API bool IsCumulativeInputAction(const UInputAction* Action);

private:
	/** Client: another player's frame, as the ring takes it, brought a press, a release or a level change, so the local frame a resim fires it on is a step boundary for resims that re-fire the player; the forward pass hears most of them late (UCadenceStateCacheSubsystem::MarkInputEdgeFrame). */
	void NoteRemoteInputEdge(int32 SourcePlayerId, uint64 ServerFrame, const FCadenceInputEntry& Arrived, const FCadenceInputEntry* Previous);

public:

	/** CLIENT: another player's input fired on this observer, forward and in a resim, for a consumer that binds no Enhanced Input component, such as that player's Verse input. An observer consumer is level-driven or keeps its latch in state the rewind restores: a frame that integrates zero fires nothing, a replay fires no edge from before the restored server state's instant, and a late end edge fires from the next forward frame with a zero value and again at its own instant in a replay that rewinds past it. */
	FCadenceClientRemoteInputFired OnClientRemoteInputFired;

	/** CLIENT: a recorder outside Cadence for local players without UCadencePlayerInput; while bound, those players are replayed through it. */
	FCadenceResimLocalInput OnResimLocalInput;

	/** CLIENT: the same recorder's patch of a local player's record with the entry the server accepted instead; unbound, an owner patch for its actions is dropped. */
	FCadencePatchLocalVerseInput PatchLocalVerseInputHook;

	/** Log this world's diagnostic counters (cadence.Input.DumpState) and reset them. */
	CADENCE_API void DumpAndResetDiagnosticCounters();

	/** This world's diagnostic counters as they are now; unlike DumpAndResetDiagnosticCounters, neither logs nor resets them. */
	FCadenceInputDiagnosticCounters GetDiagnosticCounters() const
	{
		check(IsInGameThread());
		FCadenceInputDiagnosticCounters Counters;
		Counters.HeldForwardDropped = DiagHeldForwardDropped;
		Counters.StarvedServerFrames = DiagStarvedServerFrames;
		Counters.ReconcileOutOfWindow = DiagReconcileOutOfWindow;
		Counters.PrunedSources = DiagPrunedSources;
		Counters.NetStats = NetStats;
		return Counters;
	}

	/** SERVER: apply Action's input from remote players and ask clients to send it, for a consumer that binds no input component the server fires (OnServerInputApplied); actions bound on a player's input sinks are subscribed automatically. */
	CADENCE_API void AddServerInputSubscription(const UInputAction* Action, ETriggerEvent TriggerEventMask);

	/** Server: push the subscription set to every connection on the next applied frame, e.g. because a connection's manager just joined. */
	void MarkServerInputSubscriptionsDirty()
	{
		bServerInputSubscriptionsDirty = true;
	}

	/** Server: count one fanned-out batch, sent to one connection. */
	CADENCE_API void RecordFanOutSent(const FCadenceNetInputBatch& Batch);
	/** Adds the bytes the input rings and their side tables own, by structure. */
	CADENCE_API void GetMemoryFootprint(UE::Cadence::FCadenceMemoryFootprint& OutFootprint) const;
	/** How far a received input stamp may lead or lag the server's step, exclusive, from the history budget. */
	CADENCE_API int64 GetMaxInputFrameLead() const;

	/** Replication counters, reset by cadence.Input.DumpState. */
	FCadenceInputNetStats NetStats;

	/** Map LOCAL sim frame to ring key for SourcePlayerId (every ring read/write goes through this): LOCAL player ring keyed by LOCAL frame; REMOTE ring keyed by SERVER frame (immutable wire stamp, same on every machine); remote entries NOT converted at ingest (would bake the moving tick offset into a permanent key); RULE: never persist frame derived from tick offset. */
	CADENCE_API uint64 ToRingFrame(int32 SourcePlayerId, uint64 LocalFrame) const;

protected:
	/** Server-authority check for one received entry, run once at ingest so apply, fan-out and owner echo all see its result; may modify InOutEntry; false drops the entry; default runs ValidateServerInputHook, then cadence.Debug.ForceInputCorrection. */
	CADENCE_API virtual bool ValidateServerInput(int32 SourcePlayerId, const UInputAction* Action, uint64 Frame, FCadenceInputEntry& InOutEntry) const;

private:
	/** One ring slot: the sim frame it holds (Max = empty) plus the entry for that frame. */
	struct FFrameEntry
	{
		uint64 Frame = TNumericLimits<uint64>::Max();
		FCadenceInputEntry Entry;

		/** Server applied slots only: late edges already carried out of this frame, and the level events a late entry of it was taken with, so a re-sent late entry brings each once. */
		ETriggerEvent CarriedLateEdges = ETriggerEvent::None;

		/** Input slots: the local frame, in the ring's domain, when the frame's first entry arrived (Max = unknown). A held level's staleness counts from it when it is later than Frame. */
		uint64 ArrivedAt = TNumericLimits<uint64>::Max();
	};

	/** Per action: a ring indexed by (Frame % Slots.Num()); sized so a resim re-read never evicts a live frame. */
	struct FActionRing
	{
		TArray<FFrameEntry> Slots;

		/** What was applied at each frame: client, the forward sim-proxy apply's prediction (compared when the real entry lands); server, the authoritative applied input (the fan-out source). */
		TArray<FFrameEntry> AppliedSlots;

		/** Highest frame ever ingested into this ring (Max = none). */
		uint64 NewestFrame = TNumericLimits<uint64>::Max();

		/** Server: edges that arrived after their frame was applied, fired with the next applied frame. */
		ETriggerEvent PendingLateEdges = ETriggerEvent::None;

		/** Server: the owner's newest input for the action, arrived after its frame was applied; the next applied frame takes it as its entry. */
		TOptional<FCadenceInputEntry> LateOwnerInput;

		/** Server: a late entry that starts the action again after LateOwnerInput ended it, a press after its release or a second tap: it lands the applied frame after that one, so both fire. */
		TOptional<FCadenceInputEntry> LateOwnerInputAfter;

		/** Server: the last applied frame when LateOwnerInput was first kept; one not landed within the hold-forward bound of it is dropped as stale. */
		uint64 LateOwnerInputKeptAt = TNumericLimits<uint64>::Max();

		/** Server: the ring's newest entry is late input that was applied, not one that arrived in time: newer late entries are applied as well, or its level would be held over them. */
		bool bLateInputIsNewest = false;

		/** Server: the newest stamp an entry of the owner's arrived under, in time or late (Max = none), and the events that stamp has brought so far: a re-send of it older than the rings brings none of them again. */
		uint64 NewestOwnerStamp = TNumericLimits<uint64>::Max();
		ETriggerEvent NewestOwnerEvents = ETriggerEvent::None;

		/** Client: forwarded events that arrived after the forward pass ran their frame and that it did not predict: a level or start no resim replays, and any end edge. The next forward sim-proxy apply raises them once. */
		TOptional<FCadenceInputEntry> PendingLateInput;

		/** Client: the newest frame whose end edge the carry holds (Max = none); a start in a later frame supersedes the carried end. */
		uint64 PendingLateInputFrame = TNumericLimits<uint64>::Max();

		/** Client: the oldest and the newest frame whose input the carry holds, read only while PendingLateInput is set: a replay that fires those frames delivers what the carry holds. */
		uint64 CarriedFirstFrame = 0;
		uint64 CarriedLastFrame = 0;
		/** Client: the cumulative amount each carried client frame brought, by its instant in steps, read only while PendingLateInput is set: a replay takes out the amounts of the instants it fired and leaves the others. */
		TArray<TPair<double, FVector>, TInlineAllocator<4>> CarriedAmounts;
		void NoteCarriedFrame(uint64 Frame, bool bHadCarry, float StepFraction = 0.0f, const FVector& CumulativeAmount = FVector::ZeroVector)
		{
			CarriedFirstFrame = bHadCarry ? FMath::Min(CarriedFirstFrame, Frame) : Frame;
			CarriedLastFrame = bHadCarry ? FMath::Max(CarriedLastFrame, Frame) : Frame;
			if (!bHadCarry)
			{
				CarriedAmounts.Reset();
			}
			if (!CumulativeAmount.IsZero())
			{
				CarriedAmounts.Emplace(static_cast<double>(Frame) + static_cast<double>(StepFraction), CumulativeAmount);
			}
		}

		/** Client: the carry the forward pass fires in frame LateFiringFrame, read by the sink path and the listener path alike (Max = none). */
		TOptional<FCadenceInputEntry> LateFiring;
		uint64 LateFiringFrame = TNumericLimits<uint64>::Max();

		/** Client: the first frame that a resim queued since the last sim-proxy apply replays (Max = none). The replay raises forwarded input at or after it, so that input is not carried late. */
		uint64 ResimulatedFromFrame = TNumericLimits<uint64>::Max();
	};

	/** Per source: UInputAction -> its ring. */
	struct FSourceBuffer
	{
		TMap<TObjectKey<const UInputAction>, FActionRing> Actions;

		/** Server: the newest frame this source's input was applied at (Max = none); C->S stamps at or before it are late. */
		uint64 LastAppliedFrame = TNumericLimits<uint64>::Max();

		/** Server: one of the rings may hold late input to land (LateOwnerInput), so the applied frame only walks them when it has to. */
		bool bMayHoldLateOwnerInput = false;

		/** Server: the slack this source's C->S input arrives with against LastAppliedFrame: a stream per action's re-sent window, capped as the rings are (FindOrAddWindowArrivalSlack), and one for the events that arrive once. */
		TMap<TObjectKey<const UInputAction>, FCadenceInputArrivalSlack> WindowArrivalSlack;
		FCadenceInputArrivalSlack EventArrivalSlack;

		/** Whether the action cap refuses Action a ring: the source holds MaxInputActionsPerSource distinct actions and Action is not one of them. */
		bool IsRefusedByActionCap(const UInputAction* Action) const
		{
			return Actions.Num() >= UE::Cadence::MaxInputActionsPerSource && !Actions.Contains(Action);
		}

		/** Server: the slack stream of Action's window; null when it has none, or while the action cap refuses Action a ring: input the server drops is not sampled. */
		FCadenceInputArrivalSlack* FindWindowArrivalSlack(const UInputAction* Action)
		{
			return IsRefusedByActionCap(Action) ? nullptr : WindowArrivalSlack.Find(Action);
		}

		/** Server: as FindWindowArrivalSlack, with the stream added on first use; also null once the source holds MaxInputActionsPerSource streams, so an untrusted sender cannot grow one per action it can name. */
		FCadenceInputArrivalSlack* FindOrAddWindowArrivalSlack(const UInputAction* Action);

		/** Server, forward on accept: the actions a frame was accepted for since the last forward to the other clients. */
		TSet<TObjectKey<const UInputAction>> PendingAcceptForwards;

		/** Server, forward on accept: per action the newest frame forwarded (Max = none). */
		TMap<TObjectKey<const UInputAction>, uint64> AcceptForwardedThrough;

		/** Server, forward on accept: the server frame through which the newest windows are re-sent after a send, so a lost forward of a stream's last frames heals as the owner's own re-sends do. */
		uint64 AcceptForwardRepeatUntil = TNumericLimits<uint64>::Max();

		/** Client, remote sources: the server's newest processed frame for this source (Max = unknown); server-frame domain, as the ring. */
		uint64 NewestProcessedServerFrame = TNumericLimits<uint64>::Max();

		/** Scheduled owner input: the newest owner frame the server accepted for this source (Max = none), on the server as it accepts and on a client from the heartbeat; a forwarded held level is known held through it. */
		uint64 NewestAcceptedOwnerFrame = TNumericLimits<uint64>::Max();

		/** Client, remote sources: the ring frame of the last forward sim-proxy apply (Max = none), so that a stale release the forward pass skipped over still fires once. */
		uint64 LastForwardRingFrame = TNumericLimits<uint64>::Max();

		/** Client, remote sources, sub-step input: where the last forward span ended (negative = none), where the next span's edges begin. */
		double LastForwardSpanEnd = -1.0;

		/** Client, remote sources: how far the instant the level is known held through sits behind the present head, the nearest the arrivals have shown less a slow leak, and the present head instant of the last dating (negative = never dated). */
		double KnownInstantOffset = 0.0;
		double KnownInstantHeadStamp = -1.0;

		/** Set once source's player seen in AGameStateBase::PlayerArray: prune condition is present-then-absent not absent (input can arrive before APlayerState replicates, absence alone discards joining player's first frames); see PruneDepartedSourceBuffers. */
		bool bSeenConnected = false;

		/** Set once the action cap refusal was logged for this source. */
		bool bLoggedActionCap = false;
	};

	/** Ring for (SourcePlayerId, Action), allocate on first use; NULL when source already holds MaxInputActionsPerSource distinct actions and Action not one of them (untrusted sender cannot allocate unbounded); existing actions always served. */
	FActionRing* FindOrAddRing(int32 SourcePlayerId, const UInputAction* Action);
	const FActionRing* FindRing(int32 SourcePlayerId, const UInputAction* Action) const;

	/** Whether SourcePlayerId belongs to player local to THIS machine (decides ring key domain): tested against every local PC not first (split-screen); an unassigned id counts as local. */
	bool IsLocalSourcePlayerId(int32 SourcePlayerId) const;

	/** The local controller whose PlayerState carries SourcePlayerId, or nullptr. */
	APlayerController* FindLocalController(int32 SourcePlayerId) const;

	/** THE input-selection policy (forward apply AND resim replay): 1. the REAL entry for the frame; 2. unless Extrapolation is None, the LEVEL of the newest real entry at or before (value + Triggered/Ongoing; idle when that frame ended the action; never edges); 3. else false (idle); OutSourceFrame shows staleness. With Unbounded and cadence.Input.SimProxyDecay.Model 1, the held level stays unscaled for HoldMs after it arrived, then decays, then ends with one Completed at verse.input.simproxy.ReleaseSeconds and is idle after. A later end edge fires nothing. */
	bool ResolveInputForFrame(int32 SourcePlayerId, uint64 LocalFrame, const UInputAction* Action,
		ECadenceInputExtrapolation Extrapolation, FCadenceInputEntry& OutEntry, uint64& OutSourceFrame, bool bDecayHeld = false, float* OutDecayScale = nullptr) const;

	/** ResolveInputForFrame keyed by the ring's own frame (a server step for a remote player); bSkipDecay returns a held level unscaled, for a caller that integrates the decay over a span itself. */
	bool ResolveInputForRingFrame(int32 SourcePlayerId, uint64 RingFrame, const UInputAction* Action,
		ECadenceInputExtrapolation Extrapolation, FCadenceInputEntry& OutEntry, uint64& OutSourceFrame, bool bDecayHeld = false, float* OutDecayScale = nullptr, bool bSkipDecay = false) const;

	/** cadence.Input.SimProxyDecay: the mean scale of a held axis level over the ages [AgeFromSteps, AgeToSteps] past its input's instant (a point when equal), 1 where the decay does not apply (buttons, the fixed model, the model's other pass, the server's bounded hold). */
	float HeldDecayScale(double AgeFromSteps, double AgeToSteps, ECadenceInputExtrapolation Extrapolation, bool bDecayHeld) const;

	/** The instant a remote player's level is known to have been held through: its entry's instant, or the server's newest processed step when that is later, since a change would have been forwarded. */
	double HeldKnownInstant(int32 SourcePlayerId, double EntryInstant) const;

	/** Dates a remote source's known instant: ReportedInstant, which a heartbeat or a restored server state vouches for, measured against the present head and filtered into the source's offset. */
	void DateKnownInstant(FSourceBuffer& SourceBuffer, double ReportedInstant);

	/** cadence.Input.SimProxyDecay.KnownAdvanceMaxMs in physics steps. */
	double KnownAdvanceMaxSteps() const;

	/** Sub-step input, remote players: what one frame spanning Span fires; a level action as the time-weighted mean of the ring's levels over the span (each step's entry taking effect at its fraction, held levels with the sim-proxy policy) plus the edges whose instant lies in the span; a button or an amount whole, in the span that holds its instant. False when nothing fires. */
	bool ResolveInputOverSpan(int32 SourcePlayerId, const UInputAction* Action, const FCadenceStepSpan& Span, bool bDecayHeld, FCadenceInputEntry& OutEntry, float* OutDecayScale) const;

	/** The level in effect before Step's own entry takes effect, unscaled, with the instant it took effect at: what the step before left; false when it ended or was idle. */
	bool ResolveLevelBeforeStep(int32 SourcePlayerId, const UInputAction* Action, uint64 Step, bool bDecayHeld, FVector& OutLevel, double& OutInstant) const;

	/** Client, forward pass: remembers what the sim-proxy apply fired for RingFrame (idle when nothing), so a real entry that lands later can reveal a misprediction. */
	void RecordAppliedPrediction(int32 SourcePlayerId, const UInputAction* Action, uint64 RingFrame, const FCadenceInputEntry& Entry);

	/** Client, forward pass with a span: one prediction per step the span touches, each the step's own resolution. */
	void RecordAppliedOverSpan(int32 SourcePlayerId, const UInputAction* Action, const FCadenceStepSpan& Span);

	/** cadence.Input.SimProxyDecay.Model 1: how many frames the level held from HeldFrame has gone without news at RingFrame. It counts from the arrival when that is later than HeldFrame. */
	uint64 GetHeldStaleFrames(int32 SourcePlayerId, uint64 RingFrame, uint64 HeldFrame, const UInputAction* Action) const;

	/** cadence.Input.SimProxyDecay.Model 1: whether RingFrame resolves to a held level that staleness already ended (its synthesized Completed fired at or before RingFrame). */
	bool IsStaleReleased(int32 SourcePlayerId, uint64 RingFrame, const UInputAction* Action) const;

	/** cadence.Input.SimProxyDecay.Model 1: whether the end events in Mask, at RingFrame, end a level that staleness already ended, so they fire nothing. */
	bool IsSwallowedEnd(int32 SourcePlayerId, uint64 RingFrame, ETriggerEvent Mask, const UInputAction* Action) const;

	/** The local frame that stamped ServerFrame: the driver's mapping hook, else the tick offset; false while neither knows or the frame precedes the stream. */
	bool MapServerToLocalFrame(uint64 ServerFrame, uint64& OutLocalFrame) const;

	/** Buffers per input source (APlayerState::GetPlayerId). A disconnected player's buffer is dropped in Deinitialize. */
	TMap<int32, FSourceBuffer> SourceBuffers;

	/** The Cadence subsystem's counters the input phases time into, and the subsystem whose history budget sizes the rings; set in PostInitialize. */
	UE::Cadence::FCadencePerfCounters* PerfCounters = nullptr;
	TWeakObjectPtr<UCadenceSubsystem> CadenceSource;
	FDelegateHandle EngagementChangedHandle;
	FDelegateHandle HistoryBudgetChangedHandle;
	FDelegateHandle PostGarbageCollectHandle;

	/** The history budget's capacities, copied when Cadence engages so a ring write reads an int. */
	int32 CachedLocalRingCapacity = UE::Cadence::HistoryFrames;
	int32 CachedRemoteRingCapacity = UE::Cadence::HistoryFrames;
	int64 CachedMaxInputFrameLead = UE::Cadence::MaxInputFrameLead;
	void HandleEngagementChanged(bool bRunning);
	void HandleHistoryBudgetChanged();
	/** After a garbage collection: the ring and the slack stream of an action that was collected stop counting against their player's cap (MaxInputActionsPerSource). */
	void DropInputOfDeadActions();
	void RefreshCapacities(const UCadenceSubsystem& Cadence);

	/** Slots of a ring keyed by this world's frames, and of one keyed by the server's steps, from the history budget. */
	int32 LocalRingCapacity() const;
	int32 RemoteRingCapacity() const;
	/** Sizes a ring's applied slots like its input slots. */
	void EnsureAppliedSlots(FActionRing& Ring) const;
	/** Whether a held entry of a frame in (AfterFrame, UpToFrame] carries any of Events. */
	static bool HasEntryBetween(const FActionRing& Ring, uint64 AfterFrame, uint64 UpToFrame, ETriggerEvent Events);

	/** Client, variable frame: the head instant (server stamp steps with fraction) the newest forward frame reached, the present a replay judges the known instant from. */
	double PresentHeadInstant = -1.0;

	/** Server: the step FireServerInputForFrame last applied (Max = none). */
	uint64 LastServerAppliedFrame = TNumericLimits<uint64>::Max();

	/** Client: resolve every action in SourcePlayerId's ring for LocalFrame with the sim-proxy policy and broadcast OnClientRemoteInputFired per trigger event; a forward pass records the prediction. */
	void FireRemoteInputToListeners(const APlayerState& SourcePS, int32 SourcePlayerId, uint64 LocalFrame, bool bRecordApplied, const TCHAR* Tag, bool bLog, const FCadenceStepSpan* Span = nullptr);

	void PruneApplyContexts();

	void PruneDepartedSourceBuffers();

	TSet<int32> LivePlayerIdScratch;

	/** What apply pass needs from context, resolved by VALUE (deliberately not reference/pointer): FireBuffered executes Blueprint that can grow/swap-remove container; weak not raw (handler can destroy pawn, every iteration re-checks not trusted pointer). */
	struct FApplyTarget
	{
		TWeakObjectPtr<UEnhancedInputComponent> InputComponent;

		bool IsUsable() const
		{
			return InputComponent.IsValid();
		}
	};

	FApplyTarget ResolveApplyTarget(int32 SourcePlayerId, APawn* Pawn);
	void RebuildApplyContext(FCadenceApplyContext& Context, APawn* Pawn);

	/** Dispatch a buffered entry: execute, in Enhanced Input's event order, every binding (snapshotted before any executes) whose trigger event is in the MASK; returns binding count; manual analogue of EvaluateInputComponentDelegates (server/observer has no hardware key state). */
	int32 FireBuffered(UEnhancedInputComponent* EIC, const UInputAction* Action, const FCadenceInputEntry& Entry);

	/** The one reusable dispatch instance for Action (constructing one duplicates the action's triggers and modifiers); heap-stable, so a handler holding the reference survives a nested dispatch adding another. */
	FCadenceInputActionInstance& GetDispatchInstance(const UInputAction* Action);

	TMap<TObjectKey<const UInputAction>, TUniquePtr<FCadenceInputActionInstance>> DispatchInstances;

	void GatherSourceActions(int32 SourcePlayerId, TArray<const UInputAction*>& OutActions) const;

	/** Weak snapshot of the GameState's PlayerArray: dispatched handlers may add or remove player states. */
	void SnapshotPlayerStates(TArray<TWeakObjectPtr<APlayerState>>& OutStates) const;

	void CaptureAndSendForController(APlayerController* PC, uint64 CadenceFrame);

	/** The manager that carries PC's input to the server and the tick offset to stamp it with, or nullptr when Cadence does not send it; the single send gate SendsInputFor reports. */
	ACadenceClientManager* ResolveInputSendChannel(const APlayerController* PC, int32& OutTickOffset) const;

	/** Whether Cadence sends Action's input for the local player PC: it sends PC's input at all, and the server subscribed to the action (or the filter is off). */
	bool SendsActionFor(const APlayerController* PC, const UInputAction* Action) const;

	/** The server frame LocalFrame was first sent with, assigned on first use from the mapping hook or TickOffset; every re-send carries the same stamp, so a tick-offset snap cannot move already-sent frames; false while the frame cannot be stamped yet. */
	bool GetOrAssignWireStamp(uint64 LocalFrame, int32 TickOffset, uint64& OutStamp);

	/** The local frame first sent stamped ServerFrame, tried at GuessLocalFrame first; unset when no stamp in the ring matches. */
	TOptional<uint64> FindLocalFrameForWireStamp(uint64 ServerFrame, uint64 GuessLocalFrame) const;

	/** One slot per local frame (ring, keyed LocalFrame % capacity); shared by every local player, who all stamp with the same world offset. */
	struct FWireStamp
	{
		uint64 LocalFrame = TNumericLimits<uint64>::Max();
		uint64 ServerFrame = 0;
	};
	TArray<FWireStamp> WireStamps;

	/** Server ingest after sanitisation: validation hook, late-stamp rejection with edge carry, ring write. */
	void IngestServerEntry(int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action, FCadenceInputEntry Entry);

	/** Server: a late entry's edges that its applied frame did not fire become pending for the next applied frame, once, within cadence.Input.MaxHeldForwardFrames of LastAppliedFrame. */
	void CarryLateEdges(int32 SourcePlayerId, uint64 ServerFrame, uint64 LastAppliedFrame, const UInputAction* Action, const FCadenceInputEntry& Entry);

	/** Server: a late entry that is the owner's newest for its action, past cadence.Input.MaxHeldForwardFrames or behind late input already applied, is kept for the next applied frame, level and the edges not yet fired (cadence.Input.ApplyLateInput); false leaves the entry to the caller. */
	bool CarryLateInput(int32 SourcePlayerId, uint64 ServerFrame, uint64 LastAppliedFrame, const UInputAction* Action, const FCadenceInputEntry& Entry);

	/** Server: the edges of an entry older than the rings hold, deduplicated by its stamp, are kept for the next applied frame; a press brings its level, a bare level is ignored. */
	void CarryOverAgeInput(int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action, const FCadenceInputEntry& Entry);

	/** Server: records that an entry of the owner's stamped ServerFrame brought Events: the newest stamp moves up to it, and its events add to an equal one's. */
	static void NoteOwnerStamp(FActionRing& Ring, uint64 ServerFrame, ETriggerEvent Events);

	/** Server: queues Late for Ring behind what is already kept: merged where one frame can fire both, else for the applied frame after it. */
	void KeepLateOwnerInput(int32 SourcePlayerId, FActionRing& Ring, FCadenceInputEntry&& Late, uint64 KeptAtFrame);

	/** Server: the late input kept for SourcePlayerId becomes ServerFrame's entry; where that frame has its own, newer entry, only the late edges join it. */
	void LandLateOwnerInput(int32 SourcePlayerId, uint64 ServerFrame);

	/** Server: resolve and record what SourcePlayerId applies at ServerFrame for every action in its ring. */
	void ResolveServerAppliedInput(int32 SourcePlayerId, uint64 ServerFrame);

	/** The applied entry for (SourcePlayerId, Action) at ServerFrame, or nullptr. On the server it is what the server applied. On a client it is the forward pass's prediction. */
	const FCadenceInputEntry* FindAppliedEntry(int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action) const;

	/** Server: send every source's recent applied input (windows with activity) to all connections, or with cadence.Input.ForwardOnAccept to the source alone as its echo, and the newest processed frame of every source that held something to all. */
	void FanOutServerInput(uint64 ServerFrame);

	/** Server, forward on accept: the actions SourcePlayerId's last batch accepted new frames for, each as its newest complete frames' window, to every connection but ExceptManager's; with CompleteThrough, the frame the server applied completes every action's steps up to it, and the newest windows are re-sent for a replication window of server frames after a send. */
	void FlushAcceptForwards(int32 SourcePlayerId, const ACadenceClientManager* ExceptManager, TOptional<uint64> CompleteThrough);

	/** Broadcast OnServerInputApplied with every action's applied input of SourcePlayerId at ServerFrame. */
	void BroadcastServerAppliedInput(APlayerController& SourcePC, int32 SourcePlayerId, uint64 ServerFrame);

	/** Fire another player's input for LocalFrame through every action bound on Component, holding the newest level forward (Unbounded); bRecordApplied (forward pass only) remembers what fired so a later real entry can reveal a misprediction; Tag names the path in the log. */
	void ApplyRemoteInputToComponent(int32 SourcePlayerId, uint64 LocalFrame, const TWeakObjectPtr<UEnhancedInputComponent>& Component, TArray<const UInputAction*>& BoundActionsScratch, const TCHAR* Tag, bool bLog, bool bRecordApplied, const FCadenceStepSpan* Span = nullptr);

	/** Client: the real entry for another player at ServerFrame is known; if the forward apply fired a different LEVEL at that frame, queue a resim of what that player drives from there. bResolveUnpredicted judges a frame no prediction was recorded for against what the ring resolved. */
	void CheckRemoteInputMispredict(int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action, const FCadenceInputEntry& Entry, bool bResolveUnpredicted = false);

	/** Client: end edges of another player's entry at ServerFrame that the forward pass passed without firing are carried, with a zero value and the elapsed times of Arrived, to the next forward sim-proxy apply. */
	void CarryLateEndEdges(int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action, ETriggerEvent MissedEnds, const FCadenceInputEntry& Arrived);

	/** Client: moves every pending late carry of SourcePlayerId into the firing slot for ClientFrame, which both delivery paths merge into the frame's entry. */
	void StageLateInput(int32 SourcePlayerId, uint64 ClientFrame);

	/** Client: the staged late carry of (SourcePlayerId, Action) for ClientFrame merged into InOutEntry; true when one was. */
	bool MergeStagedLateInput(int32 SourcePlayerId, const UInputAction* Action, uint64 ClientFrame, FCadenceInputEntry& InOutEntry);
	/** A replay fired Resimulated for the action at RingFrame, or over Span: the events of it the pending carry also holds for those frames were delivered at their own instant and leave the carry. */
	void DropCarriedInputResimulated(int32 SourcePlayerId, const UInputAction* Action, uint64 RingFrame, const FCadenceStepSpan* Span, const FCadenceInputEntry& Resimulated);

	/** Client: the server applied Entry for the local player LocalPC at ServerFrame; on a level mismatch patch the recorder's frame with the server value and queue a resim from there. */
	void ReconcileOwnerEcho(APlayerController* LocalPC, int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action, const FCadenceInputEntry& Entry);

	/** Client, owner patch for an action another system raised: hands it to PatchLocalVerseInputHook at the frame the stamp maps to, as a new value or a rejection, and queues a resim of what the player drives from the frame it patched. */
	void PatchVerseOwnerInput(APlayerController* LocalPC, int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action, const FCadenceInputEntry& Entry, bool bRejected);

	/** Server, sub-step input: one part of a step's input, fired in the frame whose span holds (Frame, Fraction). */
	struct FPendingSubStepInput
	{
		TWeakObjectPtr<const APlayerState> Player;
		int32 SourcePlayerId = INDEX_NONE;
		uint64 Frame = 0;
		float Fraction = 0.0f;
		TWeakObjectPtr<const UInputAction> Action;
		FCadenceInputEntry Entry;

		/** How FireOwnerRaiser raises it through an owner's component: a part, or under weighted levels the frame's mean or its frame-end level. */
		ECadenceOwnerInputRaiseKind OwnerRaiseKind = ECadenceOwnerInputRaiseKind::Part;

		/** Whether the client frame's last event ended its activation, known where its events arrived one by one: a tap ends last, a release with a new press goes on. Unset for a part read from a step's entry. */
		TOptional<bool> bEndedLast;

		/** The time the ended activation lasted, kept when a new press of the same client frame replaces the part's entry and its elapsed time. */
		TOptional<float> EndedElapsedTime;
	};
	TArray<FPendingSubStepInput> PendingSubStepInput;

	/** Server, sub-step input: the frame end the queued parts were last drained to (INDEX_NONE = never); a step is applied whole before it, its parts only up to here. */
	int64 SubStepDrainedStep = INDEX_NONE;
	double SubStepDrainedFraction = 0.0;

	/** Server, sub-step input: drops what is queued, drained to and held as a level, when the subsystem goes. */
	void ResetSubStepState();

	/** Server, weighted levels: per player and action, the level the last frame ended on and the part that fires after the step. */
	struct FSubStepLevelKey
	{
		int32 PlayerId = INDEX_NONE;
		TObjectKey<const UInputAction> Action;
		bool operator==(const FSubStepLevelKey& Other) const
		{
			return PlayerId == Other.PlayerId && Action == Other.Action;
		}
		friend uint32 GetTypeHash(const FSubStepLevelKey& Key)
		{
			return HashCombine(GetTypeHash(Key.PlayerId), GetTypeHash(Key.Action));
		}
	};
	struct FSubStepLevel
	{
		FPendingSubStepInput Last;
		bool bHasLast = false;
		FPendingSubStepInput FrameEnd;
		bool bFrameEndPending = false;
	};
	TMap<FSubStepLevelKey, FSubStepLevel> SubStepLevels;

	/** One player's action as its client frames arrive: the frame being folded, the frame before it that a level change is measured against, and the step's parts before the current frame, redone when it grows. */
	struct FSubStepFrames
	{
		FCadenceInputEntry Frame;
		FCadenceInputEntry PrevFrame;
		TArray<FCadenceInputEntry::FSubStepPart, TInlineAllocator<4>> PartsBeforeFrame;
		uint64 FrameNumber = 0;
		uint8 FrameFraction = 0;
		bool bHasFrame = false;
		bool bHasPrevFrame = false;
	};

	/** Server, scheduled owner input: the component that raises a player's action and its client frames. */
	struct FOwnerRaiser : FSubStepFrames
	{
		TWeakObjectPtr<UCadenceInputReplicationComponent> Component;

		/** The server step whose raises of frames older than the ring share one step's cumulative bound, and the magnitudes taken from it. */
		uint64 LateRaiseStep = TNumericLimits<uint64>::Max();
		FVector LateRaiseUsed = FVector::ZeroVector;

		/** Whether the client frame being folded was held to its instant, set as the frame is folded; a full entry asks it of the frame's later events. */
		bool bFrameHeld = false;

		/** The stamp the client frame being folded arrived with (Max = none), which FrameNumber and FrameFraction leave when the frame is taken after the one before it. */
		uint64 StampedFrameNumber = TNumericLimits<uint64>::Max();
		uint8 StampedFrameFraction = 0;

		/** The last client frame forwarded at the instant the server raised it late: the stamp it arrived with, and the instant it was forwarded at, in 256ths of a step. */
		bool bHasLateForward = false;
		uint64 LateForwardStampedFrame = 0;
		uint8 LateForwardStampedFraction = 0;
		int64 LateForwardInstant = 0;
	};
	TMap<FSubStepLevelKey, FOwnerRaiser> OwnerRaisers;

	/** Client, remote sources: each forwarded player's action and its client frames, so a step's parts are recorded as the server records them. */
	TMap<FSubStepLevelKey, FSubStepFrames> RemoteFrames;

	/** Drops every per-player-and-action record of a departed source: its sub-step levels, raiser, remote frames and forwarded send index. */
	void RemovePerActionState(int32 SourcePlayerId);

	/** Folds one client frame's event into the step's entry: the frame's part and where its level took effect, as the server applies them. */
	FCadenceInputEntry MergeSubStepClientFrame(FSubStepFrames& Frames, const FCadenceInputEntry* Existing, const FCadenceInputEntry& Event, uint64 ServerFrame, uint8 FrameFraction, float Fraction, bool bCumulative) const;

	/** Client: the newest SendIndex forwarded per remote player and cumulative action, so a repeated forward adds its amount once. */
	TMap<FSubStepLevelKey, uint64> LastForwardedSendIndex;

	/** Server, scheduled owner input: fires Part's events through the player's raiser instead of the Enhanced Input sinks; false when the action has none. */
	bool FireOwnerRaiser(const FPendingSubStepInput& Part, bool bLog);

	/** Whether FireOwnerRaiser would raise this player's action through an owner's component: the input the hold applies to. */
	bool IsOwnerRaised(const FSubStepLevelKey& Key) const;

	/** Server, on disengage: raises what the owners' components still have queued, as late input is, and drops their levels and frames; the next engagement counts its steps anew. */
	void RaiseAndResetOwnerSubStepState();

	/** Server, scheduled owner input: queues a client frame of a step already applied as one part at its instant, Frame being the frame's events so far; it replaces what is queued at that instant. */
	void QueueHeldOwnerFrame(const APlayerState& Source, const UInputAction& InputAction, uint64 ServerFrame, float Fraction, const FCadenceInputEntry& Frame, bool bEndedLast);

	/** Server, weighted levels: an event about to be raised whole becomes the level its action holds, after what its frame's mean left to raise after the step. */
	void NoteWholeRaiseLevel(const APlayerState& Source, const UInputAction& InputAction, uint64 ServerFrame, float Fraction, const FCadenceInputEntry& Event);

	/** Server, scheduled owner input: raises one event through Raiser with Raise, whose Raiser it sets, as the raise in progress. */
	void RaiseOwnerInput(UCadenceInputReplicationComponent& Raiser, const UInputAction* InputAction, const FVector& InputValue, ETriggerEvent TriggerEvent, float ElapsedTime, FCadenceOwnerInputRaise Raise);

	/** Server: the owner raise RaiseOwnerInput is making, set only while it runs. */
	TOptional<FCadenceOwnerInputRaise> OwnerInputRaiseInProgress;

#if !UE_BUILD_SHIPPING
	/** Server, cadence.Debug.CheckOwnerRaises: what the server accepted of one player's action in one server step, and what it raised of it. */
	struct FOwnerRaiseCheckStep
	{
		int32 AcceptedStarts = 0;
		int32 RaisedStarts = 0;
		TArray<FVector, TInlineAllocator<8>> AcceptedValues;
		TArray<FVector, TInlineAllocator<8>> RaisedValues;
		TArray<float, TInlineAllocator<2>> AcceptedEndTimes;
		TArray<float, TInlineAllocator<2>> RaisedEndTimes;
		/** A cumulative frame's amount, counted on its Triggered event, or on its Started one when the owner's bindings report no Triggered. */
		FVector AcceptedAmount = FVector::ZeroVector;
		FVector AcceptedStartedAmount = FVector::ZeroVector;
		bool bAcceptedTriggered = false;
		FVector RaisedAmount = FVector::ZeroVector;
	};
	struct FOwnerRaiseCheck
	{
		TMap<uint64, FOwnerRaiseCheckStep> Steps;
		/** The levels accepted lately: a step the owner sent nothing for, or a late one, raises the level held before it. */
		TArray<FVector, TInlineAllocator<16>> RecentAcceptedValues;
	};
	TMap<FSubStepLevelKey, FOwnerRaiseCheck> OwnerRaiseChecks;

	/** Each player's action and kind of mismatch that has warned once; later ones of the same kind log at Verbose. */
	TSet<TPair<FSubStepLevelKey, uint8>> WarnedOwnerRaiseMismatches;

	void NoteOwnerInputAccepted(int32 SourcePlayerId, const UInputAction& InputAction, uint64 ServerFrame, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime);
	void NoteOwnerInputRaised(const UCadenceInputReplicationComponent& Raiser, const UInputAction* InputAction, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime, const FCadenceOwnerInputRaise& Raise);

	/** Compares, and drops, a player's steps the server applied a few steps before AppliedFrame, so late input is in. */
	void CheckOwnerRaises(int32 SourcePlayerId, uint64 AppliedFrame);
#endif

	/** Server, weighted levels: a frame's due parts, each axis action as one weighted value, bools and cumulative per part. */
	void FireWeightedSubStepInput(TConstArrayView<FPendingSubStepInput> Due, double FrameStartInstant, double FrameEndInstant, bool bLog);

	/** Server, sub-step input: queues SourcePlayerId's applied input at Frame as parts with their fractions. */
	void QueueSubStepInput(const APlayerState& PS, int32 SourcePlayerId, uint64 Frame);

	/** Server, sub-step input: one part into every sink that binds its action, then OnServerInputApplied. */
	void FireSubStepPart(const FPendingSubStepInput& Part, bool bLog);

	/** Server: fire SourcePlayerId's applied input at CadenceFrame through every action bound on Component; weak because a fired handler can destroy it. */
	void ApplyServerInputToComponent(int32 SourcePlayerId, uint64 CadenceFrame, const TWeakObjectPtr<UEnhancedInputComponent>& Component, TArray<const UInputAction*>& BoundActionsScratch, bool bLog);

	/** Distinct actions bound on Component, snapshotted: dispatch runs Blueprint that may call BindAction/ClearBindingsForObject; distinct because action with several bindings for same event read+fired once not per binding. */
	static void GatherBoundActions(const UEnhancedInputComponent* Component, TArray<const UInputAction*>& OutActions);

	/** Per-(source, pawn) Enhanced Input apply contexts (server: remote pawns; client: sim-proxy pawns). */
	UPROPERTY(Transient)
	TArray<FCadenceApplyContext> ApplyContexts;

	/** Server: every action this world applies from remote players, and the events wanted; pushed to every connection's subscription array each frame, so a connection that joins later catches up. */
	TMap<TObjectKey<const UInputAction>, ETriggerEvent> ServerInputSubscriptions;
	bool bServerInputSubscriptionsDirty = false;

	/** Client: actions whose active input was not sent because the server does not subscribe to them, logged once each. */
	TSet<TObjectKey<const UInputAction>> LoggedUnsubscribedActions;

	void SyncServerInputSubscriptions();

	/** Events that are otherwise silent, counted per world since the last cadence.Input.DumpState; mutable because const input resolution counts too. */
	mutable int32 DiagHeldForwardDropped = 0;
	int32 DiagStarvedServerFrames = 0;
	uint64 NumHeartbeatEntriesSent = 0;
	int32 DiagReconcileOutOfWindow = 0;
	int32 DiagPrunedSources = 0;
};
