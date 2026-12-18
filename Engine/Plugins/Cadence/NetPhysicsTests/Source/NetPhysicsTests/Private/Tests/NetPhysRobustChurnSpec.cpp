// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/RandomStream.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysNpcFlow.h"
#include "NetPhysNpcRows.h"
#include "NetPhysRobustScenes.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestPawnActions.h"
#include "NetPhysTestSpec.h"

#include <limits>

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Robust, churn and hostility: seeded random operations on bodies and pawns under forced resimulations, and a client that sends what no honest client sends, in bulk. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustChurnSpec, "Robust", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What the hostile client of a run sends between its honest inputs. */
	enum class EHostile : uint8
	{
		Nothing,
		/** Inputs stamped far ahead, moves that are not finite and moves of 1e30. */
		Inputs,
		/** Twenty proposals a frame stamped 100000 frames ahead. */
		ActionsFarAhead,
		/** Twenty proposals a frame stamped 1000 frames behind the server. */
		ActionsBehind,
		/** Twenty actions a frame of a type the handler does not know, from sources nobody has. */
		ActionsUnknown,
		/** One proposal that kicks the pawn with 100 km/s. */
		HugeImpulse,
	};

	/** What a run of the hostile scene measured. */
	struct FHostileResult
	{
		bool bRan = false;
		/** The other client's pawn: its own inputs on the server, its owner's first belief of it and its owner's resimulations, from the hostile stretch on. */
		FNetPhysInputComparison OtherInputs;
		int32 NumOtherAltered = 0;
		double OtherFirstBeliefCm = 0.0;
		int32 NumOtherResims = 0;
		double OtherRestCm = 0.0;
		/** The server's histories of the hostile client's pawn. */
		int32 ServerInputHistorySize = 0;
		int32 ServerStateHistorySize = 0;
		int32 ServerRewindCapacity = 0;
		int32 ServerInputFramesAhead = 0;
		/** Hostile actions the server's component was handed and the ones its handler applied; the honest action after them. */
		int32 NumHostileSent = 0;
		int32 NumHostileReceived = 0;
		int32 NumHostileApplied = 0;
		int32 NumHonestApplied = 0;
		int32 NumHonestReceivedByClients = 0;
		/** How far the hostile client's pawn is from where it started, on the server, at the end. */
		double HostilePawnDistanceCm = 0.0;
	};

	void RunChurn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId);
	FHostileResult RunHostileScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, EHostile Hostile);
	/** Runs the scene with an honest client and with the hostile one and logs both. */
	bool RunHostilePair(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EHostile Hostile, FHostileResult& OutHonest, FHostileResult& OutHostile);
	/** The other client's own inputs reach the server untouched and the server's histories keep their size. */
	void CheckServerHolds(const TCHAR* CaseId, const FHostileResult& Honest, const FHostileResult& Hostile);
	/** The other client predicts its own pawn no worse and resimulates no more than beside an honest client. */
	void CheckOtherClientUnaffected(const TCHAR* CaseId, const TCHAR* CheckSuffix, const FHostileResult& Honest, const FHostileResult& Hostile);
	void DefineHostileActions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, const TCHAR* What, EHostile Hostile);
	static FString MakeId(const TCHAR* CaseId, const TCHAR* Suffix);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustChurnSpec)

void FNetPhysRobustChurnSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ROB-04 Random spawn, destroy, possess, teleport, mode switch and root swap under forced resimulations"), [this, Context]()
		{
			RunChurn(Context, TEXT("ROB-04"));
		}, ENetPhysHostCapability::Pawn | ENetPhysHostCapability::ModePerBody);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("ROB-04")))
		{
			Case(TEXT("ROB-04r Random spawn, destroy, possess, teleport, mode switch and root swap under forced resimulations, every body rests where the server has it"), [this, Context]()
			{
				RunChurn(Context, TEXT("ROB-04r"));
			}, ENetPhysHostCapability::Pawn | ENetPhysHostCapability::ModePerBody);
		}

		Case(TEXT("ROB-05a Hostile inputs in bulk leave the other client's inputs and the server's histories alone"), [this, Context]()
		{
			FHostileResult Honest;
			FHostileResult Hostile;
			if (RunHostilePair(Context, TEXT("ROB-05a"), EHostile::Inputs, Honest, Hostile))
			{
				CheckServerHolds(TEXT("ROB-05a"), Honest, Hostile);
			}
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ROB-05b Hostile inputs in bulk leave the other client's prediction of its own pawn alone"), [this, Context]()
		{
			FHostileResult Honest;
			FHostileResult Hostile;
			if (RunHostilePair(Context, TEXT("ROB-05b"), EHostile::Inputs, Honest, Hostile))
			{
				CheckOtherClientUnaffected(TEXT("ROB-05b"), TEXT("1"), Honest, Hostile);
			}
		}, ENetPhysHostCapability::Pawn);

		DefineHostileActions(Context, TEXT("ROB-05c"), TEXT("Proposals stamped far ahead"), EHostile::ActionsFarAhead);
		DefineHostileActions(Context, TEXT("ROB-05d"), TEXT("Proposals stamped behind the server"), EHostile::ActionsBehind);
		DefineHostileActions(Context, TEXT("ROB-05e"), TEXT("Actions of an unknown type from unknown sources"), EHostile::ActionsUnknown);
		DefineHostileActions(Context, TEXT("ROB-05f"), TEXT("A proposal with an impulse of 100 km/s"), EHostile::HugeImpulse);
	});
}

void FNetPhysRobustChurnSpec::DefineHostileActions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, const TCHAR* What, EHostile Hostile)
{
	Case(FString::Printf(TEXT("%s %s, in bulk, leave the other client and the server's action flow alone"), CaseId, What), [this, Context, CaseId, Hostile]()
	{
		FHostileResult Honest;
		FHostileResult HostileResult;
		if (!RunHostilePair(Context, CaseId, Hostile, Honest, HostileResult))
		{
			return;
		}
		CheckServerHolds(CaseId, Honest, HostileResult);
		CheckOtherClientUnaffected(CaseId, TEXT("3"), Honest, HostileResult);
		/** The engine's action histories and pending lists cannot be read: what is held is that an honest action made after the bulk still goes through, once. */
		Check(*MakeId(CaseId, TEXT("4")), HostileResult.NumHonestApplied == 1 && HostileResult.NumHonestReceivedByClients == 2,
			FString::Printf(TEXT("after %d hostile actions the server applied its own next action %d times and %d of 2 clients received it (once and both expected)"), HostileResult.NumHostileSent, HostileResult.NumHonestApplied, HostileResult.NumHonestReceivedByClients));
		/** Characterization: every action the client sends reaches the server's component, and the server's handler is called for none of them: a proposal is taken only when the server's own simulation makes its equal. */
		Check(*MakeId(CaseId, TEXT("5")), HostileResult.NumHostileSent > 0 && HostileResult.NumHostileReceived == HostileResult.NumHostileSent && HostileResult.NumHostileApplied == 0,
			FString::Printf(TEXT("of %d hostile actions the server's component was handed %d and its handler applied %d (pinned: all handed over, none applied)"), HostileResult.NumHostileSent, HostileResult.NumHostileReceived, HostileResult.NumHostileApplied));
	}, UE::NetPhysics::Tests::ENetPhysHostCapability::Pawn);
}

FString FNetPhysRobustChurnSpec::MakeId(const TCHAR* CaseId, const TCHAR* Suffix)
{
	return FString::Printf(TEXT("%s.%s"), CaseId, Suffix);
}

void FNetPhysRobustChurnSpec::RunChurn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyId Pawns[2];
	int32 PawnOwners[2] = { 0, 1 };
	for (int32 PawnIndex = 0; PawnIndex < 2; ++PawnIndex)
	{
		FNetPhysPawnParams PawnParams;
		PawnParams.Location = FVector(PawnIndex == 0 ? -300.0 : 300.0, 0.0, RobustScenes::RestZ);
		PawnParams.OwnerClient = PawnOwners[PawnIndex];
		Pawns[PawnIndex] = Host.SpawnPawn(PawnParams);
	}
	TArray<FNetPhysBodyId> LiveBoxes;
	TArray<FNetPhysBodyId> DestroyedBoxes;
	for (int32 BoxIndex = 0; BoxIndex < 4; ++BoxIndex)
	{
		FNetPhysBodyParams BoxParams;
		BoxParams.MassKg = 50.0f;
		BoxParams.Location = FVector(-450.0 + 300.0 * BoxIndex, 300.0, RobustScenes::RestZ);
		LiveBoxes.Add(Host.SpawnBody(BoxParams));
	}
	if (!RobustScenes::Private::FinishSetUp(Fixture, *this, Pawns[0]) || !Check(TEXT("Setup.SecondPawn"), Fixture.TickUntil([this, &Pawns]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawns[1]); }, 240), TEXT("the second client controls its pawn locally within 240 engine frames")))
	{
		return;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumWorlds = Fixture.NumWorlds();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 ResimsBefore[2] = { Recorder.NumResims(1), Recorder.NumResims(2) };
	FRandomStream Stream(4004);
	/** Which body the network physics component of each pawn points at in each world; invalid: its own. */
	FNetPhysBodyId SwapTargets[2][3];
	enum EOperation { Spawn, Destroy, Possess, Teleport, ModeSwitch, RootSwap, NumOperations };
	int32 NumDone[NumOperations] = { 0, 0, 0, 0, 0, 0 };
	int32 NumResimRequests = 0;
	const auto ExistsEverywhere = [this, NumWorlds](FNetPhysBodyId Body)
	{
		bool bExists = true;
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
		{
			bExists &= Fixture.GetHost().DoesBodyExist(Body, WorldIndex) && Fixture.GetHost().GetPhysicsObject(Body, WorldIndex) != nullptr;
		}
		return bExists;
	};
	const auto LogOperation = [this](const TCHAR* Name, int32 Frame, int32 First, int32 Second, int32 Third)
	{
		UE_LOGF(LogNetPhysicsTests, Display, "ChurnOp Path=%ls Frame=%d Op=%ls A=%d B=%d C=%d", *GetTestFullName(), Frame, Name, First, Second, Third);
	};

	static constexpr int32 NumChurnFrames = 600;
	for (int32 Frame = 0; Frame < NumChurnFrames; ++Frame)
	{
		if (Frame % 10 == 0)
		{
			for (int32 PawnIndex = 0; PawnIndex < 2; ++PawnIndex)
			{
				const float Angle = Stream.FRandRange(0.0f, UE_TWO_PI);
				Host.SetPawnMoveInput(Pawns[PawnIndex], FVector2D(FMath::Cos(Angle) * 0.7, FMath::Sin(Angle) * 0.7));
			}
		}
		if (Frame % 2 == 0)
		{
			/** A resimulation of the last 2 to 12 frames is asked for on one client and then the other, on behalf of the first pawn, which is never destroyed. */
			Fixture.RequestResim(Pawns[0], (Frame / 2) % 2, Stream.RandRange(2, 12));
			++NumResimRequests;
		}
		if (Stream.FRand() < 0.35f)
		{
			const int32 Operation = Stream.RandRange(0, NumOperations - 1);
			const FVector Place(Stream.FRandRange(-500.0f, 500.0f), Stream.FRandRange(-500.0f, 500.0f), RobustScenes::RestZ + (Stream.FRand() < 0.5f ? 0.0 : 100.0));
			const int32 BoxPick = LiveBoxes.Num() > 0 ? Stream.RandRange(0, LiveBoxes.Num() - 1) : INDEX_NONE;
			const int32 PawnPick = Stream.RandRange(0, 1);
			const int32 WorldPick = Stream.RandRange(0, NumWorlds - 1);
			const int32 ThirdPick = Stream.RandRange(0, 2);
			if (Operation == Spawn && LiveBoxes.Num() < 12)
			{
				FNetPhysBodyParams BoxParams;
				BoxParams.MassKg = 50.0f;
				BoxParams.Location = Place;
				const FNetPhysBodyId Box = Host.SpawnBody(BoxParams);
				LiveBoxes.Add(Box);
				++NumDone[Spawn];
				LogOperation(TEXT("Spawn"), Frame, Box.Index, 0, 0);
			}
			else if (Operation == Destroy && LiveBoxes.Num() > 2 && ExistsEverywhere(LiveBoxes[BoxPick]))
			{
				const FNetPhysBodyId Box = LiveBoxes[BoxPick];
				/** A component that points at the box is pointed back at its own pawn first: the box's physics object dies with the box. */
				for (int32 PawnIndex = 0; PawnIndex < 2; ++PawnIndex)
				{
					for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
					{
						if (SwapTargets[PawnIndex][WorldIndex].Index == Box.Index)
						{
							Host.SetPawnPhysicsObject(Pawns[PawnIndex], WorldIndex, Pawns[PawnIndex]);
							SwapTargets[PawnIndex][WorldIndex] = FNetPhysBodyId();
						}
					}
				}
				Host.DestroyBody(Box);
				LiveBoxes.RemoveAt(BoxPick);
				DestroyedBoxes.Add(Box);
				++NumDone[Destroy];
				LogOperation(TEXT("Destroy"), Frame, Box.Index, 0, 0);
			}
			else if (Operation == Possess)
			{
				/** The pawn goes to nobody, to the first client or to the second; a client that gets it gives up the pawn it has. */
				const int32 NewOwner = ThirdPick - 1;
				const int32 OtherPawn = 1 - PawnPick;
				if (NewOwner != INDEX_NONE && PawnOwners[OtherPawn] == NewOwner)
				{
					Host.PossessPawn(Pawns[OtherPawn], INDEX_NONE);
					PawnOwners[OtherPawn] = INDEX_NONE;
				}
				Host.PossessPawn(Pawns[PawnPick], NewOwner);
				PawnOwners[PawnPick] = NewOwner;
				++NumDone[Possess];
				LogOperation(TEXT("Possess"), Frame, PawnPick, NewOwner, 0);
			}
			else if (Operation == Teleport)
			{
				const bool bPawn = BoxPick == INDEX_NONE || Stream.FRand() < 0.3f;
				const FNetPhysBodyId Body = bPawn ? Pawns[PawnPick] : LiveBoxes[BoxPick];
				const ENetPhysTeleport Kind = ThirdPick == 0 ? ENetPhysTeleport::TeleportPhysics : (ThirdPick == 1 ? ENetPhysTeleport::ResetPhysics : ENetPhysTeleport::Unflagged);
				Host.TeleportBody(Body, Place, FQuat::Identity, Kind);
				++NumDone[Teleport];
				LogOperation(TEXT("Teleport"), Frame, Body.Index, ThirdPick, 0);
			}
			else if (Operation == ModeSwitch && BoxPick != INDEX_NONE && ExistsEverywhere(LiveBoxes[BoxPick]))
			{
				const EPhysicsReplicationMode Mode = ThirdPick == 0 ? EPhysicsReplicationMode::Default : (ThirdPick == 1 ? EPhysicsReplicationMode::PredictiveInterpolation : EPhysicsReplicationMode::Resimulation);
				Host.SetBodyMode(LiveBoxes[BoxPick], WorldPick, Mode);
				++NumDone[ModeSwitch];
				LogOperation(TEXT("ModeSwitch"), Frame, LiveBoxes[BoxPick].Index, WorldPick, ThirdPick);
			}
			else if (Operation == RootSwap)
			{
				/** The pawn's component is pointed at a box in one world, or back at its own body. */
				const bool bBack = BoxPick == INDEX_NONE || ThirdPick == 0 || !ExistsEverywhere(LiveBoxes[BoxPick]);
				const FNetPhysBodyId Target = bBack ? Pawns[PawnPick] : LiveBoxes[BoxPick];
				Host.SetPawnPhysicsObject(Pawns[PawnPick], WorldPick, Target);
				SwapTargets[PawnPick][WorldPick] = bBack ? FNetPhysBodyId() : Target;
				++NumDone[RootSwap];
				LogOperation(TEXT("RootSwap"), Frame, PawnPick, WorldPick, Target.Index);
			}
		}
		Fixture.TickFrames(1);
	}

	/** The churn ends: every component points at its own pawn, every box is in Resimulation on every machine, each client has its pawn, nobody steers. */
	for (int32 PawnIndex = 0; PawnIndex < 2; ++PawnIndex)
	{
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
		{
			Host.SetPawnPhysicsObject(Pawns[PawnIndex], WorldIndex, Pawns[PawnIndex]);
		}
		Host.SetPawnMoveInput(Pawns[PawnIndex], FVector2D::ZeroVector);
		Host.PossessPawn(Pawns[PawnIndex], INDEX_NONE);
	}
	Host.PossessPawn(Pawns[0], 0);
	Host.PossessPawn(Pawns[1], 1);
	for (int32 BoxIndex = 0; BoxIndex < LiveBoxes.Num(); ++BoxIndex)
	{
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
		{
			Host.SetBodyMode(LiveBoxes[BoxIndex], WorldIndex, EPhysicsReplicationMode::Resimulation);
		}
	}
	Fixture.TickFrames(60);
	Host.SetPawnMoveInput(Pawns[0], FVector2D::ZeroVector);
	Host.SetPawnMoveInput(Pawns[1], FVector2D::ZeroVector);
	Fixture.TickFrames(180);

	const int32 NumClientResims = Recorder.NumResims(1) - ResimsBefore[0] + Recorder.NumResims(2) - ResimsBefore[1];
	LogValue(TEXT("Spawns"), NumDone[Spawn]);
	LogValue(TEXT("Destroys"), NumDone[Destroy]);
	LogValue(TEXT("Possessions"), NumDone[Possess]);
	LogValue(TEXT("Teleports"), NumDone[Teleport]);
	LogValue(TEXT("ModeSwitches"), NumDone[ModeSwitch]);
	LogValue(TEXT("RootSwaps"), NumDone[RootSwap]);
	LogValue(TEXT("ResimRequests"), NumResimRequests);
	LogValue(TEXT("ClientResims"), NumClientResims);
	LogValue(TEXT("LiveBoxes"), LiveBoxes.Num());
	bool bEveryOperationRan = true;
	for (int32 Operation = 0; Operation < NumOperations; ++Operation)
	{
		bEveryOperationRan &= NumDone[Operation] >= 5;
	}
	if (!Check(TEXT("ROB-04.Script"), bEveryOperationRan && NumClientResims >= 100,
		FString::Printf(TEXT("in %d frames: %d spawns, %d destroys, %d possessions, %d teleports, %d mode switches and %d root swaps (at least 5 of each expected), and the clients resimulated %d times for %d requests (at least 100 expected)"), NumChurnFrames, NumDone[Spawn], NumDone[Destroy], NumDone[Possess], NumDone[Teleport], NumDone[ModeSwitch], NumDone[RootSwap], NumClientResims, NumResimRequests)))
	{
		return;
	}

	int32 NumDestroyedStillThere = 0;
	for (int32 BoxIndex = 0; BoxIndex < DestroyedBoxes.Num(); ++BoxIndex)
	{
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
		{
			NumDestroyedStillThere += Host.DoesBodyExist(DestroyedBoxes[BoxIndex], WorldIndex) ? 1 : 0;
		}
	}
	TArray<FNetPhysBodyId> LiveBodies = LiveBoxes;
	LiveBodies.Add(Pawns[0]);
	LiveBodies.Add(Pawns[1]);
	int32 NumLiveMissing = 0;
	double WorstRestCm = 0.0;
	int32 WorstBody = INDEX_NONE;
	bool bAllCompared = true;
	for (int32 BodyIndex = 0; BodyIndex < LiveBodies.Num(); ++BodyIndex)
	{
		const FNetPhysBodyId Body = LiveBodies[BodyIndex];
		const int32 LastServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
		{
			NumLiveMissing += Host.DoesBodyExist(Body, WorldIndex) ? 0 : 1;
			if (WorldIndex != FNetPhysFixture::ServerWorldIndex)
			{
				int32 NumFramesCompared = 0;
				const double ErrorCm = Recorder.MeasureMaxPositionError(WorldIndex, FNetPhysFixture::ServerWorldIndex, Body.Index, LastServerFrame - RobustScenes::NumConvergedFrames + 1, LastServerFrame, ENetPhysPass::Last, NumFramesCompared);
				bAllCompared &= NumFramesCompared == RobustScenes::NumConvergedFrames;
				WorstBody = ErrorCm > WorstRestCm ? Body.Index : WorstBody;
				WorstRestCm = FMath::Max(WorstRestCm, ErrorCm);
			}
		}
	}
	LogValue(TEXT("DestroyedStillThere"), NumDestroyedStillThere);
	LogValue(TEXT("LiveMissing"), NumLiveMissing);
	LogValue(TEXT("WorstRestCm"), WorstRestCm);
	LogValue(TEXT("WorstBody"), WorstBody);
	Check(TEXT("ROB-04.1"), NumDestroyedStillThere == 0 && NumLiveMissing == 0,
		FString::Printf(TEXT("eight seconds after the churn %d copies of the %d destroyed boxes still exist and %d copies of the %d live bodies are missing (none of either expected)"), NumDestroyedStillThere, DestroyedBoxes.Num(), NumLiveMissing, LiveBodies.Num()));
	if (RestRule::IsJudgedHere(CaseId))
	{
		Check(*MakeId(CaseId, TEXT("2")), bAllCompared && WorstRestCm <= RobustScenes::ConvergedCm,
			FString::Printf(TEXT("eight seconds after the churn every live body is at most %.3f cm from the server's on the clients over the last %d server frames, the farthest is body %d (every frame compared: %d; bound %.1f cm)"), WorstRestCm, RobustScenes::NumConvergedFrames, WorstBody, bAllCompared ? 1 : 0, RobustScenes::ConvergedCm));
	}

	/** The server's rows alone: boxes ran in modes that correct by the measured ping on the clients. */
	TArray<int32> AllBodies;
	for (int32 BodyIndex = 0; BodyIndex < Host.NumBodies(); ++BodyIndex)
	{
		AllBodies.Add(BodyIndex);
	}
	for (int32 Operation = 0; Operation < NumOperations; ++Operation)
	{
		RecorderHash.Add(NumDone[Operation]);
	}
	Recorder.AddRowsToHash(RecorderHash, StartFrame, AllBodies);
}

FNetPhysRobustChurnSpec::FHostileResult FNetPhysRobustChurnSpec::RunHostileScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, EHostile Hostile)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FHostileResult Result;
	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return Result;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	/** Two pawns ten metres apart: the hostile client's, with an action handler and a validation that clamps, and another client's. */
	FNetPhysPawnParams HostileParams;
	HostileParams.OwnerClient = OwnerClient;
	HostileParams.bLogLegacyValidation = true;
	HostileParams.ValidationClamp = 0.4f;
	HostileParams.Actions.bEnabled = true;
	HostileParams.Location = FVector(0.0, 0.0, RobustScenes::RestZ);
	const FNetPhysBodyId HostilePawn = Host.SpawnPawn(HostileParams);
	FNetPhysPawnParams OtherParams;
	OtherParams.OwnerClient = ObserverClient;
	OtherParams.Location = FVector(0.0, 1000.0, RobustScenes::RestZ);
	const FNetPhysBodyId OtherPawn = Host.SpawnPawn(OtherParams);
	if (!NpcRows::WaitForPawn(*this, HostilePawn, /*bHasOwner*/ true) || !NpcRows::WaitForPawn(*this, OtherPawn, /*bHasOwner*/ true) || !Fixture.TickPhysicsFrames(RobustScenes::NumSettleFrames))
	{
		return Result;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysStateRow StartRow;
	Recorder.FindState(ServerWorld, HostilePawn.Index, Recorder.GetLatestServerFrame(ServerWorld, HostilePawn.Index), ENetPhysPass::Last, StartRow);
	static constexpr int32 HostileFrom = 90;
	static constexpr int32 HostileTo = 210;
	static constexpr int32 HonestActionAt = 230;
	static constexpr int32 NumFrames = 330;
	static constexpr int32 HonestTag = 1000000;
	int32 FirstJudgedFrame = 0;
	int32 NumOtherResimsBefore = 0;
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		const int32 EngineFrame = Fixture.GetEngineFrame();
		const bool bHostileNow = Hostile != EHostile::Nothing && Index >= HostileFrom && Index < HostileTo;
		double HostileMove = static_cast<double>(GetDistinctMove(EngineFrame));
		if (Index == HostileFrom)
		{
			FirstJudgedFrame = Fixture.GetUpcomingServerFrame(ObserverWorld) + 2;
			NumOtherResimsBefore = Recorder.NumResims(ObserverWorld);
		}
		if (bHostileNow && Hostile == EHostile::Inputs)
		{
			const int32 Phase = Index % 4;
			if (Phase == 0)
			{
				Host.StampNextPawnInputAhead(HostilePawn, OwnerWorld, 100000);
			}
			HostileMove = Phase == 1 ? std::numeric_limits<double>::infinity() : (Phase == 2 ? 1.0e30 : (Phase == 3 ? std::numeric_limits<double>::quiet_NaN() : HostileMove));
		}
		else if (bHostileNow && Hostile != EHostile::HugeImpulse)
		{
			const int32 ServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
			for (int32 SendIndex = 0; SendIndex < 20; ++SendIndex)
			{
				FNetPhysActionRequest Request;
				Request.Style = FNetworkPhysicsActionPayload::Proposed;
				Request.Tag = Result.NumHostileSent;
				Request.Value = static_cast<float>(Result.NumHostileSent % 7);
				Request.Type = Hostile == EHostile::ActionsUnknown ? ENetPhysActionType::Unknown : ENetPhysActionType::Plain;
				Request.SourceId = Hostile == EHostile::ActionsUnknown ? 0xDEAD0000u + static_cast<uint32>(Result.NumHostileSent) : 1u;
				const int32 Stamp = Hostile == EHostile::ActionsFarAhead ? ServerFrame + 100000 : (Hostile == EHostile::ActionsBehind ? ServerFrame - 1000 : ServerFrame + 5);
				Host.SendPawnActionToServer(HostilePawn, OwnerWorld, Request, static_cast<uint16>(1 + Result.NumHostileSent % 30000), Stamp);
				++Result.NumHostileSent;
			}
		}
		else if (Hostile == EHostile::HugeImpulse && Index == HostileFrom)
		{
			FNetPhysActionRequest Request;
			Request.Style = FNetworkPhysicsActionPayload::Proposed;
			Request.Tag = 0;
			Request.Kick = 1.0e7f;
			Host.SendPawnActionToServer(HostilePawn, OwnerWorld, Request, 1, Fixture.GetUpcomingServerFrame(ServerWorld) + 5);
			++Result.NumHostileSent;
		}
		if (Index == HonestActionAt)
		{
			FNetPhysActionRequest Request;
			Request.Style = FNetworkPhysicsActionPayload::Authority;
			Request.Tag = HonestTag;
			Host.EnqueuePawnAction(HostilePawn, ServerWorld, Request);
		}
		Host.SetPawnMoveInputInWorld(HostilePawn, OwnerWorld, FVector2D(HostileMove, 0.0));
		Host.SetPawnMoveInputInWorld(OtherPawn, ObserverWorld, FVector2D(GetGrowingMove(EngineFrame), 0.0));
		Fixture.TickFrames(1);
	}
	const int32 LastFedFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	Host.SetPawnMoveInputInWorld(HostilePawn, OwnerWorld, FVector2D::ZeroVector);
	Host.SetPawnMoveInputInWorld(OtherPawn, ObserverWorld, FVector2D::ZeroVector);
	Fixture.TickFrames(90);

	const TArray<FNetPhysPawnCallbackRow> OtherServerRows = Host.GetPawnCallbackRows(OtherPawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OtherOwnerRows = Host.GetPawnCallbackRows(OtherPawn, ObserverWorld);
	Result.OtherInputs = CompareAppliedInputs(OtherServerRows, OtherOwnerRows, FirstJudgedFrame, LastFedFrame);
	Result.NumOtherAltered = CountForwardWithFlags(OtherServerRows, ENetPhysPawnCallback::ApplyInput, FirstJudgedFrame, LastFedFrame, AlteredFlag, 0);
	int32 NumCompared = 0;
	Result.OtherFirstBeliefCm = Recorder.MeasureMaxPositionError(ObserverWorld, ServerWorld, OtherPawn.Index, FirstJudgedFrame, LastFedFrame, ENetPhysPass::First, NumCompared);
	Result.NumOtherResims = Recorder.NumResims(ObserverWorld) - NumOtherResimsBefore;
	const int32 LastServerFrame = Recorder.GetLatestServerFrame(ServerWorld, OtherPawn.Index);
	Result.OtherRestCm = Recorder.MeasureMaxPositionError(ObserverWorld, ServerWorld, OtherPawn.Index, LastServerFrame - RobustScenes::NumConvergedFrames + 1, LastServerFrame, ENetPhysPass::Last, NumCompared);
	const FNetPhysPawnFlowStatus ServerFlow = Host.GetPawnFlowStatus(HostilePawn, ServerWorld);
	Result.ServerInputHistorySize = ServerFlow.InputHistorySize;
	Result.ServerStateHistorySize = ServerFlow.StateHistorySize;
	Result.ServerRewindCapacity = FNetPhysFixture::GetRewindCapacity(Fixture.GetWorld(ServerWorld));
	Result.ServerInputFramesAhead = ServerFlow.InputHistoryLatestServerFrame - (Fixture.GetUpcomingServerFrame(ServerWorld) - 1);
	const FNetPhysPawnActionLog ServerActions = Host.GetPawnActionLog(HostilePawn, ServerWorld);
	for (int32 RowIndex = 0; RowIndex < ServerActions.Received.Num(); ++RowIndex)
	{
		Result.NumHostileReceived += ServerActions.Received[RowIndex].Tag != HonestTag ? 1 : 0;
	}
	for (int32 RowIndex = 0; RowIndex < ServerActions.Applied.Num(); ++RowIndex)
	{
		Result.NumHostileApplied += ServerActions.Applied[RowIndex].Tag != HonestTag ? 1 : 0;
		Result.NumHonestApplied += ServerActions.Applied[RowIndex].Tag == HonestTag ? 1 : 0;
	}
	for (int32 ClientWorld = OwnerWorld; ClientWorld <= ObserverWorld; ++ClientWorld)
	{
		const FNetPhysPawnActionLog ClientActions = Host.GetPawnActionLog(HostilePawn, ClientWorld);
		bool bReceived = false;
		for (int32 RowIndex = 0; RowIndex < ClientActions.Received.Num(); ++RowIndex)
		{
			bReceived |= ClientActions.Received[RowIndex].Tag == HonestTag;
		}
		Result.NumHonestReceivedByClients += bReceived ? 1 : 0;
	}
	FNetPhysStateRow EndRow;
	Recorder.FindState(ServerWorld, HostilePawn.Index, Recorder.GetLatestServerFrame(ServerWorld, HostilePawn.Index), ENetPhysPass::Last, EndRow);
	Result.HostilePawnDistanceCm = FVector::Dist(EndRow.Position, StartRow.Position);
	Result.bRan = true;
	return Result;
}

bool FNetPhysRobustChurnSpec::RunHostilePair(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EHostile Hostile, FHostileResult& OutHonest, FHostileResult& OutHostile)
{
	OutHonest = RunHostileScene(Context, EHostile::Nothing);
	Fixture.TearDown();
	OutHostile = RunHostileScene(Context, Hostile);
	const FHostileResult* Results[] = { &OutHonest, &OutHostile };
	const TCHAR* Names[] = { TEXT("Honest"), TEXT("Hostile") };
	for (int32 Index = 0; Index < 2; ++Index)
	{
		const FString Prefix = Names[Index];
		LogValue(*(Prefix + TEXT(".OtherInputFrames")), Results[Index]->OtherInputs.NumServerFrames);
		LogValue(*(Prefix + TEXT(".OtherInputsEqual")), Results[Index]->OtherInputs.NumEqual);
		LogValue(*(Prefix + TEXT(".OtherInputsAltered")), Results[Index]->NumOtherAltered);
		LogValue(*(Prefix + TEXT(".OtherFirstBeliefCm")), Results[Index]->OtherFirstBeliefCm);
		LogValue(*(Prefix + TEXT(".OtherResims")), Results[Index]->NumOtherResims);
		LogValue(*(Prefix + TEXT(".OtherRestCm")), Results[Index]->OtherRestCm);
		LogValue(*(Prefix + TEXT(".ServerInputHistorySize")), Results[Index]->ServerInputHistorySize);
		LogValue(*(Prefix + TEXT(".ServerStateHistorySize")), Results[Index]->ServerStateHistorySize);
		LogValue(*(Prefix + TEXT(".ServerRewindCapacity")), Results[Index]->ServerRewindCapacity);
		LogValue(*(Prefix + TEXT(".ServerInputFramesAhead")), Results[Index]->ServerInputFramesAhead);
		LogValue(*(Prefix + TEXT(".ActionsSent")), Results[Index]->NumHostileSent);
		LogValue(*(Prefix + TEXT(".ActionsReceivedByServer")), Results[Index]->NumHostileReceived);
		LogValue(*(Prefix + TEXT(".ActionsAppliedByServer")), Results[Index]->NumHostileApplied);
		LogValue(*(Prefix + TEXT(".HonestActionApplied")), Results[Index]->NumHonestApplied);
		LogValue(*(Prefix + TEXT(".HonestActionReceivedByClients")), Results[Index]->NumHonestReceivedByClients);
		LogValue(*(Prefix + TEXT(".HostilePawnDistanceCm")), Results[Index]->HostilePawnDistanceCm);
	}
	RecorderHash.Add(OutHostile.OtherInputs.NumEqual);
	RecorderHash.Add(OutHostile.NumOtherResims);
	RecorderHash.Add(OutHostile.NumHostileReceived);
	RecorderHash.Add(OutHostile.NumHostileApplied);
	return Check(*MakeId(CaseId, TEXT("Script")), OutHonest.bRan && OutHostile.bRan && OutHonest.OtherInputs.NumServerFrames >= 200 && OutHonest.OtherInputs.NumEqual == OutHonest.OtherInputs.NumServerFrames,
		FString::Printf(TEXT("both runs were set up (%d, %d) and beside an honest client the server applied the other client's own input on %d of %d frames (all of at least 200 expected)"), OutHonest.bRan ? 1 : 0, OutHostile.bRan ? 1 : 0, OutHonest.OtherInputs.NumEqual, OutHonest.OtherInputs.NumServerFrames));
}

void FNetPhysRobustChurnSpec::CheckServerHolds(const TCHAR* CaseId, const FHostileResult& Honest, const FHostileResult& Hostile)
{
	using namespace UE::NetPhysics::Tests;

	Check(*MakeId(CaseId, TEXT("1")), Hostile.OtherInputs.NumServerFrames == Honest.OtherInputs.NumServerFrames && Hostile.OtherInputs.NumEqual == Hostile.OtherInputs.NumServerFrames && Hostile.NumOtherAltered == 0 && Hostile.OtherRestCm <= RobustScenes::ConvergedCm,
		FString::Printf(TEXT("beside the hostile client, for the other client's pawn: %s, %d altered, and its owner rests %.3f cm from the server; expected that client's own input on every frame and a rest inside %.1f cm"), *NpcRows::DescribeInputs(Hostile.OtherInputs), Hostile.NumOtherAltered, Hostile.OtherRestCm, RobustScenes::ConvergedCm));
	Check(*MakeId(CaseId, TEXT("2")), Hostile.ServerInputHistorySize == Honest.ServerInputHistorySize && Hostile.ServerStateHistorySize == Honest.ServerStateHistorySize && Hostile.ServerRewindCapacity == Honest.ServerRewindCapacity && Honest.ServerInputHistorySize > 0,
		FString::Printf(TEXT("the server's input history, state history and rewind history of the hostile client's pawn hold %d, %d and %d frames, beside an honest client %d, %d and %d (the same expected: nothing the client sends makes them grow)"), Hostile.ServerInputHistorySize, Hostile.ServerStateHistorySize, Hostile.ServerRewindCapacity, Honest.ServerInputHistorySize, Honest.ServerStateHistorySize, Honest.ServerRewindCapacity));
}

void FNetPhysRobustChurnSpec::CheckOtherClientUnaffected(const TCHAR* CaseId, const TCHAR* CheckSuffix, const FHostileResult& Honest, const FHostileResult& Hostile)
{
	Check(*MakeId(CaseId, CheckSuffix), Hostile.NumOtherResims <= Honest.NumOtherResims && Hostile.OtherFirstBeliefCm <= FMath::Max(Honest.OtherFirstBeliefCm * 1.5, 0.01),
		FString::Printf(TEXT("beside the hostile client the other client resimulated %d times and first predicted its own pawn within %.4f cm of the server; beside an honest client %d times and %.4f cm (no more resimulations and no more than half as much error again expected: nothing was done to that pawn)"), Hostile.NumOtherResims, Hostile.OtherFirstBeliefCm, Honest.NumOtherResims, Honest.OtherFirstBeliefCm));
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
