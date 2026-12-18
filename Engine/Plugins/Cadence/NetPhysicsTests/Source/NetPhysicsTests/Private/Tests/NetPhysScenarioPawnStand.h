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
#include "NetPhysNpcRows.h"
#include "NetPhysRestRule.h"
#include "NetPhysScenarioPawnCeilings.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** What the pawn scenarios share: the set-up of a scene with pawns of one data model, what every world drew frame by frame, and readings of the recorder's rows. */
namespace UE::NetPhysics::Tests::PawnStand
{

inline constexpr int32 OwnerClient = 0;
inline constexpr int32 ObserverClient = 1;
inline constexpr int32 NumSettleFrames = 30;
/** The centre of a 100 cm cube dropped from 1 cm above a surface at height 0. */
inline constexpr double RestZ = 51.0;
/** The time the tick offset keeps a client ahead of the server beyond its lag, np2.TickOffsetBufferTime as the fixture pins it. */
inline constexpr double TickOffsetBufferSeconds = 0.090;

inline FString MakeId(const FString& CaseId, const TCHAR* Suffix)
{
	return FString::Printf(TEXT("%s.%s"), *CaseId, Suffix);
}

/** "SC-PWN-05b" on the legacy model and "SC-PWN-05bp" on the payload model: the model is part of the case id, so one model of a scene can be pending alone. */
inline FString MakeCaseId(const TCHAR* RowAndVariant, ENetPhysPawnModel Model)
{
	return FString::Printf(TEXT("%s%s"), RowAndVariant, NpcRows::GetIdSuffix(Model));
}

inline FString MakeCaseName(const FString& CaseId, const TCHAR* Title, ENetPhysPawnModel Model)
{
	return FString::Printf(TEXT("%s %s, %s"), *CaseId, Title, NpcRows::GetName(Model));
}

inline TConstArrayView<ENetPhysPawnModel> GetModels()
{
	static const ENetPhysPawnModel Models[] = { ENetPhysPawnModel::Legacy, ENetPhysPawnModel::Payload };
	return Models;
}

inline FNetPhysPawnParams MakePawnParams(ENetPhysPawnModel Model, const FVector& Location, int32 InOwnerClient)
{
	FNetPhysPawnParams Params;
	Params.Model = Model;
	Params.Location = Location;
	Params.OwnerClient = InOwnerClient;
	return Params;
}

/** Sets the fixture up, with a floor whose top is at height 0 when the scene has one; false when the fixture could not run the case. */
inline bool SetUpScene(FNetPhysSpecBase& Spec, const FNetPhysFixtureOptions& Options, bool bWithFloor = true)
{
	if (!Spec.Fixture.SetUp(Spec, Options))
	{
		return false;
	}
	if (bWithFloor)
	{
		Spec.Fixture.GetHost().SpawnFloor(0.0f);
	}
	return true;
}

/** Ticks until every client is synced, every body is in every world and every pawn of OwnedPawns is controlled by its owner, then lets the scene settle. */
inline bool FinishSetUp(FNetPhysSpecBase& Spec, TConstArrayView<FNetPhysBodyId> OwnedPawns, int32 SettleFrames = NumSettleFrames)
{
	FNetPhysFixture& Fixture = Spec.Fixture;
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
		const bool bControlled = Fixture.GetHost().IsPawnControlledByOwner(Pawn) || Fixture.TickUntil([&Fixture, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
		if (!Spec.Check(TEXT("Setup.Pawn"), bControlled, FString::Printf(TEXT("the owner of pawn %d controls it locally within 120 engine frames"), PawnIndex)))
		{
			return false;
		}
	}
	return Fixture.TickPhysicsFrames(SettleFrames);
}

/** What the game thread of every world drew of the traced bodies after each engine frame the scene ticked. */
class FDrawnTrace
{
public:
	/** Returns the index the body is read by. */
	int32 Track(FNetPhysBodyId Body)
	{
		return Bodies.Add(Body);
	}

	void Sample(FNetPhysFixture& Fixture)
	{
		NumWorlds = Fixture.NumWorlds();
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
		{
			for (int32 TracedIndex = 0; TracedIndex < Bodies.Num(); ++TracedIndex)
			{
				FNetPhysRenderedPose Pose;
				const bool bDrawn = Fixture.GetHost().GetRenderedPose(Bodies[TracedIndex], WorldIndex, Pose);
				Positions.Add(Pose.Position);
				Valid.Add(bDrawn);
			}
		}
		++NumSamples;
	}

	int32 Num() const
	{
		return NumSamples;
	}

	/** False for a sample in which the world did not have the body. */
	bool GetPosition(int32 SampleIndex, int32 WorldIndex, int32 TracedIndex, FVector& OutPosition) const
	{
		const int32 Index = (SampleIndex * NumWorlds + WorldIndex) * Bodies.Num() + TracedIndex;
		if (SampleIndex < 0 || SampleIndex >= NumSamples || !Valid.IsValidIndex(Index) || !Valid[Index])
		{
			return false;
		}
		OutPosition = Positions[Index];
		return true;
	}

	/** The first sample from FirstSample on in which the world drew the body DistanceCm or more from Rest, measured along the floor; INDEX_NONE without one. */
	int32 FindFirstMove(int32 WorldIndex, int32 TracedIndex, const FVector& Rest, double DistanceCm, int32 FirstSample) const
	{
		for (int32 SampleIndex = FirstSample; SampleIndex < NumSamples; ++SampleIndex)
		{
			FVector Position;
			if (GetPosition(SampleIndex, WorldIndex, TracedIndex, Position) && FVector::Dist2D(Position, Rest) >= DistanceCm)
			{
				return SampleIndex;
			}
		}
		return INDEX_NONE;
	}

	/** The standard deviation of the speed the world drew the body with from sample to sample over [FirstSample, EndSample), in cm/s; negative without two samples in a row. */
	double MeasureSpeedSpread(int32 WorldIndex, int32 TracedIndex, int32 FirstSample, int32 EndSample, double FrameSeconds) const
	{
		TArray<double> Speeds;
		for (int32 SampleIndex = FirstSample + 1; SampleIndex < EndSample; ++SampleIndex)
		{
			FVector Previous;
			FVector Current;
			if (GetPosition(SampleIndex - 1, WorldIndex, TracedIndex, Previous) && GetPosition(SampleIndex, WorldIndex, TracedIndex, Current) && FrameSeconds > 0.0)
			{
				Speeds.Add(FVector::Dist(Previous, Current) / FrameSeconds);
			}
		}
		const int32 NumSpeeds = Speeds.Num();
		if (NumSpeeds == 0)
		{
			return -1.0;
		}
		double MeanSpeed = 0.0;
		for (int32 SpeedIndex = 0; SpeedIndex < NumSpeeds; ++SpeedIndex)
		{
			MeanSpeed += Speeds[SpeedIndex] / NumSpeeds;
		}
		double Variance = 0.0;
		for (int32 SpeedIndex = 0; SpeedIndex < NumSpeeds; ++SpeedIndex)
		{
			Variance += FMath::Square(Speeds[SpeedIndex] - MeanSpeed) / NumSpeeds;
		}
		return FMath::Sqrt(Variance);
	}

	/** How often the world drew the body DistanceCm or more from where it drew it one sample before, over [FirstSample, EndSample). */
	int32 CountJumps(int32 WorldIndex, int32 TracedIndex, int32 FirstSample, int32 EndSample, double DistanceCm) const
	{
		int32 NumJumps = 0;
		for (int32 SampleIndex = FMath::Max(FirstSample, 1); SampleIndex < EndSample; ++SampleIndex)
		{
			FVector Previous;
			FVector Current;
			if (GetPosition(SampleIndex - 1, WorldIndex, TracedIndex, Previous) && GetPosition(SampleIndex, WorldIndex, TracedIndex, Current) && FVector::Dist(Previous, Current) >= DistanceCm)
			{
				++NumJumps;
			}
		}
		return NumJumps;
	}

	/** The two largest distances the world drew the body from where it drew it one sample before, in cm. */
	void MeasureLargestSteps(int32 WorldIndex, int32 TracedIndex, double& OutLargestCm, double& OutSecondCm) const
	{
		OutLargestCm = 0.0;
		OutSecondCm = 0.0;
		for (int32 SampleIndex = 1; SampleIndex < NumSamples; ++SampleIndex)
		{
			FVector Previous;
			FVector Current;
			if (GetPosition(SampleIndex - 1, WorldIndex, TracedIndex, Previous) && GetPosition(SampleIndex, WorldIndex, TracedIndex, Current))
			{
				const double StepCm = FVector::Dist(Previous, Current);
				OutSecondCm = FMath::Max(OutSecondCm, FMath::Min(OutLargestCm, StepCm));
				OutLargestCm = FMath::Max(OutLargestCm, StepCm);
			}
		}
	}

private:
	TArray<FNetPhysBodyId> Bodies;
	/** Indexed by sample, then by world, then by traced body. */
	TArray<FVector> Positions;
	TArray<bool> Valid;
	int32 NumWorlds = 0;
	int32 NumSamples = 0;
};

/** Ticks the scene through the scenario and samples what every world drew after each frame. */
inline void Tick(FNetPhysScenario& Scenario, FDrawnTrace& Trace, FNetPhysFixture& Fixture, int32 NumEngineFrames)
{
	for (int32 FrameIndex = 0; FrameIndex < NumEngineFrames; ++FrameIndex)
	{
		Scenario.Tick(1);
		Trace.Sample(Fixture);
	}
}

/** The newest row one world has of a body; false without one. */
inline bool FindLatestState(const FNetPhysRecorder& Recorder, int32 WorldIndex, FNetPhysBodyId Body, FNetPhysStateRow& OutRow)
{
	return Recorder.FindState(WorldIndex, Body.Index, Recorder.GetLatestServerFrame(WorldIndex, Body.Index), ENetPhysPass::Last, OutRow);
}

/** The first server frame in the range on which one world had the body DistanceCm or more from Rest, measured along the floor; INDEX_NONE without one. */
inline int32 FindFirstMoveFrame(const FNetPhysRecorder& Recorder, int32 WorldIndex, FNetPhysBodyId Body, ENetPhysPass Pass, const FVector& Rest, double DistanceCm, int32 FromServerFrame, int32 ToServerFrame)
{
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindState(WorldIndex, Body.Index, ServerFrame, Pass, Row) && FVector::Dist2D(Row.Position, Rest) >= DistanceCm)
		{
			return ServerFrame;
		}
	}
	return INDEX_NONE;
}

/** The first server frame in the range from which one step changed the body's velocity along Axis by Change or more in the direction of its sign; INDEX_NONE without one. */
inline int32 FindVelocityChangeFrame(const FNetPhysRecorder& Recorder, int32 WorldIndex, FNetPhysBodyId Body, ENetPhysPass Pass, const FVector& Axis, double Change, int32 FromServerFrame, int32 ToServerFrame)
{
	for (int32 ServerFrame = FromServerFrame; ServerFrame < ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		FNetPhysStateRow NextRow;
		if (Recorder.FindState(WorldIndex, Body.Index, ServerFrame, Pass, Row) && Recorder.FindState(WorldIndex, Body.Index, ServerFrame + 1, Pass, NextRow))
		{
			const double Delta = FVector::DotProduct(NextRow.LinearVelocity - Row.LinearVelocity, Axis);
			if ((Change > 0.0 && Delta >= Change) || (Change < 0.0 && Delta <= Change))
			{
				return ServerFrame;
			}
		}
	}
	return INDEX_NONE;
}

/** Judges the scenario against the ceilings table of the case. */
inline void Judge(FNetPhysSpecBase& Spec, FNetPhysScenario& Scenario, const FString& CaseId)
{
	const TConstArrayView<FNetPhysScenarioCeiling> Ceilings = PawnCeilings::Find(*CaseId);
	Spec.Check(*MakeId(CaseId, TEXT("Ceilings")), Ceilings.Num() > 0, TEXT("the case has a ceilings table for this driver"));
	Scenario.Judge(*CaseId, Ceilings);
}

/** How far a rider is from where it stood on a platform, in the platform's own frame, over the rows of one world. */
struct FRide
{
	/** The farthest the rider's centre got from its first place on the platform, along the platform's surface, in cm. */
	double MaxSlipCm = 0.0;
	/** The farthest the rider's centre got above and below its first height over the platform, in cm. */
	double MaxRiseCm = 0.0;
	double MaxDropCm = 0.0;
	/** The farthest the rider's centre got from the platform's centre along either side of the platform, in cm. */
	double MaxReachCm = 0.0;
	int32 NumFrames = 0;
};

/** Reads a ride from the rows one world has last of rider and platform on the server frames [FromServerFrame, ToServerFrame]. */
inline FRide MeasureRide(const FNetPhysRecorder& Recorder, int32 WorldIndex, FNetPhysBodyId Rider, FNetPhysBodyId Platform, int32 FromServerFrame, int32 ToServerFrame)
{
	FRide Ride;
	FVector FirstLocal = FVector::ZeroVector;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow RiderRow;
		FNetPhysStateRow PlatformRow;
		if (!Recorder.FindState(WorldIndex, Rider.Index, ServerFrame, ENetPhysPass::Last, RiderRow) || !Recorder.FindState(WorldIndex, Platform.Index, ServerFrame, ENetPhysPass::Last, PlatformRow))
		{
			continue;
		}
		const FVector Local = PlatformRow.Rotation.UnrotateVector(RiderRow.Position - PlatformRow.Position);
		if (Ride.NumFrames == 0)
		{
			FirstLocal = Local;
		}
		++Ride.NumFrames;
		Ride.MaxSlipCm = FMath::Max(Ride.MaxSlipCm, FVector::Dist2D(Local, FirstLocal));
		Ride.MaxRiseCm = FMath::Max(Ride.MaxRiseCm, Local.Z - FirstLocal.Z);
		Ride.MaxDropCm = FMath::Max(Ride.MaxDropCm, FirstLocal.Z - Local.Z);
		Ride.MaxReachCm = FMath::Max3(Ride.MaxReachCm, FMath::Abs(Local.X), FMath::Abs(Local.Y));
	}
	return Ride;
}

/** The farthest a client's rows of a body, of every pass, are from the server's row of the same server frame, in cm and degrees, from FromServerFrame on. */
inline void MeasurePoseDifference(const FNetPhysRecorder& Recorder, int32 ClientWorldIndex, FNetPhysBodyId Body, int32 FromServerFrame, int32 NumClientPasses, double& OutMaxCm, double& OutMaxDegrees, int32& OutNumRowsCompared)
{
	OutMaxCm = 0.0;
	OutMaxDegrees = 0.0;
	OutNumRowsCompared = 0;
	const int32 LastServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= LastServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow ServerRow;
		if (!Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, ServerFrame, ENetPhysPass::Last, ServerRow))
		{
			continue;
		}
		for (int32 Pass = 0; Pass <= NumClientPasses; ++Pass)
		{
			FNetPhysStateRow ClientRow;
			if (Recorder.FindStateInPass(ClientWorldIndex, Body.Index, ServerFrame, Pass, ClientRow))
			{
				++OutNumRowsCompared;
				OutMaxCm = FMath::Max(OutMaxCm, FVector::Dist(ClientRow.Position, ServerRow.Position));
				/** From the vector part of the rotation between the two: the angle between two nearly equal rotations is lost in the scalar part. */
				const FQuat Difference = ClientRow.Rotation.Inverse() * ServerRow.Rotation;
				OutMaxDegrees = FMath::Max(OutMaxDegrees, FMath::RadiansToDegrees(2.0 * FMath::Asin(FMath::Min(1.0, FVector(Difference.X, Difference.Y, Difference.Z).Size()))));
			}
		}
	}
}

} // namespace UE::NetPhysics::Tests::PawnStand

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
