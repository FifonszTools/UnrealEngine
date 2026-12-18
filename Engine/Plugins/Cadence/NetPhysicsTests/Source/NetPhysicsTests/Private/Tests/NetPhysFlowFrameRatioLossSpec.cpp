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
#include "NetPhysTestHost.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.FrameRatio, lost inputs: what the server does for the server frames of a local frame whose input did not arrive in time, and what the owner makes of the inputs the server returns. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioLossSpec, "Flow.FrameRatio", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Ticks NumOwnerTicks ticks of the owner, feeding its drive a move that turns round and shrinks from tick to tick: the input the server holds over a hole is then the larger of the two of its local frame, which the pawn's merge keeps. */
	void TickOwner(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumOwnerTicks);
	/** The server frames of [FromFrame, ToFrame] whose input no copy of had reached the server's physics thread when the server stepped them. */
	TArray<int32> FindHoleFrames(const TArray<FNetPhysPawnCallbackRow>& ServerRows, int32 FromFrame, int32 ToFrame) const;
	/** FRT-13 finds the smallest loss that makes a hole (FixedLostMessages 0); FRT-14 loses FixedLostMessages messages in a row, enough that both server frames of a local frame are holes. */
	void RunLostInputs(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 FixedLostMessages);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioLossSpec)

void FNetPhysFlowFrameRatioLossSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("FRT-13 Input messages lost at ratio 2, compare-input on"), [this, Context]()
		{
			RunLostInputs(Context, TEXT("FRT-13"), 0);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-14 Both server frames of a local frame lost at ratio 2, compare-input on"), [this, Context]()
		{
			RunLostInputs(Context, TEXT("FRT-14"), 4);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysFlowFrameRatioLossSpec::TickOwner(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumOwnerTicks)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	const int32 Ratio = Fixture.GetWorldFrameRatio(OwnerWorld);
	for (int32 Index = 0; Index < NumOwnerTicks * Ratio; ++Index)
	{
		Fixture.GetHost().SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D(0.35f * NpcFlow::GetDistinctMove(Fixture.GetEngineFrame() / Ratio), 0.0));
		Fixture.TickFrames(1);
	}
}

TArray<int32> FNetPhysFlowFrameRatioLossSpec::FindHoleFrames(const TArray<FNetPhysPawnCallbackRow>& ServerRows, int32 FromFrame, int32 ToFrame) const
{
	using namespace UE::NetPhysics::Tests;

	TArray<int32> HoleFrames;
	const TMap<int32, int32> FirstValidationStep = NpcFlow::GetFirstValidationStepByInputFrame(ServerRows);
	for (int32 Frame = FromFrame; Frame <= ToFrame; ++Frame)
	{
		const int32* Step = FirstValidationStep.Find(Frame);
		if (Step == nullptr || *Step > Frame)
		{
			HoleFrames.Add(Frame);
		}
	}
	return HoleFrames;
}

void FNetPhysFlowFrameRatioLossSpec::RunLostInputs(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 FixedLostMessages)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	/** The number of inputs per message is fixed, so the redundancy is known. */
	const int32 Ratio = 2;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.DynamicInputReplicationScaling.Enabled"), TEXT("0") });
	if (!FrameRatioRows::SetUp(*this, Options, Ratio, Ratio))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.bLogLegacyValidation = true;
	Params.bSetCompareFlags = true;
	Params.bCompareInput = true;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	TickOwner(Pawn, 45);

	/** One more lost message each round, until the server steps a frame whose input has not arrived: the smallest loss the redundant copies and the server's buffer do not cover. */
	const int32 MaxLostMessages = FixedLostMessages > 0 ? FixedLostMessages : 10;
	/** Few enough that the owner's input history, a second long, still holds the local frames of the loss when it is read. */
	const int32 NumOwnerTicksAfter = 8;
	int32 NumLostMessages = 0;
	int32 NumResimsWhileCovered = 0;
	int32 NumOtherInputsWhileCovered = 0;
	int32 FirstLostFrame = 0;
	int32 NumResimsBeforeLoss = 0;
	TArray<int32> HoleFrames;
	for (int32 NumMessages = FMath::Max(FixedLostMessages, 1); NumMessages <= MaxLostMessages && HoleFrames.Num() == 0; ++NumMessages)
	{
		NumLostMessages = NumMessages;
		NumResimsBeforeLoss = Fixture.GetRecorder().NumResims(OwnerWorld);
		FirstLostFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
		Fixture.SetDropPackets(OwnerWorld, true);
		TickOwner(Pawn, NumMessages);
		Fixture.SetDropPackets(OwnerWorld, false);
		TickOwner(Pawn, NumOwnerTicksAfter);
		const int32 ToFrame = FirstLostFrame + (NumMessages + 3) * Ratio - 1;
		HoleFrames = FindHoleFrames(Host.GetPawnCallbackRows(Pawn, ServerWorld), FirstLostFrame - 2 * Ratio, ToFrame);
		if (HoleFrames.Num() == 0)
		{
			NumResimsWhileCovered += Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBeforeLoss;
			const FNetPhysInputComparison Comparison = CompareAppliedInputs(Host.GetPawnCallbackRows(Pawn, ServerWorld), Host.GetPawnCallbackRows(Pawn, OwnerWorld), FirstLostFrame, ToFrame);
			/** Judged on the server frames that start a local frame of the owner, which are the ones its rows are stamped with. */
			NumOtherInputsWhileCovered += Comparison.NumDifferent;
		}
	}
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const int32 InputsPerMessage = Host.GetPawnTransportStatus(Pawn, OwnerWorld).InputsToNetworkOwner;
	LogValue(TEXT("InputsPerMessage"), InputsPerMessage);
	LogValue(TEXT("LostMessagesForFirstHole"), NumLostMessages);
	LogValue(TEXT("HoleServerFrames"), HoleFrames.Num());
	LogValue(TEXT("ResimsWhileCovered"), NumResimsWhileCovered);

	/** A hole only past the redundancy: with 3 inputs per message a single lost message is always covered by the copies in the next. */
	Check(*FString::Printf(TEXT("%s.1"), Id), HoleFrames.Num() > 0 && NumLostMessages >= 2 && NumResimsWhileCovered == 0 && NumOtherInputsWhileCovered == 0,
		FString::Printf(TEXT("with %d inputs per message the first hole came with %d messages lost in a row (2 or more expected); while fewer were lost the owner resimulated %d times and the server applied another input than the owner's on %d frames (none expected of either)"),
			InputsPerMessage, NumLostMessages, NumResimsWhileCovered, NumOtherInputsWhileCovered));
	if (HoleFrames.Num() == 0)
	{
		return;
	}

	/** The local frames of the owner the holes fall in, and what the server applied on their server frames. */
	const int32 FirstHoleLocalFrame = Fixture.ServerToLocalFrame(OwnerWorld, HoleFrames[0]);
	const int32 LastHoleLocalFrame = Fixture.ServerToLocalFrame(OwnerWorld, HoleFrames.Last());
	const int32 NumHoleLocalFrames = LastHoleLocalFrame - FirstHoleLocalFrame + 1;
	const TMap<int32, float> OwnerValues = NpcFlow::GetForwardValuesByFrame(OwnerRows, ENetPhysPawnCallback::BuildInput);
	int32 NumHolesNotAltered = 0;
	int32 NumNotReturned = 0;
	int32 NumLocalFramesAlteredTwice = 0;
	FString HoleText;
	for (int32 LocalFrame = FirstHoleLocalFrame; LocalFrame <= LastHoleLocalFrame; ++LocalFrame)
	{
		const int32 StartFrame = Fixture.LocalToServerFrame(OwnerWorld, LocalFrame);
		/** What the owner's record of the local frame is to be: the inputs the server altered, merged in the order of their server frames, and the owner's own input for a server frame the server took it on. The pawn's merge keeps the larger move. */
		const float* OwnerValue = OwnerValues.Find(StartFrame);
		float ExpectedValue = 0.0f;
		bool bHasExpectedValue = false;
		int32 NumAlteredFrames = 0;
		for (int32 FrameIndex = 0; FrameIndex < Ratio; ++FrameIndex)
		{
			const int32 ServerFrame = StartFrame + FrameIndex;
			const FNetPhysPawnCallbackRow* Applied = NpcFlow::FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, ServerFrame);
			const bool bIsHole = HoleFrames.Contains(ServerFrame);
			const bool bAltered = Applied != nullptr && (Applied->Flags & NpcFlow::AlteredFlag) != 0;
			NumHolesNotAltered += (bIsHole && !(bAltered && (Applied->Flags & NpcFlow::ReceivedFlag) == 0)) ? 1 : 0;
			if (bAltered)
			{
				++NumAlteredFrames;
				ExpectedValue = (!bHasExpectedValue || FMath::Abs(Applied->Value) > FMath::Abs(ExpectedValue)) ? Applied->Value : ExpectedValue;
				bHasExpectedValue = true;
			}
			HoleText += FString::Printf(TEXT(" [server frame %d: hole %d, applied %.4f flags %d]"), ServerFrame, bIsHole ? 1 : 0, Applied ? Applied->Value : 0.0f, Applied ? static_cast<int32>(Applied->Flags) : -1);
		}
		NumLocalFramesAlteredTwice += NumAlteredFrames == Ratio ? 1 : 0;
		if (NumAlteredFrames < Ratio && OwnerValue != nullptr)
		{
			ExpectedValue = (!bHasExpectedValue || FMath::Abs(*OwnerValue) > FMath::Abs(ExpectedValue)) ? *OwnerValue : ExpectedValue;
			bHasExpectedValue = true;
		}
		const FNetPhysPawnHistoryEntry Entry = Host.GetPawnHistoryEntry(Pawn, OwnerWorld, /*bStateHistory*/ false, StartFrame);
		const bool bReturned = bHasExpectedValue && Entry.bIsValid && (Entry.Flags & NpcFlow::ReceivedFlag) != 0 && Entry.Value == ExpectedValue;
		NumNotReturned += bReturned ? 0 : 1;
		HoleText += FString::Printf(TEXT(" [owner record of local frame %d: valid %d flags %d value %.4f, expected %.4f; owner built %.4f]"), LocalFrame, Entry.bIsValid ? 1 : 0, static_cast<int32>(Entry.Flags), Entry.Value, ExpectedValue, OwnerValue ? *OwnerValue : 0.0f);
	}
	UE_LOGF(LogNetPhysicsTests, Display, "Holes Path=%ls FirstLostFrame=%d%ls", *GetTestFullName(), FirstLostFrame, *HoleText);
	LogValue(TEXT("HoleLocalFrames"), NumHoleLocalFrames);
	LogValue(TEXT("FirstHoleAfterFirstLostFrame"), HoleFrames[0] - FirstLostFrame);

	LogValue(TEXT("LocalFramesWithBothServerFramesAltered"), NumLocalFramesAlteredTwice);
	Check(*FString::Printf(TEXT("%s.2"), Id), NumHolesNotAltered == 0, FString::Printf(TEXT("on %d of the %d hole frames the server did not apply an input flagged altered and not received; expected an altered input on every hole"), NumHolesNotAltered, HoleFrames.Num()));

	Check(*FString::Printf(TEXT("%s.3"), Id), NumNotReturned == 0, FString::Printf(TEXT("for %d of the %d local frames with a hole the owner's input history does not hold, flagged received, the server's altered inputs of that local frame folded into one record; expected every one"), NumNotReturned, NumHoleLocalFrames));

	/** One resimulation, from the first local frame whose input the server altered. */
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBeforeLoss;
	const FNetPhysResimRow Resim = NumResims > 0 ? Fixture.GetRecorder().GetResim(OwnerWorld, NumResimsBeforeLoss) : FNetPhysResimRow();
	const int32 FirstHoleStartFrame = Fixture.LocalToServerFrame(OwnerWorld, FirstHoleLocalFrame);
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("ResimStartMinusFirstHoleLocalFrame"), NumResims > 0 ? Resim.StartServerFrame - FirstHoleStartFrame : 0);
	if (FixedLostMessages > 0)
	{
		/** The altered inputs of the two server frames of one local frame are made on two steps of the server and reach the owner in two messages: one correction for the loss all the same. */
		Check(*FString::Printf(TEXT("%s.4"), Id), NumLocalFramesAlteredTwice >= 1 && NumResims >= 1 && NumResims <= NumHoleLocalFrames && Resim.StartServerFrame == FirstHoleStartFrame,
			FString::Printf(TEXT("with %d messages lost in a row the holes fall in %d local frames of the owner, %d of them with both server frames altered (one or more needed); the owner resimulated %d times, the first from server frame %d; expected no more than one resimulation per local frame with a hole, not one per altered server frame, and the first from server frame %d, the start of the first local frame with an altered input"),
				NumLostMessages, NumHoleLocalFrames, NumLocalFramesAlteredTwice, NumResims, Resim.StartServerFrame, FirstHoleStartFrame));
	}
	else
	{
		Check(*FString::Printf(TEXT("%s.4"), Id), NumHoleLocalFrames == 1 && NumResims == 1 && Resim.StartServerFrame == FirstHoleStartFrame,
			FString::Printf(TEXT("the holes fall in %d local frames of the owner (the smallest loss that makes a hole: one expected); the owner resimulated %d times, the first from server frame %d; expected one resimulation from server frame %d, the start of the local frame of the altered input"),
				NumHoleLocalFrames, NumResims, Resim.StartServerFrame, FirstHoleStartFrame));
	}

	/** In the resimulation the owner applies its record of the hole's local frame once: the server's input, not the one it built. */
	const FNetPhysPawnHistoryEntry FirstEntry = Host.GetPawnHistoryEntry(Pawn, OwnerWorld, /*bStateHistory*/ false, FirstHoleStartFrame);
	int32 NumResimApplies = 0;
	int32 NumResimAppliesOfRecord = 0;
	for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::ApplyInput && Row.bIsResim && Row.ServerFrame == FirstHoleStartFrame)
		{
			++NumResimApplies;
			NumResimAppliesOfRecord += (Row.Value == FirstEntry.Value && (Row.Flags & NpcFlow::ReceivedFlag) != 0) ? 1 : 0;
		}
	}
	/** A later resimulation of a longer loss starts at a later local frame and does not step the first one again. */
	const bool bOncePerResim = FixedLostMessages > 0 ? NumResimApplies <= NumResims : NumResimApplies == NumResims;
	Check(*FString::Printf(TEXT("%s.5"), Id), bOncePerResim && NumResimAppliesOfRecord == NumResimApplies && NumResimApplies > 0,
		FString::Printf(TEXT("in its %d resimulations the owner applied an input on server frame %d %d times, %d of them its received record of that local frame; expected once per resimulation that steps that frame, the record"), NumResims, FirstHoleStartFrame, NumResimApplies, NumResimAppliesOfRecord));

	RecorderHash.Add(NumLostMessages);
	RecorderHash.Add(HoleFrames.Num());
	RecorderHash.Add(HoleFrames[0] - FirstLostFrame);
	RecorderHash.Add(NumHoleLocalFrames);
	RecorderHash.Add(NumHolesNotAltered);
	RecorderHash.Add(NumNotReturned);
	RecorderHash.Add(NumResims);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
