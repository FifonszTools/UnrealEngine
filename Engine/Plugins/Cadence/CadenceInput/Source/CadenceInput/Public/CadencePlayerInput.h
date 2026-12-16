// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CadenceInputActionInstance.h"
#include "CadencePerfCounters.h"
#include "EnhancedInputComponent.h"
#include "EnhancedPlayerInput.h"
#include "InputAction.h"
#include "InputTriggers.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectKey.h"
#include "UObject/ObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "CadencePlayerInput.generated.h"

#define UE_API CADENCEINPUT_API

class UInputComponent;
class UWorld;

/**
 * A record of one executed action event delegate.
 */
USTRUCT()
struct FCadenceInputEventRecord
{
	GENERATED_BODY()

	/**
	 * A snapshot of the action instance state at execution time. This is the state that the
	 * listener observed. 
	 */
	UPROPERTY(Transient)
	FCadenceInputActionInstance ActionInstance;

	/** The action of the executed binding. */
	UPROPERTY(Transient)
	TObjectPtr<const UInputAction> Action = nullptr;

	/** The trigger event that caused the binding to execute. */
	ETriggerEvent TriggerEvent = ETriggerEvent::None;

	/**
	 * The handle of the executed binding (FInputBindingHandle::GetHandle). Clone keeps the
	 * handle. 
	 * 
	 * Use this to validate on resim if a binding still exists, and skip if it does not.
	 */
	uint32 BindingHandle = 0;

	/** The input component that held the binding at execution time. */
	TWeakObjectPtr<const UInputComponent> InputComponent;

	/**
	 * A clone of the executed binding, kept for replay. The clone holds the delegate as a weak
	 * reference. If the listener object is destroyed, a replay of this clone does nothing. It
	 * does not access freed memory.
	 */
	TSharedPtr<const FEnhancedInputActionEventBinding> Binding;
};

/** All action event delegates that executed on one Cadence simulation frame, in execution order. */
USTRUCT()
struct FCadenceInputFrameRecord
{
	GENERATED_BODY()

	/** The Cadence simulation frame on which these delegates executed. */
	uint64 CadenceFrame = 0;

	/** The executed delegates, in the order in which the firing pass dispatched them. */
	UPROPERTY(Transient)
	TArray<FCadenceInputEventRecord> Events;
};

class UCadencePlayerInput;

/** Which of a span's recorded input a re-fire raises: all of it before the step, or split so that a release the span ends on is raised after the step, which then integrates the level the frames held before it. */
enum class ECadenceSpanInputPhase : uint8
{
	All,
	/** Everything the span's plan (CadencePlanSpanEvents) does not raise after the step. */
	BeforeStep,
	/** The release the span ends on, alone. */
	AfterStep,
	/** The held levels again (Triggered, Ongoing), for a later part of a step a resim ran in parts at a server state whose first part raised All: no press, release or amount, no level a release of its action followed, and a button only when a neighbouring frame holds it too. */
	LevelsOnly,
	/** The same for a step whose first part raised BeforeStep: the release the span ends on is still to come, so the level before it stands. */
	LevelsOnlyBeforeEnd,
};

/** Whether Phase is that of a later part of a step run in parts. */
inline bool CadenceIsLevelsPhase(ECadenceSpanInputPhase Phase)
{
	return Phase == ECadenceSpanInputPhase::LevelsOnly || Phase == ECadenceSpanInputPhase::LevelsOnlyBeforeEnd;
}

/** Where one action's records last occurred in a folded span, per trigger event in Enhanced Input's firing order: Started, Ongoing, Triggered, Canceled, Completed. */
struct FCadenceSpanEventTimes
{
	static constexpr int32 NumEvents = 5;
	/** Started, Ongoing and Triggered, the presses and levels, come first in the firing order. */
	static constexpr int32 NumLevelEvents = 3;

	/** Where each event's last record lies in the span, the largest value while it has none: its frame, or a finer order when the caller records one (events at one place keep the firing order); and the span's time before that record's frame, frames without a record counted. */
	uint64 LastAt[NumEvents] = { TNumericLimits<uint64>::Max(), TNumericLimits<uint64>::Max(), TNumericLimits<uint64>::Max(), TNumericLimits<uint64>::Max(), TNumericLimits<uint64>::Max() };
	double WeightBefore[NumEvents] = { 0.0, 0.0, 0.0, 0.0, 0.0 };
	/** The frame each event's last record lies in: a press in a later frame than a level began another activation, whatever time the frames between were left. */
	uint64 FrameAt[NumEvents] = { TNumericLimits<uint64>::Max(), TNumericLimits<uint64>::Max(), TNumericLimits<uint64>::Max(), TNumericLimits<uint64>::Max(), TNumericLimits<uint64>::Max() };

	/** The event's place in the firing order, INDEX_NONE for one a span does not raise. */
	UE_API static int32 IndexOf(ETriggerEvent Event);
	UE_API static ETriggerEvent EventAt(int32 Index);

	void Note(ETriggerEvent Event, uint64 At, double WeightBeforeFrame, uint64 Frame)
	{
		if (const int32 Index = IndexOf(Event); Index != INDEX_NONE)
		{
			LastAt[Index] = At;
			WeightBefore[Index] = WeightBeforeFrame;
			FrameAt[Index] = Frame;
		}
	}
};

/** How a folded span raises one action's events: each once, in Order, those marked after the step. */
struct FCadenceSpanEventPlan
{
	/** Places in the firing order of the events the span recorded, by where their last record lies; events whose last records share a place keep the firing order. */
	TArray<int32, TInlineAllocator<FCadenceSpanEventTimes::NumEvents>> Order;
	bool bAfterStep[FCadenceSpanEventTimes::NumEvents] = { false, false, false, false, false };
};

/** Plans one action's events over a folded span. A Completed or Canceled that no press or level of the action follows is the release the span ends on, raised after the step: whenever a press or level precedes it and the level carries the release's timing in its value (bLevelCarriesTiming: an axis' mean, a summed amount); else, for a button and for an action held on entry with no record before the release, when at least half the span's time (SpanWeight, every frame counted) lies before its frame. Every other event is raised before the step. */
UE_API FCadenceSpanEventPlan CadencePlanSpanEvents(const FCadenceSpanEventTimes& Times, double SpanWeight, bool bLevelCarriesTiming = true);

/** Whether the level at EventIndex of an action's plan stands once the input before the step was raised: no press in a later frame, no other level, and no Completed or Canceled raised there, lies after it. bEndReleasePending leaves out the release the plan raises after the step. */
UE_API bool CadenceSpanLevelStands(const FCadenceSpanEventTimes& Times, const FCadenceSpanEventPlan& Plan, int32 EventIndex, bool bEndReleasePending);

/**
 * Shapes what one action's triggers and listeners read on one player input, after the action's own modifiers. It applies to that player
 * alone and needs no asset change, so a system can register it for the actions it uses. Like an action modifier, it runs after the
 * mapping-level triggers, which see the mapping's value. Its functions must not set or clear processors on the player input that calls them.
 */
struct FCadenceInputActionProcessor
{
	/** The action's value after its modifiers, before its action-level triggers evaluate it; the result keeps the action's value type. */
	TFunction<FInputActionValue(const UInputAction& Action, const FInputActionValue& Value)> ProcessValue;

	/** A hold time listeners read (the elapsed processed or triggered time); the player input keeps accumulating the unprocessed time. Must not map a positive time to 0, which reads as Enhanced Input's own reset. */
	TFunction<float(const UInputAction& Action, float ElapsedTime)> ProcessElapsedTime;
};

/** Fired around each recorded input dispatch, with the frame being recorded; never during a resimulation. */
DECLARE_MULTICAST_DELEGATE_TwoParams(FCadenceInputDispatchDelegate, const UCadencePlayerInput& /*PlayerInput*/, uint64 /*CadenceFrame*/);

/** Resolves the frame that keys a world's new records; unbound, the world's simulation frame keys them. */
DECLARE_DELEGATE_RetVal_OneParam(uint64, FCadenceInputFrameKeyDelegate, const UWorld* /*World*/);

/**
 * A UEnhancedPlayerInput subclass for network resimulation and rollback. It records each enhanced
 * input action event delegate that executes while it processes input. It groups the records by
 * Cadence simulation frame. It can execute the recorded delegates again, in order.
 *
 * There are two ways to adopt this class. Both need no other code:
 * - For the full project: set the DefaultPlayerInputClass of the project (UInputSettings) to this
 *   class, or derive the input class of the game from it. The input of each player is then recorded.
 * - For one player controller: set APlayerController::OverridePlayerInputClass to this class.
 *
 * The resimulation driver (Cadence) makes these calls:
 * - BeginResimulation.
 * - ResimulateFrame for each replayed frame, or ResimulateFrames for a group of them.
 * - EndResimulation.
 * 
 * The class does not record during a resimulation.
 *
 * Limits of version 0 (V0):
 * - The class does not track the binding lifetime. A replay dispatches the recorded clone also
 *   when the listener removed the binding after the recorded frame. A replay does not include a
 *   binding that was added after the recorded frame. Each record keeps BindingHandle for the
 *   version 2 (V2) solution.
 * - The class only records enhanced action event delegates. It does not record legacy action or
 *   axis bindings, action value bindings (polled values), or debug key bindings.
 */
UCLASS(MinimalAPI, config = Input, transient)
class UCadencePlayerInput : public UEnhancedPlayerInput
{
	GENERATED_BODY()

public:

	//~ Begin UPlayerInput interface
	UE_API virtual void ProcessInputStack(const TArray<UInputComponent*>& InputComponentStack, const float DeltaTime, const bool bGamePaused) override;
	//~ End UPlayerInput interface

	/** Returns the Cadence simulation frame that receives new records. */
	UE_API uint64 GetCurrentCadenceFrame() const;

	/** The resimulation driver sets this while it runs and clears it when it stops. Clearing it drops the record, and nothing is recorded while it is clear. */
	UE_API void SetRecordingActive(bool bActive);

	/** True when the input stack records its frames (CadenceInput.EnableRecording, and the driver is running). */
	UE_API bool IsRecordingEnabled() const;

	/** Broadcast before a recorded dispatch executes any delegate, so a listener can snapshot what they are about to change. */
	static UE_API FCadenceInputDispatchDelegate& OnBeginInputDispatch();

	/** Broadcast after a recorded dispatch, while the frame's writes are still pending, so a listener can see what the executed delegates changed. */
	static UE_API FCadenceInputDispatchDelegate& OnEndInputDispatch();

	/** The frame key source a resimulation driver binds when its slot numbering is not the world's simulation frame. */
	static UE_API FCadenceInputFrameKeyDelegate& OnResolveFrameKey();

	/** Default of CadenceInput.MaxRecordedFrames; Cadence checks at compile time that it covers its own history depth. */
	static constexpr int32 DefaultMaxRecordedFrames = 256;

	/** The record buffer depth in force (CadenceInput.MaxRecordedFrames, at least 1). */
	static UE_API int32 GetMaxRecordedFrames();

	/** The counters the Record phase times into while Owner lives; the Cadence driver sets them. */
	UE_API void SetPerfCounters(const UObject* Owner, UE::Cadence::FCadencePerfCounters* Counters);

	/** Adds the bytes the record buffer holds. */
	UE_API void GetMemoryFootprint(UE::Cadence::FCadenceMemoryFootprint& OutFootprint) const;

	/**
	 * Starts a resimulation pass. The class does not record until EndResimulation. Call this
	 * before the rewind. Then call ResimulateFrame for each replayed frame.
	 */
	UE_API void BeginResimulation();

	/**
	 * Executes each recorded delegate of the given frame again, in the original execution order.
	 * You can call this in a BeginResimulation and EndResimulation pass, or alone. In both cases,
	 * the call stops the record function for its own scope.
	 *
	 * @return true if the frame is in the buffer. An idle frame with zero events also returns
	 *         true: the record exists and shows that no delegate executed. Returns false if the
	 *         frame was not recorded, or if a trim removed it.
	 */
	UE_API bool ResimulateFrame(uint64 CadenceFrame);

	/** ResimulateFrame that executes only the recorded delegates Filter accepts, e.g. those bound on the controller's own input components. */
	UE_API bool ResimulateFrame(uint64 CadenceFrame, TFunctionRef<bool(const FCadenceInputEventRecord&)> Filter);

	/**
	 * Executes the recorded delegates of FirstFrame..LastFrame as one dispatch, each binding once, as a server frame spanning those
	 * frames would have fired them: every edge (Started, Completed, Canceled) the frames hold with its recorded value, a level
	 * (Triggered, Ongoing) with the mean value of the recorded frames weighted by FrameWeights (a frame's dt, zero included; a frame
	 * without a record is left out, a recorded frame without the binding's event weighs as zero level, a frame's repeated level event
	 * counts once with its last value), an amount IsCumulative accepts summed, a button held whole. An action's bindings fire in the
	 * order its events last occurred (CadencePlanSpanEvents), in the places its bindings were first recorded in among the others.
	 * The caller keeps a press or a release at the first frame of a range. Returns true when any frame of the range is in the buffer.
	 * A levels phase raises the held axes' standing levels alone (CadenceSpanLevelStands), of one frame or of a range.
	 */
	UE_API bool ResimulateFrames(uint64 FirstFrame, uint64 LastFrame, TConstArrayView<double> FrameWeights, TFunctionRef<bool(const FCadenceInputEventRecord&)> Filter, TFunctionRef<bool(const UInputAction*)> IsCumulative, ECadenceSpanInputPhase Phase = ECadenceSpanInputPhase::All);

	/** Ends a resimulation pass. The class records again after this call. */
	UE_API void EndResimulation();

	/** Returns true during a resimulation pass or during a standalone ResimulateFrame call. */
	bool IsResimulating() const
	{
		return bIsResimulating;
	}

	/** Gets the inclusive frame range of the buffer. @return false if the buffer is empty. */
	UE_API bool GetRecordedFrameRange(uint64& OutOldestFrame, uint64& OutNewestFrame) const;

	/** Returns a read-only view of the buffered frames, with the oldest frame first. */
	const TArray<FCadenceInputFrameRecord>& GetRecordedFrames() const
	{
		return RecordedFrames;
	}

	/** Removes each buffered frame that is older than the given frame. Cadence calls this when its rewind window moves forward. */
	UE_API void TrimRecordedFramesBefore(uint64 CadenceFrame);

	/** Removes all buffered frames. Use this when the frame timeline restarts, for example for a new match. */
	UE_API void ResetRecordedFrames();

	/** Makes the frame's level events (Triggered, Ongoing) of Action match TriggerEventMask and replay Value, as an authority applied them; edges stay as recorded, values included; a missing level event is copied from the newest earlier frame that has one, in firing order; returns true if the frame changed. */
	UE_API bool PatchRecordedFrame(uint64 CadenceFrame, const UInputAction* Action, const FInputActionValue& Value, ETriggerEvent TriggerEventMask);

	/** Game thread. Sets the one processor of Action on this player input, replacing any earlier one. It applies whether or not the input is recorded, so what is recorded is what listeners read. Processors are never copied to an async input mirror. */
	UE_API void SetActionProcessor(const UInputAction* Action, FCadenceInputActionProcessor Processor);

	/** Game thread. Removes Action's processor; its hold times continue from the unprocessed time. */
	UE_API void ClearActionProcessor(const UInputAction* Action);

protected:

	//~ Begin UEnhancedPlayerInput interface
	UE_API virtual void OnActionEventDelegateExecuted(UInputComponent* InputComponent, const FEnhancedInputActionEventBinding& Binding, const FInputActionInstance& ActionData) override;
	virtual bool HasActionProcessing() const override
	{
		return !ActionProcessors.IsEmpty();
	}
	UE_API virtual FActionProcessing GetActionProcessing(const UInputAction& Action) const override;
	UE_API virtual FInputActionValue ProcessModifiedActionValue(const UInputAction& Action, const FInputActionValue& Value) const override;
	UE_API virtual float ProcessActionElapsedTime(const UInputAction& Action, float ElapsedTime) const override;
	//~ End UEnhancedPlayerInput interface

private:

	/** Opens the record for the given frame, or enters it again. Resets the buffer if the timeline moved backwards. */
	void BeginFrameRecord(uint64 CadenceFrame);

	/** Closes the current frame record and applies the buffer limit. */
	void EndFrameRecord();

	const FCadenceInputFrameRecord* FindFrameRecord(uint64 CadenceFrame) const;

	void ResimulateFrameRecord(const FCadenceInputFrameRecord& FrameRecord, TFunctionRef<bool(const FCadenceInputEventRecord&)> Filter);

	/** The buffered frames, with the oldest frame first. CadenceInput.MaxRecordedFrames limits the count. */
	UPROPERTY(Transient)
	TArray<FCadenceInputFrameRecord> RecordedFrames;

	/** True between BeginFrameRecord and EndFrameRecord, while the class must record executed delegates. */
	bool bIsRecordingFrame = false;

	/** True during a resimulation pass. The class does not record then, so a replay cannot add records. */
	bool bIsResimulating = false;

	/** True while a resimulation driver runs (SetRecordingActive). */
	bool bRecordingActive = false;

	/** Keyed by action; FObjectKey keeps a destroyed action's entry inert until it is cleared. */
	TMap<FObjectKey, FCadenceInputActionProcessor> ActionProcessors;

	/** See SetPerfCounters; the pointer is only read while the owner lives. */
	TWeakObjectPtr<const UObject> PerfCountersOwner;
	UE::Cadence::FCadencePerfCounters* PerfCounters = nullptr;

	UE::Cadence::FCadencePerfCounters* ActivePerfCounters() const
	{
		return PerfCountersOwner.IsValid() ? PerfCounters : nullptr;
	}
};

#undef UE_API
