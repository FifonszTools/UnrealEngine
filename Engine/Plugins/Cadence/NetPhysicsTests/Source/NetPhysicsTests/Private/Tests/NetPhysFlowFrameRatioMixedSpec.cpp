// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysFrameRatioRows.h"
#include "NetPhysNpcFlow.h"
#include "NetPhysNpcRows.h"
#include "NetPhysRestRule.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.FrameRatio, clients of different ratios in one match: an observer that steps slower than the owner it watches, and one that steps faster. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioMixedSpec, "Flow.FrameRatio", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What one run of FRT-19 leaves to hold against the other, by server frame counted from the first frame the server applied the anchor input on. */
	struct FRemoteLog
	{
		bool bRan = false;
		/** What the server applied on each frame. */
		TMap<int32, float> ServerValues;
		/** The value of each input the observer applied in a forward step, by the frame the input is stamped with. */
		TMap<int32, float> ObserverValuesByStamp;
		/** What the observer applied in the forward step of each of its frames. */
		TMap<int32, float> ObserverValuesByStep;
		int32 NumObserverResims = 0;
	};

	/** FRT-18: the owner at ratio 1, the observer at ratio 2 ticking on the engine frames of ObserverPhase; with bLoseMessages the observer loses what arrives on every fifth of its ticks. bJudgeRest: the case judges where the pawn rests in the end, and with bJudgeRestAlone nothing else. */
	void RunSlowerObserver(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 ObserverPhase, bool bLoseMessages, bool bJudgeRest, bool bJudgeRestAlone);
	/** FRT-19's script on one fixture: the owner at OwnerRatio, the observer at 1, the owner's move held for two server frames each. */
	FRemoteLog RunFasterObserver(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 OwnerRatio);
	/** The move of the pair of server frames PairIndex: no two pairs in a row alike, turning round every pair, too weak to beat the floor's friction. */
	static float GetPairMove(int32 PairIndex);

	/** True for the length of a case that runs RunSlowerObserver with the snapshot replicator carrying the pawn's movement, states and inputs, and the input relay on. */
	bool bSnapshotAndRelay = false;

	static constexpr int32 AnchorPair = 40;
	static constexpr int32 NumFramesHeld = 100;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioMixedSpec)

void FNetPhysFlowFrameRatioMixedSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("FRT-18a Observer at ratio 2 of an owner at ratio 1, ticking on the even engine frames"), [this, Context]()
		{
			RunSlowerObserver(Context, TEXT("FRT-18a"), 0, /*bLoseMessages*/ false, /*bJudgeRest*/ false, /*bJudgeRestAlone*/ false);
		}, ENetPhysHostCapability::Pawn);

		/** The rest check of FRT-18a: the observer's pawn does not rest where the server has it. */
		Case(TEXT("FRT-18ar Observer at ratio 2 of an owner at ratio 1, ticking on the even engine frames: the pawn at rest"), [this, Context]()
		{
			RunSlowerObserver(Context, TEXT("FRT-18ar"), 0, /*bLoseMessages*/ false, /*bJudgeRest*/ true, /*bJudgeRestAlone*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-18b Observer at ratio 2 of an owner at ratio 1, ticking on the odd engine frames"), [this, Context]()
		{
			RunSlowerObserver(Context, TEXT("FRT-18b"), 1, /*bLoseMessages*/ false, /*bJudgeRest*/ true, /*bJudgeRestAlone*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-18c Observer at ratio 2 of an owner at ratio 1, a fifth of the observer's messages lost"), [this, Context]()
		{
			RunSlowerObserver(Context, TEXT("FRT-18c"), 0, /*bLoseMessages*/ true, /*bJudgeRest*/ true, /*bJudgeRestAlone*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-50 Observer at ratio 2 of an owner at ratio 1 with the snapshot and the input relay on"), [this, Context]()
		{
			TGuardValue<bool> SnapshotGuard(bSnapshotAndRelay, true);
			RunSlowerObserver(Context, TEXT("FRT-50"), 1, /*bLoseMessages*/ false, /*bJudgeRest*/ true, /*bJudgeRestAlone*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-19 Observer at ratio 1 of an owner at ratio 2"), [this, Context]()
		{
			const FRemoteLog Log = RunFasterObserver(Context, 2);
			Fixture.TearDown();
			const FRemoteLog ControlLog = RunFasterObserver(Context, 1);
			if (!Log.bRan || !ControlLog.bRan)
			{
				return;
			}
			int32 NumServerFramesDifferent = 0;
			int32 NumStampsDifferent = 0;
			int32 NumStampsCompared = 0;
			int32 NumStepsDifferent = 0;
			for (int32 Frame = 0; Frame < NumFramesHeld; ++Frame)
			{
				const float* ServerValue = Log.ServerValues.Find(Frame);
				const float* ControlServerValue = ControlLog.ServerValues.Find(Frame);
				NumServerFramesDifferent += (ServerValue != nullptr && ControlServerValue != nullptr && *ServerValue == *ControlServerValue) ? 0 : 1;
				const float* StampValue = Log.ObserverValuesByStamp.Find(Frame);
				const float* ControlStampValue = ControlLog.ObserverValuesByStamp.Find(Frame);
				if (StampValue != nullptr && ControlStampValue != nullptr)
				{
					++NumStampsCompared;
					NumStampsDifferent += *StampValue != *ControlStampValue ? 1 : 0;
				}
				const float* StepValue = Log.ObserverValuesByStep.Find(Frame);
				const float* ControlStepValue = ControlLog.ObserverValuesByStep.Find(Frame);
				NumStepsDifferent += (StepValue != nullptr && ControlStepValue != nullptr && *StepValue == *ControlStepValue) ? 0 : 1;
			}
			LogValue(TEXT("ServerFramesDifferent"), NumServerFramesDifferent);
			LogValue(TEXT("ObserverInputsCompared"), NumStampsCompared);
			LogValue(TEXT("ObserverInputsDifferent"), NumStampsDifferent);
			LogValue(TEXT("ObserverStepsWithAnotherInput"), NumStepsDifferent);
			LogValue(TEXT("ObserverResims"), Log.NumObserverResims);
			LogValue(TEXT("ObserverResimsControl"), ControlLog.NumObserverResims);
			Check(TEXT("FRT-19.1"), NumServerFramesDifferent == 0, FString::Printf(TEXT("over %d server frames the server applied another input on %d frames with the owner at ratio 2 than with an owner at ratio 1 that holds each input for two frames; expected the same on every frame"), NumFramesHeld, NumServerFramesDifferent));
			Check(TEXT("FRT-19.2"), NumStampsCompared >= NumFramesHeld / 4 && NumStampsDifferent == 0,
				FString::Printf(TEXT("of the %d inputs the observer applied in both runs, by the server frame they are stamped with, %d have another value with the owner at ratio 2; expected none"), NumStampsCompared, NumStampsDifferent));
			Check(TEXT("FRT-19.3"), NumStepsDifferent == 0 && Log.NumObserverResims == ControlLog.NumObserverResims,
				FString::Printf(TEXT("on %d of %d of its steps the observer applied another input with the owner at ratio 2 than in the control, and it resimulated %d times against %d; expected the same log"), NumStepsDifferent, NumFramesHeld, Log.NumObserverResims, ControlLog.NumObserverResims));
			RecorderHash.Add(NumServerFramesDifferent);
			RecorderHash.Add(NumStampsDifferent);
			RecorderHash.Add(NumStepsDifferent);
		}, ENetPhysHostCapability::Pawn);
	});
}

float FNetPhysFlowFrameRatioMixedSpec::GetPairMove(int32 PairIndex)
{
	return 0.5f * UE::NetPhysics::Tests::NpcFlow::GetDistinctMove(PairIndex);
}

void FNetPhysFlowFrameRatioMixedSpec::RunSlowerObserver(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 ObserverPhase, bool bLoseMessages, bool bJudgeRest, bool bJudgeRestAlone)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	const int32 ObserverRatio = 2;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (bSnapshotAndRelay)
	{
		Options.CVars.Add({ TEXT("np2.Snapshot.Enable"), TEXT("1") });
		Options.CVars.Add({ TEXT("np2.Snapshot.InputRelay"), TEXT("1") });
	}
	if (!FrameRatioRows::SetUp(*this, Options, 1, ObserverRatio))
	{
		return;
	}
	Fixture.SetTickCadencePhase(ObserverWorld, ObserverPhase);
	if (bSnapshotAndRelay)
	{
		/** As the snapshot cases do it: the type is registered once the clients are synced and before the pawn exists. */
		if (!Fixture.TickUntilSynced())
		{
			return;
		}
		Fixture.GetHost().SetPawnSnapshotTypeRegistered(true, /*bReplicateMovement*/ true);
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** A move no two server frames in a row have alike, shrinking from frame to frame: the pawn's merge keeps the larger move, so the merge of the two server frames of a local frame is the first and an overwrite by the second would show. */
	auto TickOwner = [this, &Host, Pawn, ObserverPhase, bLoseMessages](int32 NumEngineFrames)
	{
		for (int32 Index = 0; Index < NumEngineFrames; ++Index)
		{
			const int32 EngineFrame = Fixture.GetEngineFrame();
			Host.SetPawnMoveInputInWorld(Pawn, FrameRatioRows::OwnerWorld, FVector2D(0.5f * NpcFlow::GetDistinctMove(EngineFrame), 0.0));
			/** Every fifth tick of the observer loses what it would have read. */
			const bool bObserverTicks = (EngineFrame % 2) == ObserverPhase;
			if (bLoseMessages)
			{
				Fixture.SetDropIncomingPackets(FrameRatioRows::ObserverWorld, bObserverTicks && ((EngineFrame / 2) % 5) == 0);
			}
			Fixture.TickFrames(1);
		}
		if (bLoseMessages)
		{
			Fixture.SetDropIncomingPackets(FrameRatioRows::ObserverWorld, false);
		}
	};
	TickOwner(90);
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumObserverResimsBefore = Fixture.GetRecorder().NumResims(ObserverWorld);

	/** The observer's input history is read while it still holds the local frames: the ones the server stepped two to eight local frames ago. */
	int32 NumRecords = 0;
	int32 NumRecordsMerged = 0;
	int32 NumRecordsOfSecondFrame = 0;
	int32 NumRecordsOther = 0;
	int32 NumRecordsMissing = 0;
	for (int32 Round = 0; Round < 15; ++Round)
	{
		TickOwner(12);
		const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
		const int32 NewestStart = Fixture.LocalToServerFrame(ObserverWorld, Fixture.ServerToLocalFrame(ObserverWorld, Fixture.GetUpcomingServerFrame(ServerWorld))) - 2 * ObserverRatio;
		for (int32 Index = 0; Index < 6; ++Index)
		{
			const int32 StartFrame = NewestStart - Index * ObserverRatio;
			const FNetPhysPawnCallbackRow* First = NpcFlow::FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, StartFrame);
			const FNetPhysPawnCallbackRow* Second = NpcFlow::FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, StartFrame + 1);
			const FNetPhysPawnHistoryEntry Entry = Host.GetPawnHistoryEntry(Pawn, ObserverWorld, /*bStateHistory*/ false, StartFrame);
			if (First == nullptr || Second == nullptr)
			{
				continue;
			}
			++NumRecords;
			const float MergedValue = FMath::Abs(Second->Value) > FMath::Abs(First->Value) ? Second->Value : First->Value;
			const bool bReceived = Entry.bIsValid && (Entry.Flags & NpcFlow::ReceivedFlag) != 0;
			if (!bReceived)
			{
				++NumRecordsMissing;
			}
			else if (Entry.Value == MergedValue)
			{
				++NumRecordsMerged;
			}
			else if (Entry.Value == Second->Value)
			{
				++NumRecordsOfSecondFrame;
			}
			else
			{
				++NumRecordsOther;
			}
		}
	}
	const int32 NumObserverResims = Fixture.GetRecorder().NumResims(ObserverWorld) - NumObserverResimsBefore;
	int32 NumDrivenFrames = 0;
	const double DrivenErrorCm = MeasureErrorOnLastLocalFrames(Fixture, ObserverClient, Pawn.Index, 10, NumDrivenFrames);
	/** The owner lets go: the pawn comes to rest on every machine. */
	Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D::ZeroVector);
	Fixture.TickFrames(120);
	LogValue(TEXT("ObserverOffsetRemainder"), GetOffsetRemainder(Fixture, ObserverClient));
	LogValue(TEXT("Records"), NumRecords);
	LogValue(TEXT("RecordsMerged"), NumRecordsMerged);
	LogValue(TEXT("RecordsOfSecondServerFrame"), NumRecordsOfSecondFrame);
	LogValue(TEXT("RecordsOther"), NumRecordsOther);
	LogValue(TEXT("RecordsMissing"), NumRecordsMissing);
	LogValue(TEXT("ObserverResims"), NumObserverResims);

	int32 NumRestFrames = 0;
	const double RestErrorCm = MeasureErrorOnLastLocalFrames(Fixture, ObserverClient, Pawn.Index, 10, NumRestFrames);
	LogValue(TEXT("ObserverPawnRestErrorCm"), RestErrorCm);
	if (bJudgeRest)
	{
		Check(*FString::Printf(TEXT("%s.4"), Id), NumRestFrames == 10 && RestErrorCm <= RestRule::RestCm, FString::Printf(TEXT("four seconds after the owner let go the observer has the pawn at most %.4f cm from the server's on its last %d local frames; at most %.1f cm expected at rest"), RestErrorCm, NumRestFrames, RestRule::RestCm));
	}
	if (bJudgeRestAlone)
	{
		RecorderHash.Add(NumRecords);
		return;
	}

	if (!bLoseMessages)
	{
		Check(*FString::Printf(TEXT("%s.1"), Id), NumRecords >= 60 && NumRecordsMerged == NumRecords,
			FString::Printf(TEXT("of %d local frames of the observer whose two server frames the server has applied, the observer's input history holds the merge of the two inputs, flagged received, for %d; for %d it holds the second server frame's input alone, for %d another value, for %d no received record; expected the merge for every one"),
				NumRecords, NumRecordsMerged, NumRecordsOfSecondFrame, NumRecordsOther, NumRecordsMissing));
	}
	else
	{
		/** A server frame the loss took for good leaves its local frame with the other server frame's input alone, or with none: what is judged is that the others are whole. */
		Check(*FString::Printf(TEXT("%s.1"), Id), NumRecords >= 60 && NumRecordsMerged * 2 >= NumRecords && NumRecordsOther == 0,
			FString::Printf(TEXT("of %d local frames of the observer the input history holds the merge of the two server frames' inputs for %d, the second server frame's alone for %d, another value for %d and no received record for %d; expected the merge for at least half and no other value"),
				NumRecords, NumRecordsMerged, NumRecordsOfSecondFrame, NumRecordsOther, NumRecordsMissing));
	}

	/** What the observer applied: never an input stamped later than the last server frame of the step it is applied on. */
	const TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
	int32 NumApplied = 0;
	int32 NumAppliedFromAhead = 0;
	int32 NumAppliedMerged = 0;
	for (const FNetPhysPawnCallbackRow& Row : ObserverRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim && Row.ServerFrame >= FromFrame)
		{
			++NumApplied;
			NumAppliedFromAhead += Row.DataServerFrame > Row.ServerFrame + ObserverRatio - 1 ? 1 : 0;
			NumAppliedMerged += Row.Marks.NumMerged > 0 ? 1 : 0;
		}
	}
	LogValue(TEXT("ObserverInputsApplied"), NumApplied);
	LogValue(TEXT("ObserverInputsAppliedMerged"), NumAppliedMerged);
	Check(*FString::Printf(TEXT("%s.2"), Id), NumApplied > 0 && NumAppliedFromAhead == 0, FString::Printf(TEXT("the observer applied %d inputs in forward steps, %d of them stamped with a server frame after the ones its step covers; expected none from ahead"), NumApplied, NumAppliedFromAhead));

	/** While the inputs come the observer's step runs on the merge of two moves the server applied one after the other, so its pawn is not where the server's is: it stays within one correction. */
	LogValue(TEXT("ObserverPawnDrivenErrorCm"), DrivenErrorCm);
	Check(*FString::Printf(TEXT("%s.3"), Id), NumDrivenFrames == 10 && DrivenErrorCm <= RestRule::ThresholdCm, FString::Printf(TEXT("while the owner's inputs come the observer has the pawn at most %.4f cm from the server's on its last %d local frames; at most %.1f cm expected, one correction"), DrivenErrorCm, NumDrivenFrames, RestRule::ThresholdCm));


	RecorderHash.Add(NumRecords);
	RecorderHash.Add(NumRecordsMerged);
	RecorderHash.Add(NumRecordsOfSecondFrame);
	RecorderHash.Add(NumRecordsOther);
	RecorderHash.Add(NumRecordsMissing);
	RecorderHash.Add(NumAppliedFromAhead);
}

FNetPhysFlowFrameRatioMixedSpec::FRemoteLog FNetPhysFlowFrameRatioMixedSpec::RunFasterObserver(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 OwnerRatio)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FRemoteLog Log;
	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), OwnerRatio, 1))
	{
		return Log;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return Log;
	}
	IHost& Host = Fixture.GetHost();
	Fixture.TickFrames(30);

	/** The owner's move is a function of the pair of server frames its next step starts in, counted from a server frame that starts a step of the owner: an owner at ratio 2 builds one input per pair, one at ratio 1 two alike. */
	const int32 PairBaseFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 NumEngineFrames = 2 * AnchorPair + NumFramesHeld + 60;
	for (int32 Index = 0; Index < NumEngineFrames; ++Index)
	{
		const int32 PairIndex = (Fixture.GetUpcomingServerFrame(OwnerWorld) - PairBaseFrame) / 2;
		Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D(GetPairMove(PairIndex), 0.0));
		Fixture.TickFrames(1);
	}

	/** The anchor: the first server frame the server applied the input of the anchor pair on. */
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
	const float AnchorMove = GetPairMove(AnchorPair);
	int32 AnchorFrame = INDEX_NONE;
	int32 LastAnchorFrame = INDEX_NONE;
	int32 NumAnchorFrames = 0;
	for (const FNetPhysPawnCallbackRow& Row : ServerRows)
	{
		/** The moves come round again after 64 pairs: the anchor is the first time, within the frames one pair can take. */
		const bool bWithinFirstPair = AnchorFrame == INDEX_NONE || Row.ServerFrame < AnchorFrame + 8;
		if (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim && Row.Value == AnchorMove && bWithinFirstPair)
		{
			AnchorFrame = AnchorFrame == INDEX_NONE ? Row.ServerFrame : AnchorFrame;
			LastAnchorFrame = Row.ServerFrame;
			++NumAnchorFrames;
		}
	}
	const TCHAR* Suffix = OwnerRatio == 1 ? TEXT("Control") : TEXT("");
	LogValue(*FString::Printf(TEXT("AnchorAfterPairBase%s"), Suffix), AnchorFrame == INDEX_NONE ? -1 : AnchorFrame - PairBaseFrame);
	/** The move the drive is given reaches its physics thread half a step of the owner later, so the pairs the server applies start that much after the pair base. */
	if (!Check(TEXT("FRT-19.Script"), AnchorFrame != INDEX_NONE && NumAnchorFrames == 2 && LastAnchorFrame == AnchorFrame + 1, FString::Printf(TEXT("with the owner at ratio %d the server applied the input of pair %d on %d server frames, from %+d to %+d from the pair base; the case needs two frames in a row"), OwnerRatio, AnchorPair, NumAnchorFrames, AnchorFrame - PairBaseFrame, LastAnchorFrame - PairBaseFrame)))
	{
		return Log;
	}
	for (const FNetPhysPawnCallbackRow& Row : ServerRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim)
		{
			Log.ServerValues.Add(Row.ServerFrame - AnchorFrame, Row.Value);
		}
	}
	for (const FNetPhysPawnCallbackRow& Row : ObserverRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim)
		{
			Log.ObserverValuesByStamp.Add(Row.DataServerFrame - AnchorFrame, Row.Value);
			Log.ObserverValuesByStep.Add(Row.ServerFrame - AnchorFrame, Row.Value);
		}
	}
	Log.NumObserverResims = Fixture.GetRecorder().NumResims(ObserverWorld);
	Log.bRan = true;
	return Log;
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
