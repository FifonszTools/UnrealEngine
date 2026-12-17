// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/Quat.h"
#include "Math/Transform.h"
#include "Math/Vector.h"
#include "Misc/EnumClassFlags.h"
#include "Net/ReplicatedMovementHandler.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtr.h"
#include "Subsystems/WorldSubsystem.h"
#include "UObject/ObjectKey.h"
#include "CadencePerfCounters.h"
#include "Cadence/CadenceCaptureRing.h"
#include "Cadence/CadenceHistoryBudget.h"
#include "Cadence/CadenceKeyedRing.h"
#include "CadenceStateCacheSubsystem.generated.h"

class AActor;
class APlayerState;
class UCadenceSubsystem;
class UWorld;
struct FBodyInstance;

/** Reduced, GC-safe per-frame state snapshot of a tracked object; NO UObject refs (like FCadenceInputEntry); W in radians/s; FRepMovement carries degrees/s and is converted on receive. */
struct FCadenceBodyState
{
	/** World position. */
	FVector X = FVector::ZeroVector;
	/** World rotation. */
	FQuat R = FQuat::Identity;
	/** Scale, for a source that declares ECadenceStateFields::Scale; one otherwise. */
	FVector S = FVector::OneVector;
	/** Linear velocity, cm/s. */
	FVector V = FVector::ZeroVector;
	/** Angular velocity, radians/s. */
	FVector W = FVector::ZeroVector;
	bool bSleeping = false;
};

/** Which FCadenceBodyState summary fields a source's mispredict compare thresholds on: declared PER SOURCE so a source is never judged on fields it has no meaningful value for (the built-in actor provider compares position and rotation, the entity provider scale as well). */
enum class ECadenceStateFields : uint8
{
	None            = 0,
	Position        = 1 << 0,
	Rotation        = 1 << 1,
	LinearVelocity  = 1 << 2,
	AngularVelocity = 1 << 3,
	Scale           = 1 << 4,

	/** Everything FRepMovement carries. */
	All             = Position | Rotation | LinearVelocity | AngularVelocity,

	/** What the built-in actor provider compares, and the entity provider along with the scale. */
	TransformOnly   = Position | Rotation,
};
ENUM_CLASS_FLAGS(ECadenceStateFields)

/** One frame of tracked source's state: TYPED SUMMARY cache compares + OPAQUE blob cache stores/hands back without interpreting; split because the cache is both store and mispredict DETECTOR with opposite data models (detector needs typed fields to threshold, rewind needs whatever the owner's simulation reads forward: custom velocity integration, charge timer, jump count). */
struct FCadenceSourceState
{
	/** The comparable part. Which fields are meaningful is the source's ECadenceStateFields declaration. */
	FCadenceBodyState Summary;

	/** Source's own state as bytes cache never looks inside; empty for source with nothing beyond summary (common case, no allocation). */
	TArray<uint8> Opaque;
};

/** Where a state the cache holds for an object came from. */
enum class ECadenceProvenance : uint8
{
	/** The client's own prediction. */
	Predicted,
	/**
	 * The source's last real state, copied in by the misprediction timeout once its change went unconfirmed,
	 * until a real state for an older slot clears it.
	 */
	TimeoutCorrected,
	/**
	 * Received through the object's own replication:
	 * applied by its caller when the cache declines it, and the last word on a frame.
	 */
	Replication,
	/**
	 * Received beside replication, through the <predicts> payload:
	 * applied by its caller too, and behind replication's copy of a frame.
	 */
	Payload
};

/** The newest server frame an object holds, with the provenance of its state. */
struct FCadenceReceivedFrame
{
	int32 ServerFrame = INDEX_NONE;
	ECadenceProvenance Provenance = ECadenceProvenance::Predicted;
};

/** Drained GAME-THREAD resim request: the earliest frame at which a tracked object (actor or entity) diverged; the state to rewind to lives in its ring slot (authoritative once the server's state landed there); held weakly (drain happens later than queue, object can be destroyed in between). */
struct FCadenceGTResimTarget
{
	TWeakObjectPtr<UObject> Object;
	uint64 LocalFrame = TNumericLimits<uint64>::Max();

	/** Queued for a corrected input rather than a server state, so only a replay can apply it: the aligned compare never skips it. */
	bool bResimsInput = false;

	/** The state landed past LocalFrame: in a capture a coalesced resim stepped over, or as a replicated transform that differs from its prediction in a later capture than the object's request. The resim restores it on the way, and the aligned compare at the rewind slot never skips it. */
	bool bLandsLater = false;

	/** Queued so the replay records the object's captures, with no state behind it that disagreed with the prediction: aged out of the history, it is dropped and corrects nothing. Set along with bResimsInput, since only a replay serves it. */
	bool bRecordsCaptures = false;

	/** The aligned compare never skips it, wherever a later landing or a deferred drive moves the target: the head was built on a misprediction timeout's correction that this target lands or takes back, or it is left over from a ResimSpread that was dropped, whose history behind the resume slot is corrected while the head is not. */
	bool bAlwaysResims = false;

	/** Left on the queue while a ResimSpread was in flight: it waited as a deferred divergence does, so the resim that serves it starts from its object's newest server state. */
	bool bWaitedForResimSpread = false;

	/** Joined a ResimSpread in flight, or took in a newer divergence of its object there, since that ResimSpread's last slice began: the next slice enters its object off the forward pass (UCadenceStateCacheSubsystem::BeginCoalescedResim). */
	bool bJoinedSinceLastSlice = false;
};

/** A tracked object and its state as of the current frame, in its source's own space. */
struct FCadenceTrackedState
{
	TWeakObjectPtr<UObject> Object;
	FCadenceBodyState State;
};

/** An object's live state as its source reads it, held across an alignment step segment that must not move it (UCadenceStateCacheSubsystem::SaveLiveStates). */
struct FCadenceLiveState
{
	TWeakObjectPtr<UObject> Object;
	TOptional<FCadenceBodyState> Summary;
	TArray<uint8> Opaque;
};

/** What a ring slot holds for the compare after the alignment (UCadenceStateCacheSubsystem::ReadAuthoritativeSlot). */
struct FCadenceAuthoritativeSlot
{
	bool bSummaryAuthoritative = false;
	/** The authoritative summary differed from the prediction it replaced (or the resim was forced), so a rewind to this slot has a correction to restore. */
	bool bSummaryDiverged = false;
	bool bOpaqueAuthoritative = false;
	bool bOpaqueMatched = true;
	/** The prediction the server's summary replaced; unset when the slot never held one. */
	TOptional<FCadenceBodyState> PredictedSummary;
	/** FromClientState alignment: a step of the resim places the slot's received state at the server's instant; false for a state of flags and counts alone, which takes its place at the capture. */
	bool bPlacedAtInstant = false;
	/** The stamp of the server state the object's own source consumed into the slot; INDEX_NONE where none was noted. */
	int64 AuthoritativeStamp = INDEX_NONE;
	/** The authoritative state was synthesized from the source's last real state once its change went unconfirmed (CorrectTimedOutPredictions), not received. */
	bool bTimeoutCorrected = false;
	/** What the slot's source declares (ICadenceStateSource::GetComparedFields): a judge compares no other field. */
	ECadenceStateFields ComparedFields = ECadenceStateFields::None;
	/** How far the server's summary moved per step since its previous landing for this source, the move divided by the steps between the two landings; negative without an authoritative summary or a previous landing. */
	double ServerMovedCm = -1.0;
	/** The channels the server corrects for the slot's source: it has had a summary, an opaque state, from the server at some frame of the history. */
	bool bServerSendsSummary = false;
	bool bServerSendsOpaque = false;
};

/** Which state a capture stands for where the server's state landed in it: the server's, at the server's instant, or the client's own at the capture's instant. */
enum class ECadenceCaptureView : uint8
{
	ServerWhereLanded,
	ClientAtCapture,
};

/** A received server state a resim step applies at the server's own instant (UCadenceStateCacheSubsystem::GetLandedStatesForStep). */
struct FCadenceLandedState
{
	TWeakObjectPtr<UObject> Object;
	/** The capture that holds the state. */
	uint64 CaptureFrame = TNumericLimits<uint64>::Max();
	/** Where the server's instant lies in the step's span, 0 its start and 1 its end. */
	double Alpha = 1.0;
	/** The server's instant in steps. */
	double Instant = 0.0;
	/** The rewind found the source played back: the state waits for the end of the step its capture ends, and is applied there only once a handler of the resim has written the source. */
	bool bPlayedBack = false;
};

/** Variable frame: the clock of one slot, written once per frame for the slot that frame started from; what maps a server frame onto a slot and replays the frame with its own dt. */
/** The input edges (a press, a release) fired in one forward frame: the local player's, and the remote players whose applied input had one; a coalesced resim that re-fires one of them starts a step at that frame. */
struct FCadenceInputEdgeMarks
{
	bool bOwner = false;
	TArray<int32, TInlineAllocator<2>> RemotePlayerIds;

	/** Notes an edge of SourcePlayerId (INDEX_NONE: the local player); true when it is new here. */
	bool Add(int32 SourcePlayerId)
	{
		if (SourcePlayerId == INDEX_NONE)
		{
			if (bOwner)
			{
				return false;
			}
			bOwner = true;
			return true;
		}
		if (RemotePlayerIds.Contains(SourcePlayerId))
		{
			return false;
		}
		RemotePlayerIds.Add(SourcePlayerId);
		return true;
	}

	void Merge(const FCadenceInputEdgeMarks& Other)
	{
		bOwner |= Other.bOwner;
		for (const int32 PlayerId : Other.RemotePlayerIds)
		{
			RemotePlayerIds.AddUnique(PlayerId);
		}
	}

	/** Whether a resim that re-fires the local player (bOwnerResimulated) and the remote players in ResimulatedRemoteIds starts a step here. */
	bool Cuts(bool bOwnerResimulated, TConstArrayView<int32> ResimulatedRemoteIds) const
	{
		if (bOwnerResimulated && bOwner)
		{
			return true;
		}
		for (const int32 PlayerId : RemotePlayerIds)
		{
			if (ResimulatedRemoteIds.Contains(PlayerId))
			{
				return true;
			}
		}
		return false;
	}
};

struct FCadenceFrameMeta
{
	uint64 Frame = TNumericLimits<uint64>::Max();

	/** The server physics frame the slot's state is the start of: local steps dispatched plus the network physics tick offset; INDEX_NONE before the offset is assigned. */
	int64 ServerStamp = INDEX_NONE;

	/** Seconds the game-thread clock had run past the last dispatched step when the slot began. */
	double CarrySeconds = 0.0;

	/** The dt the frame starting from this slot ran with, and the world clocks it ran at. */
	double FrameDt = 0.0;
	double TimeSeconds = 0.0;
	double UnpausedTimeSeconds = 0.0;
	double RealTimeSeconds = 0.0;

	/** The server frame of the authoritative state last consumed into this slot; INDEX_NONE while the slot holds prediction only. */
	int64 AuthoritativeStamp = INDEX_NONE;

	/** The presses and releases fired in this frame's forward input dispatch, per player: a coalesced resim that re-fires one of them starts a step here, never folds the frame with the ones before it. */
	FCadenceInputEdgeMarks InputEdges;
};

/**
 * What a source's state was relative to when a capture read it, for a source that names it.
 * See ICadenceStateSource::ReadDependentTransform_GameThread.
 */
struct FCadenceDependentTransform
{
	FTransform Transform = FTransform::Identity;
	/** The object the dependent follows, where it follows one: weak, so a replay finds by itself that it is gone. */
	TWeakObjectPtr<UObject> Object;
	/** The source's tag for the dependent: another tag is another dependent. */
	uint32 Tag = 0;
};

/** What a state source can tell of whether the server sends its state to this client whenever it changes (ICadenceStateSource::GetServerSends_GameThread). */
enum class ECadenceServerSends : uint8
{
	Unknown,
	OnChange,
	Never
};

/** Source-agnostic provider of a tracked object's state on the GT: PLAIN C++ interface (NOT UINTERFACE) so not bound to AActor (actors and SceneGraph entities implement it alike); SCOPE: custom pawns/objects whose author describes+restores state through this interface (existing large systems out of scope, UCharacterMovementComponent above all); built-in providers cover TRANSFORM ONLY BY DESIGN (velocity and anything else is the owning system's to provide, e.g. through the opaque state). */
class ICadenceStateSource
{
public:
	virtual ~ICadenceStateSource() = default;

	/** Read the source's current state on the game thread. Returns false if the object is not currently readable. */
	virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const = 0;

	/** Write State back onto the source on the GT (rewind half of the resim); false if the source cannot restore; must restore everything the owner's simulation reads forward (built-in providers restore position+rotation, the entity provider scale as well, not velocity) without sweeping or generating overlaps. */
	virtual bool RestoreState_GameThread(const FCadenceBodyState& State) = 0;

	/** True while the underlying source is alive/usable this frame. */
	virtual bool IsValid_GameThread() const = 0;

	/** Which summary fields the mispredict compare thresholds on (see ECadenceStateFields). */
	virtual ECadenceStateFields GetComparedFields() const
	{
		return ECadenceStateFields::TransformOnly;
	}

	/** Write state beyond the summary that the owner's simulation reads FORWARD so a rewind can restore it; format is the source's business, read back only by LoadOpaqueState_GameThread; keep small (stored per source per frame for the full ring). */
	virtual void SaveOpaqueState_GameThread(TArray<uint8>& OutBytes) const
	{
	}

	/** Restore what SaveOpaqueState_GameThread wrote for frame being rewound to; Bytes empty if source wrote nothing (warm-up or implementation changed). */
	virtual void LoadOpaqueState_GameThread(TConstArrayView<uint8> Bytes)
	{
	}

	/** Whether a predicted and an authoritative opaque state of the same frame agree closely enough to skip a resim (see UCadenceStateCacheSubsystem::TryConsumeAuthoritativeOpaqueState). Byte equality unless the source knows better. */
	virtual bool OpaqueStatesMatch_GameThread(TConstArrayView<uint8> Predicted, TConstArrayView<uint8> Authoritative) const
	{
		return Predicted.Num() == Authoritative.Num() && FMemory::Memcmp(Predicted.GetData(), Authoritative.GetData(), Predicted.Num()) == 0;
	}

	/** Base with what the source can blend set between Start and End at Alpha in 0..1: what a landing in a capture a coalesced step passed over is judged against, Base being what that capture holds, and what the FromClientState alignment reads as the client's state at a server instant between two captures, Base being the later one. It is never restored, so it need not be a state the source could hold. False, the default, when the source blends nothing, and Base stands. */
	virtual bool InterpolateOpaqueState_GameThread(TConstArrayView<uint8> Base, TConstArrayView<uint8> Start, TConstArrayView<uint8> End, double Alpha, TArray<uint8>& OutBytes) const
	{
		return false;
	}

	/** Whether JudgeAlignedOpaqueState_GameThread can judge this source's opaque state once the alignment step integrated it; false, the default, leaves the landing's verdict standing. */
	virtual bool CanJudgeAlignedOpaqueState_GameThread() const
	{
		return false;
	}

	/** What a skipped resim leaves on the source at a landed slot: the server's bytes, the default, which re-syncs what the step does not integrate; a source that judges aligned keeps its integrated values from Predicted instead. */
	virtual void LoadOpaqueStateAfterSkip_GameThread(TConstArrayView<uint8> Predicted, TConstArrayView<uint8> Landed)
	{
		LoadOpaqueState_GameThread(Landed);
	}

	/** Whether the alignment step's handler run integrates this source's state to the instant of a slot that received ReceivedOpaque; false for a source of flags and counts alone, which the step then leaves out, its handler running only through its entity's transform as before. */
	virtual bool HasStateToAlign_GameThread(TConstArrayView<uint8> ReceivedOpaque) const
	{
		return true;
	}

	/** The judge after alignment: whether the server's opaque state, integrated from Landed to the slot's instant (Aligned), agrees with the prediction there within FractionTolerance of each value's move per server step since the server's previous landing (PreviousLanded, StepsSincePreviousLanded steps before; empty without one, then the move over the integration); what the step does not integrate is judged as it landed; OutDifferences, when asked for, names what differs. */
	virtual bool JudgeAlignedOpaqueState_GameThread(TConstArrayView<uint8> Predicted, TConstArrayView<uint8> Aligned, TConstArrayView<uint8> Landed, TConstArrayView<uint8> PreviousLanded, double StepsSincePreviousLanded, double FractionTolerance, FString* OutDifferences) const
	{
		return OpaqueStatesMatch_GameThread(Predicted, Aligned);
	}

	/** True while the source's state is relative to a parent it does not rewind with: capture, rewind and correction skip it rather than fight the parent. */
	virtual bool IsAttached_GameThread() const
	{
		return false;
	}

	/** Parents above this source, so a rewind restores parents before children. */
	virtual int32 GetAttachmentDepth_GameThread() const
	{
		return 0;
	}

	/**
	 * What the source's state is relative to, for a source a replay may have to put it back for:
	 * the dependent's transform, the object it follows where it follows one, and a tag that tells that dependent from another.
	 * Read at every capture.
	 * False, the default, names none.
	 */
	virtual bool ReadDependentTransform_GameThread(FCadenceDependentTransform& OutDependent) const
	{
		return false;
	}

	/**
	 * A replay hands back the dependent recorded with the capture it restores, ahead of the capture's state.
	 * Null where the source named none at that capture.
	 * Its tag may be another than the one the source reads now, and its object may be gone: what to make of that is the source's.
	 * The dependent the source has when the first one comes is its own to keep (RestoreLiveDependentTransform_GameThread).
	 */
	virtual void RestoreDependentTransform_GameThread(const FCadenceDependentTransform* Dependent)
	{
	}

	/**
	 * The source takes back the dependent it had before the replay handed it a capture's.
	 * Called once the replay reaches the live slot, or ends short of it.
	 */
	virtual void RestoreLiveDependentTransform_GameThread()
	{
	}

	/** Called after a GT rewind or correction moved the source out of band, before anything derives velocity from the jump. */
	virtual void OnRewound_GameThread()
	{
	}

	/**
	 * Predicted code the replay re-runs wrote this source's state during Frame
	 * (UCadenceStateCacheSubsystem::TrackPredictedState); HasPredictedWriteSince_GameThread answers from it.
	 */
	virtual void MarkWrittenByPrediction_GameThread(uint64 Frame)
	{
	}

	/**
	 * Whether predicted code the replay re-runs wrote this source's state at or after Frame.
	 * The state cache asks with the oldest frame the ring holds.
	 * True, the default, makes the source the replay's to recompute from the rewind frame on,
	 * the frames it does not write included.
	 * Frames it does not write keep what the last write or the rewind left.
	 * False makes the replay play a source nothing in it writes, server driven
	 * or driven by local code outside the replay, back from its landed history frame by frame,
	 * and leaves its landings to the stock apply at head.
	 * Its opaque state is then restored from the same landed slot as its summary.
	 */
	virtual bool HasPredictedWriteSince_GameThread(uint64 Frame) const
	{
		return true;
	}

	/**
	 * True while a newer server state of the source is known to be on its way, such as a lost update its transport sends again:
	 * the misprediction timeout doesn't take that wait for a change the server never made.
	 */
	virtual bool IsServerStateInFlight_GameThread() const
	{
		return false;
	}

	/** Whether the server sends this source's state to this client whenever it changes: OnChange lets the misprediction timeout judge the source however few states it heard, Never keeps it out, Unknown judges it once two states were heard. */
	virtual ECadenceServerSends GetServerSends_GameThread() const
	{
		return ECadenceServerSends::Unknown;
	}

	/** The state the server holds for this source before the cache received one: by default the summary the source holds now, the server's until predicted code writes it; a source whose opaque state the server sends fills OutOpaque. */
	virtual void ReadServerState_GameThread(TOptional<FCadenceBodyState>& OutSummary, TArray<uint8>& OutOpaque) const
	{
		FCadenceBodyState Summary;
		if (GetComparedFields() != ECadenceStateFields::None && ReadState_GameThread(Summary))
		{
			OutSummary = Summary;
		}
	}

	/**
	 * The simulated world pose of what this source draws.
	 * False when it draws nothing.
	 */
	virtual bool GetVisualTransform_GameThread(FTransform& OutWorld) const
	{
		return false;
	}

	/**
	 * The pose of what this source draws in the space its own state is in, read before and after a correction to measure what the eye would see jump.
	 * A source whose state is relative to something it follows, as an entity's is to its parent, answers with that relative pose.
	 * It names what it follows in OutFollowed.
	 * The render offset it then shows is its own error alone, and what draws it adds the offset of what it follows.
	 * See ICadenceTrackingProvider::GetRenderTransform_GameThread.
	 * A correction across which OutFollowed changed has no jump to measure.
	 * The world pose and null by default.
	 * False when the source draws nothing.
	 */
	virtual bool GetVisualLocalTransform_GameThread(FTransform& OutLocal, const UObject*& OutFollowed) const
	{
		OutFollowed = nullptr;
		return GetVisualTransform_GameThread(OutLocal);
	}

	/**
	 * The render-only offset this source shows over whatever the simulation writes changed.
	 * What is left of it is a translation and a rotation about the drawn pose and a difference added to the scale, in the space of GetVisualLocalTransform_GameThread.
	 * Null once none is left.
	 * Called on every frame of a fade.
	 * The simulation state is untouched.
	 * The state cache holds the offset, so a source whose drawing reads the drawn pose there need only tell it to read again.
	 * See UCadenceStateCacheSubsystem::GetVisualOffset.
	 */
	virtual void SetVisualOffset_GameThread(const FVector* Translation, const FQuat* Rotation, const FVector* Scale)
	{
	}

	/** The player whose input drives this source, so a resim that rewinds it re-fires that input and nobody else's; null when no player drives it. */
	virtual const APlayerState* GetDrivingPlayer_GameThread() const
	{
		return nullptr;
	}

	/** Every player whose input drives this source, each once, appended to OutPlayers; a source several players' handlers move names them all. The single driver by default. */
	virtual void GetDrivingPlayers_GameThread(TArray<const APlayerState*>& OutPlayers) const
	{
		if (const APlayerState* Driver = GetDrivingPlayer_GameThread())
		{
			OutPlayers.AddUnique(Driver);
		}
	}

	/** For the visual debugger's input records: false for a source that describes part of an object another source owns (a Verse object's <predicts> vars), so input records are filed once per entity, by the source that owns it. */
	virtual bool RecordsInputsForVD() const
	{
		return true;
	}

	/** Physics bodies this source moves from the game thread, declared FullResim so a replayed write re-records their history instead of being snapped away. */
	virtual void GetPhysicsBodies_GameThread(TArray<FBodyInstance*>& OutBodies) const
	{
	}

	/** For the visual debugger, which files a source's records under a particle: the body to use when none of the bodies the source moves has one. An entity source answers with the first body below its entity (child entities, depth-first); a <predicts> vars source with its entity's own body, else the first below it. Null when there is none. */
	virtual const FBodyInstance* FindRecordsPhysicsBodyForVD() const
	{
		return nullptr;
	}

	/**
	 * For the visual debugger, when this source describes part of an object another tracked source correlates on (a <predicts> vars source
	 * of an entity or its component: the entity's transform_component): that object, so this source's records are filed under that object's
	 * game-thread particle. Null otherwise.
	 */
	virtual const UObject* GetRecordsOwnerObjectForVD() const
	{
		return nullptr;
	}

	/**
	 * For the visual debugger, which draws Body (one this source moves, or the one FindRecordsPhysicsBodyForVD names) on the game-thread track:
	 * the game-thread world pose of what owns Body when it is not a primitive component (an entity source: the mesh_component the body
	 * belongs to, its own or a descendant's). False when this source does not know Body's owner.
	 */
	virtual bool GetBodyOwnerTransformForVD(const FBodyInstance& Body, FTransform& OutWorld) const
	{
		return false;
	}

	/**
	 * For the visual debugger's predicts var records on a server, where the Verse objects that hold <predicts> vars have no source of their own:
	 * Visit each object that belongs to this source's entity and may hold vars (the entity and its components), besides the correlation object.
	 * Nothing by default. A client does not use it, as its objects with vars are sources themselves.
	 */
	virtual void ForEachRelatedObjectForVD(TFunctionRef<void(const UObject&)> Visit) const
	{
	}

	/** Push the current game-thread pose onto every body this source moves, even when unchanged, keeping any pose cache in front of the body coherent; returns the number pushed. */
	virtual int32 PushPhysicsBodies_GameThread()
	{
		return 0;
	}

	/** Bring overlap state up to date with the current pose; restores never generate overlaps, so the cache calls this once at head after a resim or snap. */
	virtual void RefreshOverlaps_GameThread()
	{
	}

	/** Name for logs. */
	virtual FString GetDebugName() const
	{
		return FString();
	}
};

/** One object a tracking provider wants tracked this frame; MakeSource runs only when the object is not tracked yet. */
struct FCadenceTrackedCandidate
{
	/** The receive-correlation key, as for UCadenceStateCacheSubsystem::RegisterSource. */
	UObject* CorrelationObject = nullptr;
	TFunction<TSharedRef<ICadenceStateSource>()> MakeSource;
};

/** Supplies the objects a world should track, diffed by the state cache once per outer frame; never offer an object whose body Chaos simulates (the physics resim owns it) or one attached to a parent it is not rewound with. */
class ICadenceTrackingProvider
{
public:
	virtual ~ICadenceTrackingProvider() = default;

	/** Append every object this provider wants tracked right now; called on server and clients alike, so both sides should derive the same set. */
	virtual void GatherTracked_GameThread(UWorld& World, TArray<FCadenceTrackedCandidate>& OutCandidates) = 0;

	/**
	 * A client's predicted code read or wrote Object's state.
	 * A provider may offer Object from its next gather on.
	 */
	virtual void TrackPredictedState_GameThread(UObject& Object)
	{
	}

	/** The state a source for Object would read, for an object no source tracks yet; false when this provider cannot read it. Asked before the predicted write that gets Object tracked lands. */
	virtual bool ReadUntrackedState_GameThread(const UObject& Object, FCadenceBodyState& OutState) const
	{
		return false;
	}

	/**
	 * Render smoothing: where Object is drawn while render offsets fade.
	 * Its world pose with the offset of its own source and of every source it follows composed in.
	 * See UCadenceStateCacheSubsystem::GetVisualOffset.
	 * Object need not be tracked: one that follows a tracked object is drawn with it.
	 * False when the provider does not know Object or no offset reaches it.
	 */
	virtual bool GetRenderTransform_GameThread(const UObject& Object, FTransform& OutWorld) const
	{
		return false;
	}
};

/** Lifetime counters of the compares and corrections a world's state cache made, read into FCadenceAnalyticsSnapshot. */
struct FCadenceStateCacheCounters
{
	/** Transform compares of a predicted source (a played-back source is no prediction to judge) and those past the mispredict thresholds, before any forced-resim override. */
	uint64 NumCompares = 0;
	uint64 NumAboveThreshold = 0;
	/** Position error over the compares whose source declares position meaningful. */
	uint64 NumPositionCompares = 0;
	double MaxPosErrCm = 0.0;
	double SumPosErrCm = 0.0;

	uint64 NumOpaqueCompares = 0;
	uint64 NumOpaqueMismatches = 0;

	/** Replicated transforms kept aside with no resim of their own until the payload stream was past their frame. */
	uint64 NumReplicationAwaitingPayload = 0;
	/** Of those, the ones queued because the wait ran out before the payload stream reached their frame. */
	uint64 NumReplicationQueuedAfterPayloadWait = 0;

	/** Corrections dropped because their frame left the state rings, one per target. */
	uint64 NumAgedOutCorrections = 0;
	/** Server states that arrived for a frame older than the oldest capture held, so the head took them with nothing to resim: a stream of them is data arriving late or a clock that moved. */
	uint64 NumPastHistoryArrivals = 0;
	/** Of those, the var payloads (opaque states). */
	uint64 NumPastHistoryOpaqueArrivals = 0;
	uint64 NumVisualSnaps = 0;
	/** Captures a coalesced resim marked stale though a server state or a timeout correction had landed in them: a group stepped across a boundary, which the group cut prevents. */
	uint64 NumBoundaryCapturesMarkedStale = 0;
	/** Rewinds not queued because every capture at or before the target's frame was one a coalesced resim stepped over, or the source has no slot at the one that was not: the landed state waits in its slot for the next. */
	uint64 NumRewindsSkippedStaleHistory = 0;
	/** Captures a coalesced step passed over that were given interpolated predictions and so stayed usable, and the source slots written for them (InterpolateFoldedCaptures). */
	uint64 NumCapturesInterpolated = 0;
	uint64 NumSlotsInterpolated = 0;
	/** Landings judged after alignment against the vars a coalesced step blended at their capture (cadence.Resim.Coalescing.InterpolatedOpaque 3). */
	uint64 NumOpaqueJudgedAgainstBlend = 0;
	/** Input edges noted per player per forward frame under the variable frame (MarkInputEdgeFrame), so a coalesced resim that re-fires the player starts a step there. */
	uint64 NumInputEdgeBoundaries = 0;
};

/** Per-world GT frame-indexed cache of tracked objects' predicted state, state-side counterpart to the input ledger (UCadenceInputSubsystem); per-source ring keyed by Cadence sim frame, captured once per fixed sub-tick (post World->Tick); on authoritative state compares the cached prediction at the matching frame and queues a GT resim on divergence; bodies Chaos simulates are not sources (the physics resim rewinds them); only while Cadence runs. */
UCLASS(MinimalAPI)
class UCadenceStateCacheSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	/** The active state cache for World, or nullptr when Cadence is disabled / World has none. Game thread. */
	static CADENCE_API UCadenceStateCacheSubsystem* GetActiveFor(const UWorld* World);

	/** Register a tracked source; Object is the receive-correlation key (what stamps and receives the replicated state: an actor, or an entity's transform component); refuses an attached source; returns SourceId or INDEX_NONE; during a resim the id is returned at once and the source joins when the resim ends; GT. */
	CADENCE_API int32 RegisterSource(TSharedRef<ICadenceStateSource> Source, UObject* Object);

	/** Register an actor through the built-in provider (transform read straight off the actor); the actor is both source and correlation key; returns SourceId or INDEX_NONE; GT. Refuses an autonomous proxy on its owning client: that client gets no replicated movement for it and Cadence sends no state itself, so such an actor needs a source of its own (RegisterSource) whose server states the caller hands to TryConsumeAuthoritativeState. */
	CADENCE_API int32 RegisterActorSource(AActor* Actor);

	/** Unregister a source (drops its ring + correlation entry); during a resim it is removed when the resim ends. Game thread. */
	CADENCE_API void UnregisterSource(int32 SourceId);

	/** Add a provider whose candidates SyncTrackedObjects tracks; the caller owns it and removes it before destroying it; GT. */
	CADENCE_API void AddTrackingProvider(ICadenceTrackingProvider* Provider);

	/** Remove a provider and untrack every object it supplied; GT. */
	CADENCE_API void RemoveTrackingProvider(ICadenceTrackingProvider* Provider);

	/**
	 * Client: predicted code read or wrote Object's state (IReplicatedMovementHandler::TrackPredictedState).
	 * A write marks the source as written by prediction at this frame,
	 * held for an object with no source yet until one registers.
	 * An add is a write that created Object: its source registers with the default state in every capture up to this frame
	 * and as its last real state, so a rewind to before the add and a timeout correction both put that state back.
	 * Written again before it registers, the source asks for one replay from the add, which records the captures taken since.
	 * Every tracking provider hears of the access and may track Object from the next sync on; GT.
	 * Returns false when the access was not tracked: a null Object, or a read while cadence.StateCache.TrackPredictedReads is off.
	 */
	CADENCE_API bool TrackPredictedState(UObject* Object, IReplicatedMovementHandler::EPredictedAccess Access);

	/** Diff every provider's candidates against what they tracked before: register new ones, unregister vanished ones; explicit RegisterSource registrations are never diffed away; once per outer frame before the sub-ticks; GT. */
	CADENCE_API void SyncTrackedObjects();

	/** An object to track turned up since the last sync, one a provider's next gather will offer: the driver syncs again before the frame's capture, so a resim in that frame finds the object tracked. GT. */
	CADENCE_API void RequestTrackingSync();
	/** SyncTrackedObjects when RequestTrackingSync asked for it since the last sync. GT. */
	CADENCE_API void SyncTrackedObjectsIfRequested();

	/** Set by both resim drivers around a replay; registry changes made meanwhile are queued and applied when it clears, so no rewind loop holds a dangling source or slot. */
	CADENCE_API void SetResimInProgress(bool bInProgress);
	bool IsResimInProgress() const
	{
		return bResimInProgress;
	}

	/** Slots of every per-source ring, from the history budget latched at engage. */
	CADENCE_API int32 GetRingCapacity() const;
	/** Slots of the frame-keyed records (the clock metas), from the same budget; what a per-frame cache beside this one sizes itself by. */
	CADENCE_API int32 GetFrameRecordCapacity() const;
	/** Seconds between the oldest and the newest clock the frame metas still hold: how much history the variable frame can rewind through right now. */
	CADENCE_API double GetHistoryHeldSeconds() const;

	/** Capture every registered source's current state into slot CadenceFrame, the frame it is the starting state of (as in FRewindData), at simulation instant SlotInstantSeconds, which the capture points space under the variable frame: once per Cadence frame, after World->Tick of frame CadenceFrame - 1. Game thread. */
	CADENCE_API void CaptureFrame(uint64 CadenceFrame, double SlotInstantSeconds);
	/** The capture a server state mapped to LocalFrame lands in: the earliest capture at or past it, LocalFrame itself when none is held. GT. */
	CADENCE_API uint64 SnapToCaptureFrame(uint64 LocalFrame) const;

	/** The first capture after FromFrame and at or before ToFrame where a var payload or a timeout-corrected state landed for any source, or an input edge fired, Max when none did: a coalesced resim ends its group before it. GT. */
	CADENCE_API uint64 FirstBoundaryFrameAfter(uint64 FromFrame, uint64 ToFrame) const;
	/** The first capture after FromFrame and at or before ToFrame where a misprediction-timeout correction landed, Max when none did: a coalesced group ends before it. GT. */
	CADENCE_API uint64 FirstTimeoutBoundaryFrameAfter(uint64 FromFrame, uint64 ToFrame) const;
	/** A press or a release of SourcePlayerId (INDEX_NONE: the local player) fired in Frame's forward input dispatch: a coalesced group that re-fires that player ends before Frame and the edge starts the next step, where a handler that sets its state on the edge integrates from it as the server's frame did; kept for a frame whose clock is not written yet; nothing under the fixed tick, whose resims never coalesce. GT. */
	CADENCE_API void MarkInputEdgeFrame(uint64 Frame, int32 SourcePlayerId);
	/** The first frame after FromFrame and at or before ToFrame where the local player (bOwnerResimulated) or one of ResimulatedRemoteIds fired a press or a release, Max when none did: a coalesced group ends before it. GT. */
	CADENCE_API uint64 FirstInputEdgeFrameAfter(uint64 FromFrame, uint64 ToFrame, bool bOwnerResimulated, TConstArrayView<int32> ResimulatedRemoteIds) const;

	/** Marks the captures from FirstFrame to LastFrame as stepped over by a coalesced resim: their predictions are not recomputed, so a state landing there is applied as diverged and no resim rewinds to them. GT. */
	CADENCE_API void MarkCapturesStale(uint64 FirstFrame, uint64 LastFrame);
	/** Whether Frame's capture was stepped over by a coalesced resim and not recaptured since; for the specs. GT. */
	CADENCE_API bool IsCaptureStale(uint64 Frame) const;
	/** The newest capture at or before Frame that no coalesced resim stepped over, or MAX_uint64 when none is held. GT. */
	CADENCE_API uint64 FreshFrameAtOrBefore(uint64 Frame) const;

	/** A summary between Start and End at Alpha in 0..1: position, scale and velocities linear, rotation along the short arc, the sleeping flag Start's. */
	CADENCE_API static FCadenceBodyState InterpolateBodyState(const FCadenceBodyState& Start, const FCadenceBodyState& End, double Alpha);

	/** Before a coalesced step over FirstFrame up to the frame before EndCaptureFrame: remembers each recomputed object's state, the start the captures the step passes over are interpolated from, what the capture at EndCaptureFrame holds of its opaque state before the recapture, the objects the resim plays back, and the captures of the span that are stale already. */
	CADENCE_API void BeginFoldedGroup(const TArray<UObject*>& Objects, uint64 FirstFrame, uint64 EndCaptureFrame);

	/** After that step and before the recapture at its end: every capture in (FirstFrame, LastFrame] gets, for each remembered object, the summary interpolated by recorded time (FrameDtOf per frame) between the start and the object's state now where its slot's summary is a prediction, and its opaque state kept or taken from the start (cadence.Resim.Coalescing.InterpolatedOpaque) where that is a prediction, with the source's blend between the start and its state now kept beside a start for the judge; a channel that holds a landed state keeps it, and a played-back object's ring is left as it is. A capture so written is no longer stale, unless it holds a predicted slot of an object that could not be read at the step's start or that was played back then and has taken a predicted write since, or was stale before the step and holds a slot of a tracked source the step left out. */
	CADENCE_API void InterpolateFoldedCaptures(uint64 FirstFrame, uint64 LastFrame, TFunctionRef<double(uint64)> FrameDtOf);
	/** At the start of a resim that may coalesce: remembers the objects it corrects (Targets), whose forward-pass opaque state no folded capture keeps unverified, and returns the frames in (RewindFrame, HeadFrame] whose capture holds the newest landed summary or opaque state of one whose target was queued for a server state, not for a corrected input, ascending: a coalesced group ends before each so the recapture there restores it. bContinues is a later slice of a ResimSpread: what the earlier slices took off the forward pass or left back on it stays so, and only the targets that joined since the last slice (FCadenceGTResimTarget::bJoinedSinceLastSlice) are entered. GT. */
	CADENCE_API void BeginCoalescedResim(TConstArrayView<FCadenceGTResimTarget> Targets, uint64 RewindFrame, uint64 HeadFrame, TArray<uint64, TInlineAllocator<8>>& OutNewestLandedFrames, bool bContinues = false);
	/** Whether a resim can start from Frame's capture: one is held there and no coalesced step left it stale. A slice of a ResimSpread only ends on such a frame. A source the slices left out so far holds its forward capture there and joins the resim from it, as any source no divergence names does. GT. */
	CADENCE_API bool IsResumableFrame(uint64 Frame) const;
	/** The frame of the last capture held at or before Frame, Max when there is none. GT. */
	CADENCE_API uint64 CaptureFrameAtOrBefore(uint64 Frame) const;
	/** Counts the times the history was emptied and started over (a budget relatch, an engagement change): a ResimSpread in flight across one has no slot to resume from. */
	uint32 GetHistoryGeneration() const
	{
		return HistoryGeneration;
	}
	/** The sources that held a slot at the frame the last RewindAllToFrame rewound to and refused the restore: such a source takes no restore just now, so a resim that left it out could not put it back either. */
	int32 GetNumRestoresRefusedByLastRewind() const
	{
		return NumRestoresRefusedByLastRewind;
	}
	/** The largest lag behind the newest capture, in frames, of any server state that landed in the last 64 to 128 frames: how far behind the head states still land, for the stats. GT. */
	uint64 RecentLandingLagFrames() const { return FMath::Max(LandingLagMaxCurrent, LandingLagMaxPrevious); }

	/** Whether a rewind to Frame restores Object: it is tracked, valid and unattached, and holds a slot at that capture, a played-back source one at or before it. GT. */
	CADENCE_API bool HoldsSlotAtFrame(const UObject* Object, uint64 Frame) const;
	/** True if Object is a registered Cadence-tracked source's correlation object. */
	CADENCE_API bool IsTracked(const UObject* Object) const;
	/** Whether Object is tracked through this very source: an explicit registration replaces a provider's source without telling the provider. GT. */
	CADENCE_API bool IsTrackedBy(const UObject* Object, const ICadenceStateSource& Source) const;

	/**
	 * Client receive for a tracked object with a cached slot at the matching local frame.
	 * The authoritative state always stomps that slot and marks it authoritative.
	 * Only a divergence above threshold also queues a GT resim.
	 * Returns TRUE so the caller keeps local state.
	 * FALSE when disabled, not tracked, unstamped or nothing cached, so the stock apply runs.
	 * TRUE all the same for a payload copy older than a frame the object already holds, dropped.
	 * FALSE also for a source nothing in the replay writes (ICadenceStateSource::HasPredictedWriteSince_GameThread
	 * false over the ring): the server's state is recorded for replays and the stock apply moves the object at head.
	 * Location/Rotation/Scale in the source's own space,
	 * null pointers for fields the channel does not carry, AngularVelocity in radians/s; GT.
	 * Channel is how the state arrived:
	 * a payload copy of a frame replication already delivered is dropped as an older arrival is.
	 */
	CADENCE_API bool TryConsumeAuthoritativeState(const UObject* Object, int32 ServerFrame, const FVector& Location, const FQuat& Rotation,
		const FVector* Scale, const FVector* LinearVelocity, const FVector* AngularVelocity, const bool* bSleeping,
		IReplicatedMovementHandler::EChannel Channel = IReplicatedMovementHandler::EChannel::Replication);

	/**
	 * Client: what a tracked source's state is relative to changed on the server at ServerFrame.
	 * Replication has just put the new dependent in place.
	 * The captures from the one that frame lands in on take the dependent in place.
	 * A replicated state that lands under another dependent than its capture recorded does the same.
	 * No state comes with it and no resim is queued: the next replay reads those frames against the dependent the server had.
	 * Nothing for an untracked object, an unstamped change or a frame no capture maps to yet; GT.
	 */
	CADENCE_API void ConsumeAuthoritativeDependentChange(const UObject* Object, int32 ServerFrame);

	/** Client receive of a tracked source's authoritative opaque state at LocalFrame (state a source caches beyond the summary, such as Verse <predicts> vars): compared with the cached prediction through the source, written into the slot and marked authoritative, and a divergence queues a GT resim. Returns FALSE when client prediction is off (cadence.ClientPrediction), the object is not tracked or nothing is cached at that frame, so the caller applies the state itself. GT. */
	CADENCE_API bool TryConsumeAuthoritativeOpaqueState(const UObject* Object, uint64 LocalFrame, TConstArrayView<uint8> Bytes, int64 ServerStamp = INDEX_NONE);

	/** The opaque state cached for Object at LocalFrame, predicted or authoritative, or false when there is none. GT. */
	CADENCE_API bool ReadOpaqueState(const UObject* Object, uint64 LocalFrame, TArray<uint8>& OutBytes) const;
	/** The slot's opaque bytes as recorded, stale or not: a source the resim does not recompute (the local pawn's pose) reads its own record here, and the viewer shows what was recorded. GT. */
	CADENCE_API bool ReadRecordedOpaqueState(const UObject* Object, uint64 LocalFrame, TArray<uint8>& OutBytes) const;

	/** The summary and opaque state cached for Object at LocalFrame, predicted or authoritative, or false when the slot holds nothing at that frame. GT. */
	CADENCE_API bool ReadCapturedState(const UObject* Object, uint64 LocalFrame, FCadenceSourceState& OutState) const;

	/**
	 * Lets Object's source revise what it captured, newest slot first, the live slot included, until Revise returns false.
	 * A summary or opaque state the server landed stays the server's. The slot is looked up again after each call. GT.
	 */
	CADENCE_API void ReviseCapturedStates(const UObject* Object, TFunctionRef<bool(uint64 Frame, FCadenceSourceState& State)> Revise);

	/** Render smoothing: read what every drawing source shows before a correction, so the jump the correction makes can be faded out of view instead of snapping. */
	CADENCE_API void BeginVisualCorrection();

	/** Render smoothing: after the correction, the difference between what was shown and what is now simulated becomes a render-only offset that decays by cadence.RenderSmoothing.*; an offset below cadence.RenderSmoothing.MinError* or above MaxErrorCm is dropped and the source shows its state at once. */
	CADENCE_API void EndVisualCorrection();

	/** Render smoothing: age every render offset by DeltaSeconds and push what remains, clearing those that have faded; once per frame on the client. */
	CADENCE_API void DecayVisualOffsets(float DeltaSeconds);

	/**
	 * Render smoothing: what remains of the render offset Object's source shows.
	 * A translation and a rotation about the drawn pose and a difference added to the scale, in the space of the source's GetVisualLocalTransform_GameThread.
	 * False when Object is not tracked or its source shows none.
	 * GT.
	 */
	CADENCE_API bool GetVisualOffset(const UObject* Object, FVector& OutTranslation, FQuat& OutRotation, FVector& OutScale) const;

	/**
	 * Render smoothing: where Object is drawn when that is not where it is simulated.
	 * Its world pose with the render offset of its own source and of every source it follows composed in, as a tracking provider resolves them.
	 * Object need not be tracked.
	 * False, with OutWorld not written, while no offset fades or none reaches Object.
	 * GT.
	 */
	CADENCE_API bool GetRenderTransform(const UObject* Object, FTransform& OutWorld) const;

	/** Map a server frame onto this client's slot: ServerFrame minus the tick offset under fixed sub-ticks; under the variable frame the earliest slot whose stamp is at or past it, the live slot when it is past every recorded one, or with bAtOrBefore the newest slot whose stamp is at or before it, none when every held clock is past it. False when no mapping exists yet. GT. */
	CADENCE_API bool MapServerFrameToLocal(int64 ServerFrame, uint64& OutLocalFrame, bool bAtOrBefore = false) const;

	/** Variable frame: record Frame's clock, keeping any authoritative stamp already noted for it. GT. */
	CADENCE_API void SetFrameMeta(uint64 Frame, const FCadenceFrameMeta& Meta);
	/** Moves the held frames' server clocks and the stamps noted on them by Delta steps when the network physics tick offset moves, so the history reads under the current offset as the fixed tick's does. GT. */
	CADENCE_API void ShiftFrameStamps(int64 Delta);

	/** The clock recorded for Frame, or null. GT. */
	CADENCE_API const FCadenceFrameMeta* FindFrameMeta(uint64 Frame) const;

	/** Remember which server frame's state was consumed into LocalFrame, so the alignment step knows the instant it starts from. GT. */
	CADENCE_API void NoteAuthoritativeStamp(uint64 LocalFrame, int64 ServerFrame);

	/** The same for the server state consumed into Object's slot, so an alignment step aligns each source from its own instant when two server frames land in one slot. GT. */
	CADENCE_API void NoteAuthoritativeStamp(const UObject* Object, uint64 LocalFrame, int64 ServerFrame);

	/**
	 * The <predicts> payload stream has reached ServerFrame, with or without a state for any object:
	 * a replicated transform whose copy travels along the payload has its resim queued once the stream reaches its frame.
	 * Each call also shows the stream alive: a transform that waits is queued on its own only once no payload has come for cadence.VariableFrame.TransformWaitsForPayloadSeconds. GT.
	 */
	CADENCE_API void NotePayloadServerFrame(int64 ServerFrame);

	/** Tracked objects whose slot at Frame holds authoritative state, summary or opaque, and the stamp each was consumed with (INDEX_NONE where none was noted). GT. */
	CADENCE_API void GetAuthoritativeObjectsAtFrame(uint64 Frame, TArray<UObject*>& OutObjects, TArray<int64>* OutStamps = nullptr, TArray<bool>* OutAlignsNothing = nullptr) const;

	/** Keeps the client-predicted part of the slot at Frame for each of MovedObjects across the alignment step; a source the rewind left alone keeps its live state. GT. */
	CADENCE_API void SavePredictedOpaqueForAlignment(uint64 Frame, TConstArrayView<UObject*> MovedObjects);

	/** Put back what SavePredictedOpaqueForAlignment kept, after the alignment step. GT. */
	CADENCE_API void RestorePredictedOpaqueAfterAlignment();

	/** Reads each tracked object's live state through its source into OutStates, for RestoreLiveStates to put back after an alignment step segment that must not move them. GT. */
	CADENCE_API void SaveLiveStates(TConstArrayView<UObject*> Objects, TArray<FCadenceLiveState>& OutStates) const;

	/** Puts back what SaveLiveStates read, through each source. GT. */
	CADENCE_API void RestoreLiveStates(TConstArrayView<FCadenceLiveState> States);
	/** RestoreLiveStates for each source the resim did not attach meanwhile, each told it was rewound, then one overlap refresh of those objects: for what a resim puts back once it is done. GT. */
	CADENCE_API void RestoreLiveStatesAtHead(TConstArrayView<FCadenceLiveState> States);
	/** SaveLiveStates for every tracked, valid, unattached source whose object is not among Objects: what a resim's rewind left out, which the handlers and input it runs move all the same, is put back afterwards; what another handler read of it meanwhile stands. GT. */
	CADENCE_API void SaveLiveStatesOfSourcesNotIn(const TSet<const UObject*>& Objects, TArray<FCadenceLiveState>& OutStates) const;

	/** What Object's slot at Frame holds of server state and the prediction it replaced; false if untracked or not at Frame. GT. */
	CADENCE_API bool ReadAuthoritativeSlot(const UObject* Object, uint64 Frame, FCadenceAuthoritativeSlot& OutSlot) const;
	/** Judges Object's opaque state at Frame after the alignment step aligned it: the live state against the prediction the landing replaced, through the source; the verdict replaces the slot's bOpaqueMatched. Unset without a kept prediction, for a timeout-corrected slot, or when the source has nothing to read. GT. */
	CADENCE_API TOptional<bool> JudgeAlignedOpaqueState(const UObject* Object, uint64 Frame, double FractionTolerance, FString* OutDifferences = nullptr);
	/** FromClientState alignment: the capture a resim for the states received at TargetFrame's capture starts from, the fresh capture before it; TargetFrame itself when its capture holds no received state of a recomputed source, or, with bOutNoCaptureBefore set, when it holds one and no capture before it is fresh, at or past OldestRestorableFrame and holding every object TargetFrame's holds. GT. */
	CADENCE_API uint64 FindFromClientStateResimStartFrame(uint64 TargetFrame, uint64 OldestRestorableFrame, bool& bOutNoCaptureBefore) const;
	/** FromClientState alignment: the received states a resim step over FirstFrame..LastFrame applies, those of the capture the step ends in or the first after it whose server instant lies in the step's span (StartInstant, EndInstant], in steps, ordered by instant; an instant outside the frames that capture stands for, or more than MaxGapSteps before it, is taken to the nearer end, and without a span (bSpanKnown false, the frames' clocks unstamped) every state of the capture the step ends in to its end. GT. */
	CADENCE_API void GetLandedStatesForStep(uint64 FirstFrame, uint64 LastFrame, bool bSpanKnown, double StartInstant, double EndInstant, double MaxGapSteps, TArray<FCadenceLandedState>& OutStates);
	/** FromClientState alignment: puts the server's summary and opaque state CaptureFrame's capture received for Object onto its source, the capture's dependent first as a rewind to it would, a channel the server did not send left as it is; false when it holds none or the source is attached. GT. */
	CADENCE_API bool ApplyLandedState(const UObject* Object, uint64 CaptureFrame, uint64 LiveSlotFrame);
	/** FromClientState alignment: Object's own summary at the instant of the server state CaptureFrame's capture received for it, read between the client's side of that capture, at EndInstant, and of the capture just before it, BeforeFrame's, at StartInstant (instants in steps); a state the resim would apply at the capture's instant (see GetLandedStatesForStep) reads there. False unless the two are neighbouring captures that both hold the client's state of the object. GT. */
	CADENCE_API bool ReadClientSummaryAtLandedInstant(const UObject* Object, uint64 BeforeFrame, uint64 CaptureFrame, double StartInstant, double EndInstant, double MaxGapSteps, FCadenceBodyState& OutClient) const;
	/** FromClientState alignment: judges the opaque state CaptureFrame's capture received for Object against the client's own at the server's instant, read between the same two captures as the source interpolates it (ICadenceStateSource::InterpolateOpaqueState_GameThread), within FractionTolerance of the server's move per step; the slot's bOpaqueMatched keeps the landing's verdict. Unset where JudgeAlignedOpaqueState is, or without the two captures. GT. */
	CADENCE_API TOptional<bool> CompareOpaqueAtLandedInstant(const UObject* Object, uint64 BeforeFrame, uint64 CaptureFrame, double StartInstant, double EndInstant, double MaxGapSteps, double FractionTolerance, FString* OutDifferences = nullptr);
	/** FromClientState alignment: judges Object's live opaque state against the one CaptureFrame's capture received, both at the server's instant, through the source: within FractionTolerance of the server's move per step where the source judges floats so, else as OpaqueStatesMatch_GameThread; the verdict replaces the slot's bOpaqueMatched. Unset when the capture received none. GT. */
	CADENCE_API TOptional<bool> CompareOpaqueAtServerInstant(const UObject* Object, uint64 CaptureFrame, double FractionTolerance, FString* OutDifferences = nullptr);
	/** Whether cadence.StateCache.Debug.ForceMispredict is on: every server state then drives its resim, which no judge may skip. */
	CADENCE_API static bool ForcesMispredicts();
	/** The summary Object's slot at Frame holds, predicted or authoritative; false if untracked or not at Frame. GT. */
	CADENCE_API bool ReadCachedState(const UObject* Object, uint64 Frame, FCadenceBodyState& OutState) const;
	/** Adds the bytes the cache owns by structure: slots, their opaque bytes, frame metas, pending resims, the registry. */
	CADENCE_API void GetMemoryFootprint(UE::Cadence::FCadenceMemoryFootprint& OutFootprint) const;

	/** Object's current state as its source reads it; false when the object is not tracked or not readable. GT. */
	CADENCE_API bool ReadCurrentState(const UObject* Object, FCadenceBodyState& OutState) const;

	/** Puts Objects back on their prediction at Frame: what a server summary replaced, else the slot's state. GT. */
	CADENCE_API void RestorePredictedAtFrame(uint64 Frame, TConstArrayView<UObject*> Objects);

	/** Puts every tracked object with a slot at Frame back on what the forward pass left there: the prediction a landed state replaced, summary and opaque alike, else the slot's own state; a played-back source its own capture. For a slice of a ResimSpread that ends short of the head; the restored objects' overlaps are refreshed once all stand there. False when a source refused its restore or holds no slot there and so still stands where the slice left it. GT. */
	CADENCE_API bool RestoreForwardStateAtFrame(uint64 Frame);
	/** Whether RestoreForwardStateAtFrame would put every source it restores back: the capture at Frame holds a slot for each tracked, valid, unattached one. A resimulated frame runs every handler, so with a source that capture does not hold no resim may end short of the head. GT. */
	CADENCE_API bool CanRestoreForwardStateAtFrame(uint64 Frame) const;

	/** Every valid, unattached tracked object's current state, in each source's own space. */
	CADENCE_API void ReadTrackedStates(TArray<FCadenceTrackedState>& OutStates) const;

	/** Move the queued game-thread resim requests out (one per object, at its earliest diverged frame) and clear them. */
	CADENCE_API void TakePendingGTResims(TArray<FCadenceGTResimTarget>& OutTargets);

	/** Drop every queued GT resim request without replaying: frames where nothing consumes queue (capture+compare run when Cadence enabled, replay driver switchable independently); without this queue grows whole session, frames age out of rings, first driver-on rewind goes to unrestorable frame. A replicated transform that waits for the payload stream was left to one of those resims: each object's newest goes to its source, unless a newer write of the object has come since. */
	CADENCE_API void DiscardPendingGTResims();

	/** Take every queued request older than OldestRestorableFrame off the queue, since no rewind could honour it; a source with a real state is corrected at LiveFrame (head + 1) from it instead, unless the request was queued to record captures, and the rest is dropped with a Warning; returns the count taken off. */
	CADENCE_API int32 AgeOutPendingGTResims(uint64 OldestRestorableFrame, uint64 LiveFrame);

	/** Client, after the frame's capture: while the server stays silent about a source past its time limit and the prediction has differed from the last server state the whole time, that state is delivered again as a received one would be: at the newest capture the server is known past, resimulated from there, or at the head for a source a resim plays back; returns the count queued (cadence.StateCache.MispredictTimeout.Enable). */
	CADENCE_API int32 CorrectTimedOutPredictions(uint64 HeadFrame);

	/** Client: a server state the cache did not land (no frame for it, no source yet, or declined) is still the server's newest, which the stock path applies: it becomes the source's last real state where it has one, and the state kept for an object whose source has not registered yet. GT. */
	CADENCE_API void NoteUnlandedServerState(const UObject* Object, const FCadenceBodyState* Summary, TConstArrayView<uint8> Opaque);

	/** Oldest frame per-source rings can still restore, given the newest captured slot (the head frame + 1). A rewind request below this cannot be honoured for any object, which bounds how far back a replay may start. */
	CADENCE_API uint64 GetOldestRestorableFrame(uint64 HeadFrame) const;

	/** Earliest queued divergence frame without draining, or INDEX_NONE if none; lets the physics resim driver pull the solver back to the frame the GT is about to rewind to. */
	CADENCE_API int32 PeekEarliestPendingGTResimFrame() const;

	/** Put drained targets back on queue, coalesce per object onto earliest frame; used when a drain cannot honour every target this frame. */
	CADENCE_API void RequeuePendingGTResims(TConstArrayView<FCadenceGTResimTarget> Targets);
	/** RequeuePendingGTResims for targets a resim left unserved at their own frames: one whose capture that resim stepped over rewinds from the recomputed capture before it, and is dropped when its source has no slot there. GT. */
	CADENCE_API void RequeueGTResimsAtFreshCaptures(TConstArrayView<FCadenceGTResimTarget> Targets);

	/** Every tracked object, for the FullResim body declaration (names the whole tracked set because a body is declared for what the driver WILL re-derive); not the replay set (that is RewindAllToFrame's OutRestored). */
	CADENCE_API void GetTrackedObjects(TArray<UObject*>& OutObjects) const;

#if WITH_CHAOS_VISUAL_DEBUGGER
	/** For the visual debugger: Visit with every valid, unattached tracked source and its correlation object, allocating nothing. Visit only reads; it must not change the registry. GT. */
	CADENCE_API void ForEachTrackedSourceForVD(TFunctionRef<void(const ICadenceStateSource& Source, const UObject& Object)> Visit) const;
#endif

	/** Rewind ALL tracked objects to their ring slot at RewindFrame (server state where it landed, else the object's own prediction), so replay resumes from one globally consistent instant; an object with no cached entry is left alone and reported in OutSkipped; OutRestored is the set that travelled back, which the caller must replay, NOT the full tracked set.
	 * OutRestored keeps the tracked order, parents before children, the order replay, re-capture and re-assert walk.
	 * At LiveSlotFrame, the slot the head frame left, a played-back source is restored from its own capture:
	 * the head is the stock path's.
	 * View ClientAtCapture restores, where the server's state landed, the client's own state at the capture's instant in its place. */
	CADENCE_API void RewindAllToFrame(uint64 RewindFrame, TArray<UObject*>& OutRestored, TArray<UObject*>& OutSkipped, uint64 LiveSlotFrame = TNumericLimits<uint64>::Max(), ECadenceCaptureView View = ECadenceCaptureView::ServerWhereLanded);

	/** An input misprediction: queue a GT resim from LocalFrame for every source Driver drives that has a cached slot there, so the replay re-derives what followed from the corrected input; returns the count queued. */
	CADENCE_API int32 QueueResimForDriver(const APlayerState* Driver, uint64 LocalFrame);

	/** Players whose input drives any of Objects (see ICadenceStateSource::GetDrivingPlayers_GameThread); each once. */
	CADENCE_API void GetDrivingPlayers(TConstArrayView<UObject*> Objects, TArray<const APlayerState*>& OutPlayers) const;

	/** Bodies the given tracked objects move (see ICadenceStateSource::GetPhysicsBodies_GameThread); each once. */
	CADENCE_API void GetPhysicsBodies(TConstArrayView<UObject*> Objects, TArray<FBodyInstance*>& OutBodies) const;

	/** Force-push each given tracked object's pose onto its bodies; returns the number of bodies pushed. */
	CADENCE_API int32 PushPhysicsBodies(TConstArrayView<UObject*> Objects);

	/**
	 * Re-capture given objects' state into rings at Frame, replacing the superseded prediction.
	 * An authoritative slot keeps the server's summary
	 * and the object is restored to it instead, so later frames continue from server state.
	 * A source nothing in the replay writes is played back instead:
	 * the object is restored to its landed history and the slot kept.
	 * Takes the replayed set explicitly, so an object the rewind could not restore keeps its slot.
	 * At LiveSlotFrame, the slot the head frame left, a played-back source is restored from its own capture:
	 * the head is the stock path's.
	 * View ClientAtCapture records, where the server's state landed, the resim's state as the client's own at the capture's instant
	 * and leaves the object on it: the resim applied the server's state at the server's instant already.
	 */
	CADENCE_API void RecaptureFrame(uint64 Frame, const TArray<UObject*>& Objects, uint64 LiveSlotFrame = TNumericLimits<uint64>::Max(), ECadenceCaptureView View = ECadenceCaptureView::ServerWhereLanded);

	/** A resim that restores the server's state where it landed goes on from Frame for Objects: the predictions kept at those landings are no longer the client's own state at that capture, which a FromClientState rewind reads. */
	CADENCE_API void NoteResimFromLandedSlots(uint64 Frame, TConstArrayView<UObject*> Objects);

	/** Bring each given tracked object's overlap state up to date with its current pose (see ICadenceStateSource::RefreshOverlaps_GameThread). */
	CADENCE_API void RefreshOverlaps(TConstArrayView<UObject*> Objects);

	const FCadenceStateCacheCounters& GetCounters() const
	{
		return Counters;
	}

protected:
	//~ Begin USubsystem / UWorldSubsystem interface
	CADENCE_API virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	CADENCE_API virtual void PostInitialize() override;
	CADENCE_API virtual void Deinitialize() override;
	//~ End interface

private:
	/** One ring slot: the sim frame it holds (Max = empty) plus the state that frame starts from, captured at the end of the frame before. Authoritative once the server's state for that frame stomped the summary. */
	struct FStateFrameEntry
	{
		uint64 Frame = TNumericLimits<uint64>::Max();
		FCadenceSourceState State;

		/** Where the summary came from: the client's prediction until a server state stomps it, received or copied in by the misprediction timeout. */
		ECadenceProvenance SummaryProvenance = ECadenceProvenance::Predicted;
		/** The authoritative summary differed from the prediction it replaced (or the resim was forced), or a timeout correction replaced it: the landing queued a correction, which a later landing that matched the slot does not clear; a recapture or the timeout correction's clearing does. */
		bool bSummaryDiverged = false;

		/**
		 * The same for the opaque blob.
		 * Once it is the server's (TryConsumeAuthoritativeOpaqueState), a replay restores it instead of recapturing it.
		 */
		ECadenceProvenance OpaqueProvenance = ECadenceProvenance::Predicted;

		/** The prediction an authoritative summary replaced, for the compare after alignment; unset without one. */
		TOptional<FCadenceBodyState> PredictedSummary;

		/** The prediction's opaque bytes an authoritative or timeout-corrected state replaced, for the judge after alignment and the restore on a skip; unset when none did. */
		TOptional<TArray<uint8>> PredictedOpaque;

		/** In a capture a coalesced step passed over, the opaque state its source blended between the step's start and end at the capture's instant: what a landing here is compared and judged against in place of the start the slot holds, never restored. Set only by such a step; a rewrite of the slot's predicted state or a landing on a timeout correction drops it. */
		TOptional<TArray<uint8>> FoldedJudgeOpaque;

		/** Whether the authoritative opaque state matched the prediction it replaced: the landing's byte compare until the judge after alignment replaces it. */
		bool bOpaqueMatched = true;
		/** A resim that restores the server's state where it landed has passed this capture since the prediction of that channel was kept: the client's own state here is the slot's, which a FromClientState rewind then starts from. */
		bool bPredictedSummaryCorrected = false;
		bool bPredictedOpaqueCorrected = false;
		/** The fields the channel carried when the summary landed, None when the landing did not say: a FromClientState step that applies the state at the server's instant leaves the others as the resim has them. */
		ECadenceStateFields SummaryCarried = ECadenceStateFields::None;
		/** The summary is a replicated state older than the frames this capture stands for, landed here because no resim starts before the payload it is queued with: the alignment step integrates it from its own stamp. */
		bool bSummaryBeforeSpan = false;

		/** The stamp of the server state this slot holds for the source, the last consumed; INDEX_NONE while it holds prediction only. */
		int64 AuthoritativeStamp = INDEX_NONE;

		/**
		 * The server frame the received summary arrived under, as the wire carried it: the write's order.
		 * AuthoritativeStamp is its place on the local timeline and follows an offset move (ShiftFrameStamps).
		 * This does not.
		 */
		int32 SummaryServerFrame = INDEX_NONE;
		/** The server frame the opaque state arrived under, as the wire carried it, INDEX_NONE when the landing did not say: the order the server sent its states in, which a move of the tick offset leaves alone. */
		int32 OpaqueServerFrame = INDEX_NONE;
		/** The order the summary's server state arrived in among all of them (0 = none): what tells a later write of one stamp from an earlier one. */
		uint64 SummaryArrivalSerial = 0;
	};

	/** The dependent a capture read, with the capture it belongs to. */
	struct FDependentTransform : FCadenceDependentTransform
	{
		/** The capture's frame, Max while the entry is no capture's. */
		uint64 Frame = TNumericLimits<uint64>::Max();
		/** False where the source named no dependent at the capture: the dependent's fields hold nothing then. */
		bool bNamed = false;
	};

	/** Per source: one slot per capture point, indexed by the point's ordinal; a slot is that point's when its Frame is the point's capture frame. */
	struct FSourceRing
	{
		TArray<FStateFrameEntry> Slots;

		/**
		 * The dependent each capture read, indexed like Slots: an entry is a capture's when its Frame is the capture's.
		 * Empty until the source names a dependent, so a source that names none allocates nothing.
		 * The captures the source holds from before are entered then, as naming none.
		 */
		TArray<FDependentTransform> DependentTransforms;

		/** True once any slot in this ring has received a landed server summary since the last ring reset, so FindPlaybackSlot can skip scanning empty history. */
		bool bHasLandedSummary = false;
	};

	/** A registered source: its provider + its ring. */
	struct FRegisteredSource
	{
		TSharedPtr<ICadenceStateSource> Source;
		FSourceRing Ring;

		/** Set while source skipped because actor became attached: exists so skip logs transitions once each not once per frame (registration refuses already-attached actor outright, this covers runtime attachment). */
		bool bSkippedForAttachment = false;

		/** Registered with a correlation object: compared, rewound and resimulated (TrackedObjectsById holds the object). */
		bool bTracked = false;

		/** A payload copy of this source's summary has arrived, so a replicated copy of a newer write is kept aside until the payload stream is past its frame. */
		bool bArrivesAlongPayload = false;

		/**
		 * The running replay handed the source a capture's dependent, and the source has not taken its own back yet.
		 * False outside a replay.
		 */
		bool bDependentTransformRestored = false;

		/** The newest server summary and opaque state known for this source, with the slots they landed in: the last received, and before any, at frame 0, the state the source held before predicted code first wrote it, where the source says the server sends its state (SeedServerState); unset otherwise. */
		TOptional<FCadenceBodyState> LastRealSummary;
		uint64 LastRealSummaryFrame = TNumericLimits<uint64>::Max();
		/** The server frame LastRealSummary arrived under; INDEX_NONE when its landing did not say. */
		int32 LastRealSummaryServerFrame = INDEX_NONE;
		TArray<uint8> LastRealOpaque;
		uint64 LastRealOpaqueFrame = TNumericLimits<uint64>::Max();
		/** The server stamp LastRealOpaque arrived under, whole, since a source can stay silent for longer than 32 bits of it span; INDEX_NONE when its landing did not say. */
		int64 LastRealOpaqueServerFrame = INDEX_NONE;

		/** Eased maxima, in seconds of capture instants, of the newest capture minus the landing capture at arrival and of the time between two arrivals (capped, a longer gap is silence, not an interval): the delivery lag and interval as this client sees them, per channel. */
		struct FArrivalStats
		{
			double LagSeconds = 0.0;
			double GapSeconds = 0.0;
			double LastArrivalSeconds = -1.0;
			uint32 Count = 0;
		};
		FArrivalStats SummaryArrivals;
		FArrivalStats OpaqueArrivals;

		/** Misprediction-timeout corrections since the last real arrival: a source that keeps needing them is written by code the server never runs. */
		int32 TimeoutCorrections = 0;
		/** The warning for a run of them (cadence.StateCache.MispredictTimeout.WarnAfterCorrections) was given for this source. */
		bool bWarnedOfTimeoutCorrectionRun = false;

		/** Per channel, the frame the server's state is taken as known through beyond the last real state: the history slot the last misprediction-timeout correction landed in, or the head a state the cache did not land arrived at. The next correction lands past it and is not due before the time limit has passed it. */
		uint64 LastTimeoutCorrectionSummaryFrame = TNumericLimits<uint64>::Max();
		uint64 LastTimeoutCorrectionOpaqueFrame = TNumericLimits<uint64>::Max();

		/**
		 * Playback of a source nothing in the replay writes:
		 * the latest landed frame the running replay has passed, so the next frame's history needs no ring walk.
		 * Unset outside a replay.
		 */
		uint64 PlaybackLandedFrame = TNumericLimits<uint64>::Max();

		/** Whether the last rewind found nothing had written the source, so the replay plays its received states back. */
		bool bPlayedBackAtRewind = false;

		/**
		 * Render smoothing: the jump the last correction made as the eye would have seen it, shown as a render-only offset that fades with age.
		 * It is in the space of the source's GetVisualLocalTransform_GameThread.
		 */
		FVector VisualErrorTranslation = FVector::ZeroVector;
		FQuat VisualErrorRotation = FQuat::Identity;
		/** Added to the scale rather than multiplied into it, so a scale corrected to zero still fades. */
		FVector VisualErrorScale = FVector::ZeroVector;
		double VisualErrorAge = 0.0;
		bool bVisualErrorActive = false;
		/** What the source followed when the current correction began, which the poses kept below are relative to. */
		TObjectKey<const UObject> VisualFollowedBeforeCorrection;

		/** What the source showed when the current correction began, remainder included, and its simulated pose then; unset outside a correction. */
		TOptional<FTransform> VisualBeforeCorrection;
		TOptional<FTransform> VisualSimBeforeCorrection;
	};

	/** Render smoothing: drop a source's fading offset and take it off its mesh; all of them when the driver stops or the cache goes away. */
	void ClearVisualOffset(FRegisteredSource& Reg);
	void ClearVisualOffsets();

	FSourceRing* FindRing(int32 SourceId);
	const FCadenceSourceState* ReadEntry(const FSourceRing& Ring, uint64 Frame) const;
	FStateFrameEntry* FindSlot(FSourceRing& Ring, uint64 Frame) const;
	const FStateFrameEntry* FindSlot(const FSourceRing& Ring, uint64 Frame) const;
	/** The stamp of a slot's own instant under the variable frame (its clock's step and carry); INDEX_NONE under the fixed tick or before the slot's clock. */
	int64 SlotOwnStamp(uint64 Frame) const;
	/** The slot of the capture Frame lands in (the one that captured it or the first after it), where a state received for the frame is kept; null outside the held span. */
	const FStateFrameEntry* FindLandingSlot(const FSourceRing& Ring, uint64 Frame) const;
	/** Ring's slot at Ordinal when it holds Frame, that point's capture frame. */
	static FStateFrameEntry* SlotAtOrdinal(FSourceRing& Ring, int64 Ordinal, uint64 Frame);

	/** Write whole predicted state (summary + opaque blob) into the slot at Ordinal, Frame's capture point, clearing its authoritative and timeout-correction marks; sizes the ring to the capture points on demand. */
	void WriteSlotAtOrdinal(FSourceRing& Ring, int64 Ordinal, uint64 Frame, const FCadenceBodyState& Summary, const TArray<uint8>& Opaque);

	/**
	 * Records what the source's capture of Frame at Ordinal read: Dependent, or that the source named none where it is null.
	 * The first dependent a source names sizes its entries, and enters the captures the source holds from before as naming none.
	 */
	void WriteDependentTransform(FSourceRing& Ring, int64 Ordinal, uint64 Frame, const FCadenceDependentTransform* Dependent);
	/** The entry Ring recorded with its capture of Frame at Ordinal, or null where it recorded nothing with that capture. */
	static const FDependentTransform* FindDependentTransform(const FSourceRing& Ring, int64 Ordinal, uint64 Frame);
	/**
	 * Hands SourceId's source what its capture of Frame recorded, a dependent or that it named none, ahead of the capture's state.
	 * At LiveSlotFrame the source takes its own back instead.
	 * Nothing for a capture that recorded nothing.
	 */
	void RestoreDependentTransform(int32 SourceId, int64 Ordinal, uint64 Frame, uint64 LiveSlotFrame);
	/** Has SourceId's source take its own dependent back, where the running replay handed it a capture's. */
	void RestoreLiveDependentTransform(int32 SourceId);
	/**
	 * The capture of SourceId's source at Ordinal, or its first after it where it holds none there, is relative to the dependent in place.
	 * Where the capture recorded another dependent, every capture from it on takes the one in place.
	 * A replay then reads them against what they are relative to.
	 * None in place where the capture recorded one is another dependent, and so is one in place where it recorded none.
	 * The source reads its dependent for this, a callout that can edit the registry: a caller looks its registration up again afterwards.
	 */
	void MoveDependentTransforms(int32 SourceId, int64 Ordinal);

	/**
	 * The slot a rewind restores a played-back source's Frame from: the slot itself when the server corrected it,
	 * else the latest server-corrected slot at or before Frame within the ring, the slot's own capture when none landed.
	 * Null when the ring has no slot for Frame.
	 */
	const FStateFrameEntry* FindPlaybackSlot(FSourceRing& Ring, uint64 Frame) const;

	/** A slot a server state landed in: received, not the last real state a timeout correction copied in (ApplyMispredictTimeoutCorrection). */
	static bool IsLandedSlot(const FStateFrameEntry& Slot)
	{
		return Slot.SummaryProvenance != ECadenceProvenance::Predicted && Slot.SummaryProvenance != ECadenceProvenance::TimeoutCorrected;
	}

	/** The same for the opaque blob. */
	static bool IsLandedOpaque(const FStateFrameEntry& Slot)
	{
		return Slot.OpaqueProvenance != ECadenceProvenance::Predicted && Slot.OpaqueProvenance != ECadenceProvenance::TimeoutCorrected;
	}

	/** FromClientState alignment: whether the opaque state Slot received for Source takes its place at the server's instant; a source of flags and counts alone has nothing an instant places, and takes it at the capture, as the alignment step leaves such a source out. */
	static bool IsOpaquePlacedAtInstant(const ICadenceStateSource& Source, const FStateFrameEntry& Slot)
	{
		return IsLandedOpaque(Slot) && Source.HasStateToAlign_GameThread(Slot.State.Opaque);
	}

	/** FromClientState alignment: the instant, in steps, of the received state Slot holds in CaptureFrame's capture, from the slot's own stamp, else the frame's; false when neither is stamped. */
	bool LandedInstant(const FStateFrameEntry& Slot, uint64 CaptureFrame, double& OutInstant) const;
	/** FromClientState alignment: where the resim since the last rewind places a received state, by source and capture, and whether a step took it. */
	enum class ELandedPlacement : uint8
	{
		AtCapture,
		AtInstant,
		Taken,
	};
	TMap<TPair<int32, uint64>, ELandedPlacement> LandedPlacements;
	/** FromClientState alignment: the instant, in steps, of Frame's own clock; false before it has one. */
	bool FrameInstant(uint64 Frame, double& OutInstant) const;
	/** FromClientState alignment: where between StartInstant and EndInstant, 0 to 1, the received state Slot holds in CaptureFrame's capture stands: 1, the capture's own instant, for a state no stamp places, one past the capture, or one more than MaxGapSteps before it. */
	double LandedAlpha(const FStateFrameEntry& Slot, uint64 CaptureFrame, double StartInstant, double EndInstant, double MaxGapSteps) const;

	/**
	 * Whether a replay plays Reg's source back from its landed history instead of recomputing it:
	 * no predicted write within the ring (ICadenceStateSource::HasPredictedWriteSince_GameThread).
	 */
	bool IsPlayedBack(const FRegisteredSource& Reg) const;

	/** Stomp the slot at Ordinal, Frame's capture point, with an authoritative summary and record its Provenance, PRESERVING the opaque blob: corrections carry only the transform, and erasing the blob would rewind to the corrected transform with DEFAULT internal state; the slot written, or null when the ordinal is gone. */
	FStateFrameEntry* WriteSlotSummaryOnlyAtOrdinal(FSourceRing& Ring, int64 Ordinal, uint64 Frame, const FCadenceBodyState& Summary, ECadenceProvenance Provenance);

	/** TryConsumeAuthoritativeState's body. Provenance says how the state reached the cache, replication or the payload: a declined one still reaches the object, so its frame counts as received, and replication's copy of a frame stands over the payload's. */
	bool ConsumeAuthoritativeState(const UObject* Object, int32 ServerFrame, const FVector& Location, const FQuat& Rotation,
		const FVector* Scale, const FVector* LinearVelocity, const FVector* AngularVelocity, const bool* bSleeping, ECadenceProvenance Provenance);

	void AddSource(int32 SourceId, const TSharedRef<ICadenceStateSource>& Source, UObject* Object);
	void RemoveSource(int32 SourceId);

	/** SourceId for Object, or INDEX_NONE if it is not tracked. */
	int32 FindSourceIdForObject(const UObject* Object) const;

	/** Registered, valid source for Object, or nullptr. */
	FRegisteredSource* FindSource(const UObject* Object);

	/** Returns Reg when Sources has not mutated since SavedGeneration, otherwise looks up SourceId again. */
	FRegisteredSource* RefreshSource(FRegisteredSource* Reg, int32 SourceId, uint64 SavedGeneration)
	{
		return (RegistryGeneration == SavedGeneration) ? Reg : Sources.Find(SourceId);
	}

	/** Visits each pre-existing registered source directly while Sources is unchanged; falls back to remaining keys if Visit mutates the registry. */
	template <typename VisitType>
	void ForEachRegisteredSource(bool bTrackedOnly, VisitType&& Visit)
	{
		const int32 SourceIdCap = NextSourceId;
		const uint64 LoopGeneration = RegistryGeneration;
		TArray<int32>& VisitedSourceIds = SourceIdsScratch;
		VisitedSourceIds.Reset();
		bool bRegistryMutated = false;

		for (TPair<int32, FRegisteredSource>& Pair : Sources)
		{
			if (bTrackedOnly && !Pair.Value.bTracked)
			{
				continue;
			}
			const int32 SourceId = Pair.Key;
			VisitedSourceIds.Add(SourceId);
			Visit(SourceId, &Pair.Value);
			if (RegistryGeneration != LoopGeneration)
			{
				bRegistryMutated = true;
				break;
			}
		}

		if (!bRegistryMutated)
		{
			return;
		}

		TSet<int32> VisitedSet;
		VisitedSet.Reserve(VisitedSourceIds.Num());
		for (const int32 VisitedId : VisitedSourceIds)
		{
			VisitedSet.Add(VisitedId);
		}

		TArray<int32> RemainingIds;
		if (bTrackedOnly)
		{
			TrackedObjectsById.GenerateKeyArray(RemainingIds);
		}
		else
		{
			Sources.GenerateKeyArray(RemainingIds);
		}
		for (const int32 SourceId : RemainingIds)
		{
			if (SourceId >= SourceIdCap || VisitedSet.Contains(SourceId))
			{
				continue;
			}
			Visit(SourceId, Sources.Find(SourceId));
		}
	}

	/** A tracked source in rewind order. */
	struct FOrderedSource
	{
		TWeakObjectPtr<UObject> Object;
		int32 SourceId = INDEX_NONE;
		int32 Depth = 0;
	};

	/** Tracked sources, parents before children: re-sorted when the registry changed or a depth no longer agrees with the order. */
	const TArray<FOrderedSource>& GetOrderedSources();

	/** Queue a GT resim from LocalFrame, coalesced per object onto its earliest frame; bLandsLater for a state that landed past it and that the compare at that frame must not skip; bAlwaysResims as FCadenceGTResimTarget says. */
	void QueueGTResim(UObject* Object, uint64 LocalFrame, bool bResimsInput = false, bool bLandsLater = false, bool bAlwaysResims = false);
	/** The same for a whole target: one queued to record captures stays so only while every request merged onto its object is. */
	void QueueGTResim(const FCadenceGTResimTarget& Target);
	/** The newest capture at or before Ordinal that a coalesced resim did not step over, INDEX_NONE when none is held. */
	int64 FreshOrdinalAtOrBefore(int64 Ordinal) const;

	/** What BeginFoldedGroup remembered of each object for InterpolateFoldedCaptures. */
	struct FFoldedStart
	{
		int32 SourceId = INDEX_NONE;
		FCadenceBodyState Summary;
		TArray<uint8> Opaque;
		/** The predicted opaque state the capture the step ends in held before the step; unset without such a capture. */
		TOptional<TArray<uint8>> ForwardEndOpaque;
	};
	TArray<FFoldedStart> FoldedStarts;
	/** The objects of the step the resim plays back, those it recomputes whose state could not be read at the step's start, and the capture ordinals of its span that were stale before it (BeginFoldedGroup). */
	TArray<int32, TInlineAllocator<8>> FoldedPlayedBack;
	TArray<int32, TInlineAllocator<8>> FoldedUnread;
	TArray<int64, TInlineAllocator<8>> FoldedStaleBefore;
	/** Sources whose state in the running resim is not known to be the forward pass's own at the resim's position: the objects it corrects, and those a coalesced step left on another opaque state than the forward pass held there. */
	TSet<int32> SourcesOffForwardPass;
	/** Raised each time ResetHistoryRings empties the history (GetHistoryGeneration). */
	uint32 HistoryGeneration = 0;
	/** Counted by RewindAllToFrame (GetNumRestoresRefusedByLastRewind). */
	int32 NumRestoresRefusedByLastRewind = 0;

	/** PendingGTResimIndex from PendingGTResims, after entries were removed. */
	void RebuildPendingGTResimIndex();
	/** The oldest frame a resim could restore from, for the sources played back rather than recomputed (IsPlayedBack). */
	uint64 OldestRestorableFrameHeld() const;

	/** SourceId -> provider + ring. */
	TMap<int32, FRegisteredSource> Sources;
	/** Incremented on every mutation of Sources so callers can avoid redundant hash lookups across callouts that did not mutate the registry. */
	uint64 RegistryGeneration = 0;
	TMap<TObjectKey<const UObject>, int32> ObjectToSourceId;
	/** SourceId -> tracked object. */
	TMap<int32, TWeakObjectPtr<UObject>> TrackedObjectsById;
	/**
	 * The newest server frame each object holds,
	 * received through any channel, Iris or the <predicts> payload, tracked or not.
	 * For a source nothing predicts, the frame its head holds, since only the stock path moves it.
	 * An arrival no slot can judge is judged against it,
	 * so a copy that arrived late never moves an object past a newer value.
	 * It remembers how that frame arrived, replication's copy standing over the payload's.
	 * A payload copy of a frame replication delivered is late as well.
	 * Swept of dead objects with the frame capture, emptied when Cadence disengages.
	 */
	TMap<TObjectKey<const UObject>, FCadenceReceivedFrame> NewestReceivedServerFrame;

	/** The newest server frame any <predicts> payload has arrived under, the payload stream's position: a replicated transform whose copy travels along the payload is kept aside until the stream is past its frame (NotePayloadServerFrame). INDEX_NONE before the first payload. */
	int32 NewestPayloadServerFrame = INDEX_NONE;
	/** The client frame a state of NewestPayloadServerFrame lands in: the resim of a replicated transform that arrives older than the payload stream starts there at the earliest, and each waiting transform that payload is the first to reach takes it as its payload's capture. Max before a payload maps to a frame. */
	uint64 NewestPayloadLandingFrame = TNumericLimits<uint64>::Max();
	/** Real time (UWorld::GetRealTimeSeconds) the newest payload arrived at, whatever frame it stamped: a waiting transform is queued on its own once the stream has been silent for cadence.VariableFrame.TransformWaitsForPayloadSeconds. */
	double NewestPayloadSeconds = 0.0;
	/** A payload arrived since the driver's last pass over the waiting transforms: that pass stamps it with its own clock, which a frame's packets are received ahead of. */
	bool bPayloadSinceLastPass = false;

	/** A replicated state as it arrived, kept out of the history while it waits for the payload stream. */
	struct FLeftToPayloadState
	{
		int32 ServerFrame = INDEX_NONE;
		FVector Location = FVector::ZeroVector;
		FQuat Rotation = FQuat::Identity;
		TOptional<FVector> Scale;
		TOptional<FVector> LinearVelocity;
		TOptional<FVector> AngularVelocity;
		TOptional<bool> bSleeping;
	};
	/** Applies a kept state to Object through its source, the object's newest server transform: when the source or the history goes before the payload stream reached it, so the object does not stay at the write before it. */
	bool ApplyKeptStateThroughSource(const UObject* Object, const FLeftToPayloadState& Kept);

	/** A replicated transform with no resim queued until the payload stream reaches its frame: kept out of every slot meanwhile. */
	struct FTransformAwaitingPayload
	{
		TObjectKey<const UObject> Object;
		/** Its own capture: where it landed, or where it lands when no later payload capture takes it. */
		uint64 LocalFrame = 0;
		/** Real time of the first driver pass that saw it (negative until then): packets are received before a frame's time is added, so its arrival would count a long frame against it. The wait is counted from here and ends at twice its length whatever the stream does. */
		double ArrivedAtRealSeconds = -1.0;
		/** The capture of the first payload past its frame, taken when that payload arrives: its resim starts there, whatever payload follows before the driver takes its targets. Max while the stream is short of its frame. */
		uint64 ReachedLandingFrame = TNumericLimits<uint64>::Max();
		/** It differs from the prediction by more than the prediction itself changed since the capture before, which is all the time offset of a landing's compare can account for: a request of the object at an earlier capture is then not skipped. */
		bool bDivergedPastOwnChange = false;
		/** As it arrived: for its payload's capture when that is a later one than its own, or for the source once nothing can replay it. */
		FLeftToPayloadState State;
		/** Due, and its source took it before the pass reached it: the pass leaves it. */
		bool bTakenBySource = false;
		/** The order it arrived in among all server summaries, which its landing carries into the slot. */
		uint64 ArrivalSerial = 0;
		/** Whether a payload stream at PayloadServerFrame has reached it, which takes a payload past its stamp: a write made after a frame's <predicts> pass replicates under that frame's stamp while its vars travel with the next pass. */
		bool IsReachedBy(int32 PayloadServerFrame) const
		{
			return PayloadServerFrame != INDEX_NONE && State.ServerFrame < PayloadServerFrame;
		}
	};
	/** In arrival order; a moving object holds as many as replication runs frames ahead of the payload. Added to and removed from through the functions below, which keep NumAwaitingPayloadOf. */
	TArray<FTransformAwaitingPayload> TransformsAwaitingPayload;
	/** The transforms the pass in progress took off the list and has not reached yet: a source that goes meanwhile still finds its object's transform here. */
	TArray<FTransformAwaitingPayload, TInlineAllocator<4>> DueTransforms;
	/** How many transforms of each object wait: what the misprediction timeout asks before it judges the object's source. */
	TMap<TObjectKey<const UObject>, int32> NumAwaitingPayloadOf;
	FTransformAwaitingPayload& AddTransformAwaitingPayload(const TObjectKey<const UObject>& Object, uint64 LocalFrame);
	void RemoveTransformAwaitingPayloadAt(int32 Index);
	/** Takes Awaiting off the count alone, for the pass that cuts the list itself once it has taken every due transform off. */
	void UncountTransformAwaitingPayload(const FTransformAwaitingPayload& Awaiting);
	/** Handed to ConsumeAuthoritativeState by QueueTransformsThePayloadReached for the transform it lands, and cleared at that call's entry: the capture the payload that passed its frame landed in, Max when its wait ran out. Such a landing is no arrival ahead of the stream and was counted when it was kept. */
	TOptional<uint64> KeptTransformPayloadFrame;
	/** With it, the arrival order of the transform that lands. */
	uint64 KeptTransformArrivalSerial = 0;
	/** The next arrival's order. */
	uint64 NextSummaryArrivalSerial = 1;
	/** True while QueueTransformsThePayloadReached lands its due transforms: a listener that drives the pass again from inside a landing finds it busy. */
	bool bLandingDueTransforms = false;
	/** Everything a transform kept aside does when it arrives, the one place a server state that sits in no slot is made known to the rest of the cache. */
	void KeepTransformAsideForPayload(const UObject* Object, int32 SourceId, int64 Ordinal, uint64 LocalFrame, const FLeftToPayloadState& Arrived, bool bDivergedPastOwnChange);
	/** Whether Target differs from the prediction of the capture at Ordinal by more than that prediction changed since the capture before, on position, rotation and carried scale. */
	bool DivergesPastOwnChange(FRegisteredSource& Reg, int64 Ordinal, uint64 LocalFrame, const FCadenceBodyState& Predicted, const FCadenceBodyState& Target, bool bScaleCarried);
	/** Whether a transform of Object waits for the payload stream: server word that lands within its wait. */
	bool HasTransformAwaitingPayload(const UObject* Object) const;
	/** Applies a waiting transform through its source unless the object has received a newer frame since, which it would take the object back behind; the live capture then holds it too. */
	void ApplyAwaitingTransformThroughSource(const UObject* Object, const FLeftToPayloadState& State, uint64 LocalFrame);
	/** Queues the resim of each replicated transform whose frame the payload stream has reached, the newest per object and payload capture, and of those whose wait ran out. Where the driver takes its targets, so the transform is judged in the resim of the vars it was written from. */
	void QueueTransformsThePayloadReached();
	/** Takes Object's transforms off the wait and applies the newest through its source: nothing will queue their resim. */
	void ApplyTransformsAwaitingPayloadThroughSource(const UObject* Object);
	/** The same for every object: Cadence disengages, or the game-thread resim goes off. */
	void ApplyTransformsAwaitingPayloadThroughSource();

	TArray<FCadenceGTResimTarget> PendingGTResims;
	/** Each queued object's index in PendingGTResims. */
	TMap<TObjectKey<const UObject>, int32> PendingGTResimIndex;
	int32 NextSourceId = 1;

	/** One source's state read before it is written into its slot, reused so no capture or rewind allocates. */
	FCadenceBodyState ScratchSummary;
	TArray<uint8> ScratchOpaque;
	/** The per-frame walks' snapshots of the registry, kept across frames. */
	TArray<int32> SourceIdsScratch;
	TSet<TObjectKey<const UObject>> SyncOffered;
	TArray<FCadenceTrackedCandidate> SyncCandidates;
	/** Sources showing a render offset, so a frame with none skips the decay walk. */
	int32 NumVisualOffsetsActive = 0;
	void SetVisualErrorActive(FRegisteredSource& Reg, bool bActive);
	TArray<FOrderedSource> OrderedSources;
	TArray<FOrderedSource> RewindScratch;
	bool bOrderedSourcesDirty = true;

	/** Variable frame: the last server frame mapped and its slot, valid while the newest recorded clock is the one it was mapped under. */
	mutable int64 MappedServerFrame = INDEX_NONE;
	mutable uint64 MappedLocalFrame = 0;
	mutable uint64 MappedNewestClock = TNumericLimits<uint64>::Max();
	bool RememberMapping(int64 ServerFrame, uint64 LocalFrame, uint64& OutLocalFrame) const;

	/** The Cadence subsystem's counters the cache's phases time into; null until PostInitialize finds it. */
	UE::Cadence::FCadencePerfCounters* PerfCounters = nullptr;

	/** The history budget's capacities, copied when Cadence engages so a write to a slot reads an int. */
	int32 CachedRingCapacity = UE::Cadence::HistoryFrames;
	int32 CachedFrameRecordCapacity = UE::Cadence::HistoryFrames;

	/** The capture points every source's ring is indexed by, and the spacing committed ones keep: the depth over the ring capacity. */
	UE::Cadence::FCadenceCaptureRing CapturePoints;
	/** The largest landing lag of the current and the previous 64-frame window (RecentLandingLagFrames). */
	uint64 LandingLagWindowStartFrame = 0;
	uint64 LandingLagMaxCurrent = 0;
	uint64 LandingLagMaxPrevious = 0;
	void NoteLandingLag(uint64 LandingFrame);
	double CachedCaptureSpacingSeconds = 0.0;
	/** Whether this engagement already warned about corrections older than the history. */
	bool bWarnedAgedOut = false;
	/** Whether this engagement already warned about a state whose frame is negative. */
	bool bWarnedOfNegativeStateFrame = false;
	/** The arrivals older than the history since the last warning about them, the furthest past the oldest capture in frames and in server steps, and when that warning went out (world real time). */
	int32 PastHistoryArrivalsSinceWarn = 0;
	uint64 PastHistoryMaxAgeFrames = 0;
	int64 PastHistoryMaxAgeSteps = 0;
	double PastHistoryWarnedAtSeconds = -1.0;
	/** A state older than the history: counted, and warned about again every cadence.StateCache.PastHistoryWarnSeconds while they keep arriving, with how far past the history they land. */
	void NotePastHistoryArrival(uint64 LocalFrame, int64 ServerStamp, bool bOpaque, bool bStomped);
	void RefreshCapacities(const UCadenceSubsystem& Cadence);
	void HandleHistoryBudgetChanged();
	/** Empties the frame-keyed history (source slots, frame metas, capture points): what it held was spaced and stamped for the budget that was latched. Queued resims stay for the next age-out, which delivers them at the head. */
	void ResetHistoryRings();
	/** Disengage: every source with a correction still queued takes its last real state now, through the source, since no resim will serve it and the stock path applies only what the server sends next. */
	void DeliverQueuedCorrectionsAtLiveState();
	/** Disengage: a source whose state predicted code wrote since the server's last word, and that differs from that word, takes it back now, per channel: the misprediction timeout's rule with no wait, since nothing runs it afterwards. */
	void WithdrawUnconfirmedPredictions();

	/** The client's part of a slot's state for one object, kept across an alignment step. */
	struct FAlignedOpaque
	{
		TWeakObjectPtr<UObject> Object;
		TOptional<FCadenceBodyState> Summary;
		TOptional<TArray<uint8>> Opaque;
	};
	TArray<FAlignedOpaque> AlignedOpaques;

	/** Variable frame: one clock record per slot, keyed like the source rings. */
	UE::Cadence::TCadenceKeyedRing<FCadenceFrameMeta, &FCadenceFrameMeta::Frame> FrameMetas;
	/** Input edges noted for frames whose clock is not written yet (MarkInputEdgeFrame before SetFrameMeta); taken into the meta when it is; at most 16 frames, the oldest dropped first. */
	TMap<uint64, FCadenceInputEdgeMarks> PendingInputEdges;

	/** The newest slot any source received a real summary, and a real opaque state, for: the server has demonstrably sent that channel for instants up to here. Per channel, since transforms and <predicts> payloads travel apart and one says nothing about the other. */
	uint64 NewestRealSummaryFrame = TNumericLimits<uint64>::Max();
	uint64 NewestRealOpaqueFrame = TNumericLimits<uint64>::Max();
	/** Every source's delivery lag per channel, an eased maximum in seconds: what a channel heard less than twice is judged with, having shown none of its own. */
	double WorldSummaryLagSeconds = 0.0;
	double WorldOpaqueLagSeconds = 0.0;
	/** How far the server's known progress trailed the head on the last frames it advanced: the smallest is its route's delay, which one advance after a silence does not raise. */
	struct FCoverageTrail
	{
		static constexpr int32 NumKept = 8;
		double Seconds[NumKept] = {};
		int32 NumSampled = 0;
		uint64 FrameSampled = TNumericLimits<uint64>::Max();
		/** The server frame heard and the channel's newest real state at the last judging: one of them newer is the server being heard. */
		uint64 HeardJudged = TNumericLimits<uint64>::Max();
		uint64 RealJudged = TNumericLimits<uint64>::Max();
		double Smallest() const
		{
			if (NumSampled < NumKept)
			{
				return 0.0;
			}
			double Result = Seconds[0];
			for (int32 Index = 1; Index < NumKept; ++Index)
			{
				Result = FMath::Min(Result, Seconds[Index]);
			}
			return Result;
		}
	};
	FCoverageTrail SummaryCoverageTrail;
	FCoverageTrail OpaqueCoverageTrail;
	/** The heard server frame last mapped to a slot and that slot, kept under the variable frame until a newer frame is heard so a stale frame cannot drift forward with the oldest clock. */
	uint64 HeardFrameMapped = TNumericLimits<uint64>::Max();
	uint64 HeardLocalFrame = TNumericLimits<uint64>::Max();

	/** A real summary, or with bOpaque a real opaque state, landed in LocalFrame for Reg: its lag and gap statistics, that channel's coverage clock, and every timeout-corrected slot newer than LocalFrame forgotten; a state with a ServerStamp, the server frame for a summary, also takes back the later slots that hold a state of its channel the server sent before it. */
	uint64 NoteRealArrival(FRegisteredSource& Reg, uint64 LocalFrame, bool bOpaque, int64 ServerStamp = INDEX_NONE);

	/** Puts the slots after LocalFrame back on their prediction where they hold, of one channel, a state the server sent before ServerStamp, and with bTimeoutCorrections a timeout correction; returns the oldest frame it did, Max when none. */
	uint64 TakeBackStatesAfter(FRegisteredSource& Reg, uint64 LocalFrame, bool bOpaque, int64 ServerStamp, bool bTimeoutCorrections);

	/** Whether a summary landing in LocalFrame under ServerFrame is the newest the server sent Reg: by its slot, or by the server's own order where a move of the tick offset put it in an earlier slot. */
	bool IsNewestRealSummary(const FRegisteredSource& Reg, uint64 LocalFrame, int32 ServerFrame) const;

	/** Whether an opaque state landing in LocalFrame under ServerStamp is the newest the server sent Reg: by its slot, or by the server's own order where a move of the tick offset put it in an earlier slot. */
	bool IsNewestRealOpaque(const FRegisteredSource& Reg, uint64 LocalFrame, int64 ServerStamp) const;

	/** Records Bytes, landed in LocalFrame under ServerStamp, as Reg's newest real opaque state when IsNewestRealOpaque says it is. */
	void NoteNewestRealOpaque(FRegisteredSource& Reg, uint64 LocalFrame, int64 ServerStamp, TConstArrayView<uint8> Bytes);

	/** Whether Summary lies past the compare thresholds from Baseline on the fields Source is judged on. */
	static bool SummaryLeftBaseline(const ICadenceStateSource& Source, const FCadenceBodyState& Summary, const FCadenceBodyState& Baseline);

	/** The newest capture whose instant is at or before Seconds, INDEX_NONE when every held capture is later. */
	int64 FindOrdinalAtOrBeforeInstant(double Seconds) const;

	/** NoteUnlandedServerState for a summary whose channel may have left fields out: ArrivedOver gives the state that arrived over the one held. */
	void NoteUnlandedServerSummary(const UObject* Object, TFunctionRef<FCadenceBodyState(const FCadenceBodyState&)> ArrivedOver);
	/** The frame a channel's state is known through once a state the cache did not land was noted: the newest capture's, KnownThroughFrame while there is none. */
	uint64 UnlandedKnownThroughFrame(uint64 KnownThroughFrame) const;

	/** Writes the source's last real summary, or with bOpaque its last real opaque state, into its slot at Frame as a timeout-corrected authoritative state and queues the object there; a landing below the live slot becomes the frame the channel's state is known through. False when the channel has no such state or the source no slot at Frame. */
	bool ApplyMispredictTimeoutCorrection(int32 SourceId, bool bOpaque, uint64 Frame, const TCHAR* Why);
	/** A frame before every capture still held has no state to compare with or rewind to. */
	bool IsOlderThanHistory(uint64 LocalFrame) const;
	/** A real state older than the history: noted as the newest real state and stood at the head at once (ApplyMispredictTimeoutCorrection), warned about once per engagement; false when no head slot took it, for the stock path to apply it. */
	bool CorrectPastHistory(int32 SourceId, FRegisteredSource& Reg, uint64 LocalFrame, int64 ServerStamp, const FCadenceBodyState* Summary, TConstArrayView<uint8> Opaque);

	/** Registry changes requested while a resim runs, applied in order when it ends. */
	struct FPendingRegistration
	{
		int32 SourceId = INDEX_NONE;
		TSharedPtr<ICadenceStateSource> Source;
		TWeakObjectPtr<UObject> Object;
		bool bHasObject = false;
	};
	TArray<FPendingRegistration> PendingRegistrations;
	TArray<int32> PendingUnregistrations;
	bool bResimInProgress = false;

	/** A provider-supplied registration; SourceId is INDEX_NONE when RegisterSource refused it, so it is not retried every frame. */
	struct FProviderTrackedObject
	{
		ICadenceTrackingProvider* Provider = nullptr;
		int32 SourceId = INDEX_NONE;
	};

	/** Unregister what Provider supplied, or what every provider supplied when null; Reason goes into the cadence.Debug.LogStateCache line. */
	void UntrackProviderObjects(const ICadenceTrackingProvider* Provider, const TCHAR* Reason);

	/** Cadence stopping ends every provider registration; the next engage re-diffs from scratch. */
	void HandleCadenceEngagementChanged(bool bRunning);

	TArray<ICadenceTrackingProvider*> TrackingProviders;
	TMap<TObjectKey<const UObject>, FProviderTrackedObject> ProviderTrackedObjects;

	/** The predicted writes to an object with no source yet. */
	struct FPredictedWriteBeforeRegistration
	{
		/** The newest Cadence frame predicted code wrote the object in. */
		uint64 Frame = 0;
		/** The Cadence frame of the write that created the object, Max when it was there before. */
		uint64 AddFrame = TNumericLimits<uint64>::Max();
		/** Whether predicted code wrote the object again after the write that created it, in a later frame or again in the frame of the add. */
		bool bWrittenAfterAdd = false;
		/** What the object held before the first of these writes landed, read through its tracking provider and kept up with what the server sent since: the state the server holds for it. Unset for an object the write created, or one no provider could read. */
		TOptional<FCadenceBodyState> StateBefore;
	};

	/** Client: gives a newly registered source's channels with no received state the state the server holds, at frame 0: the one kept from before the write that got it tracked, else what the source says. Only for a source that says the server sends its state on change. */
	void SeedServerState(int32 SourceId, const FPredictedWriteBeforeRegistration* Kept);

	/**
	 * Predicted writes to objects with no source yet:
	 * the write that gets an object tracked lands before a provider's next gather registers it,
	 * and marks the source then.
	 */
	TMap<TObjectKey<const UObject>, FPredictedWriteBeforeRegistration> PredictedWritesBeforeRegistration;

	/** RequestTrackingSync was called since the last sync. */
	bool bTrackingSyncRequested = false;

	TWeakObjectPtr<UCadenceSubsystem> EngagementSource;
	FDelegateHandle EngagementChangedHandle;
	FDelegateHandle HistoryBudgetChangedHandle;

	FCadenceStateCacheCounters Counters;
};
