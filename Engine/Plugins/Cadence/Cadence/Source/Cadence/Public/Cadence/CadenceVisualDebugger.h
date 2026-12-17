// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "DataWrappers/ChaosVDDataSerializationMacros.h"
#include "DataWrappers/ChaosVDParticleDataWrapper.h"
#include "InputTriggers.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/CString.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#if WITH_CHAOS_VISUAL_DEBUGGER
#include "ChaosVisualDebugger/ChaosVDOptionalDataChannel.h"
#include "ChaosVisualDebugger/ChaosVDParticleExtraData.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Delegates/Delegate.h"
#endif
#endif

#include "CadenceVisualDebugger.generated.h"

class FArchive;
class APlayerController;
class APlayerState;
class FProperty;
class ICadenceStateSource;
class UCadenceStateCacheSubsystem;
class UInputAction;
class UObject;
class UWorld;
struct FCadenceInputEntry;
struct FCadenceOwnerInputRaise;

/**
 * What one Cadence game-thread CVD frame was: its stamp decoded, its clock and, for a resim frame, what the resim did. Traced as CVD binary data
 * as the frame closes (UE::Cadence::VD::FScopedGameThreadFrame), so it is the last thing in the frame, and attached to that solver frame's custom
 * data by the CadenceVDEditor extension, which shows it in the viewer's details panel for the track's solver data container. A replay's values are
 * the replayed slot's, not the engine frame's. Fields are only ever appended: a reader reads the ones its version knows (pre-release exception,
 * 2026-10-29: SubStepFraction changed type at version 3). 2026-11-01: version 4 appends StampFractionBits, the frame-end stamps, HandlerDeltaSeconds,
 * bResimSkipped and the rewind-slot correction (MaxSlotCorrectionCm, MaxSlotCorrectionObject).
 *
 * The stamp is the frame's position in input time when it started: the physics steps dispatched so far plus the fraction of the next one the game
 * thread has banked. The bodies the frame draws come from physics results about ResultsLagSteps earlier (the solver's async interpolation
 * multiplier), so under Variable Tick with interpolation a game-thread particle sitting about two steps behind the physics particle of the same
 * frame number is expected, not a desync. The Results fields are read after the frame's tick, so they name the state this frame drew: under
 * Variable Tick with the default interpolation ResultsStep is usually Step - 2 or Step - 1 depending on whether the frame dispatched a step, and
 * ResultsAlpha the position within it; under Fixed Tick ResultsStep = Step.
 */
USTRUCT(DisplayName = "Cadence Frame Info")
struct FCadenceVDFrameInfo : public FChaosVDWrapperDataBase
{
	GENERATED_BODY()

	/** The CVD binary data type name the trace and the editor's data processor share. */
	CADENCE_API static FStringView WrapperTypeName;

	/** ResimKind values. */
	static constexpr uint8 ResimKindForward = 0;
	static constexpr uint8 ResimKindAlignmentStep = 1;
	static constexpr uint8 ResimKindResimFrame = 2;

	/** CompareResult values: an alignment step whose state the frame driver compared with the prediction, and whether that skipped the replay. */
	static constexpr uint8 CompareNotRun = 0;
	static constexpr uint8 CompareSkipped = 1;
	static constexpr uint8 CompareResimulated = 2;

	/** The game-thread track's CVD solver id. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	int32 SolverID = INDEX_NONE;

	/** The frame's stamp in full, step << StampFractionBits | fraction on the server's timeline; INDEX_NONE when it has none. The traced frame number is its step. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	int64 EncodedStamp = INDEX_NONE;

	/** The stamp's physics step; INDEX_NONE without a stamp. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	int64 Step = INDEX_NONE;

	/** The stamp's fraction of the next step, in 0..1 (at 6 fraction bits a stamp's 12/64 is 0.1875); 0 without a stamp and under the fixed sub-tick model. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	float SubStepFraction = 0.0f;

	/** Game-thread seconds past the last dispatched physics step at the frame's instant; 0 under the fixed sub-tick model. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	double CarrySeconds = 0.0;

	/** The physics step's length. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	double StepSeconds = 0.0;

	/** Physics steps World->Tick dispatched in the frame: none, one or several under the variable frame; 0 in a resim frame, which ticks no world. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	int32 PhysicsStepsDispatched = 0;

	/** The delta time the frame simulated: the world's, or a replay's recorded one. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	float FrameDt = 0.0f;

	/** World->TimeSeconds the frame simulated at. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	double TimeSeconds = 0.0;

	/** A replay or alignment-step frame, traced with the Resimulated attribute. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Resim")
	bool bResimulated = false;

	/** In a resim frame, the stamp of the slot the resim rewound to, numbered as the track numbers frames; INDEX_NONE in a forward frame. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Resim")
	int64 RewindSlotStamp = INDEX_NONE;

	/** ResimKindForward, ResimKindAlignmentStep or ResimKindResimFrame. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Resim")
	uint8 ResimKind = ResimKindForward;

	/** The variable frame's replay trigger when the frame ran: 0 every authoritative state replays, 1 only one that differs from the prediction; 0 under fixed sub-ticks. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Resim")
	uint8 ResimMode = 0;

	/** CompareNotRun, CompareSkipped or CompareResimulated; set on the alignment-step frame of a resim whose frame driver compares before it replays. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Resim")
	uint8 CompareResult = CompareNotRun;

	/**
	 * The Cadence frame number the frame ran as, which is the key the input recorder files the frame's local input under: a replay's is the
	 * replayed frame's, an alignment step's the frame before its rewind slot. 0 in a version 1 payload.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	uint64 CadenceFrameNumber = 0;

	/**
	 * How many physics steps behind the stamp the displayed bodies' results are: the solver's async interpolation multiplier (p.AsyncInterpolationMultiplier)
	 * when it uses async results with interpolation, else 0. Not set in a replay or alignment-step frame, which pull no results.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Results")
	float ResultsLagSteps = 0.0f;

	/**
	 * The physics step, numbered like Step, whose interval the state this frame drew was interpolated in. Read after the frame's tick, with StepAfter =
	 * Step + PhysicsStepsDispatched and Carry the seconds the clock holds past its last dispatched step then (not CarrySeconds, which is the stamp's, from
	 * before the tick): StepAfter + floor(Carry / StepSeconds - ResultsLagSteps) when results are interpolated, StepAfter - 1, the latest completed step,
	 * when they are not (Step under Fixed Tick). INDEX_NONE without a stamp, and in a replay or alignment-step frame.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Results")
	int64 ResultsStep = INDEX_NONE;

	/** The interpolation alpha in 0..1 of the state this frame drew within ResultsStep's interval, frac(Carry / StepSeconds - ResultsLagSteps) as for ResultsStep; 0 when results are not interpolated. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Results")
	float ResultsAlpha = 0.0f;

	/** The solver's GetPhysicsResultsTime_External(), in seconds, read after the frame's tick with the clock the other Results fields use, for cross-checking them. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Results")
	double ResultsTimeSeconds = 0.0;

	/** cadence.VariableFrame.StampFractionBits as latched when this frame was recorded: the width of the fraction in EncodedStamp and every stamp in this frame's records. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	int32 StampFractionBits = 6;

	/** Server forward frame: the stamp the frame's state was written with, predicted before the tick as the step the tick ends on. INDEX_NONE on clients, replays and alignment steps. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	int64 FrameEndStamp = INDEX_NONE;

	/** Server forward frame: the physics clock's stamp read after the tick. INDEX_NONE where FrameEndStamp is. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	int64 ClockEndStamp = INDEX_NONE;

	/** Server forward frame: FrameEndStamp equals ClockEndStamp. A mismatch is the "frame-end stamp predicted X, clock Y" case. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	bool bFrameEndStampMatched = false;

	/**
	 * The delta the predicted handlers stepped by this frame: the physics clock's advance when cadence.VariableFrame.StepWithPhysicsClock is on and
	 * the world has a clock, otherwise the world delta; a replay or alignment step records the delta Cadence passed.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Frame")
	float HandlerDeltaSeconds = 0.0f;

	/** Alignment step: the resim ended here because the aligned server state was within cadence.Resim.SkipWithinCm / Deg / Scale of the prediction; no resim frames follow. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Resim")
	bool bResimSkipped = false;

	/**
	 * Alignment step: the largest distance the alignment moved a tracked object's rewind-slot pose from the client's prediction at that slot, cm, and
	 * that object; what cadence.Resim.SkipWithinCm judges. Only objects whose slot holds a server summary over a prediction count;
	 * 0 and empty when none does or none moved.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Resim")
	float MaxSlotCorrectionCm = 0.0f;
	UPROPERTY(VisibleAnywhere, Category = "Cadence Resim")
	FString MaxSlotCorrectionObject;

	/** Replay frame with cadence.Resim.ResimSpread.Enable on: the slice of its resim the frame ran in, from 1, a ResimSpread's later slices running in later engine frames; 0 in every other frame. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Resim")
	int32 ResimSpreadSlice = 0;

	/** Replay frame with a ResimSpreadSlice: the most slices its resim may take (cadence.Resim.ResimSpread.MaxMs, MinFrames, MaxFrames); 0 in every other frame. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Resim")
	int32 ResimSpreadSlicesAllowed = 0;

	/** Sets EncodedStamp to InEncodedStamp and Step and SubStepFraction to its decoding with the latched fraction width, which it records in StampFractionBits; a negative stamp (INDEX_NONE) has no step and a fraction of 0. */
	CADENCE_API void SetStamp(int64 InEncodedStamp);

	/** Sets FrameEndStamp and ClockEndStamp, and bFrameEndStampMatched to whether they are equal. */
	CADENCE_API void SetFrameEnd(int64 InFrameEndStamp, int64 InClockEndStamp);

	/**
	 * Sets the Results fields from the solver's clock read after the frame's tick; call it after SetStamp and once PhysicsStepsDispatched is set.
	 * @param InResultsTimeSeconds The solver's GetPhysicsResultsTime_External().
	 * @param InCarrySeconds The seconds the solver's clock holds past its last dispatched step, raw rather than the stamp's 1/64 fraction.
	 * @param InStepSeconds The solver's async step length; without a positive one an interpolated frame has no ResultsStep.
	 * @param bInterpolated Whether the solver uses async results with interpolation.
	 * @param InResultsLagSteps The solver's async interpolation multiplier; ignored when not interpolated.
	 */
	CADENCE_API void SetResultsState(
		double InResultsTimeSeconds,
		double InCarrySeconds,
		double InStepSeconds,
		bool bInterpolated,
		float InResultsLagSteps);

	CADENCE_API bool Serialize(FArchive& Ar);
};

CVD_IMPLEMENT_SERIALIZER(FCadenceVDFrameInfo)

/**
 * What a game-thread frame did in a resim, as the viewer's details panel shows it; the values are FCadenceVDFrameInfo::ResimKind's. Not the
 * numbering of UE::Cadence::VD::EGameThreadFrameKind, which has ResimFrame before AlignmentStep.
 */
UENUM()
enum class ECadenceVDResimKind : uint8
{
	/** The frame driver's own frame, not part of a resim. */
	Forward = 0,

	/** The alignment step that carries restored server state to a slot's instant. */
	AlignmentStep = 1,

	/** A frame a resim re-ran. */
	ResimFrame = 2,
};

static_assert(static_cast<uint8>(ECadenceVDResimKind::Forward) == FCadenceVDFrameInfo::ResimKindForward, "ECadenceVDResimKind must match FCadenceVDFrameInfo::ResimKind");
static_assert(static_cast<uint8>(ECadenceVDResimKind::AlignmentStep) == FCadenceVDFrameInfo::ResimKindAlignmentStep, "ECadenceVDResimKind must match FCadenceVDFrameInfo::ResimKind");
static_assert(static_cast<uint8>(ECadenceVDResimKind::ResimFrame) == FCadenceVDFrameInfo::ResimKindResimFrame, "ECadenceVDResimKind must match FCadenceVDFrameInfo::ResimKind");

/** Which of Cadence's Verse input paths an FCadenceVDInputRaise came from, stored in its Role. */
UENUM()
enum class ECadenceVDInputRole : uint8
{
	/** Owning client: an input the local player executed in a forward frame (UVerseReplicatedInputDataComponent::OnClientInputExecuted). */
	ClientLocal,

	/**
	 * Owning client without UCadencePlayerInput: an input a resim's replay frame re-raises, read from the Verse inputs CadenceSceneGraph
	 * recorded for that frame. An alignment step re-raises nothing, so it has none.
	 */
	ClientResim,

	/** Observing client: another player's input Cadence fired, forward or in a resim (UCadenceInputSubsystem::OnClientRemoteInputFired). */
	ClientSimProxy,

	/** Server: an input raised for a player, whatever delivered it (UVerseReplicatedInputDataComponent::OnServerInputRaised); a listen host's own press is also ClientLocal. */
	Server,
};

/** How an FCadenceVDInputRaise was raised, stored in its Kind. */
UENUM()
enum class ECadenceVDInputRaiseKind : uint8
{
	/** The raise as the player made it, one per input. */
	Whole = 0,
	/** One part of a sub-stepped input: the share of the step a client frame covered. */
	Part = 1,
	/** A held level fired as its time-weighted mean over the server frame. */
	WeightedMean = 2,
	/** The level the frame ended on, fired after the step. */
	FrameEndLevel = 3,
};

/**
 * One Verse input raise as the viewer shows it: its action by name, and its trigger event and role as enum names. It carries the Cadence frame key the input
 * is recorded under rather than VerseInput's server-frame stamps: the send stamp is internal to VerseInput, and the frame key is what Cadence
 * records, replays and compares the input at.
 * Recorded field by field as an element of FCadenceVDInputFrame::Raises (see Chaos::VisualDebugger::WriteStruct).
 * A recording made before a field was added, removed or retyped still reads: fields are matched by name, and a field the recording doesn't
 * have, or holds as a type that can't take its value, keeps its default.
 */
USTRUCT(DisplayName = "Cadence Input Raise")
struct FCadenceVDInputRaise
{
	GENERATED_BODY()

	/** The raised input action's name, as a Verse name reads in source (without its __verse_0x<crc>_ mangling); None when the raise had no action. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input")
	FString ActionName;

	UPROPERTY(VisibleAnywhere, Category = "Cadence Input")
	FVector Value = FVector::ZeroVector;

	/** The input's trigger event. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input")
	ETriggerEvent TriggerEvent = ETriggerEvent::None;

	UPROPERTY(VisibleAnywhere, Category = "Cadence Input")
	float ElapsedTime = 0.0f;

	/** Which path raised the input. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input")
	ECadenceVDInputRole Role = ECadenceVDInputRole::ClientLocal;

	/**
	 * The Cadence frame key the input is recorded under, one numbering for every role: UCadenceSubsystem::GetLocalInputFrameKey of the raising
	 * world when it was raised (a ClientResim raise: the replayed frame), so it equals the entry's CadenceFrameNumber for a raise made in that
	 * frame. The physics step is the entry's EncodedStamp >> StampFractionBits (UCadenceSubsystem::DecodeStamp). Cadence's own server input
	 * ring is keyed by physics step under the variable frame model; the records do not reproduce that key.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input")
	uint64 RecordedFrame = 0;

	/** The input was raised in a resimulated frame: a ClientResim raise, or a ClientSimProxy raise Cadence re-fired in a resim. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input")
	bool bResimulating = false;

	/**
	 * Where in the physics step the raise took effect, 0..1: a client frame's own fraction for a local or replayed raise, the entry's
	 * ServerFrameFraction for a forwarded one, and for a server raise Cadence made, the fraction Cadence raised it at. A WeightedMean or
	 * FrameEndLevel raise carries the fraction of the frame's last part, though its value spans the whole server frame. A server raise Cadence
	 * did not make (the RPC on arrival, the frame tick or a host's own press) records 0, which cannot be
	 * told from a true 0.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input")
	float StepFraction = 0.0f;

	/**
	 * How the input was raised: Whole, or for a server raise Cadence made from a sub-stepped input, a Part, a WeightedMean or a FrameEndLevel.
	 * A server raise Cadence did not make records Whole at StepFraction 0.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input")
	ECadenceVDInputRaiseKind Kind = ECadenceVDInputRaiseKind::Whole;
};

/**
 * One game-thread frame of one entity a player drives, filed in the viewer under the entity's particles: the frame, and the Verse inputs the
 * player raised in it, none when it raised none (see UE::Cadence::VD::EndGameThreadFrameRecords). The game-thread particle's payload holds
 * the one of its own frame; the physics particle's holds one per game-thread frame since its last payload, in the order the frames ran:
 * forward frames, and a resim's alignment step and replays, which ResimKind tells apart.
 * Recorded field by field, the nested FCadenceVDInputRaise too (see Chaos::VisualDebugger::WriteStruct).
 * A recording made before a field was added, removed or retyped still reads: fields are matched by name, and a field the recording doesn't
 * have, or holds as a type that can't take its value, keeps its default.
 */
USTRUCT(DisplayName = "Cadence Input Frame")
struct FCadenceVDInputFrame
{
	GENERATED_BODY()

	/** The game-thread frame's stamp, as FCadenceVDFrameInfo::EncodedStamp. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input Frame")
	int64 EncodedStamp = INDEX_NONE;

	/** The stamp's physics step, as FCadenceVDFrameInfo::Step; INDEX_NONE without a stamp. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input Frame")
	int64 Step = INDEX_NONE;

	/** The stamp's fraction of the next step in 0..1, as FCadenceVDFrameInfo::SubStepFraction; 0 without a stamp. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input Frame")
	float SubStepFraction = 0.0f;

	/** The Cadence frame the game-thread frame ran as, as FCadenceVDFrameInfo::CadenceFrameNumber. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input Frame")
	uint64 CadenceFrameNumber = 0;

	/** The frame's FCadenceVDFrameInfo::ResimKind. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input Frame")
	ECadenceVDResimKind ResimKind = ECadenceVDResimKind::Forward;

	/** The raising player's APlayerState::GetPlayerId; INDEX_NONE when the raise resolved no player state. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input Frame")
	int32 PlayerId = INDEX_NONE;

	/** The tracked source's debug name (an entity source's entity), else its correlation object's name, as a Verse name reads in source. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input Frame")
	FString EntityName;

	/** The player's raises in the frame, in the order they were raised. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Input Frame")
	TArray<FCadenceVDInputRaise> Raises;
};

/** The kind of a <predicts> var, named as Verse names its types. */
UENUM()
enum class ECadenceVDPredictsVarKind : uint8
{
	/** An int var (a 64-bit integer property). */
	Int,

	/** A float var (a double property). */
	Float,

	/** A logic var (a bool property). */
	Logic,

	/** An enum var; Type is the enum's name. */
	Enum,

	/** A class-type var (an object reference); Type is the class's name, Value the referenced object's name. */
	Object,
};

/**
 * One <predicts> var's value in an FCadenceVDPredictsVarsFrame, as the viewer's details panel shows it: the Verse name, the Verse type and the
 * value as text. Value is the recorded number: it is what a trace holds and what the panel shows. IntValue and FloatValue are the exact value
 * in memory, for tests and the harness, and nothing else: they are not UPROPERTYs, so they aren't recorded, and a record read back from a
 * trace or a payload has them zeroed.
 * Recorded field by field as an element of FCadenceVDPredictsVarsFrame::Vars (see Chaos::VisualDebugger::WriteStruct).
 * A recording made before a field was added, removed or retyped still reads: fields are matched by name, and a field the recording doesn't
 * have, or holds as a type that can't take its value, keeps its default.
 */
USTRUCT(DisplayName = "Cadence Predicts Var")
struct FCadenceVDPredictsVar
{
	GENERATED_BODY()

	/** The var's name as it reads in Verse source: the property's name with its mangling removed, so __verse_0x88A2282F_VelX reads VelX. A struct var has one entry for each member a capture holds of it, named Var.Member, and so on down through a struct inside it. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Predicts Var")
	FString Name;

	/** Which kind of var this is: Int and Enum read IntValue, Float reads FloatValue, Logic reads IntValue (0 or 1), Object reads neither. An option var has its value's kind and, when set, its value's exact value. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Predicts Var")
	ECadenceVDPredictsVarKind Kind = ECadenceVDPredictsVarKind::Int;

	/** The var's Verse type: int, float, logic, or for an enum or a class-type var its enum's or class's name as it reads in Verse source. An option's type is its value's with a ? before it, and so is the type of each member of a struct inside an option. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Predicts Var")
	FString Type;

	/**
	 * The value as text: an int in decimal, a float in decimal with its trailing zeros trimmed (FString::SanitizeFloat, so a value below a
	 * millionth reads 0.0; FloatValue is exact), true or false, an enumerator by its name as it reads in Verse source (its number when the enum
	 * has no enumerator with that value), or a referenced object by its name (None when the var references no object, or one that is gone).
	 * An option reads option{...} around its value when set and false when unset, and so does each member of a struct inside an option.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Predicts Var")
	FString Value;

	/** The exact value of an Int or Enum var (the enumerator's value), and 0 or 1 for a Logic var. In memory only: not serialized, zero in a record read back from a trace; Value holds the recorded number. */
	int64 IntValue = 0;

	/** The exact value of a Float var. In memory only: not serialized, zero in a record read back from a trace; Value holds the recorded number. */
	double FloatValue = 0.0;
};

/**
 * The cacheable <predicts> vars of one tracked object as one game-thread frame left them, filed in the viewer under the object's particles (see
 * UE::Cadence::VD::EndGameThreadFrameRecords). The game-thread particle's payload holds one per object of its own frame; the physics
 * particle's one per object and game-thread frame since its last payload, in the order the frames ran, with the same stamp, frame number and
 * resim kind as the FCadenceVDInputFrame of that frame.
 * Recorded field by field, the nested FCadenceVDPredictsVar too (see Chaos::VisualDebugger::WriteStruct).
 * A recording made before a field was added, removed or retyped still reads: fields are matched by name, and a field the recording doesn't
 * have, or holds as a type that can't take its value, keeps its default.
 */
USTRUCT(DisplayName = "Cadence Predicts Vars Frame")
struct FCadenceVDPredictsVarsFrame
{
	GENERATED_BODY()

	/** The game-thread frame's stamp, as FCadenceVDFrameInfo::EncodedStamp. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Predicts Vars Frame")
	int64 EncodedStamp = INDEX_NONE;

	/** The stamp's physics step, as FCadenceVDFrameInfo::Step; INDEX_NONE without a stamp. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Predicts Vars Frame")
	int64 Step = INDEX_NONE;

	/** The stamp's fraction of the next step in 0..1, as FCadenceVDFrameInfo::SubStepFraction; 0 without a stamp. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Predicts Vars Frame")
	float SubStepFraction = 0.0f;

	/** The Cadence frame the game-thread frame ran as, as FCadenceVDFrameInfo::CadenceFrameNumber. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Predicts Vars Frame")
	uint64 CadenceFrameNumber = 0;

	/** The frame's FCadenceVDFrameInfo::ResimKind. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Predicts Vars Frame")
	ECadenceVDResimKind ResimKind = ECadenceVDResimKind::Forward;

	/** The tracked object's name, as a Verse name reads in source: the Verse object that owns the vars. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Predicts Vars Frame")
	FString ObjectName;

	/**
	 * True when the values are the state cache's slot the frame leaves, false when they were read from the live object (every entry on a server,
	 * and on a client an object the cache holds no opaque state for). A slot is the client's prediction, or the server state once consumed into
	 * it; for an AlignmentStep frame it is the slot the step starts from (the consumed server state), as nothing recaptures after the step.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Predicts Vars Frame")
	bool bFromStateCache = false;

	/** The object's vars in the order its class caches them. */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Predicts Vars Frame")
	TArray<FCadenceVDPredictsVar> Vars;

	/**
	 * The stamp of the server state this record's source holds in the slot: its own payload stamp when the slot noted one for it (the slot
	 * alignment keeps one per source), else the slot's authoritative stamp, as the alignment step aligns it. INDEX_NONE only when the slot holds
	 * no server state, for values read live, and on the server.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Cadence Predicts Vars Frame")
	int64 SourceStamp = INDEX_NONE;
};

/**
 * Chaos Visual Debugger tracks for Cadence's game thread. Each engaged Cadence world owns a CVD pseudo-solver id and traces one solver frame per
 * Cadence frame (one per engine frame under the variable frame, one per fixed sub-tick), numbered with the Cadence step, which is the physics
 * solver frame number in the server timeline (FrameNumberFromStamp), so the viewer's NetworkTick sync lines the game-thread and physics tracks of
 * both sides up by step. The stamp, with the sub-step fraction, is in the frame info. Everything is gated by the CadenceGameThread data channel,
 * which is off by default, and costs one check per frame when no recording is running.
 */
namespace UE::Cadence::VD
{
	/** What a game-thread frame is; it decides the Resimulated attribute and which counter the frame moves. */
	enum class EGameThreadFrameKind : uint8
	{
		/** The frame driver's own frame: one per engine frame (variable frame) or per sub-tick (fixed sub-tick). */
		Forward,

		/** A frame ResimGameThreadFrame re-runs; traced with the Resimulated attribute. */
		ResimFrame,

		/**
		 * The alignment step that carries restored server state to a slot's instant; traced with the Resimulated attribute. One frame per
		 * call: a call that returns before stepping (no authoritative stamp or clock, a delta time out of range, nothing to step) still traces
		 * its frame, with zero clock fields and RewindSlotStamp INDEX_NONE, and counts in FCadenceVDStats::AlignmentStepFrames.
		 */
		AlignmentStep,
	};

	/**
	 * The stage names Cadence's frame drivers pass to FScopedGameThreadStage, in the order of FCadenceVDStats::StageCounts. A frame driver
	 * without the step a name stands for never traces it, and its count stays 0.
	 */
	inline constexpr int32 NumGameThreadStageNames = 14;
	inline constexpr const TCHAR* GameThreadStageNames[NumGameThreadStageNames] = {
		TEXT("ServerInput"), TEXT("SimProxyInput"), TEXT("WorldTick"), TEXT("CaptureInput"), TEXT("PredictedStep"), TEXT("SnapshotPush"), TEXT("CaptureFrame"),
		TEXT("RefireInput"), TEXT("ResimPredictedStep"), TEXT("Recapture"),
		TEXT("AlignmentStep"), TEXT("ForwardCompare"),
		TEXT("ServerStateCompare"), TEXT("ServerStateApply"),
	};

	/** Half the side of the default box TraceTrackedSourceParticles gives a source that has neither body geometry nor bounds. */
	inline constexpr double PoseMarkerHalfExtentCm = 25.0;

	/**
	 * The first particle index of a game-thread particle that has no body (TraceTrackedSourceParticles): each world numbers its body-less sources
	 * from here, once per source. A body's particle index (its UniqueIdx) is a free-list index far below it.
	 */
	inline constexpr int32 GameThreadSyntheticParticleBase = 0x40000000;

	/** One traced frame start, as FCadenceVDStats keeps the newest of them. */
	struct FCadenceVDTracedFrame
	{
		EGameThreadFrameKind Kind = EGameThreadFrameKind::Forward;
		int32 FrameNumber = INDEX_NONE;
	};

	/** What one world's game-thread track traced since Cadence last engaged there. Each counter moves only when its trace was emitted. */
	struct FCadenceVDStats
	{
		/** How many of the newest traced frames RecentFrames keeps. */
		static constexpr int32 MaxRecentFrames = 64;

		/** Forward frames whose start event reached the recording. */
		int32 ForwardFrames = 0;

		/** Replay frames whose start event reached the recording. */
		int32 ResimFrames = 0;

		/** Alignment-step frames whose start event reached the recording. */
		int32 AlignmentStepFrames = 0;

		/** Game-thread particles traced (TraceTrackedSourceParticles): one per tracked source with a world pose per game-thread frame. */
		int32 ParticlesTraced = 0;

		/** Of ParticlesTraced: drawn with their body's own geometry. */
		int32 ParticlesWithBodyGeometry = 0;

		/** Of ParticlesTraced: drawn with a default box, for a source with no body, or a body with no geometry. */
		int32 ParticlesWithDefaultBox = 0;

		/** Tracked sources traced as no particle because they have no world pose (an opaque-only source such as a <predicts> var set). */
		int32 SourcesWithoutPose = 0;

		/** Frame infos traced: one as each traced frame closes, unless tracing stopped or the channel was switched off in between. */
		int32 FrameInfos = 0;

		/** Of FrameInfos: those of replay and alignment-step frames. */
		int32 ResimulatedFrameInfos = 0;

		/** The sum of PhysicsStepsDispatched over FrameInfos. */
		int64 FrameInfoPhysicsSteps = 0;

		/** For tests: the last frame info traced. */
		FCadenceVDFrameInfo LastFrameInfo;

		/** Verse input raises buffered into the world's open game-thread frame while the CadenceInputs channel was on. */
		int32 InputRaisesBuffered = 0;

		/** Raises recorded per ECadenceVDInputRole, in enum order. */
		uint64 InputRaisesByRole[4] = {};

		/** FCadenceVDInputFrame entries filed under a physics particle: one per game-thread frame and driven entity with one, with or without raises. */
		int32 InputFramesEmitted = 0;

		/** FCadenceVDInputFrame entries traced on the game-thread track: one per game-thread frame and driven entity with a game-thread particle. */
		int32 InputFramesTracedOnGameThread = 0;

		/** Physics-keyed payloads traced, for either channel: one per physics particle with records (input frames, predicts var frames) at each flush (EndEngineFrameRecords). */
		int32 PayloadsTraced = 0;

		/** Engine frames that ended with records pending (of either channel) but kept them, because no physics step was dispatched since the last flush. */
		int32 FlushesSkipped = 0;

		/** Entries cut from a particle's category, at a flush or while kept across a stalled physics step, because it held more than MaxEntriesPerCategory (the oldest go first); non-zero means a recording lost history. */
		int32 RecordEntriesDropped = 0;

		/**
		 * Raises filed under no particle, so never traced: per entity the raising player drives that has neither a game-thread particle (no
		 * pose) nor a physics body of its own or below it, and once for a raise whose player drives no tracked entity (or that resolved no player).
		 */
		int32 InputRaisesUnmapped = 0;

		/**
		 * Raises dropped because no traced game-thread frame of the world was open when they arrived (the CadenceGameThread channel off, a frame
		 * refused). Counted only for a world that already has a track, so a world Cadence never traced allocates none for a raise.
		 */
		int32 InputRaisesOutsideFrame = 0;

		/** FCadenceVDPredictsVarsFrame entries filed under a physics particle: one per tracked object with vars and one, per game-thread frame. */
		int32 PredictsVarFramesEmitted = 0;

		/** FCadenceVDPredictsVarsFrame entries traced on the game-thread track: one per tracked object with vars and a game-thread particle, per game-thread frame. */
		int32 PredictsVarFramesTracedOnGameThread = 0;

		/** Tracked objects with cacheable <predicts> vars skipped in a frame because they have neither a game-thread particle nor a physics body on their source or below it. */
		int32 PredictsVarObjectsUnmapped = 0;

		/** State cache blobs that did not decode because their size disagrees with the object's var list (a layout change between capture and read). */
		int32 PredictsVarDecodeFailures = 0;

		/**
		 * Frames a live recording lost: the frame found CVD tracing with the channel on, but the start event was refused (tracing stopped
		 * between the check and the trace) or tracing stopped before the frame closed, so the recording holds a truncated frame.
		 */
		int32 FramesDroppedNotTracing = 0;

		/** The frame number the last traced frame start carried (the stamp's step, or INDEX_NONE for a frame traced without one). */
		int32 LastFrameNumber = INDEX_NONE;

		/**
		 * Replay or alignment-step frames that were not traced because a forward frame was still open when they began: a resim must start after
		 * the forward frame of its engine frame has closed, so anything above 0 is a frame driver bug.
		 */
		int32 ForwardFrameOpenDuringResim = 0;

		/** For tests: stage starts traced, per name of GameThreadStageNames by index; a stage name outside that list is not counted. */
		int32 StageCounts[NumGameThreadStageNames] = {};

		/** For tests: every frame start traced, in trace order; RecentFrames holds the newest MaxRecentFrames of them as a ring. */
		int32 TracedFrames = 0;
		FCadenceVDTracedFrame RecentFrames[MaxRecentFrames];

		/** StageCounts for StageName; 0 for a name outside GameThreadStageNames. */
		int32 GetStageCount(const TCHAR* StageName) const
		{
			for (int32 Index = 0; Index < NumGameThreadStageNames; ++Index)
			{
				if (FCString::Strcmp(GameThreadStageNames[Index], StageName) == 0)
				{
					return StageCounts[Index];
				}
			}
			return 0;
		}

		/** The newest traced frames RecentFrames still holds, oldest first. */
		TArray<FCadenceVDTracedFrame> GetRecentFrames() const
		{
			TArray<FCadenceVDTracedFrame> Frames;
			const int32 NumKept = TracedFrames < MaxRecentFrames ? TracedFrames : MaxRecentFrames;
			Frames.Reserve(NumKept);
			for (int32 Index = TracedFrames - NumKept; Index < TracedFrames; ++Index)
			{
				Frames.Add(RecentFrames[Index % MaxRecentFrames]);
			}
			return Frames;
		}
	};

#if WITH_CHAOS_VISUAL_DEBUGGER
	/**
	 * Gates the game-thread tracks: id CadenceGameThread, shown as "Cadence Game Thread"; off by default, like CadenceInputs and CadencePredictsVars,
	 * and switchable while recording. With it off there are no game-thread tracks at all, and the two record channels record nothing.
	 */
	CVD_DECLARE_OPTIONAL_DATA_CHANNEL_EXTERN(CadenceGameThread, CADENCE_API)

	/** True while CVD is tracing and the CadenceGameThread channel is on: what a frame needs to be traced. Lets callers skip computing a stamp. */
	CADENCE_API bool IsGameThreadTrackEnabled();

	/**
	 * The CVD frame number of a game-thread frame with stamp EncodedStamp: its Cadence step, EncodedStamp >> UCadenceSubsystem::GetStampFractionBits().
	 * INDEX_NONE for a frame with no stamp (INDEX_NONE or any negative value) or a step that does not fit int32.
	 *
	 * The frame number is the Cadence step, which is the physics solver frame number in the server timeline, so the viewer's NetworkTick sync
	 * should align the game-thread track with the physics tracks: the solver asserts PushData.InternalStep == CurrentFrame, so the step Cadence
	 * reads from GetInternalStep_External is the frame number the physics track traces. Several game-thread frames may share a number
	 * (zero-step frames, replays, the alignment step); the fraction is in the frame info.
	 *
	 * A client frame before its network tick offset is known stays INDEX_NONE, which NetworkTick sync does not place meaningfully (it maps to
	 * the first frame of the other track). The viewer finds a frame by lower-bound search over the numbers, which assumes they never decrease,
	 * but replays and the alignment step repeat earlier numbers, so a sync that lands inside a correction picks one of the repeated frames.
	 */
	CADENCE_API int32 FrameNumberFromStamp(int64 EncodedStamp);

	/**
	 * The CVD solver id of World's game-thread track: created on the first call (from FChaosVDRuntimeModule::GenerateUniqueID, the counter the
	 * physics solvers draw from, so it never collides with theirs) and kept for World's lifetime, across disengage and re-engage.
	 */
	CADENCE_API int32 GetOrCreateGameThreadSolverId(const UWorld& World);

	/**
	 * "Server GameThread | <map>" for a dedicated or listen server, else "Client GameThread <PIE instance, or 0> | <map>". The viewer reads a track
	 * as a server's when its whole name contains "Server", so a client on a map whose name contains it reads as a server, as physics tracks do.
	 */
	CADENCE_API FString MakeGameThreadTrackName(const UWorld& World);

	/** True while CVD is tracing (FChaosVisualDebuggerTrace::IsTracing), which happens only once a started recording's trace connection is up. */
	CADENCE_API bool IsRecordingForTest();

	/** World's counters, valid while World lives; a shared zeroed instance when World has no track yet. */
	CADENCE_API const FCadenceVDStats& GetStatsForTest(const UWorld& World);

	/** Zeroes World's counters; Cadence calls it each time it engages a world. */
	CADENCE_API void ResetStats(const UWorld& World);

	/**
	 * The frame info of World's open game-thread frame, for the frame driver to fill in what only it knows (the clock, the resim details) while
	 * the frame runs; the frame traces it as it closes. Null unless a frame of World's track is open and traced, so a refused or untraced frame
	 * costs its caller one check.
	 */
	CADENCE_API FCadenceVDFrameInfo* GetOpenFrameInfo(const UWorld& World);

	/**
	 * One game-thread frame of World's track, from construction to destruction. Traces the frame start with FrameNumberFromStamp(EncodedStamp)
	 * as its frame number and, on the track's first frame of a recording, a network tick offset of 0, since the step is already in the server
	 * timeline.
	 *
	 * EncodedStamp is step << StampFractionBits | fraction on the server's timeline, or INDEX_NONE for a frame that has no server-aligned stamp
	 * yet (a client before its offset is known), which the viewer treats as a frame without sync data. The step must fit in int32 (2^31 steps,
	 * over a year at 60 Hz); a stamp past that is ensured and traced as INDEX_NONE. The fraction is not part of the frame number; it is in the
	 * frame info.
	 *
	 * Every game-thread frame is a CVD keyframe: the track carries no delta-compressed particle data. CVD marks a solver's frames as deltas
	 * once its first frame-end event has been traced, so the scope emits no frame-end event; the viewer ignores it and ends each frame at
	 * the next one's start. The last thing in a frame is its FCadenceVDFrameInfo (GetOpenFrameInfo), traced at destruction while the channel
	 * is on. The game-thread solver context is pushed only around the scope's own trace calls, never across the frame's body, so engine work
	 * in the frame (physics tasks dispatched from World->Tick capture the current context) traces as it did before.
	 *
	 * Frames do not nest; a replay opens its own frame after the forward frame has closed. A resim frame begun inside a forward frame is not
	 * traced and counts in FCadenceVDStats::ForwardFrameOpenDuringResim; any other nesting is ensured. Either way the refused frame's stages are
	 * not traced either, so nothing lands in the open frame. No-op when IsGameThreadTrackEnabled is false.
	 */
	struct FScopedGameThreadFrame
	{
		CADENCE_API FScopedGameThreadFrame(const UWorld& World, int64 EncodedStamp, EGameThreadFrameKind Kind);
		CADENCE_API ~FScopedGameThreadFrame();

		FScopedGameThreadFrame(const FScopedGameThreadFrame&) = delete;
		FScopedGameThreadFrame& operator=(const FScopedGameThreadFrame&) = delete;

	private:
		const UWorld* World = nullptr;
		int32 SolverId = INDEX_NONE;
		int32 Attributes = 0;
		bool bOpened = false;
		bool bSuppressed = false;
	};

	/**
	 * Traces every tracked source of Cache, World's state cache, into World's open game-thread frame as a selectable, kinematic CVD particle of
	 * World's track, so the viewer files it under that solver frame. Call it where the frame's state is final: after the forward frame's capture,
	 * and in a replay frame's Recapture stage, so a replay shows the replayed pose. A frame that closes without having called it (an alignment step)
	 * calls it as it closes: the viewer deactivates a particle a keyframe does not trace, and every game-thread frame is a keyframe.
	 *
	 * - Particle index: the body's (UE::Cadence::VD::FindRecordsBody, the rule the records use: an actor's root primitive's, else the first
	 *   body the source moves, else the first below it) UniqueIdx, else a synthetic id from GameThreadSyntheticParticleBase, allocated once per
	 *   source and world. The track is its own solver id space, so a body's index does not collide with that body's particle on the physics
	 *   track. Sources that move their body are traced first; a source whose body below it already has a particle this frame (a tracked
	 *   child's) is traced as body-less, so two sources never share an index.
	 * - Geometry: the body's, with one shape entry per body shape copied from its game-thread shapes; else a default box centred on the pose,
	 *   half extents from the source's bounds when it is first seen (its actor's root component, or itself as a scene component), else
	 *   PoseMarkerHalfExtentCm, with one query-only shape entry, so the viewer draws it at query-only opacity. The viewer requires one entry per
	 *   shape: a mesh whose shape index has no entry is hidden and ensures (FChaosVDGeometryComponentUtils::UpdateCollisionDataFromShapeArray).
	 *   The boxes live for the process, as CVD caches a traced geometry's hash by its pointer for a whole recording.
	 * - Pose, without scale as the geometry carries its own: a source with a body is drawn at its body owner's game-thread pose (its primitive
	 *   component's transform, else ICadenceStateSource::GetBodyOwnerTransformForVD: an entity's mesh, its own or a descendant's), so it sits
	 *   where its physics particle does, but never from the physics particle's own pose, which a replayed frame may not have pushed. That holds
	 *   even when the body has no geometry and falls back to the default box, which is then centred on the body owner's pose. Only a source
	 *   with no body, or a body whose owner is unknown, is drawn at its own pose: GetVisualTransform_GameThread, else the summary position and
	 *   rotation.
	 * - Type Kinematic, state Kinematic, game-thread context.
	 * - Name: an FChaosVDParticleMetadata traced once per recording with the source's GetDebugName (an entity source's entity, else the
	 *   object's name) as owner and "Cadence GameThread" as component, so the outliner reads "<name> | Cadence GameThread" where the physics
	 *   particle of the same body reads "<owner> | <component>". Its ids start at a base the engine's id counter cannot reach.
	 *
	 * Attached sources are skipped, and a source without a pose counts in FCadenceVDStats::SourcesWithoutPose. The particle lands in the stage
	 * open when it is traced, else in an automatic "Between Stage Data" stage: no explicit stage is needed. No-op unless a frame of World's track
	 * is open and traced.
	 */
	CADENCE_API void TraceTrackedSourceParticles(const UWorld& World, const UCadenceStateCacheSubsystem& Cache);

	/**
	 * One explicit stage of the open game-thread frame, named from GameThreadStageNames: the frame driver's steps in a forward frame (ServerInput,
	 * WorldTick, CaptureFrame and the like), RefireInput, ResimPredictedStep and Recapture in a replay frame, ServerStateCompare and
	 * ServerStateApply between the parts of a FromClientState resim's step, and the alignment step's own steps in an alignment-step frame. CVD stages do not nest (the viewer ensures on a stage started inside an open explicit one), so stages are siblings within a
	 * frame, and a stage that started is always ended, even if the channel was switched off in between. No-op when no game-thread frame is open.
	 */
	struct FScopedGameThreadStage
	{
		CADENCE_API explicit FScopedGameThreadStage(const TCHAR* StageName);
		CADENCE_API ~FScopedGameThreadStage();

		FScopedGameThreadStage(const FScopedGameThreadStage&) = delete;
		FScopedGameThreadStage& operator=(const FScopedGameThreadStage&) = delete;

	private:
		int32 SolverId = INDEX_NONE;
		int32 Attributes = 0;
		bool bStarted = false;
	};

	/**
	 * Gates the input records: id CadenceInputs, shown as "Cadence Inputs"; off by default and switchable while recording. It records nothing
	 * unless the CadenceGameThread channel is on as well: the records are filed as a traced game-thread frame closes, and a raise that finds
	 * no traced frame open is dropped (counted in FCadenceVDStats::InputRaisesOutsideFrame, only for a world that already has a track). Each
	 * entry is filed twice: under the entity's game-thread particle, in a payload of that game-thread frame alone, which is exact per frame;
	 * and under its physics particle, in a payload that lands on the physics solver frame open in the trace stream when it is flushed, which
	 * may be one physics frame after the game-thread frames it holds. Each entry carries its own stamp and Cadence frame number, so the
	 * alignment stays readable on both.
	 */
	CVD_DECLARE_OPTIONAL_DATA_CHANNEL_EXTERN(CadenceInputs, CADENCE_API)

	/**
	 * Gates the predicts var records: id CadencePredictsVars, shown as "Cadence Predicts Vars"; off by default and switchable while recording.
	 * Its entries share the payload, and so the placement note, of the CadenceInputs records, and it too records nothing unless the
	 * CadenceGameThread channel is on.
	 */
	CVD_DECLARE_OPTIONAL_DATA_CHANNEL_EXTERN(CadencePredictsVars, CADENCE_API)

	/**
	 * Most entries a category may carry in one payload: the viewer refuses a category with more when it reads it back (the limit in
	 * FChaosVDExtraDataCategory::Serialize, Chaos ChaosVDParticleExtraData.cpp), and then files nothing of the payload, both categories lost. A
	 * category is cut to its newest entries at a flush (a resim's replays across several objects can pass this in one physics step) and while
	 * entries wait for a stalled physics step to move; the cut ones count in FCadenceVDStats::RecordEntriesDropped.
	 */
	inline constexpr int32 MaxEntriesPerCategory = 256;

	/** True while CVD is tracing and the CadenceInputs channel is on: what the input records need. Every records call returns at once otherwise. */
	CADENCE_API bool IsInputRecordsEnabled();

	/** True while CVD is tracing and the CadencePredictsVars channel is on: what the predicts var records need. */
	CADENCE_API bool IsPredictsVarsRecordsEnabled();

	/**
	 * Supplies the cacheable <predicts> vars of an object, in the order its state cache blob holds them, for the predicts var records. Cadence
	 * cannot reach the Verse predicts bindings that know them (CadenceSceneGraph depends on Cadence), so that module installs the resolver as
	 * it starts, and clears it as it shuts down. The resolver appends nothing for an object with no cacheable vars. Game thread.
	 */
	using FPredictsVarsResolver = TFunction<void(const UObject& Object, TArray<const FProperty*>& OutVars)>;
	CADENCE_API void SetPredictsVarsResolver(FPredictsVarsResolver&& Resolver);

	/**
	 * Decodes a state cache blob of Object's <predicts> vars into OutVars, in the order the resolver lists them, a struct var as one entry for
	 * each member a capture holds of it: offsets are rebuilt from that list with the capture rule (a bool is one byte, an object reference an
	 * FWeakObjectPtr, an option a set byte followed by its value's capture, a struct the captures of its <predicts> members or, where
	 * Predicts replicates it as one native value, of that value's properties, any other var its property's size, values back to back). False with OutVars empty when the blob's size is not the list's total,
	 * which includes any non-empty blob for an object with no vars; an empty blob of an object with no vars decodes to nothing and returns true.
	 */
	CADENCE_API bool DecodePredictsVars(const UObject& Object, TConstArrayView<uint8> Blob, TArray<FCadenceVDPredictsVar>& OutVars);

	/** The var-list-driven core of DecodePredictsVars, for callers (and tests) that hold the list. */
	CADENCE_API bool DecodePredictsVarsFromList(TConstArrayView<const FProperty*> Properties, TConstArrayView<uint8> Blob, TArray<FCadenceVDPredictsVar>& OutVars);

	/** Visits one recorded Verse input: its action, value, trigger event and elapsed time. */
	using FRecordedVerseInputVisitor = TFunctionRef<void(const UInputAction* Action, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime)>;

	/**
	 * Visits, in order, the Verse inputs a resim re-raises for PC, a local player without UCadencePlayerInput, when it replays Frame: what
	 * CadenceSceneGraph recorded for that frame and re-raises through UCadenceInputSubsystem::OnResimLocalInput. Cadence cannot reach that
	 * record (CadenceSceneGraph depends on Cadence), so that module installs the reader as it starts and clears it as it shuts down. The input
	 * records read it on a replay frame rather than binding OnResimLocalInput, whose binding alone changes which players a resim replays. Game thread.
	 */
	using FRecordedVerseInputReader = TFunction<void(const APlayerController& PC, uint64 Frame, FRecordedVerseInputVisitor Visit)>;
	CADENCE_API void SetRecordedVerseInputReader(FRecordedVerseInputReader&& Reader);

	/**
	 * The input records' raise sources are bound lazily, per world, only while they can record: the first traced game-thread frame of a world
	 * that opens with CVD tracing and the CadenceInputs channel on binds UVerseReplicatedInputDataComponent::OnServerInputRaised and
	 * OnClientInputExecuted (process-wide, held while any world has them bound) and that world's UCadenceInputSubsystem::OnClientRemoteInputFired.
	 * The close of a traced frame that finds CadenceInputs off, or the end of an engine frame that finds tracing, CadenceInputs or
	 * CadenceGameThread off, unbinds them, and so does UnbindRecords. The
	 * reason is Cadence's IsBound checks: a bound OnClientRemoteInputFired keeps a remote player without input sinks in a resim's replay set
	 * and makes Cadence resolve and record that player's fired input, so a recording must not change what Cadence does while it is not
	 * recording. (With CadenceSceneGraph loaded, its subsystem binds the delegate anyway, and the records add nothing to its effect.)
	 * OnResimLocalInput is never bound (see FRecordedVerseInputReader). Binding as the frame opens records that frame's raises too.
	 *
	 * Called by Cadence as it disengages World: unbinds World's sources and drops the records World still held, so none of them flush if it
	 * engages again. Game thread.
	 */
	CADENCE_API void UnbindRecords(const UWorld* World);

	/**
	 * Called as World's game-thread frame closes, before its FrameInfo is traced. With the CadenceInputs channel on, files one
	 * FCadenceVDInputFrame per tracked entity a player drives (ICadenceStateSource::GetDrivingPlayer_GameThread) under that entity's particle,
	 * with the frame fields from FrameInfo and the raises that player made in the frame. In a Resimulated frame, a local player without
	 * UCadencePlayerInput also gets the inputs the replay re-raised for it (FRecordedVerseInputReader), as ClientResim raises. An AlignmentStep
	 * frame re-raises no input, so it gets none; and under the fixed sub-tick model Cadence re-raises only for the players in the resim's replay
	 * set, which the records do not see, so a Resimulated entry can show raises for a player that resim skipped (rare: the player's own entity is
	 * normally why the resim runs). A player with UCadencePlayerInput gets no replay raises: its recorder's re-fire reaches Verse through
	 * VerseInput's own input binding, which fires no delegate in a resimulated frame. With the CadencePredictsVars channel on, files one
	 * FCadenceVDPredictsVarsFrame per object with cacheable <predicts> vars that a tracked source names: on a client the tracked object itself,
	 * from the state cache's opaque slot the frame leaves (FrameInfo.CadenceFrameNumber + 1), decoded, else the live values; on a server the
	 * tracked object and what ICadenceStateSource::ForEachRelatedObjectForVD names (an entity source: its entity and the entity's
	 * components), live.
	 *
	 * Each entry goes to two particles. The source's game-thread particle (TraceTrackedSourceParticles; for a source without a pose, the one
	 * of the object it describes part of, ICadenceStateSource::GetRecordsOwnerObjectForVD, else the one traced in this frame under its records
	 * body's index) gets, at once and into this still open frame of World's track, one payload per
	 * particle holding this frame's entries only, while the CadenceGameThread channel is on. The physics particle of the source's records body
	 * (UE::Cadence::VD::FindRecordsBody: the first body the source moves, else the first below it; a vars source answers with its entity's own
	 * body, else the first below it) collects them for EndEngineFrameRecords. An entry with neither particle counts its raises in
	 * FCadenceVDStats::InputRaisesUnmapped, or its object in PredictsVarObjectsUnmapped, and no payload is ever traced for INDEX_NONE. Clears
	 * the raise buffer, also when the records are off by now.
	 */
	CADENCE_API void EndGameThreadFrameRecords(const UWorld& World, const FCadenceVDFrameInfo& FrameInfo);

	/**
	 * Called by the frame driver after the last game-thread frame of World's engine frame. A raise arriving while a traced game-thread frame of
	 * World is open is buffered for its player, else dropped, and counted in FCadenceVDStats::InputRaisesOutsideFrame only when World already has a
	 * track; each game-thread frame files its entries as it closes (EndGameThreadFrameRecords), and the physics-keyed ones pend here until a
	 * flush. The viewer keeps one payload per particle per physics frame, the last traced, so a flush happens only once a physics step was
	 * dispatched since the last one (the solver's internal step moved): it traces one payload per particle on World's physics solver, holding every entry since the last flush in frame
	 * order, so engine frames that share a physics frame, and a resim's alignment step and replays, share a payload instead of overwriting each
	 * other. Otherwise the entries are kept (FCadenceVDStats::FlushesSkipped), however long physics stalls: no second payload is ever traced for
	 * a physics frame. The payload lands on the physics frame open in the trace stream when it is traced, which may be one after the game-thread
	 * frames it holds; each entry carries its own stamp and Cadence frame number. A category is cut to its newest MaxEntriesPerCategory entries,
	 * at a flush and while kept (FCadenceVDStats::RecordEntriesDropped).
	 */
	CADENCE_API void EndEngineFrameRecords(const UWorld& World);

	namespace Private
	{
		/**
		 * One particle's records since the last flush: one member per category, each holding one entry per game-thread frame in the order the
		 * frames closed. BuildPayload makes the particle's payload from it, one category per member that has entries.
		 */
		struct FAccumulated
		{
			TArray<FCadenceVDInputFrame> InputFrames;
			TArray<FCadenceVDPredictsVarsFrame> VarsFrames;
		};

		/** One world's records since the last flush, by the particle id they are filed under. */
		using FAccumulator = TMap<int32, FAccumulated>;

		/** One world's records waiting for a flush, and the physics step the last flush saw. */
		struct FPendingRecords
		{
			FAccumulator Accumulator;
			int32 LastFlushPhysicsStep = INDEX_NONE;
		};

		/** The two particles a source's records are filed under; either may be INDEX_NONE. */
		struct FRecordParticleIds
		{
			/** The physics particle of the source's records body (UE::Cadence::VD::FindRecordsBody), batched until a physics step moves. */
			int32 PhysicsParticleId = INDEX_NONE;

			/** The source's particle on the game-thread track, traced as the game-thread frame closes. */
			int32 GameThreadParticleId = INDEX_NONE;

			/** The entity name the source's input frame carries when it is not NAME_None, so the frame builds none; else the filing names the entity itself. */
			FName EntityName;
		};

		/** Where a game-thread frame's records go: the physics-keyed ones pending a flush, and the frame's own game-thread-keyed ones. */
		struct FRecordTargets
		{
			FAccumulator& Pending;
			FAccumulator& GameThreadFrame;
		};

		/** The fields every input frame of a game-thread frame with FrameInfo shares: the stamp, its step and fraction, the Cadence frame number and the resim kind. */
		CADENCE_API FCadenceVDInputFrame MakeInputFrameFields(const FCadenceVDFrameInfo& FrameInfo);

		/** The fields every vars frame of a game-thread frame with FrameInfo shares: the stamp, its step and fraction, the Cadence frame number and the resim kind. */
		CADENCE_API FCadenceVDPredictsVarsFrame MakePredictsVarsFrameFields(const FCadenceVDFrameInfo& FrameInfo);

#if WITH_DEV_AUTOMATION_TESTS
		/**
		 * For tests: files InputFrame under each particle of Ids that is not INDEX_NONE, or with neither counts its raises in
		 * Stats.InputRaisesUnmapped and files nothing.
		 */
		CADENCE_API void AccumulateInputFrame(FRecordTargets& Targets, const FRecordParticleIds& Ids, FCadenceVDInputFrame&& InputFrame, FCadenceVDStats& Stats);

		/**
		 * For tests: files VarsFrame under each particle of Ids that is not INDEX_NONE. A frame with no vars files nothing, and neither counts: an
		 * object without cacheable vars has no entry. With neither particle a frame with vars counts in Stats.PredictsVarObjectsUnmapped and files
		 * nothing.
		 */
		CADENCE_API void AccumulatePredictsVarsFrame(FRecordTargets& Targets, const FRecordParticleIds& Ids, FCadenceVDPredictsVarsFrame&& VarsFrame, FCadenceVDStats& Stats);

		/**
		 * For tests: the input filing of one tracked source. Files one FCadenceVDInputFrame (FrameFields, the player id, the entity name, the
		 * raises GetRaises adds for the player) under GetParticleIds() and returns the player it filed for, or null with nothing filed and nothing
		 * counted when the source does not record inputs (ICadenceStateSource::RecordsInputsForVD) or has no driving player.
		 */
		CADENCE_API const APlayerState* FileInputFrameOfSource(FRecordTargets& Targets, const ICadenceStateSource& Source, const UObject& Object, const FCadenceVDInputFrame& FrameFields,
			TFunctionRef<void(const APlayerState& Player, TArray<FCadenceVDInputRaise>& OutRaises)> GetRaises, TFunctionRef<FRecordParticleIds()> GetParticleIds, FCadenceVDStats& Stats);

		/**
		 * For tests: adds to OutVars what one var reads as from Value: the live value in its object (bCaptured false), or its capture in a blob
		 * (bCaptured true, where a bool is a plain byte rather than a bit of its property's field, an object reference an FWeakObjectPtr rather
		 * than the property's pointer, an option a set byte followed by its value's capture rather than the property's layout, and a struct its
		 * members' captures back to back). A capture is read where it lies in its blob, at any alignment. Value is null for a value
		 * inside an unset option. A value that is not a struct adds one entry, named Name. An option reports its value's kind, with a ? before
		 * its type, option{...} around a set value and false for an unset one; an option of an option has one ? for each, and one option{...}
		 * for each that is set. A captured set option whose object is gone reads as unset, the way a rewind restores it. A struct adds the
		 * entries of each of its members, named Name.Member, with the options around the struct read as options around each of them.
		 * False, with OutVars as it came in, for a value of a kind a var source does not cache.
		 */
		CADENCE_API bool AppendVarValues(const FString& Name, const FProperty& Property, const void* Value, bool bCaptured, TArray<FCadenceVDPredictsVar>& OutVars);

		/**
		 * For tests: the predicts var filing of one tracked source. Files Object's vars frame and, when ClientCache is null (a server),
		 * the frames of the objects Source names (ForEachRelatedObjectForVD), each under GetParticleIds() (called at most once, for the
		 * first object that has vars). Resolver lists an object's vars; FrameFields carries the frame's stamp, number and kind. With ClientCache
		 * an object's blob is read from it, else values are read live. Objects without vars file nothing.
		 */
		CADENCE_API void FilePredictsVarsOfSource(FRecordTargets& Targets, const ICadenceStateSource& Source, const UObject& Object, const FPredictsVarsResolver& Resolver,
			TFunctionRef<FRecordParticleIds()> GetParticleIds, const FCadenceVDPredictsVarsFrame& FrameFields, const UCadenceStateCacheSubsystem* ClientCache, FCadenceVDStats& Stats);

		/**
		 * For tests: EndGameThreadFrameRecords' game-thread emission. Calls TracePayload once per particle of GameThreadFrame, which holds one
		 * game-thread frame's entries, counts them in Stats.InputFramesTracedOnGameThread and PredictsVarFramesTracedOnGameThread, and empties it,
		 * keeping the emptied per-particle arrays for the next frame's entries.
		 */
		CADENCE_API void TraceGameThreadFrameRecords(FAccumulator& GameThreadFrame, FCadenceVDStats& Stats, TFunctionRef<void(int32 ParticleId, const FAccumulated& Accumulated)> TracePayload);

		/** For tests: the particle's payload, without the solver and particle ids, which the trace sets. */
		CADENCE_API Chaos::VisualDebugger::FChaosVDParticleExtraData BuildPayload(const FAccumulated& Accumulated);

		/** For tests: the ClientSimProxy record, under RecordedFrame, of another player's input Cadence fired (UCadenceInputSubsystem::OnClientRemoteInputFired). */
		CADENCE_API FCadenceVDInputRaise MakeRemoteInputRaise(const UInputAction* Action, ETriggerEvent TriggerEvent, const FCadenceInputEntry& Entry, uint64 RecordedFrame, bool bResim);

		/**
		 * For tests: the Server record, under RecordedFrame, of an input UVerseReplicatedInputDataComponent::OnServerInputRaised reported. OwnerRaise is
		 * the owner raise Cadence was making through that component (UCadenceInputSubsystem::GetOwnerInputRaiseInProgress), whose fraction and kind
		 * it takes; null for a raise Cadence did not make, which is Whole at fraction 0.
		 */
		CADENCE_API FCadenceVDInputRaise MakeServerInputRaise(const UInputAction* Action, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime, uint64 RecordedFrame, const FCadenceOwnerInputRaise* OwnerRaise);

		/** For tests: counts one raise buffered into a game-thread frame, in Stats.InputRaisesBuffered and under its role in Stats.InputRaisesByRole. */
		CADENCE_API void CountRecordedRaise(const FCadenceVDInputRaise& Raise, FCadenceVDStats& Stats);

		/**
		 * For tests: appends to OutRaises one ClientResim raise, bResimulating and RecordedFrame CadenceFrameNumber, per input ForEachRecorded
		 * visits for CadenceFrameNumber when ResimKind is FCadenceVDFrameInfo::ResimKindResimFrame; nothing for any other kind, which is not asked.
		 */
		CADENCE_API void AddResimRaises(uint8 ResimKind, uint64 CadenceFrameNumber, TFunctionRef<void(uint64 Frame, FRecordedVerseInputVisitor Visit)> ForEachRecorded, TArray<FCadenceVDInputRaise>& OutRaises);

		/**
		 * For tests: EndEngineFrameRecords' flush rule with the solver's internal step as PhysicsStep. Calls TracePayload once per particle and
		 * clears Pending when PhysicsStep differs from the last flush's, cutting each category to MaxEntriesPerCategory first; else keeps Pending,
		 * cut the same way. Nothing pending does nothing. True if it flushed.
		 */
		CADENCE_API bool FlushRecords(FPendingRecords& Pending, int32 PhysicsStep, FCadenceVDStats& Stats, TFunctionRef<void(int32 ParticleId, const FAccumulated& Accumulated)> TracePayload);
#endif
	}

#if WITH_DEV_AUTOMATION_TESTS
	/** The world, the particle id, the records the payload was built from and the payload as traced. */
	DECLARE_MULTICAST_DELEGATE_FourParams(FOnCadenceVDPayloadTraced, const UWorld&, int32, const Private::FAccumulated&, const Chaos::VisualDebugger::FChaosVDParticleExtraData&);

	/** For tests: fired by EndEngineFrameRecords after each physics-keyed payload it traced. */
	CADENCE_API FOnCadenceVDPayloadTraced& OnPayloadTraced();

	/** For tests: fired by EndGameThreadFrameRecords after each game-thread-keyed payload it traced, with the game-thread particle id. */
	CADENCE_API FOnCadenceVDPayloadTraced& OnGameThreadPayloadTraced();
#endif
#else
	inline constexpr bool IsGameThreadTrackEnabled()
	{
		return false;
	}

	inline int32 GetOrCreateGameThreadSolverId(const UWorld& World)
	{
		return INDEX_NONE;
	}

	inline FString MakeGameThreadTrackName(const UWorld& World)
	{
		return FString();
	}

	inline bool IsRecordingForTest()
	{
		return false;
	}

	inline const FCadenceVDStats& GetStatsForTest(const UWorld& World)
	{
		static const FCadenceVDStats EmptyStats;
		return EmptyStats;
	}

	inline void ResetStats(const UWorld& World)
	{
	}

	inline FCadenceVDFrameInfo* GetOpenFrameInfo(const UWorld& World)
	{
		return nullptr;
	}

	inline void TraceTrackedSourceParticles(const UWorld& World, const UCadenceStateCacheSubsystem& Cache)
	{
	}

	struct FScopedGameThreadFrame
	{
		FScopedGameThreadFrame(const UWorld& World, int64 EncodedStamp, EGameThreadFrameKind Kind)
		{
		}
	};

	struct FScopedGameThreadStage
	{
		explicit FScopedGameThreadStage(const TCHAR* StageName)
		{
		}
	};

	inline constexpr bool IsInputRecordsEnabled()
	{
		return false;
	}

	inline constexpr bool IsPredictsVarsRecordsEnabled()
	{
		return false;
	}

	using FPredictsVarsResolver = TFunction<void(const UObject& Object, TArray<const FProperty*>& OutVars)>;

	inline void SetPredictsVarsResolver(FPredictsVarsResolver&& Resolver)
	{
	}

	inline bool DecodePredictsVars(const UObject& Object, TConstArrayView<uint8> Blob, TArray<FCadenceVDPredictsVar>& OutVars)
	{
		OutVars.Reset();
		return false;
	}

	inline bool DecodePredictsVarsFromList(TConstArrayView<const FProperty*> Properties, TConstArrayView<uint8> Blob, TArray<FCadenceVDPredictsVar>& OutVars)
	{
		OutVars.Reset();
		return false;
	}

	using FRecordedVerseInputVisitor = TFunctionRef<void(const UInputAction* Action, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime)>;
	using FRecordedVerseInputReader = TFunction<void(const APlayerController& PC, uint64 Frame, FRecordedVerseInputVisitor Visit)>;

	inline void SetRecordedVerseInputReader(FRecordedVerseInputReader&& Reader)
	{
	}

	inline void UnbindRecords(const UWorld* World)
	{
	}

	inline void EndGameThreadFrameRecords(const UWorld& World, const FCadenceVDFrameInfo& FrameInfo)
	{
	}

	inline void EndEngineFrameRecords(const UWorld& World)
	{
	}
#endif // WITH_CHAOS_VISUAL_DEBUGGER
}
