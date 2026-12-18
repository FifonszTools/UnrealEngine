// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/Quat.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "NetPhysRestRule.h"
#include "NetPhysScenarioGameplayCeilings.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestPawnActions.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"
#include "Templates/Function.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** What the gameplay scenarios share: the set-up of a scene, game code that acts in one world on the tick of a server frame, and readings of the recorder's and the action rows. */
namespace UE::NetPhysics::Tests::GameplayStand
{

inline constexpr int32 OwnerClient = 0;
inline constexpr int32 ObserverClient = 1;
inline constexpr int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
inline constexpr int32 OwnerWorld = 1;
inline constexpr int32 ObserverWorld = 2;
inline constexpr int32 NumSettleFrames = 30;
/** The centre of a 100 cm cube dropped from 1 cm above a surface at height 0. */
inline constexpr double RestZ = 51.0;
/** Every body of these scenes is in Resimulation and at rest when a scene ends. */
inline constexpr double ConvergedCm = RestRule::RestCm;

/** The applies of one action tag in one world's action rows, held against the frame the action is for. */
struct FApplies
{
	int32 Num = 0;
	int32 NumOnFrame = 0;
	int32 NumForward = 0;
	/** The most applies one pass has: 1 for an action no pass applied twice. */
	int32 MaxInOnePass = 0;
	/** The frame of the first apply; INDEX_NONE without one. */
	int32 FirstFrame = INDEX_NONE;

	/** Applied, never off the frame, never twice in one pass. */
	bool IsOnceOnFrame() const
	{
		return Num >= 1 && NumOnFrame == Num && MaxInOnePass == 1;
	}
};

inline FApplies CountApplies(const TArray<FNetPhysActionRow>& Rows, int32 Tag, int32 ServerFrame)
{
	FApplies Applies;
	for (int32 RowIndex = 0; RowIndex < Rows.Num(); ++RowIndex)
	{
		const FNetPhysActionRow& Row = Rows[RowIndex];
		if (Row.Tag != Tag)
		{
			continue;
		}
		++Applies.Num;
		Applies.NumOnFrame += Row.ServerFrame == ServerFrame ? 1 : 0;
		Applies.NumForward += Row.Pass == 0 ? 1 : 0;
		Applies.FirstFrame = Applies.FirstFrame == INDEX_NONE ? Row.ServerFrame : Applies.FirstFrame;
		int32 NumInPass = 0;
		for (int32 OtherIndex = 0; OtherIndex < Rows.Num(); ++OtherIndex)
		{
			NumInPass += (Rows[OtherIndex].Tag == Tag && Rows[OtherIndex].Pass == Row.Pass) ? 1 : 0;
		}
		Applies.MaxInOnePass = FMath::Max(Applies.MaxInOnePass, NumInPass);
	}
	return Applies;
}

inline FString DescribeApplies(const FApplies& Applies, int32 BaseFrame)
{
	return FString::Printf(TEXT("%d applies (%d forward, %d on the frame, at most %d in one pass, first on script frame %d)"), Applies.Num, Applies.NumForward, Applies.NumOnFrame, Applies.MaxInOnePass, Applies.FirstFrame == INDEX_NONE ? -999 : Applies.FirstFrame - BaseFrame);
}

/** The newest row one world has of a body; false without one. */
inline bool FindLatestState(const FNetPhysRecorder& Recorder, int32 WorldIndex, FNetPhysBodyId Body, FNetPhysStateRow& OutRow)
{
	return Recorder.FindState(WorldIndex, Body.Index, Recorder.GetLatestServerFrame(WorldIndex, Body.Index), ENetPhysPass::Last, OutRow);
}

/** What the game code and the actions of the step of ServerFrame added to the body's velocity in one world: the recorder reads a step after they ran, so the row of the frame less the row of the frame before; false when a row is missing. */
inline bool MeasureVelocityGain(const FNetPhysRecorder& Recorder, int32 WorldIndex, FNetPhysBodyId Body, int32 ServerFrame, ENetPhysPass Pass, FVector& OutGain)
{
	FNetPhysStateRow PreviousRow;
	FNetPhysStateRow Row;
	if (!Recorder.FindState(WorldIndex, Body.Index, ServerFrame - 1, Pass, PreviousRow) || !Recorder.FindState(WorldIndex, Body.Index, ServerFrame, Pass, Row))
	{
		return false;
	}
	OutGain = Row.LinearVelocity - PreviousRow.LinearVelocity;
	return true;
}

/** The farthest a body got from a place in one world over the server frames [FromServerFrame, ToServerFrame], in cm. */
inline double MeasureMaxDistanceFrom(const FNetPhysRecorder& Recorder, int32 WorldIndex, FNetPhysBodyId Body, const FVector& Place, int32 FromServerFrame, int32 ToServerFrame, ENetPhysPass Pass)
{
	double MaxDistanceCm = 0.0;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindState(WorldIndex, Body.Index, ServerFrame, Pass, Row))
		{
			MaxDistanceCm = FMath::Max(MaxDistanceCm, FVector::Dist(Row.Position, Place));
		}
	}
	return MaxDistanceCm;
}

/** How far a client's rows of a body are from the server's rows of the same server frames. */
struct FPoseDifference
{
	double MaxCm = 0.0;
	double MaxDegrees = 0.0;
	int32 NumRows = 0;
	/** Rows compared on frames on which the server had the body MovedCm or more from Rest. */
	int32 NumRowsMoved = 0;
};

/** Compares the client's rows of the passes [FirstPass, LastPass] (0 the forward steps, N the Nth resimulation) with the server's over [FromServerFrame, ToServerFrame]. */
inline FPoseDifference MeasurePoseDifference(const FNetPhysRecorder& Recorder, int32 ClientWorldIndex, FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame, int32 FirstPass, int32 LastPass, const FVector& Rest, double MovedCm)
{
	FPoseDifference Difference;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow ServerRow;
		if (!Recorder.FindState(ServerWorld, Body.Index, ServerFrame, ENetPhysPass::Last, ServerRow))
		{
			continue;
		}
		for (int32 Pass = FirstPass; Pass <= LastPass; ++Pass)
		{
			FNetPhysStateRow ClientRow;
			if (Recorder.FindStateInPass(ClientWorldIndex, Body.Index, ServerFrame, Pass, ClientRow))
			{
				++Difference.NumRows;
				Difference.NumRowsMoved += FVector::Dist(ServerRow.Position, Rest) >= MovedCm ? 1 : 0;
				Difference.MaxCm = FMath::Max(Difference.MaxCm, FVector::Dist(ClientRow.Position, ServerRow.Position));
				/** From the vector part of the rotation between the two: the angle between two nearly equal rotations is lost in the scalar part. */
				const FQuat Between = ClientRow.Rotation.Inverse() * ServerRow.Rotation;
				Difference.MaxDegrees = FMath::Max(Difference.MaxDegrees, FMath::RadiansToDegrees(2.0 * FMath::Asin(FMath::Min(1.0, FVector(Between.X, Between.Y, Between.Z).Size()))));
			}
		}
	}
	return Difference;
}

/** The largest distance between a world's first and last row of a body over a frame range, in cm and cm/s: what a resimulation changed of what the world first simulated. */
inline void MeasurePassDifference(const FNetPhysRecorder& Recorder, int32 WorldIndex, FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame, double& OutCm, double& OutCmPerSecond, int32& OutNumResimulatedFrames)
{
	OutCm = 0.0;
	OutCmPerSecond = 0.0;
	OutNumResimulatedFrames = 0;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow FirstRow;
		FNetPhysStateRow LastRow;
		if (Recorder.FindState(WorldIndex, Body.Index, ServerFrame, ENetPhysPass::First, FirstRow) && Recorder.FindState(WorldIndex, Body.Index, ServerFrame, ENetPhysPass::Last, LastRow))
		{
			OutNumResimulatedFrames += (FirstRow.Pass == 0 && LastRow.Pass > 0) ? 1 : 0;
			OutCm = FMath::Max(OutCm, FVector::Dist(FirstRow.Position, LastRow.Position));
			OutCmPerSecond = FMath::Max(OutCmPerSecond, FVector::Dist(FirstRow.LinearVelocity, LastRow.LinearVelocity));
		}
	}
}

/** The largest distance in cm between a client's rows of a body and the server's over a frame range; -1 without a frame both have. */
inline double MeasureErrorToServer(const FNetPhysRecorder& Recorder, int32 ClientWorldIndex, FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame, ENetPhysPass Pass)
{
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(ClientWorldIndex, ServerWorld, Body.Index, FromServerFrame, ToServerFrame, Pass, NumFramesCompared);
	return NumFramesCompared > 0 ? ErrorCm : -1.0;
}

/** One scene of a gameplay scenario: its set-up, the game code of each world that acts on a server frame, and its checks under the case's id. */
class FGameplayScene
{
public:
	FGameplayScene(FNetPhysSpecBase& InSpec, const TCHAR* InCaseId)
		: Spec(InSpec)
		, Fixture(InSpec.Fixture)
		, CaseId(InCaseId)
	{
	}

	FGameplayScene(const FGameplayScene&) = delete;
	FGameplayScene& operator=(const FGameplayScene&) = delete;

	FString Id(const TCHAR* Suffix) const
	{
		return FString::Printf(TEXT("%s.%s"), *CaseId, Suffix);
	}

	bool Check(const TCHAR* Suffix, bool bCondition, const FString& Message)
	{
		return Spec.Check(*Id(Suffix), bCondition, Message);
	}

	/** Sets the fixture up, with a floor whose top is at height 0 when the scene has one; false when the fixture could not run the case. */
	bool SetUp(const FNetPhysFixtureOptions& Options, bool bWithFloor)
	{
		if (!Fixture.SetUp(Spec, Options))
		{
			return false;
		}
		if (bWithFloor)
		{
			Fixture.GetHost().SpawnFloor(0.0f);
		}
		return true;
	}

	/** A pawn with networked actions, given to a client. */
	FNetPhysBodyId SpawnPawn(const FVector& Location, int32 InOwnerClient = OwnerClient)
	{
		FNetPhysPawnParams Params;
		Params.Actions.bEnabled = true;
		Params.Location = Location;
		Params.OwnerClient = InOwnerClient;
		const FNetPhysBodyId Pawn = Fixture.GetHost().SpawnPawn(Params);
		OwnedPawns.Add(Pawn);
		return Pawn;
	}

	FNetPhysBodyId SpawnBox(const FVector& Location, float MassKg, const FVector& HalfExtent = FVector(50.0))
	{
		FNetPhysBodyParams Params;
		Params.Location = Location;
		Params.MassKg = MassKg;
		Params.HalfExtent = HalfExtent;
		return Fixture.GetHost().SpawnBody(Params);
	}

	/** Ticks until every client is synced, every body is in every world and every pawn is controlled by its owner, then lets the scene settle. */
	bool Finish(int32 SettleFrames = NumSettleFrames)
	{
		bool bAllSpawned = true;
		for (int32 PawnIndex = 0; PawnIndex < OwnedPawns.Num(); ++PawnIndex)
		{
			bAllSpawned &= OwnedPawns[PawnIndex].IsValid();
		}
		if (!Spec.Check(TEXT("Setup.Spawn"), bAllSpawned, TEXT("the host spawned every pawn of the scene")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
		{
			return false;
		}
		for (int32 PawnIndex = 0; PawnIndex < OwnedPawns.Num(); ++PawnIndex)
		{
			const FNetPhysBodyId Pawn = OwnedPawns[PawnIndex];
			const bool bControlled = Fixture.GetHost().IsPawnControlledByOwner(Pawn) || Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
			if (!Spec.Check(TEXT("Setup.Pawn"), bControlled, FString::Printf(TEXT("the owner of pawn %d controls it locally within 120 engine frames"), PawnIndex)))
			{
				return false;
			}
		}
		if (!Fixture.TickPhysicsFrames(SettleFrames))
		{
			return false;
		}
		MarkResims();
		return true;
	}

	/** Counts the resimulations of every world from here on. */
	void MarkResims()
	{
		ResimsAtMark.Reset();
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			ResimsAtMark.Add(Fixture.GetRecorder().NumResims(WorldIndex));
		}
	}

	/** The index of the first resimulation of a world after the mark. */
	int32 GetFirstResim(int32 WorldIndex) const
	{
		return ResimsAtMark.IsValidIndex(WorldIndex) ? ResimsAtMark[WorldIndex] : 0;
	}

	/** The resimulations a world ran since the mark. */
	int32 NumResims(int32 WorldIndex) const
	{
		return Fixture.GetRecorder().NumResims(WorldIndex) - GetFirstResim(WorldIndex);
	}

	/** True when a resimulation the world ran since the mark replayed the step of ServerFrame. */
	bool DidResimCover(int32 WorldIndex, int32 ServerFrame) const
	{
		const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
		for (int32 ResimIndex = GetFirstResim(WorldIndex); ResimIndex < Recorder.NumResims(WorldIndex); ++ResimIndex)
		{
			const FNetPhysResimRow Resim = Recorder.GetResim(WorldIndex, ResimIndex);
			if (Resim.StartServerFrame <= ServerFrame && Resim.StartServerFrame + Resim.NumSteps > ServerFrame)
			{
				return true;
			}
		}
		return false;
	}

	/** Has Act run in one world right before the tick in which that world simulates ServerFrame, as game code of that world would on its game thread. */
	void At(int32 WorldIndex, int32 ServerFrame, TFunction<void()> Act)
	{
		Actions.Add({ WorldIndex, ServerFrame, MoveTemp(Act), false });
	}

	/** Has Act run in every world, each right before the tick in which it simulates ServerFrame. */
	void AtInEveryWorld(int32 ServerFrame, TFunction<void(int32)> Act)
	{
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			Actions.Add({ WorldIndex, ServerFrame, [Act, WorldIndex]() { Act(WorldIndex); }, false });
		}
	}

	/** One engine frame at a time through the scenario, running the game code that is due before each. */
	void Tick(FNetPhysScenario& Scenario, int32 NumFrames)
	{
		for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
		{
			RunDueActions();
			Scenario.Tick(1);
		}
	}

	/** Ticks through the scenario until one world simulates ServerFrame next; false when it is past it or does not get there in 400 frames. */
	bool TickUntilUpcoming(FNetPhysScenario& Scenario, int32 WorldIndex, int32 ServerFrame)
	{
		for (int32 FrameIndex = 0; FrameIndex < 400 && Fixture.GetUpcomingServerFrame(WorldIndex) < ServerFrame; ++FrameIndex)
		{
			Tick(Scenario, 1);
		}
		return Fixture.GetUpcomingServerFrame(WorldIndex) == ServerFrame;
	}

	/** Game code that ran when its world was already past its frame: a script that asked for a frame too close. */
	int32 GetNumActionsRunLate() const
	{
		return NumActionsRunLate;
	}

	/** A server frame no world has simulated yet, LeadFrames after the frame the world furthest ahead simulates next. */
	int32 PickFutureServerFrame(int32 LeadFrames) const
	{
		int32 UpcomingServerFrame = 0;
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			UpcomingServerFrame = FMath::Max(UpcomingServerFrame, Fixture.GetUpcomingServerFrame(WorldIndex));
		}
		return UpcomingServerFrame + LeadFrames;
	}

	/** Judges the scenario against the ceilings table of the case. */
	void Judge(FNetPhysScenario& Scenario)
	{
		const TConstArrayView<FNetPhysScenarioCeiling> Ceilings = GameplayCeilings::Find(*CaseId);
		Check(TEXT("Ceilings"), Ceilings.Num() > 0, TEXT("the case has a ceilings table for this driver"));
		Scenario.Judge(*CaseId, Ceilings);
	}

private:
	struct FAction
	{
		int32 WorldIndex = INDEX_NONE;
		int32 ServerFrame = 0;
		TFunction<void()> Act;
		bool bDone = false;
	};

	void RunDueActions()
	{
		for (int32 ActionIndex = 0; ActionIndex < Actions.Num(); ++ActionIndex)
		{
			FAction& Action = Actions[ActionIndex];
			if (!Action.bDone && Fixture.GetUpcomingServerFrame(Action.WorldIndex) >= Action.ServerFrame)
			{
				Action.bDone = true;
				NumActionsRunLate += Fixture.GetUpcomingServerFrame(Action.WorldIndex) > Action.ServerFrame ? 1 : 0;
				/** Game code may give the scene more game code, which moves the entry it runs from. */
				const TFunction<void()> Act = Action.Act;
				Act();
			}
		}
	}

	FNetPhysSpecBase& Spec;
	FNetPhysFixture& Fixture;
	FString CaseId;
	TArray<FNetPhysBodyId> OwnedPawns;
	TArray<FAction> Actions;
	TArray<int32> ResimsAtMark;
	int32 NumActionsRunLate = 0;
};

} // namespace UE::NetPhysics::Tests::GameplayStand

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
