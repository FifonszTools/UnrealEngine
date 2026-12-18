// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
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

/** Flow.FrameRatio, the server's input buffer and the important flow: what the server holds and applies of an owner that sends the inputs of two server frames at a time. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioBufferSpec, "Flow.FrameRatio", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** FRT-16 at one ratio. PinnedRises and PinnedFalls are the steps on which the buffer target went up and down in the first clean run; negative: reported only. */
	void RunSteadyBuffer(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 Ratio, int32 PinnedRises, int32 PinnedFalls);
	/** FRT-15 at one ratio: what the server applies of the inputs the owner flags important (bJudgeImportant) and of the ones between them (bJudgeOthers). */
	void RunImportantInputs(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 Ratio, bool bJudgeImportant, bool bJudgeOthers);

	static constexpr uint8 ImportantFlag = 4;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioBufferSpec)

void FNetPhysFlowFrameRatioBufferSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("FRT-16 Server input buffer over 60 s of steady play at ratio 2"), [this, Context]()
		{
			RunSteadyBuffer(Context, TEXT("FRT-16"), 2, 143, 1023);
		}, ENetPhysHostCapability::Pawn);

		/** The same play with every machine at the server's rate: what the case at ratio 2 is held against. */
		Case(TEXT("FRT-16a Server input buffer over 60 s of steady play at ratio 1"), [this, Context]()
		{
			RunSteadyBuffer(Context, TEXT("FRT-16a"), 1, 0, 253);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-15 Important inputs of an owner at ratio 2"), [this, Context]()
		{
			RunImportantInputs(Context, TEXT("FRT-15"), 2, /*bJudgeImportant*/ true, /*bJudgeOthers*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-15c The inputs between the important ones of an owner at ratio 2"), [this, Context]()
		{
			RunImportantInputs(Context, TEXT("FRT-15c"), 2, /*bJudgeImportant*/ false, /*bJudgeOthers*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-15a Important inputs of an owner at ratio 1"), [this, Context]()
		{
			RunImportantInputs(Context, TEXT("FRT-15a"), 1, /*bJudgeImportant*/ true, /*bJudgeOthers*/ true);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysFlowFrameRatioBufferSpec::RunSteadyBuffer(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 Ratio, int32 PinnedRises, int32 PinnedFalls)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), Ratio, Ratio))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** One steady move, too weak to beat the floor's friction: the pawn stays where it is and every input is the same. */
	NpcFlow::FSampler Sampler(Fixture, Pawn);
	Sampler.bHasFixedMove = true;
	Sampler.FixedMove = 0.2f;
	Sampler.Tick(90);
	const int32 FirstSample = Sampler.Num();
	const int32 FromFrame = Sampler.Last().ServerUpcomingFrame;
	const int32 NumOwnerResimsBefore = Sampler.Last().OwnerNumResims;
	const int32 NumFrames = 1800;
	Sampler.Tick(NumFrames);
	const int32 ToFrame = Sampler.Last().ServerUpcomingFrame - 1;

	/** np2.Resim.DynamicInputBufferScaling: MinBufferTime 17 ms, MaxBufferTime 90 ms, BumpUpMultiplier 0.2; the limits are at least one step and three steps of the server. */
	const float StepMs = Fixture.GetStepSeconds() * 1000.0f;
	const float MinMs = FMath::Max(17.0f, StepMs);
	const float MaxMs = FMath::Max(90.0f, MinMs + StepMs * 2.0f);
	const float ToleranceMs = 0.01f;
	int32 NumEmpty = 0;
	int32 NumOutOfRange = 0;
	int32 NumTargetRises = 0;
	int32 NumTargetFalls = 0;
	int32 MinBufferFrames = MAX_int32;
	int32 MaxBufferFrames = MIN_int32;
	float LowestMs = TNumericLimits<float>::Max();
	float HighestMs = 0.0f;
	for (int32 Index = FirstSample; Index < Sampler.Num(); ++Index)
	{
		const float Previous = Sampler[Index - 1].ServerBufferTargetMs;
		const float Current = Sampler[Index].ServerBufferTargetMs;
		const int32 BufferFrames = Sampler[Index].ServerBufferFrames;
		NumEmpty += BufferFrames <= 0 ? 1 : 0;
		NumOutOfRange += (Current < MinMs - ToleranceMs || Current > MaxMs + ToleranceMs) ? 1 : 0;
		NumTargetRises += Current > Previous + UE_SMALL_NUMBER ? 1 : 0;
		NumTargetFalls += Current < Previous - UE_SMALL_NUMBER ? 1 : 0;
		MinBufferFrames = FMath::Min(MinBufferFrames, BufferFrames);
		MaxBufferFrames = FMath::Max(MaxBufferFrames, BufferFrames);
		LowestMs = FMath::Min(LowestMs, Current);
		HighestMs = FMath::Max(HighestMs, Current);
	}
	LogValue(TEXT("StepsWithEmptyBuffer"), NumEmpty);
	LogValue(TEXT("BufferFramesMin"), MinBufferFrames);
	LogValue(TEXT("BufferFramesMax"), MaxBufferFrames);
	LogValue(TEXT("TargetRises"), NumTargetRises);
	LogValue(TEXT("TargetFalls"), NumTargetFalls);
	LogValue(TEXT("LowestTargetMs"), LowestMs);
	LogValue(TEXT("HighestTargetMs"), HighestMs);
	LogValue(TEXT("FirstTargetMs"), Sampler[FirstSample].ServerBufferTargetMs);
	LogValue(TEXT("FinalTargetMs"), Sampler.Last().ServerBufferTargetMs);

	/** No missing input: every server frame applied an input the owner sent, as it was sent. */
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const int32 NumApplied = NpcRows::Count(ServerRows, ENetPhysPawnCallback::ApplyInput, NpcRows::EStep::Forward, FromFrame, ToFrame);
	const int32 NumReceived = NpcFlow::CountForwardWithFlags(ServerRows, ENetPhysPawnCallback::ApplyInput, FromFrame, ToFrame, NpcFlow::ReceivedFlag, NpcFlow::AlteredFlag);
	const int32 NumOtherValue = NpcRows::CountOtherValue(ServerRows, ENetPhysPawnCallback::ApplyInput, NpcRows::EStep::Forward, Sampler.FixedMove, FromFrame, ToFrame);
	const int32 NumOwnerResims = Sampler.Last().OwnerNumResims - NumOwnerResimsBefore;
	LogValue(TEXT("ServerInputsApplied"), NumApplied);
	LogValue(TEXT("ServerInputsNotAsSent"), NumApplied - NumReceived);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	Check(*FString::Printf(TEXT("%s.1"), Id), NumApplied == ToFrame - FromFrame + 1 && NumReceived == NumApplied && NumOtherValue == 0 && NumEmpty == 0,
		FString::Printf(TEXT("over %d server frames the server applied %d inputs, %d of them received and not altered, %d not the owner's value, and its buffer was empty on %d steps; expected one received, unaltered input of the owner on every frame and never an empty buffer"),
			ToFrame - FromFrame + 1, NumApplied, NumReceived, NumOtherValue, NumEmpty));

	Check(*FString::Printf(TEXT("%s.2"), Id), NumOutOfRange == 0, FString::Printf(TEXT("the buffer target ran from %.3f ms to %.3f ms, %d samples outside the limits of %.3f and %.3f ms; expected it never to leave the limits"), LowestMs, HighestMs, NumOutOfRange, MinMs, MaxMs));

	/** Characterization: what the target did over the minute, as the first clean run had it. Nothing was lost or late, so a target that goes up is the scaling reading a buffer it takes for too low. */
	if (PinnedRises >= 0)
	{
		Check(*FString::Printf(TEXT("%s.3"), Id), NumTargetRises == PinnedRises && NumTargetFalls == PinnedFalls, FString::Printf(TEXT("in %d s of steady play at ratio %d the buffer target rose on %d steps and fell on %d, between %.3f and %.3f ms, with %d to %d server frames buffered; pinned at %d steps up and %d down"),
			NumFrames / 30, Ratio, NumTargetRises, NumTargetFalls, LowestMs, HighestMs, MinBufferFrames, MaxBufferFrames, PinnedRises, PinnedFalls));
	}

	RecorderHash.Add(NumEmpty);
	RecorderHash.Add(NumOutOfRange);
	RecorderHash.Add(NumTargetRises);
	RecorderHash.Add(NumTargetFalls);
	RecorderHash.Add(MinBufferFrames);
	RecorderHash.Add(MaxBufferFrames);
	RecorderHash.Add(NumApplied - NumReceived);
}

void FNetPhysFlowFrameRatioBufferSpec::RunImportantInputs(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 Ratio, bool bJudgeImportant, bool bJudgeOthers)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	/** Important inputs go on the reliable call alone. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.EnableReliableFlow"), TEXT("1") });
	if (!FrameRatioRows::SetUp(*this, Options, Ratio, Ratio))
	{
		return;
	}
	/** The owner's local frames start on the even server frames, so at ratio 2 every second of them starts on a server frame four divides: the ones the drive flags important. */
	ChooseOffsetRemainder(Fixture, OwnerClient, 0);
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid() || !Check(TEXT("Setup.Parity"), GetOffsetRemainder(Fixture, OwnerClient) == 0, TEXT("the owner's local frames start on the even server frames")))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.ApplyPawnOperation(Pawn, OwnerWorld, ENetPhysPawnOperation::FlagEveryFourthFrameImportant);
	for (int32 Index = 0; Index < 60; ++Index)
	{
		Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D(0.5f * NpcFlow::GetDistinctMove(Fixture.GetEngineFrame() / Ratio), 0.0));
		Fixture.TickFrames(1);
	}
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	for (int32 Index = 0; Index < 120; ++Index)
	{
		Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D(0.5f * NpcFlow::GetDistinctMove(Fixture.GetEngineFrame() / Ratio), 0.0));
		Fixture.TickFrames(1);
	}
	const int32 NumLocalFrames = (Fixture.GetUpcomingServerFrame(ServerWorld) - FromFrame) / Ratio;
	const int32 ToFrame = FromFrame + NumLocalFrames * Ratio - 1;

	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	int32 NumImportantBuilt = 0;
	int32 NumImportantAppliesByServer = 0;
	int32 NumImportantInputsNotOnEveryServerFrame = 0;
	for (const FNetPhysPawnCallbackRow& OwnerRow : OwnerRows)
	{
		if (OwnerRow.Kind != ENetPhysPawnCallback::BuildInput || OwnerRow.bIsResim || OwnerRow.ServerFrame < FromFrame || OwnerRow.ServerFrame > ToFrame || (OwnerRow.Flags & ImportantFlag) == 0)
		{
			continue;
		}
		++NumImportantBuilt;
		/** The server frames this input covers on which the server applied it, flagged important and received. */
		int32 NumApplies = 0;
		for (int32 FrameIndex = 0; FrameIndex < Ratio; ++FrameIndex)
		{
			const FNetPhysPawnCallbackRow* Applied = NpcFlow::FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, OwnerRow.ServerFrame + FrameIndex);
			NumApplies += (Applied != nullptr && Applied->Value == OwnerRow.Value && (Applied->Flags & ImportantFlag) != 0 && (Applied->Flags & NpcFlow::ReceivedFlag) != 0) ? 1 : 0;
		}
		NumImportantAppliesByServer += NumApplies;
		NumImportantInputsNotOnEveryServerFrame += NumApplies != Ratio ? 1 : 0;
	}
	LogValue(TEXT("ImportantInputsBuilt"), NumImportantBuilt);
	LogValue(TEXT("ImportantInputAppliesOnServer"), NumImportantAppliesByServer);

	/** Characterization: the engine repeats an important input on every server frame its local frame covers, as its header says, so an input meant to act once acts Ratio times on the server. */
	Check(*FString::Printf(TEXT("%s.1"), Id), !bJudgeImportant || (NumImportantBuilt >= 20 && NumImportantAppliesByServer == NumImportantBuilt * Ratio && NumImportantInputsNotOnEveryServerFrame == 0),
		FString::Printf(TEXT("the owner built %d important inputs, one per local frame it flagged; the server applied them %d times, flagged important and received; pinned: %d, once on each of the %d server frames the input's local frame covers (%d inputs were not applied on all of them)"),
			NumImportantBuilt, NumImportantAppliesByServer, NumImportantBuilt * Ratio, Ratio, NumImportantInputsNotOnEveryServerFrame));

	/** With every other input on the reliable call the server still applies the owner's input of the covering local frame on every server frame. */
	TMap<int32, float> OwnerValueByFrame;
	for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::BuildInput && !Row.bIsResim)
		{
			OwnerValueByFrame.Add(Row.ServerFrame, Row.Value);
		}
	}
	int32 NumServerFramesOtherValue = 0;
	int32 NumOtherValueOnImportantFrames = 0;
	FString OtherText;
	for (int32 ServerFrame = FromFrame; ServerFrame <= ToFrame; ++ServerFrame)
	{
		const FNetPhysPawnCallbackRow* Applied = NpcFlow::FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, ServerFrame);
		const int32 CoveringStart = Fixture.LocalToServerFrame(OwnerWorld, Fixture.ServerToLocalFrame(OwnerWorld, ServerFrame));
		const float* OwnerValue = OwnerValueByFrame.Find(CoveringStart);
		if (Applied != nullptr && OwnerValue != nullptr && Applied->Value == *OwnerValue)
		{
			continue;
		}
		++NumServerFramesOtherValue;
		NumOtherValueOnImportantFrames += (CoveringStart % 4) == 0 ? 1 : 0;
		if (NumServerFramesOtherValue <= 12)
		{
			OtherText += FString::Printf(TEXT(" [frame %+d, %d into its local frame, important %d: applied %.4f flags %d stamped %+d, owner built %.4f]"), ServerFrame - FromFrame, ServerFrame - CoveringStart, (CoveringStart % 4) == 0 ? 1 : 0,
				Applied ? Applied->Value : 0.0f, Applied ? static_cast<int32>(Applied->Flags) : -1, Applied ? Applied->DataServerFrame - FromFrame : -1000, OwnerValue ? *OwnerValue : 0.0f);
		}
	}
	LogValue(TEXT("ServerFramesWithAnotherInput"), NumServerFramesOtherValue);
	LogValue(TEXT("ServerFramesWithAnotherInputOnImportantFrames"), NumOtherValueOnImportantFrames);
	UE_LOGF(LogNetPhysicsTests, Display, "OtherInputs Path=%ls%ls", *GetTestFullName(), *OtherText);
	Check(*FString::Printf(TEXT("%s.2"), Id), !bJudgeOthers || NumServerFramesOtherValue == 0, FString::Printf(TEXT("on %d of %d server frames the server did not apply the input the owner built for the covering local frame; expected it on every frame"), NumServerFramesOtherValue, ToFrame - FromFrame + 1));

	RecorderHash.Add(NumImportantBuilt);
	RecorderHash.Add(NumImportantAppliesByServer);
	RecorderHash.Add(NumServerFramesOtherValue);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
