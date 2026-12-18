// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysNpcFlow.h"
#include "NetPhysNpcRows.h"
#include "NetPhysRobustScenes.h"
#include "NetPhysTestSpec.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "RewindData.h"
#include "Unit/NetPhysUnitHisTypes.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Robust, loss in bursts and the rings: a second of loss in each direction, server sends lost by index, and a flow that runs many times past its history rings. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustLossSpec, "Robust", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Which packets a burst case loses. */
	enum class EBurst : uint8
	{
		/** Everything the owner sends, for a second. */
		OwnerToServer,
		/** Everything the owner receives, for a second. */
		ServerToOwner,
		/** What the server sends on the frames of a fixed list, to every client. */
		ServerSendsByIndex,
	};

	void DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model);
	void RunBurst(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, EBurst Burst);
	void RunPastTheRings(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunLargeFrameNumbers();
	/** The largest distance of the pawn on a client from the server's over the last server frames, and whether every one of them was compared. */
	double MeasureRestError(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, bool& bOutAllCompared) const;
	/** How often a client's tick offset changed over the engine frames (FromEngineFrame, ToEngineFrame]. */
	int32 CountOffsetChanges(int32 WorldIndex, int32 FromEngineFrame, int32 ToEngineFrame) const;
	static FString MakeId(const FString& CaseId, const TCHAR* Suffix);

	static constexpr int32 NumBurstFrames = 30;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustLossSpec)

void FNetPhysRobustLossSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineCasesOfModel(Context, ENetPhysPawnModel::Legacy);
		DefineCasesOfModel(Context, ENetPhysPawnModel::Payload);
	});

	Case(TEXT("ROB-10b A history ring at frame numbers near the largest"), [this]()
	{
		RunLargeFrameNumbers();
	});
}

void FNetPhysRobustLossSpec::DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	const TCHAR* Suffix = NpcRows::GetIdSuffix(Model);
	const TCHAR* ModelName = NpcRows::GetName(Model);

	const FString OwnerBurstId = FString::Printf(TEXT("ROB-02a%s"), Suffix);
	Case(FString::Printf(TEXT("%s A second of loss from the owner to the server, %s"), *OwnerBurstId, ModelName), [this, Context, OwnerBurstId, Model]()
	{
		RunBurst(Context, OwnerBurstId, Model, EBurst::OwnerToServer);
	}, ENetPhysHostCapability::Pawn);

	const FString OwnerBurstRestId = FString::Printf(TEXT("ROB-02a%sr"), Suffix);
	if (RestRule::HasRestCaseOfItsOwn(FStringView(OwnerBurstRestId).LeftChop(1)))
	{
		Case(FString::Printf(TEXT("%s A second of loss from the owner to the server, %s, the pawn rests where the server has it"), *OwnerBurstRestId, ModelName), [this, Context, OwnerBurstRestId, Model]()
		{
			RunBurst(Context, OwnerBurstRestId, Model, EBurst::OwnerToServer);
		}, ENetPhysHostCapability::Pawn);
	}

	const FString ServerBurstId = FString::Printf(TEXT("ROB-02b%s"), Suffix);
	Case(FString::Printf(TEXT("%s A second of loss from the server to the owner, %s"), *ServerBurstId, ModelName), [this, Context, ServerBurstId, Model]()
	{
		RunBurst(Context, ServerBurstId, Model, EBurst::ServerToOwner);
	}, ENetPhysHostCapability::Pawn);

	const FString IndexId = FString::Printf(TEXT("ROB-02c%s"), Suffix);
	Case(FString::Printf(TEXT("%s Server sends lost by index, %s"), *IndexId, ModelName), [this, Context, IndexId, Model]()
	{
		RunBurst(Context, IndexId, Model, EBurst::ServerSendsByIndex);
	}, ENetPhysHostCapability::Pawn);

	const FString IndexRestId = FString::Printf(TEXT("ROB-02c%sr"), Suffix);
	if (RestRule::HasRestCaseOfItsOwn(FStringView(IndexRestId).LeftChop(1)))
	{
		Case(FString::Printf(TEXT("%s Server sends lost by index, %s, the pawn rests where the server has it"), *IndexRestId, ModelName), [this, Context, IndexRestId, Model]()
		{
			RunBurst(Context, IndexRestId, Model, EBurst::ServerSendsByIndex);
		}, ENetPhysHostCapability::Pawn);
	}

	const FString RingsId = FString::Printf(TEXT("ROB-10a%s"), Suffix);
	Case(FString::Printf(TEXT("%s A flow that runs many times past its history rings, %s"), *RingsId, ModelName), [this, Context, RingsId, Model]()
	{
		RunPastTheRings(Context, RingsId, Model);
	}, ENetPhysHostCapability::Pawn);
}

FString FNetPhysRobustLossSpec::MakeId(const FString& CaseId, const TCHAR* Suffix)
{
	return FString::Printf(TEXT("%s.%s"), *CaseId, Suffix);
}

double FNetPhysRobustLossSpec::MeasureRestError(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, bool& bOutAllCompared) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LastServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pawn.Index);
	double WorstCm = 0.0;
	bOutAllCompared = Fixture.NumClients() > 0;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		int32 NumFramesCompared = 0;
		WorstCm = FMath::Max(WorstCm, Recorder.MeasureMaxPositionError(FNetPhysFixture::GetClientWorldIndex(ClientIndex), FNetPhysFixture::ServerWorldIndex, Pawn.Index, LastServerFrame - RobustScenes::NumConvergedFrames + 1, LastServerFrame, ENetPhysPass::Last, NumFramesCompared));
		bOutAllCompared &= NumFramesCompared == RobustScenes::NumConvergedFrames;
	}
	return WorstCm;
}

int32 FNetPhysRobustLossSpec::CountOffsetChanges(int32 WorldIndex, int32 FromEngineFrame, int32 ToEngineFrame) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	int32 NumChanges = 0;
	for (int32 EngineFrame = FromEngineFrame + 1; EngineFrame <= ToEngineFrame; ++EngineFrame)
	{
		const int32 Row = Frames.FindGameThreadRow(WorldIndex, EngineFrame);
		const int32 PreviousRow = Frames.FindGameThreadRow(WorldIndex, EngineFrame - 1);
		if (Row != INDEX_NONE && PreviousRow != INDEX_NONE)
		{
			NumChanges += Frames.GetGameThreadFrame(WorldIndex, Row).TickOffset != Frames.GetGameThreadFrame(WorldIndex, PreviousRow).TickOffset ? 1 : 0;
		}
	}
	return NumChanges;
}

void FNetPhysRobustLossSpec::RunBurst(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, EBurst Burst)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bLogLegacyValidation = true;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FSampler Sampler(Fixture, Pawn);
	/** Three seconds first: the server is older than its input history, so a slot it reads was written by this pawn. */
	Sampler.Tick(90);
	const int32 EngineFrameBefore = Fixture.GetEngineFrame();
	const int32 FirstJudgedFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 ResimsBefore[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };

	FLossWindow Window;
	if (Burst == EBurst::OwnerToServer)
	{
		Window = LoseOwnerPackets(Fixture, Sampler, NumBurstFrames, 0);
	}
	else if (Burst == EBurst::ServerToOwner)
	{
		Fixture.SetDropIncomingPackets(OwnerWorld, true);
		Sampler.Tick(NumBurstFrames);
		Fixture.SetDropIncomingPackets(OwnerWorld, false);
	}
	else
	{
		/** Seventeen of thirty sends, alone and in runs of up to five. */
		static constexpr int32 LostSends[] = { 0, 1, 2, 3, 6, 7, 10, 13, 14, 15, 16, 17, 21, 24, 25, 28, 29 };
		int32 NextLost = 0;
		for (int32 SendIndex = 0; SendIndex < NumBurstFrames; ++SendIndex)
		{
			const bool bLost = NextLost < static_cast<int32>(UE_ARRAY_COUNT(LostSends)) && LostSends[NextLost] == SendIndex;
			NextLost += bLost ? 1 : 0;
			Fixture.SetDropPackets(ServerWorld, bLost);
			Sampler.Tick(1);
		}
		Fixture.SetDropPackets(ServerWorld, false);
	}
	const int32 EngineFrameAfterBurst = Fixture.GetEngineFrame();
	Sampler.Tick(90);
	const int32 LastFedFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D::ZeroVector);
	Sampler.Tick(120, /*bFeedOwner*/ false);

	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - ResimsBefore[0];
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - ResimsBefore[1];
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogValue(TEXT("OwnerOffsetChanges"), CountOffsetChanges(OwnerWorld, EngineFrameBefore, Fixture.GetEngineFrame()));
	LogValue(TEXT("OwnerInputsPerMessageAtEnd"), Sampler.Last().Owner.InputsToNetworkOwner);

	if (Burst == EBurst::OwnerToServer)
	{
		/** A hole is a frame whose input had not reached the server's physics thread when the server stepped it. */
		FindHoles(ServerRows, Window);
		const TMap<int32, float> OwnerValues = GetForwardValuesByFrame(OwnerRows, ENetPhysPawnCallback::BuildInput);
		int32 NumHolesNotAltered = 0;
		int32 NumHolesNotHeld = 0;
		int32 NumOthersNotOwners = 0;
		int32 NumWithoutApply = 0;
		float PreviousValue = 0.0f;
		bool bHasPrevious = false;
		for (int32 Frame = Window.FromFrame; Frame <= Window.ToFrame; ++Frame)
		{
			const FNetPhysPawnCallbackRow* Applied = FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, Frame);
			if (Applied == nullptr)
			{
				++NumWithoutApply;
				continue;
			}
			const bool bAltered = (Applied->Flags & AlteredFlag) != 0;
			const bool bReceived = (Applied->Flags & ReceivedFlag) != 0;
			if (Window.HoleFrames.Contains(Frame))
			{
				NumHolesNotAltered += (bAltered && !bReceived) ? 0 : 1;
				const bool bHeld = bHasPrevious && Applied->Value == PreviousValue;
				NumHolesNotHeld += (bHeld || Applied->Marks.NumInterpolated > 0) ? 0 : 1;
			}
			else
			{
				const float* OwnerValue = OwnerValues.Find(Frame);
				const bool bIsOwners = OwnerValue != nullptr && *OwnerValue == Applied->Value && !bAltered;
				NumOthersNotOwners += (bIsOwners || (bAltered && Applied->Marks.NumMerged > 0)) ? 0 : 1;
			}
			PreviousValue = Applied->Value;
			bHasPrevious = true;
		}
		LogValue(TEXT("BufferFramesBeforeBurst"), Window.BufferFrames);
		LogValue(TEXT("Holes"), Window.HoleFrames.Num());
		LogValue(TEXT("LateInputs"), Window.LateFrames.Num());
		LogValue(TEXT("HolesNotAltered"), NumHolesNotAltered);
		LogValue(TEXT("HolesNotHeld"), NumHolesNotHeld);
		LogValue(TEXT("OtherFramesNotOwners"), NumOthersNotOwners);
		Check(*MakeId(CaseId, TEXT("1")), Window.HoleFrames.Num() >= NumBurstFrames - 8 && NumHolesNotAltered == 0 && NumHolesNotHeld == 0 && NumWithoutApply == 0,
			FString::Printf(TEXT("%d packets of the owner lost with %d frames buffered: %d frames were holes; on %d of them the server applied an input that is not flagged altered and not received, on %d neither the value of the frame before nor an interpolated one, and %d frames applied nothing; expected the last input held on every hole"),
				NumBurstFrames, Window.BufferFrames, Window.HoleFrames.Num(), NumHolesNotAltered, NumHolesNotHeld, NumWithoutApply));
		Check(*MakeId(CaseId, TEXT("2")), NumOthersNotOwners == 0,
			FString::Printf(TEXT("of the %d frames around the burst that were no holes, %d applied something else than the owner's own input of the frame (or one a late input was merged into); expected none"), Window.ToFrame - Window.FromFrame + 1 - Window.HoleFrames.Num(), NumOthersNotOwners));
		RecorderHash.Add(Window.HoleFrames.Num());
		RecorderHash.Add(NumHolesNotAltered);
		RecorderHash.Add(NumHolesNotHeld);
		RecorderHash.Add(NumOthersNotOwners);
	}
	else
	{
		/** Nothing the owner sent was lost: the server applies the owner's own input on every frame, burst or not. */
		const FNetPhysInputComparison Through = CompareAppliedInputs(ServerRows, OwnerRows, FirstJudgedFrame, LastFedFrame);
		const int32 NumAltered = CountForwardWithFlags(ServerRows, ENetPhysPawnCallback::ApplyInput, FirstJudgedFrame, LastFedFrame, AlteredFlag, 0);
		const int32 NumFrames = LastFedFrame - FirstJudgedFrame + 1;
		LogValue(TEXT("InputFramesJudged"), NumFrames);
		LogValue(TEXT("InputsEqual"), Through.NumEqual);
		LogValue(TEXT("InputsAltered"), NumAltered);
		Check(*MakeId(CaseId, TEXT("1")), Through.NumServerFrames == NumFrames && Through.NumEqual == NumFrames && NumAltered == 0,
			FString::Printf(TEXT("server frames %d to %d, through the burst: %s, %d altered; expected the owner's own input on every frame, since nothing the owner sent was lost"), FirstJudgedFrame, LastFedFrame, *NpcRows::DescribeInputs(Through), NumAltered));
		NpcRows::AddToHash(RecorderHash, Through);
		RecorderHash.Add(NumAltered);
	}

	/** After the burst the server applies the owner's inputs again, frame for frame. */
	const int32 FirstFrameAfter = LastFedFrame - 59;
	const FNetPhysInputComparison After = CompareAppliedInputs(ServerRows, OwnerRows, FirstFrameAfter, LastFedFrame);
	const int32 NumAlteredAfter = CountForwardWithFlags(ServerRows, ENetPhysPawnCallback::ApplyInput, FirstFrameAfter, LastFedFrame, AlteredFlag, 0);
	LogValue(TEXT("InputsEqualAfter"), After.NumEqual);
	Check(*MakeId(CaseId, TEXT("3")), After.NumServerFrames == 60 && After.NumEqual == 60 && NumAlteredAfter == 0,
		FString::Printf(TEXT("over the last 60 fed frames, which begin %d frames after the burst: %s, %d altered; expected the owner's own input on every frame"), FirstFrameAfter - (FirstJudgedFrame + NumBurstFrames), *NpcRows::DescribeInputs(After), NumAlteredAfter));

	bool bAllCompared = false;
	const double RestErrorCm = MeasureRestError(Pawn, bAllCompared);
	LogValue(TEXT("RestErrorCm"), RestErrorCm);
	if (RestRule::IsJudgedHere(CaseId))
	{
		Check(*MakeId(CaseId, TEXT("4")), bAllCompared && RestErrorCm <= RobustScenes::ConvergedCm,
			FString::Printf(TEXT("four seconds after the input stopped the clients are at most %.3f cm from the server over the last %d server frames (every frame compared: %d; bound %.1f cm)"), RestErrorCm, RobustScenes::NumConvergedFrames, bAllCompared ? 1 : 0, RobustScenes::ConvergedCm));
	}

	int32 NumBurstFramesCompared = 0;
	const int32 BurstFromFrame = FirstJudgedFrame;
	const int32 BurstToFrame = FirstJudgedFrame + NumBurstFrames + 30;
	LogValue(TEXT("OwnerFirstBeliefInBurstCm"), Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Pawn.Index, BurstFromFrame, BurstToFrame, ENetPhysPass::First, NumBurstFramesCompared));
	LogValue(TEXT("ObserverFirstBeliefInBurstCm"), Recorder.MeasureMaxPositionError(ObserverWorld, ServerWorld, Pawn.Index, BurstFromFrame, BurstToFrame, ENetPhysPass::First, NumBurstFramesCompared));
	LogValue(TEXT("BurstEngineFrames"), EngineFrameAfterBurst - EngineFrameBefore);
	NpcRows::AddToHash(RecorderHash, After);
	Recorder.AddRowsToHash(RecorderHash, FirstJudgedFrame);
}

void FNetPhysRobustLossSpec::RunPastTheRings(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(60);
	const int32 RewindCapacity = FNetPhysFixture::GetRewindCapacity(Fixture.GetWorld(OwnerWorld));
	const int32 InputHistorySize = Sampler.Last().Owner.InputHistorySize;
	const int32 FirstJudgedFrame = Fixture.GetUpcomingServerFrame(ServerWorld);

	/** Ten rounds of 43 frames, a number that shares no factor with a ring of 32 or 30 slots, so every round's resimulation lies elsewhere in the rings. */
	static constexpr int32 NumRounds = 10;
	static constexpr int32 RoundFrames = 43;
	static constexpr int32 NumFramesAfterRequest = 6;
	static constexpr int32 ResimDepth = 20;
	TArray<int32> RequestedFrames;
	TArray<int32> FirstResimOfRound;
	for (int32 Round = 0; Round < NumRounds; ++Round)
	{
		Sampler.Tick(RoundFrames - NumFramesAfterRequest);
		FirstResimOfRound.Add(Recorder.NumResims(OwnerWorld));
		RequestedFrames.Add(Fixture.GetUpcomingServerFrame(OwnerWorld) - ResimDepth);
		Fixture.RequestResim(Pawn, OwnerClient, ResimDepth);
		Sampler.Tick(NumFramesAfterRequest);
	}
	const int32 LastFedFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld);
	Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D::ZeroVector);
	Sampler.Tick(90, /*bFeedOwner*/ false);

	const int32 NumFramesRun = LastFedFrame - FirstJudgedFrame + 1;
	LogValue(TEXT("RewindCapacity"), RewindCapacity);
	LogValue(TEXT("InputHistorySize"), InputHistorySize);
	LogValue(TEXT("FramesRun"), NumFramesRun);
	if (!Check(*MakeId(CaseId, TEXT("Script")), RewindCapacity > 0 && InputHistorySize > 0 && NumFramesRun >= 10 * FMath::Max(RewindCapacity, InputHistorySize),
		FString::Printf(TEXT("the flow ran %d frames with a rewind history of %d frames and an input history of %d (at least ten times the longer one expected)"), NumFramesRun, RewindCapacity, InputHistorySize)))
	{
		return;
	}

	/** Each round's request is served by one resimulation that starts on the frame asked for. */
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const TMap<int32, float> OwnerBuiltValues = GetForwardValuesByFrame(OwnerRows, ENetPhysPawnCallback::BuildInput);
	int32 NumRoundsServed = 0;
	int32 NumResimStepsJudged = 0;
	int32 NumResimStepsWithoutOneInput = 0;
	int32 NumResimInputsNotAsBuilt = 0;
	int32 SlotsSeenMask = 0;
	for (int32 Round = 0; Round < NumRounds; ++Round)
	{
		const int32 NextFirst = Round + 1 < NumRounds ? FirstResimOfRound[Round + 1] : NumOwnerResims;
		FNetPhysResimRow Served;
		bool bServed = false;
		for (int32 ResimIndex = FirstResimOfRound[Round]; ResimIndex < NextFirst && !bServed; ++ResimIndex)
		{
			Served = Recorder.GetResim(OwnerWorld, ResimIndex);
			bServed = Served.StartServerFrame == RequestedFrames[Round];
		}
		LogValue(*FString::Printf(TEXT("Round%d.Resims"), Round), NextFirst - FirstResimOfRound[Round]);
		LogValue(*FString::Printf(TEXT("Round%d.Steps"), Round), bServed ? Served.NumSteps : 0);
		LogValue(*FString::Printf(TEXT("Round%d.RingSlot"), Round), RewindCapacity > 0 ? Served.StartLocalFrame % RewindCapacity : 0);
		if (!bServed)
		{
			continue;
		}
		++NumRoundsServed;
		SlotsSeenMask |= 1 << ((Served.StartLocalFrame % RewindCapacity) * 8 / RewindCapacity);
		for (int32 Frame = Served.StartServerFrame; Frame < Served.StartServerFrame + Served.NumSteps; ++Frame)
		{
			int32 NumApplied = 0;
			bool bAsBuilt = true;
			for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
			{
				if (Row.Kind == ENetPhysPawnCallback::ApplyInput && Row.bIsResim && Row.ServerFrame == Frame)
				{
					++NumApplied;
					const float* Built = OwnerBuiltValues.Find(Frame);
					bAsBuilt &= Built != nullptr && *Built == Row.Value;
				}
			}
			++NumResimStepsJudged;
			NumResimStepsWithoutOneInput += NumApplied == 1 ? 0 : 1;
			NumResimInputsNotAsBuilt += bAsBuilt ? 0 : 1;
		}
	}
	LogValue(TEXT("RoundsServed"), NumRoundsServed);
	LogValue(TEXT("ResimStepsJudged"), NumResimStepsJudged);
	LogValue(TEXT("ResimStepsWithoutOneInput"), NumResimStepsWithoutOneInput);
	LogValue(TEXT("ResimInputsNotAsBuilt"), NumResimInputsNotAsBuilt);
	LogValue(TEXT("RingEighthsSeenMask"), SlotsSeenMask);
	Check(*MakeId(CaseId, TEXT("1")), NumRoundsServed == NumRounds,
		FString::Printf(TEXT("%d of %d requests for a resimulation of the last %d frames, made every %d frames, were served by a resimulation that starts on the frame asked for (all expected)"), NumRoundsServed, NumRounds, ResimDepth, RoundFrames));
	Check(*MakeId(CaseId, TEXT("2")), NumResimStepsJudged >= NumRounds * ResimDepth && NumResimStepsWithoutOneInput == 0 && NumResimInputsNotAsBuilt == 0,
		FString::Printf(TEXT("of %d resimulated steps of the owner, %d did not apply exactly one input and %d applied another value than the owner built for that frame the first time (none expected: the input history holds every frame of a resimulation wherever it lies in the ring)"), NumResimStepsJudged, NumResimStepsWithoutOneInput, NumResimInputsNotAsBuilt));

	const FNetPhysInputComparison Comparison = CompareAppliedInputs(ServerRows, OwnerRows, FirstJudgedFrame, LastFedFrame);
	const int32 NumAltered = CountForwardWithFlags(ServerRows, ENetPhysPawnCallback::ApplyInput, FirstJudgedFrame, LastFedFrame, AlteredFlag, 0);
	Check(*MakeId(CaseId, TEXT("3")), Comparison.NumServerFrames == NumFramesRun && Comparison.NumEqual == NumFramesRun && NumAltered == 0,
		FString::Printf(TEXT("server frames %d to %d: %s, %d altered; expected the owner's own input on every frame"), FirstJudgedFrame, LastFedFrame, *NpcRows::DescribeInputs(Comparison), NumAltered));

	bool bAllCompared = false;
	const double RestErrorCm = MeasureRestError(Pawn, bAllCompared);
	LogValue(TEXT("RestErrorCm"), RestErrorCm);
	if (RestRule::IsJudgedHere(CaseId))
	{
		Check(*MakeId(CaseId, TEXT("4")), bAllCompared && RestErrorCm <= RobustScenes::ConvergedCm,
			FString::Printf(TEXT("three seconds after the input stopped the clients are at most %.3f cm from the server over the last %d server frames (every frame compared: %d; bound %.1f cm)"), RestErrorCm, RobustScenes::NumConvergedFrames, bAllCompared ? 1 : 0, RobustScenes::ConvergedCm));
	}

	NpcRows::AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(NumRoundsServed);
	RecorderHash.Add(NumResimInputsNotAsBuilt);
	Recorder.AddRowsToHash(RecorderHash, FirstJudgedFrame);
}

void FNetPhysRobustLossSpec::RunLargeFrameNumbers()
{
	using FHistory = TNetRewindHistory<FNetPhysUnitHisPayload>;

	UE::NetPhysics::Tests::FScopedNetPhysicsSettings Settings;
	Settings.SetFrameRatio(1);

	/** Thirty-one frames that end ten short of the largest frame number, into a ring of eight. */
	static constexpr int32 HistorySize = 8;
	static constexpr int32 NumFrames = 31;
	const int32 BaseFrame = MAX_int32 - 40;
	FHistory History(HistorySize);
	int32 NumRecorded = 0;
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		FNetPhysUnitHisPayload Entry;
		Entry.LocalFrame = BaseFrame + Index;
		Entry.ServerFrame = Index;
		Entry.Value = static_cast<float>(Index);
		NumRecorded += History.RecordData(Entry.LocalFrame, &Entry) ? 1 : 0;
	}
	const int32 LastFrame = BaseFrame + NumFrames - 1;
	int32 NumValidInRing = 0;
	int32 NumExtractedRight = 0;
	for (int32 Frame = LastFrame - HistorySize + 1; Frame <= LastFrame; ++Frame)
	{
		NumValidInRing += History.HasValidData(Frame) ? 1 : 0;
		FNetPhysUnitHisPayload Extracted;
		const bool bExtracted = History.ExtractData(Frame, /*bResetSolver*/ false, &Extracted, /*bExactFrame*/ true);
		NumExtractedRight += (bExtracted && Extracted.LocalFrame == Frame && Extracted.ServerFrame == Frame - BaseFrame && Extracted.Value == static_cast<float>(Frame - BaseFrame)) ? 1 : 0;
	}
	int32 NumValidBeforeRing = 0;
	for (int32 Frame = BaseFrame; Frame <= LastFrame - HistorySize; ++Frame)
	{
		NumValidBeforeRing += History.HasValidData(Frame) ? 1 : 0;
	}
	LogValue(TEXT("Recorded"), NumRecorded);
	LogValue(TEXT("ValidInRing"), NumValidInRing);
	LogValue(TEXT("ExtractedRight"), NumExtractedRight);
	LogValue(TEXT("ValidBeforeRing"), NumValidBeforeRing);
	Check(TEXT("ROB-10b.1"), NumRecorded == NumFrames && History.GetLatestFrame() == LastFrame,
		FString::Printf(TEXT("%d of %d frames from %d on were recorded and the latest frame reads %d (expected %d)"), NumRecorded, NumFrames, BaseFrame, History.GetLatestFrame(), LastFrame));
	Check(TEXT("ROB-10b.2"), NumValidInRing == HistorySize && NumExtractedRight == HistorySize && NumValidBeforeRing == 0,
		FString::Printf(TEXT("of the newest %d frames %d are valid and %d are extracted with their own frame, server frame and value; %d of the %d older frames still read valid (expected %d, %d and 0)"), HistorySize, NumValidInRing, NumExtractedRight, NumValidBeforeRing, NumFrames - HistorySize, HistorySize, HistorySize));

	/** A batch whose server frames are small arrives on a machine whose local frames are near the largest, and the other way round: the offset between the two is itself near the largest number. */
	FHistory LargeLocal(HistorySize);
	FHistory SmallBatch(2);
	FHistory SmallLocal(HistorySize);
	FHistory LargeBatch(2);
	for (int32 Index = 0; Index < 2; ++Index)
	{
		FNetPhysUnitHisPayload Small;
		Small.LocalFrame = 1000 + Index;
		Small.ServerFrame = 1000 + Index;
		Small.Value = 10.0f + static_cast<float>(Index);
		SmallBatch.RecordData(Index, &Small);
		FNetPhysUnitHisPayload Large;
		Large.LocalFrame = BaseFrame + Index;
		Large.ServerFrame = BaseFrame + Index;
		Large.Value = 20.0f + static_cast<float>(Index);
		LargeBatch.RecordData(Index, &Large);
	}
	LargeLocal.ReceiveNewData(SmallBatch, /*FrameOffset*/ 1000 - BaseFrame, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ INDEX_NONE);
	SmallLocal.ReceiveNewData(LargeBatch, /*FrameOffset*/ BaseFrame - 1000, /*CompareDataForRewind*/ false, /*bImportant*/ false, /*TryInjectAtFrame*/ INDEX_NONE);
	int32 NumLanded = 0;
	for (int32 Index = 0; Index < 2; ++Index)
	{
		FNetPhysUnitHisPayload AtLarge;
		const bool bAtLarge = LargeLocal.ExtractData(BaseFrame + Index, /*bResetSolver*/ false, &AtLarge, /*bExactFrame*/ true);
		NumLanded += (bAtLarge && AtLarge.ServerFrame == 1000 + Index && AtLarge.Value == 10.0f + static_cast<float>(Index)) ? 1 : 0;
		FNetPhysUnitHisPayload AtSmall;
		const bool bAtSmall = SmallLocal.ExtractData(1000 + Index, /*bResetSolver*/ false, &AtSmall, /*bExactFrame*/ true);
		NumLanded += (bAtSmall && AtSmall.ServerFrame == BaseFrame + Index && AtSmall.Value == 20.0f + static_cast<float>(Index)) ? 1 : 0;
	}
	LogValue(TEXT("ReceivedEntriesLanded"), NumLanded);
	Check(TEXT("ROB-10b.3"), NumLanded == 4 && LargeLocal.GetLatestFrame() == BaseFrame + 1 && SmallLocal.GetLatestFrame() == 1001,
		FString::Printf(TEXT("%d of 4 received entries landed on their local frame with their server frame and value, across an offset of %d frames either way; the latest frames read %d and %d (expected %d and 1001)"), NumLanded, BaseFrame - 1000, LargeLocal.GetLatestFrame(), SmallLocal.GetLatestFrame(), BaseFrame + 1));
	RecorderHash.Add(NumRecorded);
	RecorderHash.Add(NumValidInRing);
	RecorderHash.Add(NumExtractedRight);
	RecorderHash.Add(NumLanded);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
