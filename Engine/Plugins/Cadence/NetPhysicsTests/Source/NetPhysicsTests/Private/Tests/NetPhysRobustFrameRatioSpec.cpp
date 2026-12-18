// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
#include "Math/RandomStream.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysFlowBodyProbes.h"
#include "NetPhysFrameRatioRows.h"
#include "NetPhysNpcRows.h"
#include "NetPhysRestRule.h"
#include "NetPhysRobustScenes.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Robust, clients that step their physics slower than the server: the same scene twice gives the same rows, and ten minutes of random input leave the offsets, the resimulation rate and the histories where they were. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustFrameRatioSpec, "Robust", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** ROB-08c: a scene of the sweep with one client at frame ratio 2, run twice. */
	void RunSceneTwice(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bPushBox, int32 OwnerRatio, int32 ObserverRatio);
	void RunSoak(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 Ratio = 2;
	static constexpr int32 NumMinutes = 10;
	/** Characterization: over the ten minutes the lead of the owner, whose inputs the server buffers, runs over this many server frames more than the one a step of its own spans; its tick offset does not change. */
	static constexpr int32 PinnedOwnerLeadWander = 2;
	/** No resimulation loop: no more than one local frame in four of a minute starts one. A pawn that accelerates leaves the server's by the length of the step alone and is corrected at a steady rate. */
	static constexpr int32 MaxResimsPerMinute = 1800 / Ratio / 4;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustFrameRatioSpec)

void FNetPhysRobustFrameRatioSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ROB-08c The hold scene with the owner at frame ratio 2 run twice gives the same recorder rows"), [this, Context]()
		{
			RunSceneTwice(Context, TEXT("ROB-08c"), /*bPushBox*/ false, Ratio, 1);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ROB-08d The push scene with the observer at frame ratio 2 run twice gives the same recorder rows"), [this, Context]()
		{
			RunSceneTwice(Context, TEXT("ROB-08d"), /*bPushBox*/ true, 1, Ratio);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ROB-03b Ten simulated minutes of seeded random input with both clients at frame ratio 2"), [this, Context]()
		{
			RunSoak(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysRobustFrameRatioSpec::RunSceneTwice(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bPushBox, int32 OwnerRatio, int32 ObserverRatio)
{
	using namespace UE::NetPhysics::Tests;

	RobustScenes::FSceneOptions Options;
	Options.Fixture = MakeFixtureOptions(Context);
	Options.Fixture.ClientFrameRatios.Add(OwnerRatio);
	Options.Fixture.ClientFrameRatios.Add(ObserverRatio);
	Options.RowPath = GetTestFullName();
	const RobustScenes::FRepeatResult Repeat = RobustScenes::RunRepeated(Fixture, 2, [this, &Options, bPushBox]()
	{
		return bPushBox ? RobustScenes::RunPushBox(Fixture, *this, Options) : RobustScenes::RunPawnHold(Fixture, *this, Options);
	});
	LogValue(TEXT("RunsDifferentFromFirst"), Repeat.NumDifferent);
	LogValue(TEXT("OwnerResims"), Repeat.First.NumResims[RobustScenes::OwnerClient]);
	LogValue(TEXT("ObserverResims"), Repeat.First.NumResims[RobustScenes::ObserverClient]);
	LogValue(TEXT("WorstRestCm"), Repeat.First.WorstRestCm);
	const double MinTravelCm = bPushBox ? 100.0 : 500.0;
	if (!Check(*FString::Printf(TEXT("%s.Script"), Id), Repeat.NumRan == 2 && Repeat.First.ServerTravelCm > MinTravelCm,
		FString::Printf(TEXT("the scene ran %d of 2 times and the server moved the %s %.1f cm in the first run (more than %.0f cm expected)"), Repeat.NumRan, bPushBox ? TEXT("box") : TEXT("pawn"), Repeat.First.ServerTravelCm, MinTravelCm)))
	{
		return;
	}
	Check(*FString::Printf(TEXT("%s.1"), Id), Repeat.First.NumHashedRows > 0 && Repeat.NumDifferent == 0,
		FString::Printf(TEXT("with the owner at frame ratio %d and the observer at %d the second run gave %s recorder rows as the first; hash, rows, owner and observer resims per run: %s"), OwnerRatio, ObserverRatio, Repeat.NumDifferent == 0 ? TEXT("the same") : TEXT("other"), *Repeat.Runs));
	RecorderHash.Add(Repeat.First.NumHashedRows);
	RecorderHash.Add(static_cast<double>(Repeat.First.Hash >> 11));
}

void FNetPhysRobustFrameRatioSpec::RunSoak(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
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
	if (!Pawn.IsValid() || !Fixture.TickPhysicsFrames(60))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 ClientWorlds[2] = { OwnerWorld, ObserverWorld };

	/** A fifth of the stretches idle; the others a direction and a size drawn from a seeded stream, held for a drawn time: the same ten minutes every run. */
	constexpr int32 FramesPerMinute = 1800;
	FRandomStream MoveStream(20261213);
	int32 HoldFrames = 0;
	int32 NumOffsetChanges[2] = { 0, 0 };
	int32 MinLead[2] = { MAX_int32, MAX_int32 };
	int32 MaxLead[2] = { MIN_int32, MIN_int32 };
	int32 LastOffset[2] = { Fixture.GetTickOffset(OwnerWorld), Fixture.GetTickOffset(ObserverWorld) };
	int32 MostResims[2] = { 0, 0 };
	int32 NumResimsInAll[2] = { 0, 0 };
	int32 FirstSizes[2][3] = { { 0, 0, 0 }, { 0, 0, 0 } };
	int32 NumMinutesWithOtherSizes = 0;
	double ServerPathCm = 0.0;
	FNetPhysStateRow LastServerRow;
	BodyProbes::FindLatestState(Fixture, ServerWorld, Pawn, LastServerRow);
	FVector2D Move = FVector2D::ZeroVector;
	for (int32 Minute = 0; Minute < NumMinutes; ++Minute)
	{
		const int32 NumResimsBefore[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
		for (int32 Frame = 0; Frame < FramesPerMinute; ++Frame)
		{
			if (--HoldFrames <= 0)
			{
				HoldFrames = MoveStream.RandRange(5, 45);
				const float Angle = MoveStream.FRandRange(0.0f, UE_TWO_PI);
				const float Size = MoveStream.FRandRange(0.4f, 1.0f);
				Move = MoveStream.FRand() < 0.2f ? FVector2D::ZeroVector : FVector2D(FMath::Cos(Angle) * Size, FMath::Sin(Angle) * Size);
			}
			FNetPhysStateRow ServerRow;
			const bool bHasServerRow = BodyProbes::FindLatestState(Fixture, ServerWorld, Pawn, ServerRow);
			if (bHasServerRow)
			{
				ServerPathCm += FVector::Dist2D(ServerRow.Position, LastServerRow.Position);
				LastServerRow = ServerRow;
			}
			/** Twenty metres out the pawn is sent back towards the middle of the floor, which ends at fifty. */
			const bool bFarOut = bHasServerRow && ServerRow.Position.Size2D() > 2000.0;
			Host.SetPawnMoveInput(Pawn, bFarOut ? FVector2D(-ServerRow.Position.GetSafeNormal2D().X * 0.8, -ServerRow.Position.GetSafeNormal2D().Y * 0.8) : Move);
			Fixture.TickFrames(1);
			const int32 ServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
			for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
			{
				const int32 Offset = Fixture.GetTickOffset(ClientWorlds[ClientIndex]);
				NumOffsetChanges[ClientIndex] += Offset != LastOffset[ClientIndex] ? 1 : 0;
				LastOffset[ClientIndex] = Offset;
				const int32 Lead = Fixture.GetUpcomingServerFrame(ClientWorlds[ClientIndex]) - ServerFrame;
				MinLead[ClientIndex] = FMath::Min(MinLead[ClientIndex], Lead);
				MaxLead[ClientIndex] = FMath::Max(MaxLead[ClientIndex], Lead);
			}
		}
		for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
		{
			const int32 NumResims = Recorder.NumResims(ClientWorlds[ClientIndex]) - NumResimsBefore[ClientIndex];
			MostResims[ClientIndex] = FMath::Max(MostResims[ClientIndex], NumResims);
			NumResimsInAll[ClientIndex] += NumResims;
			const FNetPhysPawnFlowStatus Status = Host.GetPawnFlowStatus(Pawn, ClientWorlds[ClientIndex]);
			const int32 Sizes[3] = { FNetPhysFixture::GetRewindCapacity(Fixture.GetWorld(ClientWorlds[ClientIndex])), Status.InputHistorySize, Status.StateHistorySize };
			for (int32 SizeIndex = 0; SizeIndex < 3; ++SizeIndex)
			{
				if (Minute == 0)
				{
					FirstSizes[ClientIndex][SizeIndex] = Sizes[SizeIndex];
				}
				NumMinutesWithOtherSizes += Sizes[SizeIndex] != FirstSizes[ClientIndex][SizeIndex] ? 1 : 0;
				if (Sizes[SizeIndex] != FirstSizes[ClientIndex][SizeIndex])
				{
					LogValue(*FString::Printf(TEXT("Minute%d.Client%d.Size%d"), Minute + 1, ClientIndex, SizeIndex), Sizes[SizeIndex]);
				}
			}
			LogValue(*FString::Printf(TEXT("Minute%d.%sResims"), Minute + 1, ClientIndex == OwnerClient ? TEXT("Owner") : TEXT("Observer")), NumResims);
		}
	}
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Fixture.TickPhysicsFrames(120);

	LogValue(TEXT("ServerPathCm"), ServerPathCm);
	LogValue(TEXT("OwnerOffsetChanges"), NumOffsetChanges[0]);
	LogValue(TEXT("ObserverOffsetChanges"), NumOffsetChanges[1]);
	LogValue(TEXT("OwnerLeadMin"), MinLead[0]);
	LogValue(TEXT("OwnerLeadMax"), MaxLead[0]);
	LogValue(TEXT("ObserverLeadMin"), MinLead[1]);
	LogValue(TEXT("ObserverLeadMax"), MaxLead[1]);
	LogValue(TEXT("OwnerMostResimsInAMinute"), MostResims[0]);
	LogValue(TEXT("ObserverMostResimsInAMinute"), MostResims[1]);
	LogValue(TEXT("OwnerRewindCapacity"), FirstSizes[0][0]);
	LogValue(TEXT("OwnerInputHistorySize"), FirstSizes[0][1]);
	LogValue(TEXT("OwnerStateHistorySize"), FirstSizes[0][2]);
	if (!Check(TEXT("ROB-03b.Script"), ServerPathCm > 100000.0, FString::Printf(TEXT("on the server the pawn travelled %.0f cm in ten minutes of random input (more than 1 km expected)"), ServerPathCm)))
	{
		return;
	}
	/** A client that takes one step per frame is one to Ratio server frames ahead of where it was a frame before: the lead of a client the server does not dilate spans Ratio - 1 frames and no more. */
	Check(TEXT("ROB-03b.1"), NumOffsetChanges[0] == 0 && NumOffsetChanges[1] == 0 && MaxLead[1] - MinLead[1] <= Ratio - 1 && MaxLead[0] - MinLead[0] == Ratio - 1 + PinnedOwnerLeadWander,
		FString::Printf(TEXT("over ten minutes the tick offset of the owner changed %d times and the observer's %d times (never expected), the observer's lead ran from %d to %d server frames (a span of %d at the most expected) and the owner's from %d to %d (pinned: a span of %d, %d more than a step of its own spans)"),
			NumOffsetChanges[0], NumOffsetChanges[1], MinLead[1], MaxLead[1], Ratio - 1, MinLead[0], MaxLead[0], Ratio - 1 + PinnedOwnerLeadWander, PinnedOwnerLeadWander));
	Check(TEXT("ROB-03b.2"), MostResims[0] <= MaxResimsPerMinute && MostResims[1] <= MaxResimsPerMinute,
		FString::Printf(TEXT("the owner resimulated %d times in its worst minute and %d times in all, the observer %d and %d; at most %d in a minute expected, one local frame in four"), MostResims[0], NumResimsInAll[0], MostResims[1], NumResimsInAll[1], MaxResimsPerMinute));
	Check(TEXT("ROB-03b.3"), FirstSizes[0][0] > 0 && FirstSizes[0][1] > 0 && FirstSizes[1][0] > 0 && NumMinutesWithOtherSizes == 0,
		FString::Printf(TEXT("the owner's rewind history holds %d frames, its input history %d and its state history %d entries after the first minute, and %d later readings of a client's three sizes differ from its first (none expected)"), FirstSizes[0][0], FirstSizes[0][1], FirstSizes[0][2], NumMinutesWithOtherSizes));

	double WorstRestCm = 0.0;
	bool bAllRestFrames = true;
	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		int32 NumRestFrames = 0;
		WorstRestCm = FMath::Max(WorstRestCm, MeasureErrorOnLastLocalFrames(Fixture, ClientIndex, Pawn.Index, 10, NumRestFrames));
		bAllRestFrames &= NumRestFrames == 10;
	}
	LogValue(TEXT("WorstRestCm"), WorstRestCm);
	Check(TEXT("ROB-03b.4"), bAllRestFrames && WorstRestCm <= RestRule::RestCm, FString::Printf(TEXT("four seconds after the last input the pawn rests at most %.4f cm from the server's on the clients; at most %.1f cm expected"), WorstRestCm, RestRule::RestCm));
	RecorderHash.Add(NumResimsInAll[0]);
	RecorderHash.Add(NumResimsInAll[1]);
	RecorderHash.Add(NumOffsetChanges[0] + NumOffsetChanges[1]);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
