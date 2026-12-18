// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/PlatformTime.h"
#include "Math/RandomStream.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysRobustScenes.h"
#include "NetPhysTestPawnActions.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Robust, length and size: ten simulated minutes of seeded random input, and a scene of two hundred bodies and eight pawns. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustSoakSpec, "Robust", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What one simulated minute of the soak measured. */
	struct FMinute
	{
		/** Indexed by client. */
		int32 NumResims[2] = { 0, 0 };
		int32 NumOffsetChanges[2] = { 0, 0 };
		int32 MinLead[2] = { MAX_int32, MAX_int32 };
		int32 MaxLead[2] = { MIN_int32, MIN_int32 };
		double FirstBeliefCm[2] = { 0.0, 0.0 };
		/** How many frames ahead of its step the server holds inputs of the pawn, largest over the minute. */
		int32 MaxServerBufferFrames = 0;
		/** Indexed by world. */
		int32 InputHistorySize[3] = { 0, 0, 0 };
		int32 StateHistorySize[3] = { 0, 0, 0 };
		int32 RewindCapacity[3] = { 0, 0, 0 };
		int32 InputsPerMessage = 0;
	};

	void RunSoak(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId);
	void RunScale(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId);

	static constexpr int32 NumMinutes = 10;
	static constexpr int32 FramesPerMinute = 1800;
	/** One and a half times the resimulations of the first minute of the first clean run: 19 on the owner and 85 on the observer. */
	static constexpr int32 MaxOwnerResimsPerMinute = 29;
	static constexpr int32 MaxObserverResimsPerMinute = 128;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustSoakSpec)

void FNetPhysRobustSoakSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ROB-03 Ten simulated minutes of seeded random input"), [this, Context]()
		{
			RunSoak(Context, TEXT("ROB-03"));
		}, ENetPhysHostCapability::Pawn);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("ROB-03")))
		{
			Case(TEXT("ROB-03r Ten simulated minutes of seeded random input, every body rests where the server has it"), [this, Context]()
			{
				RunSoak(Context, TEXT("ROB-03r"));
			}, ENetPhysHostCapability::Pawn);
		}

		Case(TEXT("ROB-11 Two hundred bodies and eight pawns"), [this, Context]()
		{
			RunScale(Context, TEXT("ROB-11"));
		}, ENetPhysHostCapability::Pawn);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("ROB-11")))
		{
			Case(TEXT("ROB-11r Two hundred bodies and eight pawns, every pawn rests where the server has it"), [this, Context]()
			{
				RunScale(Context, TEXT("ROB-11r"));
			}, ENetPhysHostCapability::Pawn);
		}
	});
}

void FNetPhysRobustSoakSpec::RunSoak(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams PawnParams;
	PawnParams.Location = FVector(0.0, 0.0, RobustScenes::RestZ);
	PawnParams.OwnerClient = RobustScenes::OwnerClient;
	PawnParams.Actions.bEnabled = true;
	const FNetPhysBodyId Pawn = Host.SpawnPawn(PawnParams);
	FNetPhysBodyParams BoxParams;
	BoxParams.MassKg = 50.0f;
	BoxParams.Location = FVector(300.0, 0.0, RobustScenes::RestZ);
	const FNetPhysBodyId FirstBox = Host.SpawnBody(BoxParams);
	BoxParams.Location = FVector(-300.0, 200.0, RobustScenes::RestZ);
	const FNetPhysBodyId SecondBox = Host.SpawnBody(BoxParams);
	if (!RobustScenes::Private::FinishSetUp(Fixture, *this, Pawn))
	{
		return;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 ClientWorlds[2] = { FNetPhysFixture::GetClientWorldIndex(RobustScenes::OwnerClient), FNetPhysFixture::GetClientWorldIndex(RobustScenes::ObserverClient) };
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const double StartSeconds = FPlatformTime::Seconds();
	FRandomStream InputStream(20261211);
	FVector2D Move = FVector2D::ZeroVector;
	int32 HoldFrames = 0;
	int32 NumActionsEnqueued = 0;
	double ServerPathCm = 0.0;
	FVector PreviousServerPosition = FVector::ZeroVector;
	bool bHasPreviousServerPosition = false;
	int32 PreviousOffsets[2] = { 0, 0 };
	TArray<FMinute> Minutes;
	Minutes.SetNum(NumMinutes);
	for (int32 MinuteIndex = 0; MinuteIndex < NumMinutes; ++MinuteIndex)
	{
		FMinute& Minute = Minutes[MinuteIndex];
		const int32 ResimsBefore[2] = { Recorder.NumResims(ClientWorlds[0]), Recorder.NumResims(ClientWorlds[1]) };
		for (int32 FrameIndex = 0; FrameIndex < FramesPerMinute; ++FrameIndex)
		{
			FNetPhysRenderedPose ServerPose;
			const bool bHasServerPose = Host.GetRenderedPose(Pawn, FNetPhysFixture::ServerWorldIndex, ServerPose);
			if (bHasServerPose && bHasPreviousServerPosition)
			{
				ServerPathCm += FVector::Dist2D(ServerPose.Position, PreviousServerPosition);
			}
			PreviousServerPosition = ServerPose.Position;
			bHasPreviousServerPosition = bHasServerPose;
			if (--HoldFrames <= 0)
			{
				/** A fifth of the stretches idle; the others a direction and a size drawn from the seed, held for a drawn time. */
				HoldFrames = InputStream.RandRange(5, 45);
				const float Angle = InputStream.FRandRange(0.0f, UE_TWO_PI);
				const float Size = InputStream.FRandRange(0.4f, 1.0f);
				Move = InputStream.FRand() < 0.2f ? FVector2D::ZeroVector : FVector2D(FMath::Cos(Angle) * Size, FMath::Sin(Angle) * Size);
			}
			/** Twenty metres out the pawn is sent back towards the middle of the floor, which ends at fifty. */
			const FVector2D Applied = (bHasServerPose && ServerPose.Position.Size2D() > 2000.0) ? FVector2D(-ServerPose.Position.GetSafeNormal2D().X * 0.8, -ServerPose.Position.GetSafeNormal2D().Y * 0.8) : Move;
			Host.SetPawnMoveInput(Pawn, Applied);
			if (FrameIndex % 90 == 45)
			{
				FNetPhysActionRequest Request;
				Request.Style = FNetworkPhysicsActionPayload::Authority;
				Request.Value = 1.0f;
				Request.Kick = 100.0f;
				Request.Tag = NumActionsEnqueued;
				Host.EnqueuePawnAction(Pawn, FNetPhysFixture::ServerWorldIndex, Request);
				++NumActionsEnqueued;
			}
			Fixture.TickFrames(1);

			const int32 ServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
			for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
			{
				const int32 Lead = Fixture.GetUpcomingServerFrame(ClientWorlds[ClientIndex]) - ServerFrame;
				Minute.MinLead[ClientIndex] = FMath::Min(Minute.MinLead[ClientIndex], Lead);
				Minute.MaxLead[ClientIndex] = FMath::Max(Minute.MaxLead[ClientIndex], Lead);
				const int32 Offset = Fixture.GetUpcomingServerFrame(ClientWorlds[ClientIndex]) - FNetPhysFixture::GetSolverFrame(Fixture.GetWorld(ClientWorlds[ClientIndex]));
				const bool bFirstSample = MinuteIndex == 0 && FrameIndex == 0;
				Minute.NumOffsetChanges[ClientIndex] += (!bFirstSample && Offset != PreviousOffsets[ClientIndex]) ? 1 : 0;
				PreviousOffsets[ClientIndex] = Offset;
			}
			if (FrameIndex % 30 == 29)
			{
				const FNetPhysPawnFlowStatus ServerFlow = Host.GetPawnFlowStatus(Pawn, FNetPhysFixture::ServerWorldIndex);
				Minute.MaxServerBufferFrames = FMath::Max(Minute.MaxServerBufferFrames, ServerFlow.InputHistoryLatestServerFrame - (ServerFrame - 1));
			}
		}
		const int32 LastServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) - 1;
		for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
		{
			Minute.NumResims[ClientIndex] = Recorder.NumResims(ClientWorlds[ClientIndex]) - ResimsBefore[ClientIndex];
			int32 NumFramesCompared = 0;
			Minute.FirstBeliefCm[ClientIndex] = Recorder.MeasureMaxPositionError(ClientWorlds[ClientIndex], FNetPhysFixture::ServerWorldIndex, Pawn.Index, LastServerFrame - 59, LastServerFrame, ENetPhysPass::First, NumFramesCompared);
		}
		for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
		{
			const FNetPhysPawnFlowStatus Flow = Host.GetPawnFlowStatus(Pawn, WorldIndex);
			Minute.InputHistorySize[WorldIndex] = Flow.InputHistorySize;
			Minute.StateHistorySize[WorldIndex] = Flow.StateHistorySize;
			Minute.RewindCapacity[WorldIndex] = FNetPhysFixture::GetRewindCapacity(Fixture.GetWorld(WorldIndex));
			Minute.InputsPerMessage = WorldIndex == ClientWorlds[0] ? Flow.InputsToNetworkOwner : Minute.InputsPerMessage;
		}
		const FString Prefix = FString::Printf(TEXT("Minute%d"), MinuteIndex + 1);
		LogValue(*(Prefix + TEXT(".OwnerResims")), Minute.NumResims[0]);
		LogValue(*(Prefix + TEXT(".ObserverResims")), Minute.NumResims[1]);
		LogValue(*(Prefix + TEXT(".OwnerOffsetChanges")), Minute.NumOffsetChanges[0]);
		LogValue(*(Prefix + TEXT(".ObserverOffsetChanges")), Minute.NumOffsetChanges[1]);
		LogValue(*(Prefix + TEXT(".OwnerMinLead")), Minute.MinLead[0]);
		LogValue(*(Prefix + TEXT(".OwnerMaxLead")), Minute.MaxLead[0]);
		LogValue(*(Prefix + TEXT(".ObserverMinLead")), Minute.MinLead[1]);
		LogValue(*(Prefix + TEXT(".ObserverMaxLead")), Minute.MaxLead[1]);
		LogValue(*(Prefix + TEXT(".OwnerFirstBeliefLastTwoSecondsCm")), Minute.FirstBeliefCm[0]);
		LogValue(*(Prefix + TEXT(".ObserverFirstBeliefLastTwoSecondsCm")), Minute.FirstBeliefCm[1]);
		LogValue(*(Prefix + TEXT(".MaxServerBufferFrames")), Minute.MaxServerBufferFrames);
		LogValue(*(Prefix + TEXT(".OwnerInputsPerMessage")), Minute.InputsPerMessage);
		LogValue(*(Prefix + TEXT(".ServerInputHistorySize")), Minute.InputHistorySize[0]);
		LogValue(*(Prefix + TEXT(".OwnerRewindCapacity")), Minute.RewindCapacity[ClientWorlds[0]]);
		LogValue(*(Prefix + TEXT(".WallSeconds")), FPlatformTime::Seconds() - StartSeconds);
	}
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Fixture.TickFrames(120);

	LogValue(TEXT("ServerPathCm"), ServerPathCm);
	LogValue(TEXT("ActionsEnqueued"), NumActionsEnqueued);
	LogValue(TEXT("WallSeconds"), FPlatformTime::Seconds() - StartSeconds);
	if (!Check(TEXT("ROB-03.Script"), ServerPathCm > 100000.0, FString::Printf(TEXT("on the server the pawn travelled %.0f cm in ten minutes of random input (more than 1 km expected)"), ServerPathCm)))
	{
		return;
	}

	int32 NumOffsetChanges = 0;
	int32 MinLead[2] = { MAX_int32, MAX_int32 };
	int32 MaxLead[2] = { MIN_int32, MIN_int32 };
	int32 MostResims[2] = { 0, 0 };
	int32 NumMinutesWithOtherSizes = 0;
	int32 MaxServerBufferFrames = 0;
	for (int32 MinuteIndex = 0; MinuteIndex < NumMinutes; ++MinuteIndex)
	{
		const FMinute& Minute = Minutes[MinuteIndex];
		bool bSameSizes = true;
		for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
		{
			NumOffsetChanges += Minute.NumOffsetChanges[ClientIndex];
			MinLead[ClientIndex] = FMath::Min(MinLead[ClientIndex], Minute.MinLead[ClientIndex]);
			MaxLead[ClientIndex] = FMath::Max(MaxLead[ClientIndex], Minute.MaxLead[ClientIndex]);
			MostResims[ClientIndex] = FMath::Max(MostResims[ClientIndex], Minute.NumResims[ClientIndex]);
		}
		for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
		{
			bSameSizes &= Minute.InputHistorySize[WorldIndex] == Minutes[0].InputHistorySize[WorldIndex] && Minute.StateHistorySize[WorldIndex] == Minutes[0].StateHistorySize[WorldIndex] && Minute.RewindCapacity[WorldIndex] == Minutes[0].RewindCapacity[WorldIndex];
		}
		NumMinutesWithOtherSizes += bSameSizes ? 0 : 1;
		MaxServerBufferFrames = FMath::Max(MaxServerBufferFrames, Minute.MaxServerBufferFrames);
	}
	Check(TEXT("ROB-03.1"), NumOffsetChanges == 0 && MaxLead[0] - MinLead[0] <= 1 && MaxLead[1] - MinLead[1] <= 1,
		FString::Printf(TEXT("in ten minutes the tick offsets of owner and observer changed %d times and their leads over the server ran from %d to %d and from %d to %d frames (no change and a lead that moves by at most one frame expected)"), NumOffsetChanges, MinLead[0], MaxLead[0], MinLead[1], MaxLead[1]));
	Check(TEXT("ROB-03.2"), MostResims[0] <= MaxOwnerResimsPerMinute && MostResims[1] <= MaxObserverResimsPerMinute,
		FString::Printf(TEXT("the most resimulations in one minute are %d on the owner and %d on the observer (bounds %d and %d: one and a half times the first minute of the first clean run)"), MostResims[0], MostResims[1], MaxOwnerResimsPerMinute, MaxObserverResimsPerMinute));
	Check(TEXT("ROB-03.3"), Minutes[0].RewindCapacity[ClientWorlds[0]] > 0 && Minutes[0].InputHistorySize[0] > 0 && NumMinutesWithOtherSizes == 0 && MaxServerBufferFrames <= Minutes[0].InputHistorySize[0],
		FString::Printf(TEXT("in %d of ten minutes an input history, a state history or a rewind history has another size than after the first minute (server input history %d, owner rewind history %d frames), and the server held inputs at most %d frames ahead of its step (no growth and no more than the history holds expected)"), NumMinutesWithOtherSizes, Minutes[0].InputHistorySize[0], Minutes[0].RewindCapacity[ClientWorlds[0]], MaxServerBufferFrames));

	/** The action histories of the component cannot be read: what is held of them is that every action the server made was applied by it once and reached both clients. */
	int32 NumForwardApplied[3] = { 0, 0, 0 };
	int32 NumResimApplied[3] = { 0, 0, 0 };
	int32 NumReceived[3] = { 0, 0, 0 };
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		const FNetPhysPawnActionLog ActionLog = Host.GetPawnActionLog(Pawn, WorldIndex);
		for (int32 RowIndex = 0; RowIndex < ActionLog.Applied.Num(); ++RowIndex)
		{
			NumForwardApplied[WorldIndex] += ActionLog.Applied[RowIndex].bIsResim ? 0 : 1;
			NumResimApplied[WorldIndex] += ActionLog.Applied[RowIndex].bIsResim ? 1 : 0;
		}
		NumReceived[WorldIndex] = ActionLog.Received.Num();
	}
	LogValue(TEXT("ServerActionsApplied"), NumForwardApplied[0]);
	LogValue(TEXT("OwnerActionsReceived"), NumReceived[ClientWorlds[0]]);
	LogValue(TEXT("ObserverActionsReceived"), NumReceived[ClientWorlds[1]]);
	LogValue(TEXT("OwnerActionsAppliedForward"), NumForwardApplied[ClientWorlds[0]]);
	LogValue(TEXT("OwnerActionsAppliedInResims"), NumResimApplied[ClientWorlds[0]]);
	LogValue(TEXT("ObserverActionsAppliedForward"), NumForwardApplied[ClientWorlds[1]]);
	LogValue(TEXT("ObserverActionsAppliedInResims"), NumResimApplied[ClientWorlds[1]]);
	Check(TEXT("ROB-03.4"), NumForwardApplied[0] == NumActionsEnqueued && NumReceived[ClientWorlds[0]] == NumActionsEnqueued && NumReceived[ClientWorlds[1]] == NumActionsEnqueued,
		FString::Printf(TEXT("of %d actions the server made, it applied %d, the owner received %d and the observer %d (every one expected, once)"), NumActionsEnqueued, NumForwardApplied[0], NumReceived[ClientWorlds[0]], NumReceived[ClientWorlds[1]]));

	double WorstRestCm = 0.0;
	bool bAllCompared = true;
	const FNetPhysBodyId Bodies[] = { Pawn, FirstBox, SecondBox };
	for (int32 BodyIndex = 0; BodyIndex < 3; ++BodyIndex)
	{
		const int32 LastServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Bodies[BodyIndex].Index);
		for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
		{
			int32 NumFramesCompared = 0;
			WorstRestCm = FMath::Max(WorstRestCm, Recorder.MeasureMaxPositionError(ClientWorlds[ClientIndex], FNetPhysFixture::ServerWorldIndex, Bodies[BodyIndex].Index, LastServerFrame - RobustScenes::NumConvergedFrames + 1, LastServerFrame, ENetPhysPass::Last, NumFramesCompared));
			bAllCompared &= NumFramesCompared == RobustScenes::NumConvergedFrames;
		}
	}
	LogValue(TEXT("WorstRestCm"), WorstRestCm);
	if (RestRule::IsJudgedHere(CaseId))
	{
		Check(*FString::Printf(TEXT("%s.5"), CaseId), bAllCompared && WorstRestCm <= RobustScenes::ConvergedCm,
			FString::Printf(TEXT("four seconds after the input stopped the pawn and the two boxes are at most %.3f cm from the server's on the clients over the last %d server frames (every frame compared: %d; bound %.1f cm)"), WorstRestCm, RobustScenes::NumConvergedFrames, bAllCompared ? 1 : 0, RobustScenes::ConvergedCm));
	}

	for (int32 MinuteIndex = 0; MinuteIndex < NumMinutes; ++MinuteIndex)
	{
		RecorderHash.Add(Minutes[MinuteIndex].NumResims[0]);
		RecorderHash.Add(Minutes[MinuteIndex].NumResims[1]);
	}
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysRobustSoakSpec::RunScale(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId)
{
	using namespace UE::NetPhysics::Tests;

	static constexpr int32 NumPawns = 8;
	static constexpr int32 NumBoxes = 200;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.Worlds.NumClients = NumPawns;
	const double SetUpStartSeconds = FPlatformTime::Seconds();
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	/** Eight pawns on a ring of 20 m, each owned by a client of its own, around a field of 20 by 10 boxes of half a metre. */
	TArray<FNetPhysBodyId> Pawns;
	TArray<FVector2D> Inwards;
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		const double Angle = UE_DOUBLE_TWO_PI * static_cast<double>(PawnIndex) / static_cast<double>(NumPawns);
		FNetPhysPawnParams PawnParams;
		PawnParams.Location = FVector(FMath::Cos(Angle) * 2000.0, FMath::Sin(Angle) * 2000.0, RobustScenes::RestZ);
		PawnParams.OwnerClient = PawnIndex;
		Pawns.Add(Host.SpawnPawn(PawnParams));
		Inwards.Add(FVector2D(-FMath::Cos(Angle), -FMath::Sin(Angle)));
	}
	TArray<FNetPhysBodyId> Boxes;
	for (int32 BoxIndex = 0; BoxIndex < NumBoxes; ++BoxIndex)
	{
		FNetPhysBodyParams BoxParams;
		BoxParams.HalfExtent = FVector(25.0);
		BoxParams.MassKg = 20.0f;
		BoxParams.Location = FVector((static_cast<double>(BoxIndex % 20) - 9.5) * 120.0, (static_cast<double>(BoxIndex / 20) - 4.5) * 120.0, 26.0);
		Boxes.Add(Host.SpawnBody(BoxParams));
	}
	bool bAllSpawned = true;
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		bAllSpawned &= Pawns[PawnIndex].IsValid();
	}
	if (!Check(TEXT("Setup.Spawn"), bAllSpawned && Fixture.NumClients() == NumPawns, FString::Printf(TEXT("the host spawned %d pawns for %d clients"), NumPawns, Fixture.NumClients())) || !Fixture.TickUntilSynced(1200) || !Fixture.TickUntilBodiesReplicated(1200))
	{
		return;
	}
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		const FNetPhysBodyId Pawn = Pawns[PawnIndex];
		const bool bControlled = Host.IsPawnControlledByOwner(Pawn) || Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 240);
		if (!Check(TEXT("Setup.Pawn"), bControlled, FString::Printf(TEXT("the owner of pawn %d controls it locally within 240 engine frames"), PawnIndex)))
		{
			return;
		}
	}
	if (!Fixture.TickPhysicsFrames(RobustScenes::NumSettleFrames))
	{
		return;
	}
	LogValue(TEXT("SetUpWallSeconds"), FPlatformTime::Seconds() - SetUpStartSeconds);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 StartEngineFrame = Fixture.GetEngineFrame();
	TArray<int32> ResimsBefore;
	TArray<FVector> StartPositions;
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		ResimsBefore.Add(Recorder.NumResims(FNetPhysFixture::GetClientWorldIndex(PawnIndex)));
		FNetPhysStateRow Row;
		Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawns[PawnIndex].Index, StartFrame - 1, ENetPhysPass::Last, Row);
		StartPositions.Add(Row.Position);
	}
	const double RunStartSeconds = FPlatformTime::Seconds();
	/** Every pawn drives inwards for three seconds, into the field; halfway a box in the path of the first pawn is moved 40 cm towards it on that pawn's client alone. */
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		Host.SetPawnMoveInput(Pawns[PawnIndex], Inwards[PawnIndex] * 0.5);
	}
	Fixture.TickFrames(45);
	Fixture.DisplaceOnClient(Boxes[99], 0, FVector(40.0, 0.0, 0.0));
	Fixture.TickFrames(45);
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		Host.SetPawnMoveInput(Pawns[PawnIndex], FVector2D::ZeroVector);
	}
	Fixture.TickFrames(150);
	const double RunSeconds = FPlatformTime::Seconds() - RunStartSeconds;
	const int32 NumEngineFrames = Fixture.GetEngineFrame() - StartEngineFrame;

	double LeastTravelCm = TNumericLimits<double>::Max();
	const int32 LastServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pawns[0].Index);
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		FNetPhysStateRow Row;
		Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawns[PawnIndex].Index, LastServerFrame, ENetPhysPass::Last, Row);
		LeastTravelCm = FMath::Min(LeastTravelCm, FVector::Dist2D(Row.Position, StartPositions[PawnIndex]));
	}
	LogValue(TEXT("LeastPawnTravelCm"), LeastTravelCm);
	LogValue(TEXT("EngineFrames"), NumEngineFrames);
	LogValue(TEXT("RunWallSeconds"), RunSeconds);
	LogValue(TEXT("WallMsPerEngineFrame"), 1000.0 * RunSeconds / static_cast<double>(FMath::Max(NumEngineFrames, 1)));
	if (!Check(TEXT("ROB-11.Script"), LeastTravelCm > 300.0, FString::Printf(TEXT("on the server every pawn ended at least %.1f cm from where it started (more than 300 cm expected)"), LeastTravelCm)))
	{
		return;
	}

	/** Resimulation cost per client: how many, how many steps, and the real time they took; the times are reported and never judged. */
	int32 NumResimsInAll = 0;
	int32 NumResimStepsInAll = 0;
	double ResimSecondsInAll = 0.0;
	double LongestResimSeconds = 0.0;
	for (int32 ClientIndex = 0; ClientIndex < NumPawns; ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		const int32 NumResims = Recorder.NumResims(WorldIndex);
		int32 NumSteps = 0;
		double Seconds = 0.0;
		for (int32 ResimIndex = ResimsBefore[ClientIndex]; ResimIndex < NumResims; ++ResimIndex)
		{
			const FNetPhysResimRow Resim = Recorder.GetResim(WorldIndex, ResimIndex);
			NumSteps += Resim.NumSteps;
			Seconds += Resim.Seconds;
			LongestResimSeconds = FMath::Max(LongestResimSeconds, Resim.Seconds);
		}
		LogValue(*FString::Printf(TEXT("Client%d.Resims"), ClientIndex), NumResims - ResimsBefore[ClientIndex]);
		LogValue(*FString::Printf(TEXT("Client%d.ResimSteps"), ClientIndex), NumSteps);
		LogValue(*FString::Printf(TEXT("Client%d.ResimWallMs"), ClientIndex), 1000.0 * Seconds);
		NumResimsInAll += NumResims - ResimsBefore[ClientIndex];
		NumResimStepsInAll += NumSteps;
		ResimSecondsInAll += Seconds;
	}
	LogValue(TEXT("Resims"), NumResimsInAll);
	LogValue(TEXT("ResimSteps"), NumResimStepsInAll);
	LogValue(TEXT("ResimWallMs"), 1000.0 * ResimSecondsInAll);
	LogValue(TEXT("ResimWallMsPerStep"), NumResimStepsInAll > 0 ? 1000.0 * ResimSecondsInAll / static_cast<double>(NumResimStepsInAll) : 0.0);
	LogValue(TEXT("LongestResimWallMs"), 1000.0 * LongestResimSeconds);
	LogValue(TEXT("ResimShareOfRunWallTime"), RunSeconds > 0.0 ? ResimSecondsInAll / RunSeconds : 0.0);
	Check(TEXT("ROB-11.1"), Recorder.NumResims(FNetPhysFixture::GetClientWorldIndex(0)) - ResimsBefore[0] >= 1,
		FString::Printf(TEXT("the first client resimulated %d times for a box moved 40 cm on it among %d bodies (at least once expected)"), Recorder.NumResims(FNetPhysFixture::GetClientWorldIndex(0)) - ResimsBefore[0], NumBoxes + NumPawns));

	double WorstPawnRestCm = 0.0;
	bool bAllCompared = true;
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		for (int32 ClientIndex = 0; ClientIndex < NumPawns; ++ClientIndex)
		{
			int32 NumFramesCompared = 0;
			WorstPawnRestCm = FMath::Max(WorstPawnRestCm, Recorder.MeasureMaxPositionError(FNetPhysFixture::GetClientWorldIndex(ClientIndex), FNetPhysFixture::ServerWorldIndex, Pawns[PawnIndex].Index, LastServerFrame - RobustScenes::NumConvergedFrames + 1, LastServerFrame, ENetPhysPass::Last, NumFramesCompared));
			bAllCompared &= NumFramesCompared == RobustScenes::NumConvergedFrames;
		}
	}
	LogValue(TEXT("WorstPawnRestCm"), WorstPawnRestCm);
	if (RestRule::IsJudgedHere(CaseId))
	{
		Check(*FString::Printf(TEXT("%s.2"), CaseId), bAllCompared && WorstPawnRestCm <= RobustScenes::ConvergedCm,
			FString::Printf(TEXT("five seconds after the input stopped every pawn is at most %.3f cm from the server's on every client over the last %d server frames (every frame compared: %d; bound %.1f cm)"), WorstPawnRestCm, RobustScenes::NumConvergedFrames, bAllCompared ? 1 : 0, RobustScenes::ConvergedCm));
	}

	/** The counts of the resimulations and the server's rows; never the times. */
	RecorderHash.Add(NumResimsInAll);
	RecorderHash.Add(NumResimStepsInAll);
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		for (int32 ServerFrame = StartFrame; ServerFrame <= LastServerFrame; ServerFrame += 10)
		{
			FNetPhysStateRow Row;
			if (Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawns[PawnIndex].Index, ServerFrame, ENetPhysPass::Last, Row))
			{
				RecorderHash.Add(Row.Position.X);
				RecorderHash.Add(Row.Position.Y);
			}
		}
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
