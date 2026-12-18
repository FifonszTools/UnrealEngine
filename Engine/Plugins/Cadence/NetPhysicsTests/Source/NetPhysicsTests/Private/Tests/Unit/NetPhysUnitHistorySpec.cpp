// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestSettings.h"
#include "NetPhysTestSpec.h"
#include "NetPhysUnitHisTypes.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "RewindData.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/UniquePtr.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitHistory
{
	using FPayloadHistory = TNetRewindHistory<FNetPhysUnitHisPayload>;
	using FLegacyHistory = TNetRewindHistory<FNetPhysUnitHisLegacyData, true>;
	using FLegacyTypeAsPayloadHistory = TNetRewindHistory<FNetPhysUnitHisLegacyData, false>;

	/** An entry of local frame Frame whose server frame is Frame + FrameOffset. */
	static FNetPhysUnitHisPayload MakeEntry(const int32 Frame, const float Value, const int32 FrameOffset = 0)
	{
		FNetPhysUnitHisPayload Entry;
		Entry.LocalFrame = Frame;
		Entry.ServerFrame = Frame + FrameOffset;
		Entry.Value = Value;
		Entry.Trail = FString::FromInt(Frame);
		return Entry;
	}

	static FNetPhysUnitHisLegacyData MakeLegacyEntry(const int32 Frame, const float Value)
	{
		FNetPhysUnitHisLegacyData Entry;
		Entry.LocalFrame = Frame;
		Entry.ServerFrame = Frame;
		Entry.Value = Value;
		return Entry;
	}

	static void RecordEntry(FPayloadHistory& History, const FNetPhysUnitHisPayload& Entry)
	{
		History.RecordData(Entry.LocalFrame, &Entry);
	}

	/** A batch as the receiving side holds it after deserialization: entry I in slot I, the local frame still equal to the server frame. */
	static FPayloadHistory MakeBatch(const TConstArrayView<FNetPhysUnitHisPayload> Entries)
	{
		FPayloadHistory Batch(Entries.Num());
		for (int32 Index = 0; Index < Entries.Num(); ++Index)
		{
			Batch.RecordData(Index, &Entries[Index]);
		}
		return Batch;
	}

	static const FNetPhysUnitHisPayload* FindEntry(const FPayloadHistory& History, const int32 Frame)
	{
		return History.HasValidData(Frame) ? &History.GetDataHistoryConst()[static_cast<int32>(History.GetFrameIndex(Frame))] : nullptr;
	}

	static FString DescribeEntry(const FNetPhysUnitHisPayload* Entry)
	{
		if (Entry == nullptr)
		{
			return TEXT("no entry");
		}
		return FString::Printf(TEXT("frame=%d server=%d value=%.3f altered=%d received=%d important=%d trail=%s"),
			Entry->LocalFrame, Entry->ServerFrame, Entry->Value, Entry->bDataAltered ? 1 : 0, Entry->bReceivedData ? 1 : 0, Entry->bImportant ? 1 : 0, *Entry->Trail);
	}

	static bool IsNear(const float A, const float B)
	{
		return FMath::IsNearlyEqual(A, B, 1.e-3f);
	}

	static int32 CountValidFrames(const Chaos::FBaseRewindHistory& History, const int32 FirstFrame, const int32 LastFrame)
	{
		int32 Count = 0;
		for (int32 Frame = FirstFrame; Frame <= LastFrame; ++Frame)
		{
			Count += History.HasValidData(Frame) ? 1 : 0;
		}
		return Count;
	}

	static int32 SumApplyCalls(const TArray<FNetPhysUnitHisLegacyData>& Entries)
	{
		int32 Sum = 0;
		for (const FNetPhysUnitHisLegacyData& Entry : Entries)
		{
			Sum += Entry.NumApplyCalls;
		}
		return Sum;
	}

	static int32 SumValidateCalls(const TArray<FNetPhysUnitHisLegacyData>& Entries)
	{
		int32 Sum = 0;
		for (const FNetPhysUnitHisLegacyData& Entry : Entries)
		{
			Sum += Entry.NumValidateCalls;
		}
		return Sum;
	}

	/** A collection of one input per server frame, as an input RPC delivers it. */
	static FNetworkPhysicsDataCollection MakeCollection(const TConstArrayView<int32> ServerFrames)
	{
		FNetworkPhysicsDataCollection Collection;
		for (const int32 ServerFrame : ServerFrames)
		{
			Collection.DataArray.Add(TInstancedStruct<FNetPhysUnitHisPayload>::Make(MakeEntry(ServerFrame, static_cast<float>(ServerFrame))));
		}
		return Collection;
	}

	/** Puts an async input's history back the way the engine does before it reuses the input. */
	static void RecycleAsyncInputHistory(Chaos::FBaseRewindHistory& AsyncInputData)
	{
		AsyncInputData.ResizeDataHistory(0, EAllowShrinking::No);
		AsyncInputData.ResetFast();
	}

	/** Records which frames the server validated. */
	class FValidationRecorder : public INetworkPhysicsInputState_Internal
	{
	public:
		virtual ~FValidationRecorder() = default;

		virtual void BuildInput(FNetworkPhysicsPayload& Input) const override
		{
		}

		virtual void ValidateInput(FNetworkPhysicsPayload& Input) const override
		{
			ValidatedFrames.Add(Input.LocalFrame);
		}

		virtual void ApplyInput(const FNetworkPhysicsPayload& Input) override
		{
		}

		virtual void BuildState(FNetworkPhysicsPayload& State) const override
		{
		}

		virtual void ApplyState(const FNetworkPhysicsPayload& State) override
		{
		}

		bool HasValidated(const int32 Frame) const
		{
			return ValidatedFrames.Contains(Frame);
		}

		mutable TArray<int32> ValidatedFrames;
	};

	/** One input RPC of the payload model as the server takes it in at step Step: into the async input, validated, then received by the history. */
	static void DeliverInputsToServer(TNetworkPhysicsDataHelper<FNetPhysUnitHisPayload>& Helper, FValidationRecorder& Validation, Chaos::FBaseRewindHistory& History,
		TUniquePtr<Chaos::FBaseRewindHistory>& AsyncInputData, const TConstArrayView<int32> ServerFrames, const int32 Step)
	{
		if (AsyncInputData)
		{
			RecycleAsyncInputHistory(*AsyncInputData);
		}
		UE::NetworkPhysicsUtils::ApplyCollectionToAsyncHistory(MakeCollection(ServerFrames), Helper, AsyncInputData);
		if (AsyncInputData && AsyncInputData->HasDataInHistory())
		{
			Helper.ValidateData(AsyncInputData.Get(), Validation);
			History.ReceiveNewData(*AsyncInputData, /*FrameOffset*/ 0, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ Step);
		}
	}
}

/** Unit.History: the rewind history container that holds inputs and states per frame, without a world. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitHistorySpec, "Unit.History", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitHistorySpec)

void FNetPhysUnitHistorySpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitHistory;

	Case(TEXT("U-HIS-01 Record and extract by exact frame"), [this]()
	{
		FScopedNetPhysicsSettings Settings;
		Settings.SetFrameRatio(1);

		FPayloadHistory History(8);
		Check(TEXT("U-HIS-01.1"), History.GetHistorySize() == 8 && !History.HasDataInHistory() && History.GetLatestFrame() == INDEX_NONE,
			FString::Printf(TEXT("a new history of 8 frames holds no data: size %d, has data %d, latest frame %d"), History.GetHistorySize(), History.HasDataInHistory() ? 1 : 0, History.GetLatestFrame()));

		const FNetPhysUnitHisPayload Entry3 = MakeEntry(3, 30.0f);
		const bool bRecorded3 = History.RecordData(3, &Entry3);
		Check(TEXT("U-HIS-01.2"), bRecorded3 && History.HasDataInHistory() && History.GetLatestFrame() == 3,
			FString::Printf(TEXT("recording frame 3 succeeds and makes it the latest frame: recorded %d, has data %d, latest frame %d"), bRecorded3 ? 1 : 0, History.HasDataInHistory() ? 1 : 0, History.GetLatestFrame()));
		Check(TEXT("U-HIS-01.3"), History.HasValidData(3) && !History.HasValidData(2) && !History.HasValidData(4) && !History.HasValidData(11),
			FString::Printf(TEXT("only frame 3 is valid: frame 3 %d, frame 2 %d, frame 4 %d, frame 11 (same slot) %d"),
				History.HasValidData(3) ? 1 : 0, History.HasValidData(2) ? 1 : 0, History.HasValidData(4) ? 1 : 0, History.HasValidData(11) ? 1 : 0));

		FNetPhysUnitHisPayload Extracted;
		const bool bExtracted3 = History.ExtractData(3, /*bResetSolver*/ false, &Extracted, /*bExactFrame*/ true);
		Check(TEXT("U-HIS-01.4"), bExtracted3 && Extracted.LocalFrame == 3 && IsNear(Extracted.Value, 30.0f) && !Extracted.bDataAltered,
			FString::Printf(TEXT("exact extraction of frame 3 returns the recorded entry unaltered: extracted %d, %s"), bExtracted3 ? 1 : 0, *DescribeEntry(&Extracted)));

		FNetPhysUnitHisPayload Untouched = MakeEntry(77, -7.0f);
		const bool bExtracted11 = History.ExtractData(11, /*bResetSolver*/ false, &Untouched, /*bExactFrame*/ true);
		Check(TEXT("U-HIS-01.5"), !bExtracted11 && Untouched.LocalFrame == 77 && IsNear(Untouched.Value, -7.0f),
			FString::Printf(TEXT("exact extraction of frame 11, whose slot holds frame 3, fails and leaves the output alone: extracted %d, %s"), bExtracted11 ? 1 : 0, *DescribeEntry(&Untouched)));

		const FNetPhysUnitHisPayload Entry11 = MakeEntry(11, 110.0f);
		History.RecordData(11, &Entry11);
		Check(TEXT("U-HIS-01.6"), History.HasValidData(11) && !History.HasValidData(3) && History.GetLatestFrame() == 11,
			FString::Printf(TEXT("frame 11 takes the slot of frame 3: frame 11 %d, frame 3 %d, latest frame %d"), History.HasValidData(11) ? 1 : 0, History.HasValidData(3) ? 1 : 0, History.GetLatestFrame()));
		const bool bExtracted3AfterWrap = History.ExtractData(3, /*bResetSolver*/ false, &Untouched, /*bExactFrame*/ true);
		const bool bExtracted11AfterWrap = History.ExtractData(11, /*bResetSolver*/ false, &Extracted, /*bExactFrame*/ true);
		Check(TEXT("U-HIS-01.7"), !bExtracted3AfterWrap && bExtracted11AfterWrap && Extracted.LocalFrame == 11 && IsNear(Extracted.Value, 110.0f),
			FString::Printf(TEXT("after the wrap frame 3 is gone and frame 11 is extracted: frame 3 extracted %d, frame 11 extracted %d, %s"), bExtracted3AfterWrap ? 1 : 0, bExtracted11AfterWrap ? 1 : 0, *DescribeEntry(&Extracted)));

		History.SetRecordDataIncremental(true);
		const FNetPhysUnitHisPayload Older3 = MakeEntry(3, 31.0f);
		const FNetPhysUnitHisPayload Same11 = MakeEntry(11, 111.0f);
		const FNetPhysUnitHisPayload Newer19 = MakeEntry(19, 190.0f);
		const bool bRecordedOlder = History.RecordData(3, &Older3);
		const bool bRecordedSame = History.RecordData(11, &Same11);
		const FNetPhysUnitHisPayload* SlotAfterRefusals = FindEntry(History, 11);
		const bool bSlotKept = SlotAfterRefusals != nullptr && IsNear(SlotAfterRefusals->Value, 110.0f);
		const bool bRecordedNewer = History.RecordData(19, &Newer19);
		History.SetRecordDataIncremental(false);
		Check(TEXT("U-HIS-01.8"), !bRecordedOlder && !bRecordedSame && bSlotKept && bRecordedNewer && History.HasValidData(19),
			FString::Printf(TEXT("an incremental history refuses a frame that is not above the slot's and takes a newer one: older recorded %d, same recorded %d, slot kept %d, newer recorded %d, frame 19 valid %d"),
				bRecordedOlder ? 1 : 0, bRecordedSame ? 1 : 0, bSlotKept ? 1 : 0, bRecordedNewer ? 1 : 0, History.HasValidData(19) ? 1 : 0));

		FPayloadHistory Receiver(8);
		RecordEntry(Receiver, MakeEntry(5, 50.0f));
		FPayloadHistory NegativeBatch = MakeBatch({ MakeEntry(2, 20.0f) });
		Receiver.ReceiveNewData(NegativeBatch, /*FrameOffset*/ 4, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ INDEX_NONE);
		const FNetPhysUnitHisPayload& NegativeSlot = Receiver.GetDataHistoryConst()[static_cast<int32>(Receiver.GetFrameIndex(-2))];
		Check(TEXT("U-HIS-01.9"), !Receiver.HasValidData(-2) && Receiver.GetLatestFrame() == 5 && NegativeSlot.LocalFrame == 0 && !NegativeSlot.bReceivedData,
			FString::Printf(TEXT("a received entry whose local frame is -2 is rejected: frame -2 valid %d, latest frame %d, its slot holds %s"),
				Receiver.HasValidData(-2) ? 1 : 0, Receiver.GetLatestFrame(), *DescribeEntry(&NegativeSlot)));

		FPayloadHistory Direct(8);
		const FNetPhysUnitHisPayload NegativeEntry = MakeEntry(-1, -10.0f);
		LogValue(TEXT("DirectRecordOfNegativeFrameReturned"), Direct.RecordData(-1, &NegativeEntry) ? 1.0 : 0.0);
		LogValue(TEXT("DirectRecordOfNegativeFrameIsValid"), Direct.HasValidData(-1) ? 1.0 : 0.0);
	});

	Case(TEXT("U-HIS-02 Extract a missing frame"), [this]()
	{
		FPayloadHistory History(8);
		RecordEntry(History, MakeEntry(2, 20.0f, 100));
		RecordEntry(History, MakeEntry(6, 60.0f, 100));

		FNetPhysUnitHisPayload Between;
		const bool bBetween = History.ExtractData(4, /*bResetSolver*/ false, &Between, /*bExactFrame*/ false);
		Check(TEXT("U-HIS-02.1"), bBetween && Between.LocalFrame == 4 && Between.ServerFrame == 104 && Between.bDataAltered,
			FString::Printf(TEXT("frame 4 between frames 2 and 6 is extracted, restamped to frame 4 and server frame 104, and flagged altered: extracted %d, %s"), bBetween ? 1 : 0, *DescribeEntry(&Between)));
		Check(TEXT("U-HIS-02.2"), Between.NumInterpolations == 1 && Between.InterpolatedMinFrame == 2 && Between.InterpolatedMaxFrame == 6 && IsNear(Between.InterpolatedAlpha, 0.5f) && IsNear(Between.Value, 40.0f),
			FString::Printf(TEXT("it is interpolated once between the closest earlier frame 2 and the closest later frame 6 at alpha 0.5, value 40: interpolations %d, min %d, max %d, alpha %.3f, value %.3f"),
				Between.NumInterpolations, Between.InterpolatedMinFrame, Between.InterpolatedMaxFrame, Between.InterpolatedAlpha, Between.Value));

		const FNetPhysUnitHisPayload* Stored2 = FindEntry(History, 2);
		const FNetPhysUnitHisPayload* Stored6 = FindEntry(History, 6);
		Check(TEXT("U-HIS-02.3"), !History.HasValidData(4) && Stored2 != nullptr && !Stored2->bDataAltered && IsNear(Stored2->Value, 20.0f) && Stored6 != nullptr && !Stored6->bDataAltered && IsNear(Stored6->Value, 60.0f),
			FString::Printf(TEXT("the extraction writes nothing into the history: frame 4 valid %d, frame 2 %s, frame 6 %s"), History.HasValidData(4) ? 1 : 0, *DescribeEntry(Stored2), *DescribeEntry(Stored6)));

		FNetPhysUnitHisPayload Untouched = MakeEntry(77, -7.0f);
		const bool bExact4 = History.ExtractData(4, /*bResetSolver*/ false, &Untouched, /*bExactFrame*/ true);
		Check(TEXT("U-HIS-02.4"), !bExact4 && Untouched.LocalFrame == 77, FString::Printf(TEXT("exact extraction of the missing frame 4 fails: extracted %d, %s"), bExact4 ? 1 : 0, *DescribeEntry(&Untouched)));

		FNetPhysUnitHisPayload After;
		const bool bAfter = History.ExtractData(7, /*bResetSolver*/ false, &After, /*bExactFrame*/ false);
		Check(TEXT("U-HIS-02.5"), bAfter && After.LocalFrame == 7 && After.ServerFrame == 107 && After.bDataAltered && After.NumInterpolations == 0 && IsNear(After.Value, 60.0f),
			FString::Printf(TEXT("frame 7 with no later entry is a copy of frame 6, restamped to frame 7 and server frame 107, flagged altered, not interpolated: extracted %d, interpolations %d, %s"),
				bAfter ? 1 : 0, After.NumInterpolations, *DescribeEntry(&After)));

		FNetPhysUnitHisPayload WithinBuffer;
		const bool bWithinBuffer = History.ExtractData(13, /*bResetSolver*/ false, &WithinBuffer, /*bExactFrame*/ false);
		Check(TEXT("U-HIS-02.6"), bWithinBuffer && WithinBuffer.LocalFrame == 13 && WithinBuffer.ServerFrame == 113 && IsNear(WithinBuffer.Value, 60.0f),
			FString::Printf(TEXT("frame 13, less than one buffer length of 8 past the latest frame 6, is still a copy of frame 6: extracted %d, %s"), bWithinBuffer ? 1 : 0, *DescribeEntry(&WithinBuffer)));

		Untouched = MakeEntry(77, -7.0f);
		const bool bBeyondBuffer = History.ExtractData(15, /*bResetSolver*/ false, &Untouched, /*bExactFrame*/ false);
		Check(TEXT("U-HIS-02.7"), !bBeyondBuffer && Untouched.LocalFrame == 77,
			FString::Printf(TEXT("frame 15, more than one buffer length of 8 past the latest frame 6, is not extracted: extracted %d, %s"), bBeyondBuffer ? 1 : 0, *DescribeEntry(&Untouched)));
		FNetPhysUnitHisPayload AtBufferLength;
		LogValue(TEXT("ExtractedAtLatestPlusBufferLength"), History.ExtractData(14, /*bResetSolver*/ false, &AtBufferLength, /*bExactFrame*/ false) ? 1.0 : 0.0);

		FPayloadHistory Full(4);
		for (int32 Frame = 8; Frame <= 11; ++Frame)
		{
			RecordEntry(Full, MakeEntry(Frame, static_cast<float>(Frame)));
		}
		Untouched = MakeEntry(77, -7.0f);
		const bool bNoEarlier = Full.ExtractData(6, /*bResetSolver*/ false, &Untouched, /*bExactFrame*/ false);
		Check(TEXT("U-HIS-02.8"), !bNoEarlier && Untouched.LocalFrame == 77,
			FString::Printf(TEXT("frame 6 of a history that holds only frames 8 to 11 has no earlier entry and is not extracted: extracted %d, %s"), bNoEarlier ? 1 : 0, *DescribeEntry(&Untouched)));

		/** Char.: a slot never written counts as an entry of frame 0, so a frame before the first recorded one is interpolated from default data. */
		FPayloadHistory Fresh(8);
		RecordEntry(Fresh, MakeEntry(2, 20.0f));
		FNetPhysUnitHisPayload BeforeFirst;
		const bool bBeforeFirst = Fresh.ExtractData(1, /*bResetSolver*/ false, &BeforeFirst, /*bExactFrame*/ false);
		Check(TEXT("U-HIS-02.9"), bBeforeFirst && BeforeFirst.LocalFrame == 1 && BeforeFirst.bDataAltered && BeforeFirst.InterpolatedMinFrame == 0 && BeforeFirst.InterpolatedMaxFrame == 2 && IsNear(BeforeFirst.Value, 10.0f),
			FString::Printf(TEXT("frame 1 of a new history that holds only frame 2 is interpolated between the never-written slot 0 and frame 2: extracted %d, min %d, max %d, %s"),
				bBeforeFirst ? 1 : 0, BeforeFirst.InterpolatedMinFrame, BeforeFirst.InterpolatedMaxFrame, *DescribeEntry(&BeforeFirst)));

		FLegacyHistory Legacy(8);
		const FNetPhysUnitHisLegacyData Legacy2 = MakeLegacyEntry(2, 20.0f);
		const FNetPhysUnitHisLegacyData Legacy6 = MakeLegacyEntry(6, 60.0f);
		Legacy.RecordData(2, &Legacy2);
		Legacy.RecordData(6, &Legacy6);
		FNetPhysUnitHisLegacyData LegacyBetween;
		const bool bLegacyBetween = Legacy.ExtractData(4, /*bResetSolver*/ false, &LegacyBetween, /*bExactFrame*/ false);
		Check(TEXT("U-HIS-02.10"), bLegacyBetween && LegacyBetween.LocalFrame == 4 && LegacyBetween.bDataAltered && LegacyBetween.NumInterpolations == 1 && LegacyBetween.InterpolatedMinFrame == 2 && LegacyBetween.InterpolatedMaxFrame == 6,
			FString::Printf(TEXT("the legacy data model interpolates frame 4 between frames 2 and 6 too: extracted %d, frame %d, altered %d, interpolations %d, min %d, max %d"),
				bLegacyBetween ? 1 : 0, LegacyBetween.LocalFrame, LegacyBetween.bDataAltered ? 1 : 0, LegacyBetween.NumInterpolations, LegacyBetween.InterpolatedMinFrame, LegacyBetween.InterpolatedMaxFrame));
	});

	Case(TEXT("U-HIS-03 ReceiveNewData record rule"), [this]()
	{
		FScopedNetPhysicsSettings Settings;
		Settings.SetFrameRatio(1);

		FPayloadHistory History(8);
		RecordEntry(History, MakeEntry(2, 2.0f));
		RecordEntry(History, MakeEntry(4, 4.0f));

		FPayloadHistory NewerBatch = MakeBatch({ MakeEntry(10, 100.0f) });
		const int32 RewindFrame = History.ReceiveNewData(NewerBatch, /*FrameOffset*/ 0, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ INDEX_NONE);
		const FNetPhysUnitHisPayload* Stored10 = FindEntry(History, 10);
		Check(TEXT("U-HIS-03.1"), Stored10 != nullptr && IsNear(Stored10->Value, 100.0f) && Stored10->bReceivedData && !Stored10->bImportant && !History.HasValidData(2) && History.GetLatestFrame() == 10 && RewindFrame == INDEX_NONE,
			FString::Printf(TEXT("frame 10 is newer than frame 2 in its slot and is recorded as received: %s, frame 2 valid %d, latest frame %d, rewind frame %d"),
				*DescribeEntry(Stored10), History.HasValidData(2) ? 1 : 0, History.GetLatestFrame(), RewindFrame));

		FPayloadHistory PredictionBatch = MakeBatch({ MakeEntry(4, 44.0f) });
		History.ReceiveNewData(PredictionBatch, /*FrameOffset*/ 0, /*CompareDataForRewind*/ false, /*bImportant*/ true, /*TryInjectAtFrame*/ INDEX_NONE);
		const FNetPhysUnitHisPayload* Stored4 = FindEntry(History, 4);
		Check(TEXT("U-HIS-03.2"), Stored4 != nullptr && IsNear(Stored4->Value, 44.0f) && Stored4->bReceivedData && Stored4->bImportant,
			FString::Printf(TEXT("frame 4 held as an unreceived, unaltered prediction is overwritten by the received entry, flagged received and important: %s"), *DescribeEntry(Stored4)));

		FPayloadHistory RepeatBatch = MakeBatch({ MakeEntry(4, 45.0f) });
		History.ReceiveNewData(RepeatBatch, /*FrameOffset*/ 0, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ INDEX_NONE);
		Stored4 = FindEntry(History, 4);
		Check(TEXT("U-HIS-03.3"), Stored4 != nullptr && IsNear(Stored4->Value, 44.0f) && Stored4->bImportant,
			FString::Printf(TEXT("a second entry for frame 4, already received, is rejected: %s"), *DescribeEntry(Stored4)));

		FPayloadHistory OlderBatch = MakeBatch({ MakeEntry(2, 22.0f) });
		History.ReceiveNewData(OlderBatch, /*FrameOffset*/ 0, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ INDEX_NONE);
		Stored10 = FindEntry(History, 10);
		Check(TEXT("U-HIS-03.4"), !History.HasValidData(2) && Stored10 != nullptr && IsNear(Stored10->Value, 100.0f),
			FString::Printf(TEXT("an entry for frame 2, whose slot holds the newer frame 10, is rejected: frame 2 valid %d, slot holds %s"), History.HasValidData(2) ? 1 : 0, *DescribeEntry(Stored10)));

		FPayloadHistory OffsetBatch = MakeBatch({ MakeEntry(113, 113.0f) });
		History.ReceiveNewData(OffsetBatch, /*FrameOffset*/ 100, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ INDEX_NONE);
		const FNetPhysUnitHisPayload* Stored13 = FindEntry(History, 13);
		Check(TEXT("U-HIS-03.5"), Stored13 != nullptr && Stored13->ServerFrame == 113 && Stored13->bReceivedData && History.GetLatestFrame() == 13,
			FString::Printf(TEXT("with a frame offset of 100 the entry of server frame 113 is recorded at local frame 13: %s, latest frame %d"), *DescribeEntry(Stored13), History.GetLatestFrame()));
	});

	Case(TEXT("U-HIS-04 Late entry for a frame the receiver produced itself"), [this]()
	{
		FScopedNetPhysicsSettings Settings;
		Settings.SetFrameRatio(1);

		FPayloadHistory History(8);
		FNetPhysUnitHisPayload Produced5 = MakeEntry(5, 500.0f);
		Produced5.bDataAltered = true;
		RecordEntry(History, Produced5);

		FPayloadHistory Batch = MakeBatch({ MakeEntry(5, 50.0f), MakeEntry(6, 60.0f) });
		History.ReceiveNewData(Batch, /*FrameOffset*/ 0, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ INDEX_NONE);
		const FNetPhysUnitHisPayload* Stored5 = FindEntry(History, 5);
		const FNetPhysUnitHisPayload* Stored6 = FindEntry(History, 6);
		Check(TEXT("U-HIS-04.1"), Stored5 != nullptr && IsNear(Stored5->Value, 500.0f) && Stored5->Trail == TEXT("5") && Stored5->bDataAltered,
			FString::Printf(TEXT("the late entry does not replace the entry the receiver produced for frame 5: %s"), *DescribeEntry(Stored5)));
		Check(TEXT("U-HIS-04.2"), Stored6 != nullptr && Stored6->Trail == TEXT("(6<5)") && IsNear(Stored6->Value, 55.0f) && Stored6->bDataAltered && Stored6->bReceivedData,
			FString::Printf(TEXT("the late entry is merged into the next entry of the batch, frame 6, which is recorded flagged altered: %s"), *DescribeEntry(Stored6)));
		Check(TEXT("U-HIS-04.3"), Stored5 != nullptr && Stored5->bReceivedData,
			FString::Printf(TEXT("the produced entry of frame 5 is flagged received, so a redundant copy is not merged again: %s"), *DescribeEntry(Stored5)));

		FPayloadHistory RedundantBatch = MakeBatch({ MakeEntry(5, 50.0f), MakeEntry(6, 60.0f) });
		History.ReceiveNewData(RedundantBatch, /*FrameOffset*/ 0, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ INDEX_NONE);
		Stored5 = FindEntry(History, 5);
		Stored6 = FindEntry(History, 6);
		Check(TEXT("U-HIS-04.4"), Stored5 != nullptr && IsNear(Stored5->Value, 500.0f) && Stored6 != nullptr && Stored6->Trail == TEXT("(6<5)") && IsNear(Stored6->Value, 55.0f),
			FString::Printf(TEXT("a redundant copy of the batch changes neither frame: frame 5 %s, frame 6 %s"), *DescribeEntry(Stored5), *DescribeEntry(Stored6)));

		FNetPhysUnitHisPayload Produced7 = MakeEntry(7, 700.0f);
		Produced7.bDataAltered = true;
		RecordEntry(History, Produced7);
		FPayloadHistory LastBatch = MakeBatch({ MakeEntry(7, 70.0f) });
		History.ReceiveNewData(LastBatch, /*FrameOffset*/ 0, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ INDEX_NONE);
		const FNetPhysUnitHisPayload* Stored7 = FindEntry(History, 7);
		Check(TEXT("U-HIS-04.5"), Stored7 != nullptr && IsNear(Stored7->Value, 700.0f) && Stored7->Trail == TEXT("7") && History.GetLatestFrame() == 7 && !History.HasValidData(8),
			FString::Printf(TEXT("a late entry with no next entry in its batch is discarded: frame 7 %s, latest frame %d, frame 8 valid %d"), *DescribeEntry(Stored7), History.GetLatestFrame(), History.HasValidData(8) ? 1 : 0));
	});

	Case(TEXT("U-HIS-05 Empty-buffer injection"), [this]()
	{
		FScopedNetPhysicsSettings Settings;
		Settings.SetFrameRatio(1);

		FPayloadHistory History(8);
		FPayloadHistory FirstBatch = MakeBatch({ MakeEntry(2, 20.0f), MakeEntry(3, 30.0f) });
		History.ReceiveNewData(FirstBatch, /*FrameOffset*/ 0, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ 3);
		Check(TEXT("U-HIS-05.1"), History.GetLatestFrame() == 3 && CountValidFrames(History, 2, 3) == 2 && !History.HasValidData(4),
			FString::Printf(TEXT("a batch that reaches the current step 3 injects nothing: latest frame %d, frames 2 to 3 valid %d, frame 4 valid %d"), History.GetLatestFrame(), CountValidFrames(History, 2, 3), History.HasValidData(4) ? 1 : 0));

		FPayloadHistory RedundantBatch = MakeBatch({ MakeEntry(2, 20.0f), MakeEntry(3, 30.0f) });
		History.ReceiveNewData(RedundantBatch, /*FrameOffset*/ 0, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ 6);
		const FNetPhysUnitHisPayload* Injected = FindEntry(History, 6);
		Check(TEXT("U-HIS-05.2"), Injected != nullptr && IsNear(Injected->Value, 30.0f) && Injected->Trail == TEXT("3") && Injected->ServerFrame == 6,
			FString::Printf(TEXT("with the buffer empty at step 6 a copy of the last entry of the batch, frame 3, is recorded at frame 6: %s"), *DescribeEntry(Injected)));
		Check(TEXT("U-HIS-05.3"), Injected != nullptr && Injected->bDataAltered && !Injected->bReceivedData,
			FString::Printf(TEXT("the injected entry is flagged altered and not received: %s"), *DescribeEntry(Injected)));
		Check(TEXT("U-HIS-05.4"), !History.HasValidData(4) && !History.HasValidData(5) && History.GetLatestFrame() == 6,
			FString::Printf(TEXT("only the current step is injected: frame 4 valid %d, frame 5 valid %d, latest frame %d"), History.HasValidData(4) ? 1 : 0, History.HasValidData(5) ? 1 : 0, History.GetLatestFrame()));

		FPayloadHistory AheadHistory(8);
		FPayloadHistory AheadBatch = MakeBatch({ MakeEntry(7, 70.0f) });
		AheadHistory.ReceiveNewData(AheadBatch, /*FrameOffset*/ 0, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ 6);
		Check(TEXT("U-HIS-05.5"), AheadHistory.HasValidData(7) && !AheadHistory.HasValidData(6),
			FString::Printf(TEXT("a batch that reaches past the current step 6 injects nothing: frame 7 valid %d, frame 6 valid %d"), AheadHistory.HasValidData(7) ? 1 : 0, AheadHistory.HasValidData(6) ? 1 : 0));

		FPayloadHistory OffsetHistory(8);
		FPayloadHistory OffsetBatch = MakeBatch({ MakeEntry(103, 30.0f) });
		OffsetHistory.ReceiveNewData(OffsetBatch, /*FrameOffset*/ 100, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ 6);
		const FNetPhysUnitHisPayload* OffsetInjected = FindEntry(OffsetHistory, 6);
		Check(TEXT("U-HIS-05.6"), OffsetInjected != nullptr && OffsetInjected->ServerFrame == 106 && OffsetInjected->bDataAltered && !OffsetInjected->bReceivedData && OffsetHistory.HasValidData(3),
			FString::Printf(TEXT("with a frame offset of 100 the entry injected at local frame 6 carries server frame 106: %s, frame 3 valid %d"), *DescribeEntry(OffsetInjected), OffsetHistory.HasValidData(3) ? 1 : 0));
	});

	Case(TEXT("U-HIS-06 MergeData over a gap"), [this]()
	{
		FPayloadHistory History(8);
		FNetPhysUnitHisPayload Stale4 = MakeEntry(4, 4.0f);
		Stale4.bReceivedData = true;
		Stale4.bImportant = true;
		FNetPhysUnitHisPayload Stale5 = MakeEntry(5, 5.0f);
		Stale5.bReceivedData = true;
		Stale5.bImportant = true;
		RecordEntry(History, Stale4);
		RecordEntry(History, Stale5);
		RecordEntry(History, MakeEntry(10, 100.0f, 100));
		RecordEntry(History, MakeEntry(11, 110.0f, 100));

		FNetPhysUnitHisPayload Target = MakeEntry(14, 140.0f, 100);
		History.MergeData(10, &Target);
		Check(TEXT("U-HIS-06.1"), Target.Trail == TEXT("(14<(I13<(I12<(11<10))))"),
			FString::Printf(TEXT("frames 10 to 13 are accumulated oldest to newest, the missing frames 12 and 13 as interpolated entries, and merged into the target: trail %s"), *Target.Trail));
		Check(TEXT("U-HIS-06.2"), IsNear(Target.Value, 130.625f),
			FString::Printf(TEXT("the missing frames enter the merge with the values interpolated between frame 11 and the target, 120 and 130, which gives 130.625: value %.3f"), Target.Value));
		Check(TEXT("U-HIS-06.3"), Target.bDataAltered && Target.LocalFrame == 14 && Target.ServerFrame == 114,
			FString::Printf(TEXT("the target is flagged altered and keeps its frames: %s"), *DescribeEntry(&Target)));

		/** Char.: the synthesised entries are written into the history, and keep the received and important flags of the entries their slots held before. */
		const FNetPhysUnitHisPayload* Synthesised12 = FindEntry(History, 12);
		const FNetPhysUnitHisPayload* Synthesised13 = FindEntry(History, 13);
		Check(TEXT("U-HIS-06.4"), Synthesised12 != nullptr && Synthesised12->ServerFrame == 112 && Synthesised12->bDataAltered && IsNear(Synthesised12->Value, 120.0f) && Synthesised12->InterpolatedMinFrame == 11 && Synthesised12->InterpolatedMaxFrame == 14
			&& Synthesised13 != nullptr && Synthesised13->ServerFrame == 113 && Synthesised13->bDataAltered && IsNear(Synthesised13->Value, 130.0f) && Synthesised13->InterpolatedMinFrame == 12 && Synthesised13->InterpolatedMaxFrame == 14,
			FString::Printf(TEXT("the history now holds frames 12 and 13, altered, interpolated towards the target: frame 12 %s, frame 13 %s"), *DescribeEntry(Synthesised12), *DescribeEntry(Synthesised13)));
		Check(TEXT("U-HIS-06.5"), Synthesised12 != nullptr && Synthesised12->bReceivedData && Synthesised12->bImportant && Synthesised13 != nullptr && Synthesised13->bReceivedData && Synthesised13->bImportant,
			FString::Printf(TEXT("they keep the received and important flags of frames 4 and 5, which held their slots: frame 12 %s, frame 13 %s"), *DescribeEntry(Synthesised12), *DescribeEntry(Synthesised13)));

		FNetPhysUnitHisPayload SameFrame = MakeEntry(20, 200.0f);
		History.MergeData(20, &SameFrame);
		Check(TEXT("U-HIS-06.6"), SameFrame.Trail == TEXT("20") && !SameFrame.bDataAltered && IsNear(SameFrame.Value, 200.0f),
			FString::Printf(TEXT("a merge from the target's own frame changes nothing: %s"), *DescribeEntry(&SameFrame)));

		FPayloadHistory Dense(8);
		RecordEntry(Dense, MakeEntry(1, 10.0f));
		RecordEntry(Dense, MakeEntry(2, 20.0f));
		RecordEntry(Dense, MakeEntry(3, 30.0f));
		FNetPhysUnitHisPayload DenseTarget = MakeEntry(4, 40.0f);
		Dense.MergeData(1, &DenseTarget);
		Check(TEXT("U-HIS-06.7"), DenseTarget.Trail == TEXT("(4<(3<(2<1)))") && DenseTarget.bDataAltered,
			FString::Printf(TEXT("without a gap the recorded frames 1 to 3 are accumulated oldest to newest: %s"), *DescribeEntry(&DenseTarget)));
	});

	Case(TEXT("U-HIS-07 Resize"), [this]()
	{
		/** Char.: a resize keeps the entries in their slots, so they no longer sit where their frames index. */
		FPayloadHistory Grown(4);
		for (int32 Frame = 4; Frame <= 7; ++Frame)
		{
			RecordEntry(Grown, MakeEntry(Frame, static_cast<float>(Frame)));
		}
		Check(TEXT("U-HIS-07.1"), CountValidFrames(Grown, 4, 7) == 4, FString::Printf(TEXT("before the resize frames 4 to 7 are valid: %d of 4"), CountValidFrames(Grown, 4, 7)));

		Grown.ResizeDataHistory(8);
		const TArray<FNetPhysUnitHisPayload>& GrownEntries = Grown.GetDataHistoryConst();
		Check(TEXT("U-HIS-07.2"), Grown.GetHistorySize() == 8 && GrownEntries.Num() == 8 && GrownEntries[0].LocalFrame == 4 && GrownEntries[3].LocalFrame == 7,
			FString::Printf(TEXT("after growing to 8 the entries are still in slots 0 to 3: size %d, slot 0 holds frame %d, slot 3 holds frame %d"), Grown.GetHistorySize(), GrownEntries[0].LocalFrame, GrownEntries[3].LocalFrame));
		Check(TEXT("U-HIS-07.3"), CountValidFrames(Grown, 4, 7) == 0 && Grown.GetLatestFrame() == 7 && Grown.HasDataInHistory(),
			FString::Printf(TEXT("none of frames 4 to 7 is valid any more, while the latest frame still reads 7: valid %d of 4, latest frame %d, has data %d"), CountValidFrames(Grown, 4, 7), Grown.GetLatestFrame(), Grown.HasDataInHistory() ? 1 : 0));
		FNetPhysUnitHisPayload Untouched = MakeEntry(77, -7.0f);
		const bool bExtractedLatest = Grown.ExtractData(7, /*bResetSolver*/ false, &Untouched, /*bExactFrame*/ true);
		Check(TEXT("U-HIS-07.4"), !bExtractedLatest, FString::Printf(TEXT("exact extraction of the latest frame 7 fails after the resize: extracted %d"), bExtractedLatest ? 1 : 0));

		FPayloadHistory Shrunk(8);
		for (int32 Frame = 8; Frame <= 15; ++Frame)
		{
			RecordEntry(Shrunk, MakeEntry(Frame, static_cast<float>(Frame)));
		}
		Shrunk.ResizeDataHistory(6);
		const TArray<FNetPhysUnitHisPayload>& ShrunkEntries = Shrunk.GetDataHistoryConst();
		Check(TEXT("U-HIS-07.5"), Shrunk.GetHistorySize() == 6 && ShrunkEntries.Num() == 6 && ShrunkEntries[0].LocalFrame == 8 && ShrunkEntries[5].LocalFrame == 13 && CountValidFrames(Shrunk, 8, 15) == 0 && Shrunk.GetLatestFrame() == 15,
			FString::Printf(TEXT("after shrinking from 8 to 6 the slots still hold frames 8 to 13, none of frames 8 to 15 is valid and the latest frame still reads 15: size %d, slot 0 frame %d, slot 5 frame %d, valid %d of 8, latest frame %d"),
				Shrunk.GetHistorySize(), ShrunkEntries[0].LocalFrame, ShrunkEntries[5].LocalFrame, CountValidFrames(Shrunk, 8, 15), Shrunk.GetLatestFrame()));

		FPayloadHistory SameSize(4);
		for (int32 Frame = 4; Frame <= 7; ++Frame)
		{
			RecordEntry(SameSize, MakeEntry(Frame, static_cast<float>(Frame)));
		}
		SameSize.ResizeDataHistory(4);
		Check(TEXT("U-HIS-07.6"), CountValidFrames(SameSize, 4, 7) == 4, FString::Printf(TEXT("a resize to the same size keeps frames 4 to 7 valid: %d of 4"), CountValidFrames(SameSize, 4, 7)));
	});

	Case(TEXT("U-HIS-08 First-use history receiving a multi-entry batch"), [this]()
	{
		FScopedNetPhysicsSettings Settings;
		Settings.SetFrameRatio(1);

		TNetworkPhysicsDataHelper<FNetPhysUnitHisPayload> Helper(ENetworkPhysicsDataRole::Input);
		const TUniquePtr<Chaos::FBaseRewindHistory> History = Helper.CreateUniqueRewindHistory(16);
		TUniquePtr<Chaos::FBaseRewindHistory> AsyncInputData;
		UE::NetworkPhysicsUtils::ApplyCollectionToAsyncHistory(MakeCollection({ 10, 11, 12 }), Helper, AsyncInputData);
		if (Check(TEXT("U-HIS-08.1"), AsyncInputData.IsValid() && AsyncInputData->HasDataInHistory(), TEXT("a collection of three inputs gives a first-use async input history with data")))
		{
			History->ReceiveNewData(*AsyncInputData, /*FrameOffset*/ 0, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ INDEX_NONE);
		}
		const int32 NumConsumedFirstUse = CountValidFrames(*History, 10, 12);
		LogValue(TEXT("ConsumedFirstUsePayload"), NumConsumedFirstUse);
		Check(TEXT("U-HIS-08.2"), NumConsumedFirstUse == 3,
			FString::Printf(TEXT("payload model: every entry of the three-entry batch for frames 10 to 12 reaches the history through a first-use async input: %d of 3 (frame 10 %d, frame 11 %d, frame 12 %d)"),
				NumConsumedFirstUse, History->HasValidData(10) ? 1 : 0, History->HasValidData(11) ? 1 : 0, History->HasValidData(12) ? 1 : 0));

		/** The legacy model, as the input RPC body fills a first-use async input: a history of the batch's size, then an ordered growing copy. */
		TNetworkPhysicsDataHelper<FNetPhysUnitHisLegacyData, true> LegacyHelper(ENetworkPhysicsDataRole::Input);
		const TUniquePtr<Chaos::FBaseRewindHistory> LegacyHistory = LegacyHelper.CreateUniqueRewindHistory(16);
		const TUniquePtr<Chaos::FBaseRewindHistory> LegacyReceived = LegacyHelper.CreateUniqueRewindHistory(3);
		for (int32 Index = 0; Index < 3; ++Index)
		{
			const FNetPhysUnitHisLegacyData Entry = MakeLegacyEntry(10 + Index, static_cast<float>(10 + Index));
			LegacyReceived->RecordData(Index, &Entry);
		}
		const TUniquePtr<Chaos::FBaseRewindHistory> LegacyAsyncInputData = LegacyHelper.CreateUniqueRewindHistory(LegacyReceived->GetHistorySize());
		LegacyReceived->CopyAllDataGrowingOrdered(*LegacyAsyncInputData);
		LegacyHistory->ReceiveNewData(*LegacyAsyncInputData, /*FrameOffset*/ 0, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ INDEX_NONE);
		const int32 NumConsumedFirstUseLegacy = CountValidFrames(*LegacyHistory, 10, 12);
		LogValue(TEXT("ConsumedFirstUseLegacy"), NumConsumedFirstUseLegacy);
		Check(TEXT("U-HIS-08.3"), NumConsumedFirstUseLegacy == 3,
			FString::Printf(TEXT("legacy model: every entry of the three-entry batch for frames 10 to 12 reaches the history through a first-use async input: %d of 3 (frame 10 %d, frame 11 %d, frame 12 %d)"),
				NumConsumedFirstUseLegacy, LegacyHistory->HasValidData(10) ? 1 : 0, LegacyHistory->HasValidData(11) ? 1 : 0, LegacyHistory->HasValidData(12) ? 1 : 0));

		if (AsyncInputData.IsValid())
		{
			RecycleAsyncInputHistory(*AsyncInputData);
			UE::NetworkPhysicsUtils::ApplyCollectionToAsyncHistory(MakeCollection({ 20, 21, 22 }), Helper, AsyncInputData);
			History->ReceiveNewData(*AsyncInputData, /*FrameOffset*/ 0, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ INDEX_NONE);
		}
		const int32 NumConsumedRecycled = CountValidFrames(*History, 20, 22);
		LogValue(TEXT("ConsumedRecycledPayload"), NumConsumedRecycled);
		Check(TEXT("U-HIS-08.4"), NumConsumedRecycled == 3,
			FString::Printf(TEXT("the same async input history, recycled, delivers every entry of the next batch for frames 20 to 22: %d of 3"), NumConsumedRecycled));
	});

	Case(TEXT("U-HIS-09 A frame far in the future"), [this]()
	{
		FScopedNetPhysicsSettings Settings;
		Settings.SetFrameRatio(1);

		const int32 HistorySize = 64;
		const int32 FarFrame = 1000110;
		TNetworkPhysicsDataHelper<FNetPhysUnitHisPayload> Helper(ENetworkPhysicsDataRole::Input);
		FValidationRecorder Validation;
		const TUniquePtr<Chaos::FBaseRewindHistory> History = Helper.CreateUniqueRewindHistory(HistorySize);
		TUniquePtr<Chaos::FBaseRewindHistory> AsyncInputData = Helper.CreateUniqueRewindHistory(0);

		DeliverInputsToServer(Helper, Validation, *History, AsyncInputData, { 97, 98, 99, 100 }, /*Step*/ 100);
		Check(TEXT("U-HIS-09.1"), History->GetLatestFrame() == 100 && CountValidFrames(*History, 97, 100) == 4 && Validation.ValidatedFrames.Num() == 4,
			FString::Printf(TEXT("before the far frame the server at step 100 holds and has validated frames 97 to 100: latest frame %d, valid %d of 4, validated %d"),
				History->GetLatestFrame(), CountValidFrames(*History, 97, 100), Validation.ValidatedFrames.Num()));

		DeliverInputsToServer(Helper, Validation, *History, AsyncInputData, { FarFrame }, /*Step*/ 101);
		const int32 LatestAfterFarFrame = History->GetLatestFrame();
		LogValue(TEXT("LatestFrameAfterFarFrame"), LatestAfterFarFrame);
		Check(TEXT("U-HIS-09.2"), LatestAfterFarFrame <= 101 + HistorySize,
			FString::Printf(TEXT("an input stamped a million frames ahead at step 101 is rejected or clamped, so the latest frame stays within one buffer length of the step: latest frame %d, step 101, buffer length %d"), LatestAfterFarFrame, HistorySize));

		DeliverInputsToServer(Helper, Validation, *History, AsyncInputData, { 101, 102 }, /*Step*/ 102);
		Check(TEXT("U-HIS-09.3"), Validation.HasValidated(101) && Validation.HasValidated(102),
			FString::Printf(TEXT("the inputs of frames 101 and 102 that follow are still validated: frame 101 %d, frame 102 %d"), Validation.HasValidated(101) ? 1 : 0, Validation.HasValidated(102) ? 1 : 0));

		DeliverInputsToServer(Helper, Validation, *History, AsyncInputData, { 101, 102 }, /*Step*/ 103);
		LogValue(TEXT("InjectedAtStepAfterFarFrame"), History->HasValidData(103) ? 1.0 : 0.0);
		Check(TEXT("U-HIS-09.4"), History->HasValidData(103),
			FString::Printf(TEXT("with no input for step 103 the newest input is still injected at step 103: frame 103 valid %d, latest frame %d"), History->HasValidData(103) ? 1 : 0, History->GetLatestFrame()));
	});

	Case(TEXT("U-HIS-10 Copy helpers, importance filter, ResetFast, earliest frame"), [this]()
	{
		FScopedNetPhysicsSettings Settings;
		Settings.SetFrameRatio(1);

		/** Frame 2 plain, frame 3 important, frame 4 altered, frame 5 important and altered; slots 0, 1, 6 and 7 are never written. */
		FPayloadHistory Source(8);
		FNetPhysUnitHisPayload Entry3 = MakeEntry(3, 30.0f);
		Entry3.bImportant = true;
		FNetPhysUnitHisPayload Entry4 = MakeEntry(4, 40.0f);
		Entry4.bDataAltered = true;
		FNetPhysUnitHisPayload Entry5 = MakeEntry(5, 50.0f);
		Entry5.bImportant = true;
		Entry5.bDataAltered = true;
		RecordEntry(Source, MakeEntry(2, 20.0f));
		RecordEntry(Source, Entry3);
		RecordEntry(Source, Entry4);
		RecordEntry(Source, Entry5);

		FPayloadHistory Unimportant(8);
		FPayloadHistory Important(8);
		FPayloadHistory Both(8);
		FPayloadHistory Nothing(8);
		const bool bCopiedUnimportant = Source.CopyData(Unimportant, 2, 4);
		const bool bCopiedImportant = Source.CopyData(Important, 2, 4, /*bIncludeUnimportant*/ false, /*bIncludeImportant*/ true);
		const bool bCopiedBoth = Source.CopyData(Both, 2, 5, /*bIncludeUnimportant*/ true, /*bIncludeImportant*/ true);
		const bool bCopiedNothing = Source.CopyData(Nothing, 6, 7, /*bIncludeUnimportant*/ true, /*bIncludeImportant*/ true);
		Check(TEXT("U-HIS-10.1"), bCopiedUnimportant && Unimportant.HasValidData(2) && !Unimportant.HasValidData(3) && Unimportant.HasValidData(4) && !Unimportant.HasValidData(5),
			FString::Printf(TEXT("CopyData of frames 2 to 4 with the default filter copies the unimportant frames 2 and 4: copied %d, frame 2 %d, frame 3 %d, frame 4 %d, frame 5 %d"),
				bCopiedUnimportant ? 1 : 0, Unimportant.HasValidData(2) ? 1 : 0, Unimportant.HasValidData(3) ? 1 : 0, Unimportant.HasValidData(4) ? 1 : 0, Unimportant.HasValidData(5) ? 1 : 0));
		Check(TEXT("U-HIS-10.2"), bCopiedImportant && !Important.HasValidData(2) && Important.HasValidData(3) && !Important.HasValidData(4) && !Important.HasValidData(5),
			FString::Printf(TEXT("CopyData of frames 2 to 4 for important entries copies frame 3 only: copied %d, frame 2 %d, frame 3 %d, frame 4 %d, frame 5 %d"),
				bCopiedImportant ? 1 : 0, Important.HasValidData(2) ? 1 : 0, Important.HasValidData(3) ? 1 : 0, Important.HasValidData(4) ? 1 : 0, Important.HasValidData(5) ? 1 : 0));
		Check(TEXT("U-HIS-10.3"), bCopiedBoth && CountValidFrames(Both, 2, 5) == 4 && !bCopiedNothing && !Nothing.HasDataInHistory(),
			FString::Printf(TEXT("the end frame is included, and a range without valid frames copies nothing: frames 2 to 5 copied %d of 4, empty range copied %d, its target has data %d"),
				CountValidFrames(Both, 2, 5), bCopiedNothing ? 1 : 0, Nothing.HasDataInHistory() ? 1 : 0));

		FPayloadHistory AllUnimportant(8);
		const bool bCopiedAll = Source.CopyAllData(AllUnimportant);
		FPayloadHistory Empty(8);
		FPayloadHistory FromEmpty(8);
		const bool bCopiedFromEmpty = Empty.CopyAllData(FromEmpty);
		Check(TEXT("U-HIS-10.4"), bCopiedAll && AllUnimportant.HasValidData(2) && !AllUnimportant.HasValidData(3) && AllUnimportant.HasValidData(4) && !AllUnimportant.HasValidData(5),
			FString::Printf(TEXT("CopyAllData with the default filter copies the unimportant frames 2 and 4: copied %d, frame 2 %d, frame 3 %d, frame 4 %d, frame 5 %d"),
				bCopiedAll ? 1 : 0, AllUnimportant.HasValidData(2) ? 1 : 0, AllUnimportant.HasValidData(3) ? 1 : 0, AllUnimportant.HasValidData(4) ? 1 : 0, AllUnimportant.HasValidData(5) ? 1 : 0));
		Check(TEXT("U-HIS-10.5"), bCopiedFromEmpty && FromEmpty.GetLatestFrame() == 0 && FromEmpty.HasDataInHistory(),
			FString::Printf(TEXT("CopyAllData copies never-written slots as entries of frame 0, so the copy of an empty history has data: copied %d, latest frame %d, has data %d"),
				bCopiedFromEmpty ? 1 : 0, FromEmpty.GetLatestFrame(), FromEmpty.HasDataInHistory() ? 1 : 0));

		FPayloadHistory AlteredUnimportant(8);
		FPayloadHistory AlteredImportant(8);
		FPayloadHistory AlteredFromEmpty(8);
		const bool bCopiedAltered = Source.CopyAlteredData(AlteredUnimportant);
		const bool bCopiedAlteredImportant = Source.CopyAlteredData(AlteredImportant, /*bIncludeUnimportant*/ false, /*bIncludeImportant*/ true);
		const bool bCopiedAlteredFromEmpty = Empty.CopyAlteredData(AlteredFromEmpty);
		Check(TEXT("U-HIS-10.6"), bCopiedAltered && CountValidFrames(AlteredUnimportant, 2, 5) == 1 && AlteredUnimportant.HasValidData(4)
			&& bCopiedAlteredImportant && CountValidFrames(AlteredImportant, 2, 5) == 1 && AlteredImportant.HasValidData(5) && !bCopiedAlteredFromEmpty,
			FString::Printf(TEXT("CopyAlteredData copies the altered frame 4, or the altered important frame 5, and nothing from an empty history: unimportant copied %d (frame 4 %d), important copied %d (frame 5 %d), empty copied %d"),
				bCopiedAltered ? 1 : 0, AlteredUnimportant.HasValidData(4) ? 1 : 0, bCopiedAlteredImportant ? 1 : 0, AlteredImportant.HasValidData(5) ? 1 : 0, bCopiedAlteredFromEmpty ? 1 : 0));

		const TUniquePtr<Chaos::FBaseRewindHistory> OffsetCopy = Source.CopyFramesWithOffset(2, 5, 100);
		const FPayloadHistory& OffsetHistory = static_cast<const FPayloadHistory&>(*OffsetCopy);
		const FNetPhysUnitHisPayload* Offset2 = FindEntry(OffsetHistory, 2);
		const FNetPhysUnitHisPayload* Offset3 = FindEntry(OffsetHistory, 3);
		const FNetPhysUnitHisPayload* Offset4 = FindEntry(OffsetHistory, 4);
		Check(TEXT("U-HIS-10.7"), OffsetHistory.GetHistorySize() == 3 && Offset2 != nullptr && Offset2->ServerFrame == 102 && Offset3 != nullptr && Offset3->ServerFrame == 103 && Offset4 != nullptr && Offset4->ServerFrame == 104 && !OffsetHistory.HasValidData(5),
			FString::Printf(TEXT("CopyFramesWithOffset of frames 2 up to but not 5 with offset 100 gives three entries with server frames 102 to 104: size %d, frame 2 %s, frame 3 %s, frame 4 %s, frame 5 valid %d"),
				OffsetHistory.GetHistorySize(), *DescribeEntry(Offset2), *DescribeEntry(Offset3), *DescribeEntry(Offset4), OffsetHistory.HasValidData(5) ? 1 : 0));

		const int32 NumValidUnimportant = Source.CountValidData(2, 5);
		const int32 NumValidImportant = Source.CountValidData(2, 5, /*bIncludeUnimportant*/ false, /*bIncludeImportant*/ true);
		const int32 NumValidBoth = Source.CountValidData(2, 4, /*bIncludeUnimportant*/ true, /*bIncludeImportant*/ true);
		const int32 NumValidOutside = Source.CountValidData(6, 7, /*bIncludeUnimportant*/ true, /*bIncludeImportant*/ true);
		Check(TEXT("U-HIS-10.8"), NumValidUnimportant == 2 && NumValidImportant == 2 && NumValidBoth == 3 && NumValidOutside == 0,
			FString::Printf(TEXT("CountValidData counts by importance over an inclusive range: unimportant in 2 to 5 %d (2), important in 2 to 5 %d (2), both in 2 to 4 %d (3), both in 6 to 7 %d (0)"),
				NumValidUnimportant, NumValidImportant, NumValidBoth, NumValidOutside));
		const int32 NumAlteredUnimportant = Source.CountAlteredData();
		const int32 NumAlteredImportant = Source.CountAlteredData(/*bIncludeUnimportant*/ false, /*bIncludeImportant*/ true);
		const int32 NumAlteredBoth = Source.CountAlteredData(/*bIncludeUnimportant*/ true, /*bIncludeImportant*/ true);
		Check(TEXT("U-HIS-10.9"), NumAlteredUnimportant == 1 && NumAlteredImportant == 1 && NumAlteredBoth == 2,
			FString::Printf(TEXT("CountAlteredData counts the altered slots by importance: unimportant %d (1), important %d (1), both %d (2)"), NumAlteredUnimportant, NumAlteredImportant, NumAlteredBoth));

		FPayloadHistory Marked(Source);
		Marked.SetImportant(true, 2);
		Marked.SetImportant(true, 6);
		const bool bOneFrameMarked = Marked.GetDataHistoryConst()[2].bImportant && !Marked.GetDataHistoryConst()[4].bImportant && !Marked.GetDataHistoryConst()[6].bImportant;
		Marked.SetImportant(false);
		const int32 NumImportantAfterClear = Marked.CountValidData(2, 5, /*bIncludeUnimportant*/ false, /*bIncludeImportant*/ true);
		Marked.SetImportant(true);
		const int32 NumImportantAfterSet = Marked.CountValidData(2, 5, /*bIncludeUnimportant*/ false, /*bIncludeImportant*/ true);
		const bool bUnwrittenSlotMarked = Marked.GetDataHistoryConst()[6].bImportant;
		Check(TEXT("U-HIS-10.10"), bOneFrameMarked && NumImportantAfterClear == 0 && NumImportantAfterSet == 4 && bUnwrittenSlotMarked,
			FString::Printf(TEXT("SetImportant with a frame marks that valid frame only, and without a frame marks every slot: one frame marked %d, important after clearing all %d (0), after setting all %d (4), never-written slot marked %d"),
				bOneFrameMarked ? 1 : 0, NumImportantAfterClear, NumImportantAfterSet, bUnwrittenSlotMarked ? 1 : 0));

		FLegacyHistory Legacy(8);
		FLegacyTypeAsPayloadHistory LegacyTypeAsPayload(8);
		for (int32 Frame = 2; Frame <= 4; ++Frame)
		{
			FNetPhysUnitHisLegacyData Entry = MakeLegacyEntry(Frame, static_cast<float>(Frame));
			Entry.bImportant = Frame == 3;
			Legacy.RecordData(Frame, &Entry);
			LegacyTypeAsPayload.RecordData(Frame, &Entry);
		}
		Legacy.ApplyDataRange(2, 3, nullptr);
		const int32 NumAppliedInRange = SumApplyCalls(Legacy.GetDataHistoryConst());
		const int32 NumAppliedOnEnd = Legacy.GetDataHistoryConst()[3].NumApplyCalls;
		Legacy.ApplyDataRange(2, 4, nullptr, /*bOnlyImportant*/ true);
		const int32 NumAppliedImportant = SumApplyCalls(Legacy.GetDataHistoryConst()) - NumAppliedInRange;
		Legacy.ApplyDataRange(5, 7, nullptr);
		const int32 NumAppliedTotal = SumApplyCalls(Legacy.GetDataHistoryConst());
		Legacy.ValidateDataInHistory(nullptr);
		const int32 NumValidated = SumValidateCalls(Legacy.GetDataHistoryConst());
		Check(TEXT("U-HIS-10.11"), NumAppliedInRange == 2 && NumAppliedOnEnd == 1 && NumAppliedImportant == 1 && NumAppliedTotal == 3 && NumValidated == 8,
			FString::Printf(TEXT("a legacy history applies the valid frames of an inclusive range, optionally the important ones only, and validates every slot: applied in 2 to 3 %d (2), on frame 3 %d (1), important in 2 to 4 %d (1), total after an invalid range %d (3), validated %d (8)"),
				NumAppliedInRange, NumAppliedOnEnd, NumAppliedImportant, NumAppliedTotal, NumValidated));
		LegacyTypeAsPayload.ApplyDataRange(2, 4, nullptr);
		LegacyTypeAsPayload.ValidateDataInHistory(nullptr);
		Check(TEXT("U-HIS-10.12"), SumApplyCalls(LegacyTypeAsPayload.GetDataHistoryConst()) == 0 && SumValidateCalls(LegacyTypeAsPayload.GetDataHistoryConst()) == 0,
			FString::Printf(TEXT("a history that is not marked as legacy applies and validates nothing: applied %d, validated %d"), SumApplyCalls(LegacyTypeAsPayload.GetDataHistoryConst()), SumValidateCalls(LegacyTypeAsPayload.GetDataHistoryConst())));

		FPayloadHistory Reset(Source);
		Reset.ResetFast();
		Check(TEXT("U-HIS-10.13"), !Reset.HasDataInHistory() && Reset.GetLatestFrame() == INDEX_NONE && Reset.GetHistorySize() == 8 && CountValidFrames(Reset, 2, 5) == 4,
			FString::Printf(TEXT("ResetFast reports no data and keeps the size and the entries: has data %d, latest frame %d, size %d, frames 2 to 5 valid %d of 4"),
				Reset.HasDataInHistory() ? 1 : 0, Reset.GetLatestFrame(), Reset.GetHistorySize(), CountValidFrames(Reset, 2, 5)));

		FPayloadHistory Full(4);
		for (int32 Frame = 8; Frame <= 11; ++Frame)
		{
			RecordEntry(Full, MakeEntry(Frame, static_cast<float>(Frame)));
		}
		Check(TEXT("U-HIS-10.14"), Empty.GetEarliestFrame() == 0 && Empty.GetLatestFrame() == INDEX_NONE && Empty.GetAndLoadEarliestData().LocalFrame == 0 && Source.GetEarliestFrame() == 0 && Full.GetEarliestFrame() == 8,
			FString::Printf(TEXT("never-written slots count as frame 0 for the earliest frame: empty history %d (latest %d), history holding frames 2 to 5 %d, full history of frames 8 to 11 %d"),
				Empty.GetEarliestFrame(), Empty.GetLatestFrame(), Source.GetEarliestFrame(), Full.GetEarliestFrame()));

		FPayloadHistory Growing(0);
		const FNetPhysUnitHisPayload Growing5 = MakeEntry(5, 50.0f);
		const FNetPhysUnitHisPayload Growing6 = MakeEntry(6, 60.0f);
		const FNetPhysUnitHisPayload Growing7 = MakeEntry(7, 70.0f);
		const bool bGrew5 = Growing.RecordDataGrowingOrdered(&Growing5);
		const bool bGrew7 = Growing.RecordDataGrowingOrdered(&Growing7);
		const bool bGrew5Again = Growing.RecordDataGrowingOrdered(&Growing5);
		const bool bGrew6 = Growing.RecordDataGrowingOrdered(&Growing6);
		const TArray<FNetPhysUnitHisPayload>& GrowingEntries = Growing.GetDataHistoryConst();
		const bool bOrdered = GrowingEntries.Num() == 3 && GrowingEntries[0].LocalFrame == 5 && GrowingEntries[1].LocalFrame == 6 && GrowingEntries[2].LocalFrame == 7;
		Check(TEXT("U-HIS-10.15"), bGrew5 && bGrew7 && !bGrew5Again && bGrew6 && Growing.GetHistorySize() == 3 && bOrdered && Growing.GetLatestFrame() == 7,
			FString::Printf(TEXT("an ordered growing record refuses a stored frame and keeps the entries in frame order: frame 5 %d, frame 7 %d, frame 5 again %d, frame 6 %d, size %d, ordered %d, latest frame %d"),
				bGrew5 ? 1 : 0, bGrew7 ? 1 : 0, bGrew5Again ? 1 : 0, bGrew6 ? 1 : 0, Growing.GetHistorySize(), bOrdered ? 1 : 0, Growing.GetLatestFrame()));

		FPayloadHistory GrowingTarget(0);
		GrowingTarget.RecordDataGrowingOrdered(&Growing6);
		const bool bCopiedGrowing = Growing.CopyAllDataGrowingOrdered(GrowingTarget);
		const TArray<FNetPhysUnitHisPayload>& GrowingTargetEntries = GrowingTarget.GetDataHistoryConst();
		const bool bTargetOrdered = GrowingTargetEntries.Num() == 3 && GrowingTargetEntries[0].LocalFrame == 5 && GrowingTargetEntries[1].LocalFrame == 6 && GrowingTargetEntries[2].LocalFrame == 7;
		Check(TEXT("U-HIS-10.16"), bCopiedGrowing && bTargetOrdered,
			FString::Printf(TEXT("an ordered growing copy of frames 5 to 7 into a history that holds frame 6 skips the duplicate and keeps the order: copied %d, size %d, ordered %d"),
				bCopiedGrowing ? 1 : 0, GrowingTargetEntries.Num(), bTargetOrdered ? 1 : 0));
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
