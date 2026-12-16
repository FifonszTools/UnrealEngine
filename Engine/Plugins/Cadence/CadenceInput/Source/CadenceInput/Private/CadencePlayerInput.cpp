// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadencePlayerInput.h"

#include "CadenceInputLog.h"
#include "CadenceMemoryTracker.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CoreMiscDefines.h"
#include "WorldTickDriver.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CadencePlayerInput)

namespace UE::CadenceInput
{
	static bool bEnableRecording = true;
	static FAutoConsoleVariableRef CVarEnableRecording(TEXT("CadenceInput.EnableRecording"),
		bEnableRecording,
		TEXT("1 = UCadencePlayerInput records each executed enhanced input action event delegate per Cadence frame. ")
		TEXT("0 = stop the recording. The class keeps the existing buffer, and a resimulation can still replay it."));

	static int32 MaxRecordedFrames = UCadencePlayerInput::DefaultMaxRecordedFrames;
	static FAutoConsoleVariableRef CVarMaxRecordedFrames(TEXT("CadenceInput.MaxRecordedFrames"),
		MaxRecordedFrames,
		TEXT("The maximum number of Cadence frames that UCadencePlayerInput keeps in its record buffer. ")
		TEXT("The class drops the oldest frame when the buffer is full. Use a value that is at least the depth of the Cadence rewind window."));
}

void UCadencePlayerInput::ProcessInputStack(const TArray<UInputComponent*>& InputComponentStack, const float DeltaTime, const bool bGamePaused)
{
	/** Not while paused: a paused world simulates no frame, so its input would be appended to the last simulated one and replayed with it.
	 *  Game thread only: a physics-thread input mirror runs this on the physics thread, and the frame key and dispatch listeners are game-thread state. */
	const bool bShouldRecord = IsInGameThread() && !bIsResimulating && !bGamePaused && IsRecordingEnabled();
	const uint64 CadenceFrame = bShouldRecord ? GetCurrentCadenceFrame() : 0;
	if (bShouldRecord)
	{
		UE::Cadence::FCadencePerfScope RecordScope(ActivePerfCounters(), UE::Cadence::EPerfPhase::Record);
		BeginFrameRecord(CadenceFrame);
		OnBeginInputDispatch().Broadcast(*this, CadenceFrame);
	}

	Super::ProcessInputStack(InputComponentStack, DeltaTime, bGamePaused);

	if (bShouldRecord)
	{
		UE::Cadence::FCadencePerfScope RecordScope(ActivePerfCounters(), UE::Cadence::EPerfPhase::Record);
		OnEndInputDispatch().Broadcast(*this, CadenceFrame);
		EndFrameRecord();
	}
}

FCadenceInputDispatchDelegate& UCadencePlayerInput::OnBeginInputDispatch()
{
	static FCadenceInputDispatchDelegate Delegate;
	return Delegate;
}

FCadenceInputDispatchDelegate& UCadencePlayerInput::OnEndInputDispatch()
{
	static FCadenceInputDispatchDelegate Delegate;
	return Delegate;
}

FCadenceInputFrameKeyDelegate& UCadencePlayerInput::OnResolveFrameKey()
{
	static FCadenceInputFrameKeyDelegate Delegate;
	return Delegate;
}

void UCadencePlayerInput::SetPerfCounters(const UObject* Owner, UE::Cadence::FCadencePerfCounters* Counters)
{
	PerfCountersOwner = Owner;
	PerfCounters = Counters;
}

void UCadencePlayerInput::GetMemoryFootprint(UE::Cadence::FCadenceMemoryFootprint& OutFootprint) const
{
	uint64 Bytes = RecordedFrames.GetAllocatedSize();
	/** Each distinct binding clone once, however many events share it, at the base size that stands for the binding's own type; the instances' trigger and modifier arrays with it. */
	TSet<const FEnhancedInputActionEventBinding*> Clones;
	for (const FCadenceInputFrameRecord& Frame : RecordedFrames)
	{
		Bytes += Frame.Events.GetAllocatedSize();
		for (const FCadenceInputEventRecord& Event : Frame.Events)
		{
			Bytes += Event.ActionInstance.GetTriggers().GetAllocatedSize() + Event.ActionInstance.GetModifiers().GetAllocatedSize();
			bool bAlreadyCounted = false;
			if (Event.Binding.IsValid())
			{
				Clones.Add(Event.Binding.Get(), &bAlreadyCounted);
				Bytes += bAlreadyCounted ? 0 : sizeof(FEnhancedInputActionEventBinding);
			}
		}
	}
	OutFootprint.Add(TEXT("PlayerInput.RecordedFrames"), Bytes, RecordedFrames.Num());
}

int32 UCadencePlayerInput::GetMaxRecordedFrames()
{
	return FMath::Max(1, UE::CadenceInput::MaxRecordedFrames);
}

uint64 UCadencePlayerInput::GetCurrentCadenceFrame() const
{
	const APlayerController* OwningController = GetOuterAPlayerController();
	const UWorld* World = OwningController ? OwningController->GetWorld() : nullptr;
	if (OnResolveFrameKey().IsBound())
	{
		return OnResolveFrameKey().Execute(World);
	}

	/** The world's own simulation frame, which a fixed-tick driver rewinds and re-advances during a resimulation; with no driver installed it is the engine frame, so the buffer degrades to one record per input tick. */
	return UE::WorldTickDriver::GetSimulationFrame(World);
}

void UCadencePlayerInput::SetRecordingActive(bool bActive)
{
	/** A record kept from an earlier run would replay into a timeline it does not belong to. */
	if (bRecordingActive && !bActive)
	{
		ResetRecordedFrames();
	}
	bRecordingActive = bActive;
}

bool UCadencePlayerInput::IsRecordingEnabled() const
{
	return UE::CadenceInput::bEnableRecording && bRecordingActive;
}

void UCadencePlayerInput::BeginResimulation()
{
	ensureMsgf(!bIsResimulating, TEXT("BeginResimulation called while already resimulating on '%s'."), *GetNameSafe(this));
	bIsResimulating = true;
}

namespace UE::Cadence::Input::Private
{
	/** Enhanced Input's firing order within a frame. */
	static const ETriggerEvent SpanEventFiringOrder[FCadenceSpanEventTimes::NumEvents] = { ETriggerEvent::Started, ETriggerEvent::Ongoing, ETriggerEvent::Triggered, ETriggerEvent::Canceled, ETriggerEvent::Completed };
}

int32 FCadenceSpanEventTimes::IndexOf(ETriggerEvent Event)
{
	for (int32 Index = 0; Index < NumEvents; ++Index)
	{
		if (UE::Cadence::Input::Private::SpanEventFiringOrder[Index] == Event)
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

ETriggerEvent FCadenceSpanEventTimes::EventAt(int32 Index)
{
	return (Index >= 0 && Index < NumEvents) ? UE::Cadence::Input::Private::SpanEventFiringOrder[Index] : ETriggerEvent::None;
}

FCadenceSpanEventPlan CadencePlanSpanEvents(const FCadenceSpanEventTimes& Times, double SpanWeight, bool bLevelCarriesTiming)
{
	constexpr uint64 NoFrame = TNumericLimits<uint64>::Max();
	FCadenceSpanEventPlan Plan;
	for (int32 Index = 0; Index < FCadenceSpanEventTimes::NumEvents; ++Index)
	{
		if (Times.LastAt[Index] != NoFrame)
		{
			Plan.Order.Add(Index);
		}
	}
	/** Stable: events whose last records share a place keep the firing order. */
	Plan.Order.StableSort([&Times](int32 A, int32 B) { return Times.LastAt[A] < Times.LastAt[B]; });

	/** Where the action's last press or level lies in the span. */
	bool bAnyLevel = false;
	uint64 LastLevelAt = 0;
	for (int32 Index = 0; Index < FCadenceSpanEventTimes::NumLevelEvents; ++Index)
	{
		if (Times.LastAt[Index] != NoFrame)
		{
			LastLevelAt = bAnyLevel ? FMath::Max(LastLevelAt, Times.LastAt[Index]) : Times.LastAt[Index];
			bAnyLevel = true;
		}
	}
	for (int32 Index = FCadenceSpanEventTimes::NumLevelEvents; Index < FCadenceSpanEventTimes::NumEvents; ++Index)
	{
		if (Times.LastAt[Index] == NoFrame)
		{
			continue;
		}
		/** A press or level at the release's own place came before it, by the firing order. */
		const bool bLevelAfter = bAnyLevel && LastLevelAt > Times.LastAt[Index];
		/** A level that carries the release's timing in its value makes any release after it the span's end; a button's release, and one of an action held on entry with no record before it, ends the span when most of the span came before it. */
		const bool bEndsSpan = (bAnyLevel && bLevelCarriesTiming) || (SpanWeight > 0.0 && Times.WeightBefore[Index] >= 0.5 * SpanWeight);
		Plan.bAfterStep[Index] = !bLevelAfter && bEndsSpan;
	}
	return Plan;
}

bool CadenceSpanLevelStands(const FCadenceSpanEventTimes& Times, const FCadenceSpanEventPlan& Plan, int32 EventIndex, bool bEndReleasePending)
{
	const int32 LevelPlace = Plan.Order.IndexOfByKey(EventIndex);
	if (LevelPlace == INDEX_NONE)
	{
		return false;
	}
	for (int32 Place = LevelPlace + 1; Place < Plan.Order.Num(); ++Place)
	{
		const int32 LaterIndex = Plan.Order[Place];
		const ETriggerEvent Later = FCadenceSpanEventTimes::EventAt(LaterIndex);
		const bool bRelease = Later == ETriggerEvent::Completed || Later == ETriggerEvent::Canceled;
		/** A press in a later frame began another activation; one in the level's own frame is its own press, which another component's binding raised after it. */
		const bool bPressedAgain = Later == ETriggerEvent::Started && Times.FrameAt[LaterIndex] > Times.FrameAt[EventIndex];
		/** An Ongoing the action went on to Triggered from, or the other way, is no longer its level. */
		const bool bOtherLevel = Later == ETriggerEvent::Triggered || Later == ETriggerEvent::Ongoing;
		if (bPressedAgain || bOtherLevel || (bRelease && !(bEndReleasePending && Plan.bAfterStep[LaterIndex])))
		{
			return false;
		}
	}
	return true;
}

bool UCadencePlayerInput::ResimulateFrame(uint64 CadenceFrame)
{
	return ResimulateFrame(CadenceFrame, [](const FCadenceInputEventRecord&) { return true; });
}

bool UCadencePlayerInput::ResimulateFrame(uint64 CadenceFrame, TFunctionRef<bool(const FCadenceInputEventRecord&)> Filter)
{
	const FCadenceInputFrameRecord* FrameRecord = FindFrameRecord(CadenceFrame);
	if (FrameRecord == nullptr)
	{
		UE_LOGF(LogCadenceInput, Verbose, "[%ls] No recorded input for cadence frame %llu (buffer holds %d frames).",
			*GetNameSafe(this), CadenceFrame, RecordedFrames.Num());
		return false;
	}

	TGuardValue<bool> ResimGuard(bIsResimulating, true);
	ResimulateFrameRecord(*FrameRecord, Filter);
	return true;
}

bool UCadencePlayerInput::ResimulateFrames(uint64 FirstFrame, uint64 LastFrame, TConstArrayView<double> FrameWeights, TFunctionRef<bool(const FCadenceInputEventRecord&)> Filter, TFunctionRef<bool(const UInputAction*)> IsCumulative, ECadenceSpanInputPhase Phase)
{
	/** A later part of a step run in parts resolves its levels as a span does, of one frame too: each binding once, by its action's plan. */
	const bool bLevels = CadenceIsLevelsPhase(Phase);
	if (LastFrame <= FirstFrame && !bLevels)
	{
		/** One frame has no span to end on: everything is raised before the step. */
		return Phase != ECadenceSpanInputPhase::AfterStep && ResimulateFrame(FirstFrame, Filter);
	}

	/** One entry per recorded binding, in the order the bindings were first recorded; a binding has one trigger event. */
	struct FMergedBinding
	{
		uint32 BindingHandle = 0;
		TWeakObjectPtr<const UInputComponent> InputComponent;
		FCadenceInputEventRecord Template;
		FVector Weighted = FVector::ZeroVector;
		FVector Sum = FVector::ZeroVector;
		FVector LastValue = FVector::ZeroVector;
		uint64 LastValueFrame = TNumericLimits<uint64>::Max();
		FVector LastContribution = FVector::ZeroVector;
		bool bAny = false;
		/** The binding's action, as its place among the span's actions. */
		int32 ActionIndex = INDEX_NONE;
	};
	TArray<FMergedBinding, TInlineAllocator<16>> Bindings;
	/** Per action, in the order the actions were first recorded: where each of its trigger events last occurred in the span. */
	struct FSpanAction
	{
		const UInputAction* Action = nullptr;
		FCadenceSpanEventTimes Times;
		/** An axis' mean and a summed amount carry in their value how long the action was held; a button's level does not. */
		bool bLevelCarriesTiming = true;
	};
	TArray<FSpanAction, TInlineAllocator<8>> Actions;
	/** The records' own order over the span: the delegates' real execution order, finer than the frame. */
	uint64 NextRecordOrder = 0;
	double TotalWeight = 0.0;
	/** The span's whole time, frames without a record included: a release is placed in the span on it, the action having stayed as it was through those frames. */
	double SpanWeight = 0.0;
	bool bAnyFrame = false;

	for (uint64 Frame = FirstFrame; Frame <= LastFrame; ++Frame)
	{
		const int32 Index = static_cast<int32>(Frame - FirstFrame);
		/** The caller's weight stands, zero included (a frame a dispatch cap left without time); a frame outside the weights weighs one. */
		const double Weight = FrameWeights.IsValidIndex(Index) ? FMath::Max(FrameWeights[Index], 0.0) : 1.0;
		const double SpanWeightBeforeFrame = SpanWeight;
		SpanWeight += Weight;
		const FCadenceInputFrameRecord* FrameRecord = FindFrameRecord(Frame);
		/** A frame without a record (no input tick ran, or it was trimmed) is left out of the mean: its level held on unseen. */
		if (FrameRecord == nullptr)
		{
			continue;
		}
		TotalWeight += Weight;
		bAnyFrame = true;
		for (const FCadenceInputEventRecord& EventRecord : FrameRecord->Events)
		{
			if (!EventRecord.Binding.IsValid() || !Filter(EventRecord))
			{
				continue;
			}
			FMergedBinding* Merged = Bindings.FindByPredicate([&EventRecord](const FMergedBinding& Entry)
			{
				return Entry.BindingHandle == EventRecord.BindingHandle && Entry.InputComponent == EventRecord.InputComponent;
			});
			if (Merged == nullptr)
			{
				Merged = &Bindings.AddDefaulted_GetRef();
				Merged->BindingHandle = EventRecord.BindingHandle;
				Merged->InputComponent = EventRecord.InputComponent;
			}
			Merged->Template = EventRecord;
			Merged->bAny = true;
			int32 ActionIndex = Actions.IndexOfByPredicate([&EventRecord](const FSpanAction& Entry) { return Entry.Action == EventRecord.Action; });
			if (ActionIndex == INDEX_NONE)
			{
				ActionIndex = Actions.AddDefaulted();
				Actions[ActionIndex].Action = EventRecord.Action;
				Actions[ActionIndex].bLevelCarriesTiming = EventRecord.Action == nullptr || EventRecord.Action->ValueType != EInputActionValueType::Boolean || IsCumulative(EventRecord.Action);
			}
			Merged->ActionIndex = ActionIndex;
			Actions[ActionIndex].Times.Note(EventRecord.TriggerEvent, NextRecordOrder++, SpanWeightBeforeFrame, Frame);
			if (EventRecord.TriggerEvent == ETriggerEvent::Triggered || EventRecord.TriggerEvent == ETriggerEvent::Ongoing)
			{
				/** The Axis3D getter is the raw storage whatever the action's type, and the typed constructor at dispatch clears the components past the type, so a Boolean reads and rebuilds as X alone. */
				const FVector Value = EventRecord.ActionInstance.GetRawValue().Get<FVector>();
				/** A frame's later level event for the binding replaces its earlier one in the mean: the frame weighs once, whatever it recorded. */
				const FVector Contribution = Value * Weight;
				Merged->Weighted += (Merged->LastValueFrame == Frame) ? Contribution - Merged->LastContribution : Contribution;
				/** And in the sum: a cumulative amount is the frame's, counted once. */
				Merged->Sum += (Merged->LastValueFrame == Frame) ? Value - Merged->LastValue : Value;
				Merged->LastValueFrame = Frame;
				Merged->LastContribution = Contribution;
				Merged->LastValue = Value;
			}
		}
	}
	if (!bAnyFrame)
	{
		UE_LOGF(LogCadenceInput, Verbose, "[%ls] No recorded input for cadence frames %llu..%llu (buffer holds %d frames).",
			*GetNameSafe(this), FirstFrame, LastFrame, RecordedFrames.Num());
		return false;
	}

	/** Each action's events are raised in the order its plan gives: a release before the press that followed it, and the release the span ends on after the step. */
	TArray<FCadenceSpanEventPlan, TInlineAllocator<8>> Plans;
	for (const FSpanAction& Action : Actions)
	{
		Plans.Add(CadencePlanSpanEvents(Action.Times, SpanWeight, Action.bLevelCarriesTiming));
	}
	auto RankOf = [&Bindings, &Plans](int32 BindingIndex)
	{
		const FMergedBinding& Binding = Bindings[BindingIndex];
		return Plans[Binding.ActionIndex].Order.IndexOfByKey(FCadenceSpanEventTimes::IndexOf(Binding.Template.TriggerEvent));
	};
	/** An action's bindings keep the places they were first recorded in among the other actions' and take the plan's order among themselves. */
	TArray<int32, TInlineAllocator<16>> DispatchOrder;
	DispatchOrder.SetNumUninitialized(Bindings.Num());
	for (int32 ActionIndex = 0; ActionIndex < Actions.Num(); ++ActionIndex)
	{
		TArray<int32, TInlineAllocator<8>> Places;
		for (int32 BindingIndex = 0; BindingIndex < Bindings.Num(); ++BindingIndex)
		{
			if (Bindings[BindingIndex].ActionIndex == ActionIndex)
			{
				Places.Add(BindingIndex);
			}
		}
		TArray<int32, TInlineAllocator<8>> Ordered = Places;
		Ordered.StableSort([&RankOf](int32 A, int32 B) { return RankOf(A) < RankOf(B); });
		for (int32 Place = 0; Place < Places.Num(); ++Place)
		{
			DispatchOrder[Places[Place]] = Ordered[Place];
		}
	}

	/** 1 when Frame's record holds a level of the binding, 0 when it holds none, INDEX_NONE when the frame has no record. */
	auto LevelHeldIn = [this, &Filter](uint64 Frame, const FMergedBinding& Binding) -> int32
	{
		const FCadenceInputFrameRecord* Record = FindFrameRecord(Frame);
		if (Record == nullptr)
		{
			return INDEX_NONE;
		}
		for (const FCadenceInputEventRecord& EventRecord : Record->Events)
		{
			const bool bLevelEvent = EventRecord.TriggerEvent == ETriggerEvent::Triggered || EventRecord.TriggerEvent == ETriggerEvent::Ongoing;
			if (bLevelEvent && EventRecord.BindingHandle == Binding.BindingHandle && EventRecord.InputComponent == Binding.InputComponent && Filter(EventRecord))
			{
				return 1;
			}
		}
		return 0;
	};

	/** Dispatch from the merged copies: a resimulated delegate can run gameplay code that changes the record buffer. */
	TGuardValue<bool> ResimGuard(bIsResimulating, true);
	for (const int32 BindingIndex : DispatchOrder)
	{
		FMergedBinding& Merged = Bindings[BindingIndex];
		if (!Merged.bAny || !Merged.Template.Binding.IsValid())
		{
			continue;
		}
		const ETriggerEvent Event = Merged.Template.TriggerEvent;
		const int32 EventIndex = FCadenceSpanEventTimes::IndexOf(Event);
		if (bLevels)
		{
			/** A held level alone, and only one the input before the step left standing: an amount was the first part's, and so was a level neither neighbouring frame holds, which can be the action's one press. */
			const UInputAction* Action = Merged.Template.Action;
			const bool bLevel = Event == ETriggerEvent::Triggered || Event == ETriggerEvent::Ongoing;
			const bool bAmount = Action == nullptr || IsCumulative(Action);
			if (!bLevel || bAmount || !CadenceSpanLevelStands(Actions[Merged.ActionIndex].Times, Plans[Merged.ActionIndex], EventIndex, Phase == ECadenceSpanInputPhase::LevelsOnlyBeforeEnd))
			{
				continue;
			}
			/** Until the frame after is recorded a first frame cannot be told from a one-shot: an axis is taken as held, a button as pressed once. */
			const int32 HeldAfter = LevelHeldIn(LastFrame + 1, Merged);
			const bool bHeldBefore = FirstFrame > 0 && LevelHeldIn(FirstFrame - 1, Merged) == 1;
			if (!bHeldBefore && HeldAfter != 1 && (HeldAfter != INDEX_NONE || Action->ValueType == EInputActionValueType::Boolean))
			{
				continue;
			}
		}
		else if (Phase != ECadenceSpanInputPhase::All)
		{
			const bool bAfterStep = EventIndex != INDEX_NONE && Plans[Merged.ActionIndex].bAfterStep[EventIndex];
			if (bAfterStep != (Phase == ECadenceSpanInputPhase::AfterStep))
			{
				continue;
			}
		}
		if (Event == ETriggerEvent::Triggered || Event == ETriggerEvent::Ongoing)
		{
			const FInputActionValue& Recorded = Merged.Template.ActionInstance.GetRawValue();
			FVector Value = Merged.LastValue;
			if (IsCumulative(Merged.Template.Action))
			{
				Value = Merged.Sum;
			}
			else if (Recorded.GetValueType() != EInputActionValueType::Boolean)
			{
				Value = (TotalWeight > 0.0) ? Merged.Weighted / TotalWeight : Merged.LastValue;
			}
			Merged.Template.ActionInstance.SetValue(FInputActionValue(Recorded.GetValueType(), Value));
		}
		Merged.Template.Binding->Execute(Merged.Template.ActionInstance);
	}
	return true;
}

void UCadencePlayerInput::EndResimulation()
{
	ensureMsgf(bIsResimulating, TEXT("EndResimulation called without a matching BeginResimulation on '%s'."), *GetNameSafe(this));
	bIsResimulating = false;
}

bool UCadencePlayerInput::GetRecordedFrameRange(uint64& OutOldestFrame, uint64& OutNewestFrame) const
{
	if (RecordedFrames.IsEmpty())
	{
		return false;
	}
	OutOldestFrame = RecordedFrames[0].CadenceFrame;
	OutNewestFrame = RecordedFrames.Last().CadenceFrame;
	return true;
}

void UCadencePlayerInput::TrimRecordedFramesBefore(uint64 CadenceFrame)
{
	int32 NumToTrim = 0;
	while (NumToTrim < RecordedFrames.Num() && RecordedFrames[NumToTrim].CadenceFrame < CadenceFrame)
	{
		++NumToTrim;
	}
	if (NumToTrim > 0)
	{
		RecordedFrames.RemoveAt(0, NumToTrim);
	}
}

void UCadencePlayerInput::ResetRecordedFrames()
{
	RecordedFrames.Reset();
	bIsRecordingFrame = false;
}

namespace UE::CadenceInput
{
	static bool SetRecordValue(FCadenceInputEventRecord& EventRecord, const FInputActionValue& Value)
	{
		const FInputActionValue& RecordedValue = EventRecord.ActionInstance.GetRawValue();
		if (RecordedValue.GetValueType() == Value.GetValueType() && RecordedValue.Get<FVector>() == Value.Get<FVector>())
		{
			return false;
		}
		EventRecord.ActionInstance.SetValue(Value);
		return true;
	}

	/** Enhanced Input fires one action's events in this order within a tick. */
	static int32 GetFiringRank(ETriggerEvent TriggerEvent)
	{
		switch (TriggerEvent)
		{
		case ETriggerEvent::Started:   return 0;
		case ETriggerEvent::Ongoing:   return 1;
		case ETriggerEvent::Triggered: return 2;
		case ETriggerEvent::Canceled:  return 3;
		case ETriggerEvent::Completed: return 4;
		default:                       return 5;
		}
	}
}

bool UCadencePlayerInput::PatchRecordedFrame(uint64 CadenceFrame, const UInputAction* Action, const FInputActionValue& Value, ETriggerEvent TriggerEventMask)
{
	const int32 FrameIndex = RecordedFrames.IndexOfByPredicate([CadenceFrame](const FCadenceInputFrameRecord& FrameRecord)
		{
			return FrameRecord.CadenceFrame == CadenceFrame;
		});
	if (FrameIndex == INDEX_NONE || Action == nullptr)
	{
		return false;
	}

	LLM_SCOPE_BYTAG(Cadence_Input);
	static const ETriggerEvent LevelEvents[] = { ETriggerEvent::Triggered, ETriggerEvent::Ongoing };

	bool bChanged = false;
	ETriggerEvent RecordedLevels = ETriggerEvent::None;
	TArray<FCadenceInputEventRecord>& Events = RecordedFrames[FrameIndex].Events;
	for (int32 Index = Events.Num() - 1; Index >= 0; --Index)
	{
		FCadenceInputEventRecord& EventRecord = Events[Index];
		if (EventRecord.Action != Action)
		{
			continue;
		}

		const bool bIsLevel = EventRecord.TriggerEvent == ETriggerEvent::Triggered || EventRecord.TriggerEvent == ETriggerEvent::Ongoing;
		if (bIsLevel && !EnumHasAnyFlags(TriggerEventMask, EventRecord.TriggerEvent))
		{
			Events.RemoveAt(Index);
			bChanged = true;
			continue;
		}

		/** Only level events carry the authority's value; an edge keeps the value its handler saw on the forward pass. */
		if (bIsLevel)
		{
			RecordedLevels |= EventRecord.TriggerEvent;
			bChanged |= UE::CadenceInput::SetRecordValue(EventRecord, Value);
		}
	}

	for (const ETriggerEvent Level : LevelEvents)
	{
		if (!EnumHasAnyFlags(TriggerEventMask, Level) || EnumHasAnyFlags(RecordedLevels, Level))
		{
			continue;
		}

		/** Every record of the newest earlier frame that executed this level event: one per bound component. */
		TArray<FCadenceInputEventRecord, TInlineAllocator<2>> Templates;
		for (int32 EarlierIndex = FrameIndex - 1; EarlierIndex >= 0 && Templates.IsEmpty(); --EarlierIndex)
		{
			for (const FCadenceInputEventRecord& Candidate : RecordedFrames[EarlierIndex].Events)
			{
				if (Candidate.Action == Action && Candidate.TriggerEvent == Level && Candidate.Binding.IsValid())
				{
					Templates.Add(Candidate);
				}
			}
		}

		/** Inserted in firing order, ahead of this action's later events, so a replay never runs Triggered after the frame's Completed or Canceled. */
		const int32 LevelRank = UE::CadenceInput::GetFiringRank(Level);
		int32 InsertIndex = Events.Num();
		for (int32 Index = 0; Index < Events.Num(); ++Index)
		{
			if (Events[Index].Action == Action && UE::CadenceInput::GetFiringRank(Events[Index].TriggerEvent) > LevelRank)
			{
				InsertIndex = Index;
				break;
			}
		}

		for (FCadenceInputEventRecord& Template : Templates)
		{
			UE::CadenceInput::SetRecordValue(Template, Value);
			Events.Insert(MoveTemp(Template), InsertIndex++);
			bChanged = true;
		}
	}

	return bChanged;
}

void UCadencePlayerInput::SetActionProcessor(const UInputAction* Action, FCadenceInputActionProcessor Processor)
{
	check(IsInGameThread());
	if (!Action)
	{
		return;
	}
	RestoreUnprocessedElapsedTimes(Action);
	ActionProcessors.Add(FObjectKey(Action), MoveTemp(Processor));
}

void UCadencePlayerInput::ClearActionProcessor(const UInputAction* Action)
{
	check(IsInGameThread());
	if (Action && ActionProcessors.Remove(FObjectKey(Action)) > 0)
	{
		RestoreUnprocessedElapsedTimes(Action);
	}
}

UEnhancedPlayerInput::FActionProcessing UCadencePlayerInput::GetActionProcessing(const UInputAction& Action) const
{
	FActionProcessing Processing;
	if (const FCadenceInputActionProcessor* Processor = ActionProcessors.Find(FObjectKey(&Action)))
	{
		Processing.bValue = static_cast<bool>(Processor->ProcessValue);
		Processing.bElapsedTime = static_cast<bool>(Processor->ProcessElapsedTime);
	}
	return Processing;
}

FInputActionValue UCadencePlayerInput::ProcessModifiedActionValue(const UInputAction& Action, const FInputActionValue& Value) const
{
	const FCadenceInputActionProcessor* Processor = ActionProcessors.Find(FObjectKey(&Action));
	return (Processor && Processor->ProcessValue) ? Processor->ProcessValue(Action, Value) : Value;
}

float UCadencePlayerInput::ProcessActionElapsedTime(const UInputAction& Action, float ElapsedTime) const
{
	const FCadenceInputActionProcessor* Processor = ActionProcessors.Find(FObjectKey(&Action));
	return (Processor && Processor->ProcessElapsedTime) ? Processor->ProcessElapsedTime(Action, ElapsedTime) : ElapsedTime;
}

void UCadencePlayerInput::OnActionEventDelegateExecuted(UInputComponent* InputComponent, const FEnhancedInputActionEventBinding& Binding, const FInputActionInstance& ActionData)
{
	// A delegate can trim or reset the buffer during the tick. Then there is no open record.
	if (!bIsRecordingFrame || RecordedFrames.IsEmpty())
	{
		return;
	}

	UE::Cadence::FCadencePerfScope RecordScope(ActivePerfCounters(), UE::Cadence::EPerfPhase::Record);
	LLM_SCOPE_BYTAG(Cadence_Input);
	FCadenceInputEventRecord& EventRecord = RecordedFrames.Last().Events.AddDefaulted_GetRef();
	EventRecord.ActionInstance = FCadenceInputActionInstance(ActionData);
	EventRecord.Action = Binding.GetAction();
	EventRecord.TriggerEvent = Binding.GetTriggerEvent();
	EventRecord.BindingHandle = Binding.GetHandle();
	EventRecord.InputComponent = InputComponent;
	EventRecord.Binding = MakeShareable(Binding.Clone().Release());
}

void UCadencePlayerInput::BeginFrameRecord(uint64 CadenceFrame)
{
	if (!RecordedFrames.IsEmpty())
	{
		const uint64 NewestFrame = RecordedFrames.Last().CadenceFrame;
		if (CadenceFrame < NewestFrame)
		{
			// The frame source moved backwards outside a resimulation, for example for a new
			// match. The buffered history does not apply to the new timeline. Discard it.
			UE_LOGF(LogCadenceInput, Log, "[%ls] Cadence frame went backwards (%llu -> %llu) outside a resimulation; resetting the input record buffer.",
				*GetNameSafe(this), NewestFrame, CadenceFrame);
			ResetRecordedFrames();
		}
		else if (CadenceFrame == NewestFrame)
		{
			// A second input tick on the same cadence frame appends to the same record.
			bIsRecordingFrame = true;
			return;
		}
	}

	LLM_SCOPE_BYTAG(Cadence_Input);
	FCadenceInputFrameRecord& NewRecord = RecordedFrames.AddDefaulted_GetRef();
	NewRecord.CadenceFrame = CadenceFrame;
	bIsRecordingFrame = true;
}

void UCadencePlayerInput::EndFrameRecord()
{
	bIsRecordingFrame = false;

	const int32 MaxFrames = GetMaxRecordedFrames();
	if (RecordedFrames.Num() > MaxFrames)
	{
		RecordedFrames.RemoveAt(0, RecordedFrames.Num() - MaxFrames);
	}
}

const FCadenceInputFrameRecord* UCadencePlayerInput::FindFrameRecord(uint64 CadenceFrame) const
{
	return RecordedFrames.FindByPredicate([CadenceFrame](const FCadenceInputFrameRecord& FrameRecord)
		{
			return FrameRecord.CadenceFrame == CadenceFrame;
		});
}

void UCadencePlayerInput::ResimulateFrameRecord(const FCadenceInputFrameRecord& FrameRecord, TFunctionRef<bool(const FCadenceInputEventRecord&)> Filter)
{
	// A replayed delegate can run gameplay code that changes the record buffer, for example a
	// bind, an unbind, or a trim. Thus dispatch from a copy, not from the live array.
	TArray<FCadenceInputEventRecord> EventsToResim = FrameRecord.Events;
	for (const FCadenceInputEventRecord& EventRecord : EventsToResim)
	{
		if (EventRecord.Binding.IsValid() && Filter(EventRecord))
		{
			EventRecord.Binding->Execute(EventRecord.ActionInstance);
		}
	}
}
