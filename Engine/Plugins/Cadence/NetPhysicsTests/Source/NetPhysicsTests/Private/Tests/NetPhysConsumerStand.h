// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "NetPhysRestRule.h"
#include "NetPhysTestConsumerTypes.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestRecorder.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** What the engine consumer cases share: the worlds by name, readings of the recorder's rows, and what a cluster union and a character are in a world. */
namespace UE::NetPhysics::Tests::ConsumerStand
{

inline constexpr int32 OwnerClient = 0;
inline constexpr int32 ObserverClient = 1;
inline constexpr int32 ServerWorld = 0;
inline constexpr int32 OwnerWorld = 1;
inline constexpr int32 ObserverWorld = 2;
inline constexpr int32 NumWorlds = 3;
/** How far from the server's a body may end on a client: by the rest rule in Resimulation, by the correction threshold where a client corrects it by its measured ping. */
inline double GetRestBoundCm(EPhysicsReplicationMode Mode, bool bPrediction = true)
{
	return (Mode == EPhysicsReplicationMode::Resimulation && bPrediction) ? RestRule::RestCm : RestRule::ThresholdCm;
}
/** More resimulations of one client per second than this, held over a phase, is a resimulation storm: a correction every tenth step at 30 steps a second. */
inline constexpr double StormResimsPerSecond = 3.0;

/** Where the centre of the character's capsule is when it stands on a surface at height 0: half its height and the gap the movement component keeps to the floor. */
inline constexpr double CharacterStandZ = 90.0;

inline const TCHAR* GetWorldName(int32 WorldIndex)
{
	static const TCHAR* const Names[] = { TEXT("Server"), TEXT("Owner"), TEXT("Observer") };
	return (WorldIndex >= 0 && WorldIndex < NumWorlds) ? Names[WorldIndex] : TEXT("World");
}

inline FString MakeId(const TCHAR* CaseId, const TCHAR* Suffix)
{
	return FString::Printf(TEXT("%s.%s"), CaseId, Suffix);
}

inline FString MakeKey(const TCHAR* Name, int32 WorldIndex)
{
	return FString::Printf(TEXT("%s.%s"), Name, GetWorldName(WorldIndex));
}

/** The newest row one world has of a body; false without one. */
inline bool FindLatestState(const FNetPhysRecorder& Recorder, int32 WorldIndex, FNetPhysBodyId Body, FNetPhysStateRow& OutRow)
{
	return Recorder.FindState(WorldIndex, Body.Index, Recorder.GetLatestServerFrame(WorldIndex, Body.Index), ENetPhysPass::Last, OutRow);
}

/** The largest distance in cm between a client's last belief of a body and the server's over the last NumFrames server frames the server simulated; negative when no frame was compared. */
inline double MeasureRestError(const FNetPhysRecorder& Recorder, int32 ClientWorldIndex, FNetPhysBodyId Body, int32 NumFrames = 10)
{
	const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);
	int32 NumCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(ClientWorldIndex, ServerWorld, Body.Index, LastFrame - NumFrames + 1, LastFrame, ENetPhysPass::Last, NumCompared);
	return NumCompared > 0 ? ErrorCm : -1.0;
}

/** The first server frame in the range from which one step changed the body's velocity by Change or more along Axis; INDEX_NONE without one. */
inline int32 FindVelocityChangeFrame(const FNetPhysRecorder& Recorder, int32 WorldIndex, FNetPhysBodyId Body, ENetPhysPass Pass, const FVector& Axis, double Change, int32 FromServerFrame, int32 ToServerFrame)
{
	for (int32 ServerFrame = FromServerFrame; ServerFrame < ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		FNetPhysStateRow NextRow;
		if (Recorder.FindState(WorldIndex, Body.Index, ServerFrame, Pass, Row) && Recorder.FindState(WorldIndex, Body.Index, ServerFrame + 1, Pass, NextRow))
		{
			if (FVector::DotProduct(NextRow.LinearVelocity - Row.LinearVelocity, Axis) >= Change)
			{
				return ServerFrame;
			}
		}
	}
	return INDEX_NONE;
}

inline const TCHAR* GetRigidStateName(ENetPhysRigidState State)
{
	switch (State)
	{
	case ENetPhysRigidState::Dynamic: return TEXT("Dynamic");
	case ENetPhysRigidState::Sleeping: return TEXT("Sleeping");
	case ENetPhysRigidState::Kinematic: return TEXT("Kinematic");
	case ENetPhysRigidState::Static: return TEXT("Static");
	default: return TEXT("None");
	}
}

/** One bit per child of a union: 1 << the index of a collection, 1 << (16 + the index) of a body. */
inline uint32 GetChildMask(const FNetPhysClusterUnionState& State)
{
	uint32 Mask = 0;
	for (int32 ChildIndex = 0; ChildIndex < State.Collections.Num(); ++ChildIndex)
	{
		Mask |= 1u << static_cast<uint32>(State.Collections[ChildIndex].Index);
	}
	for (int32 ChildIndex = 0; ChildIndex < State.Bodies.Num(); ++ChildIndex)
	{
		Mask |= 1u << static_cast<uint32>(16 + State.Bodies[ChildIndex].Index);
	}
	return Mask;
}

/** One bit per piece of a collection that left the cluster it was built in. */
inline uint32 GetReleasedMask(const FNetPhysCollectionState& State)
{
	uint32 Mask = 0;
	for (int32 PieceIndex = 0; PieceIndex < State.Pieces.Num() && PieceIndex < 30; ++PieceIndex)
	{
		Mask |= State.Pieces[PieceIndex].bReleased ? (1u << static_cast<uint32>(PieceIndex)) : 0u;
	}
	return Mask;
}

/** How far the furthest piece of one reading of a collection is from the same piece in another, in cm; a large number when the two cannot be compared. */
inline double MeasurePieceError(const FNetPhysCollectionState& Left, const FNetPhysCollectionState& Right)
{
	if (!Left.bExists || !Right.bExists || Left.Pieces.Num() != Right.Pieces.Num() || Left.Pieces.Num() == 0)
	{
		return 1.0e9;
	}
	double MaxError = 0.0;
	for (int32 PieceIndex = 0; PieceIndex < Left.Pieces.Num(); ++PieceIndex)
	{
		MaxError = FMath::Max(MaxError, FVector::Dist(Left.Pieces[PieceIndex].Transform.GetLocation(), Right.Pieces[PieceIndex].Transform.GetLocation()));
	}
	return MaxError;
}

/** The middle of the pieces of a collection as one world shows them. */
inline FVector GetPieceCentre(const FNetPhysCollectionState& State)
{
	FVector Sum = FVector::ZeroVector;
	for (int32 PieceIndex = 0; PieceIndex < State.Pieces.Num(); ++PieceIndex)
	{
		Sum += State.Pieces[PieceIndex].Transform.GetLocation();
	}
	return State.Pieces.Num() > 0 ? Sum / State.Pieces.Num() : Sum;
}

/** How a rider moved against what carries it, over the samples a case took of both in one world. */
struct FRide
{
	/** The farthest the rider got from its first place on the carrier along the floor, and off its first height over it, in cm. */
	double MaxSlipCm = 0.0;
	double MaxLiftCm = 0.0;
	int32 NumSamples = 0;
	FVector FirstOffset = FVector::ZeroVector;

	void AddSample(const FVector& RiderPosition, const FVector& CarrierPosition)
	{
		const FVector Offset = RiderPosition - CarrierPosition;
		if (NumSamples == 0)
		{
			FirstOffset = Offset;
		}
		++NumSamples;
		MaxSlipCm = FMath::Max(MaxSlipCm, FVector::Dist2D(Offset, FirstOffset));
		MaxLiftCm = FMath::Max(MaxLiftCm, FMath::Abs(Offset.Z - FirstOffset.Z));
	}
};

/** Counts the resimulations of owner and observer stage by stage: a storm is judged over a stage, not over a whole case with its quiet tail. */
struct FStormWatch
{
	TArray<FString> Names;
	TArray<int32> NumOwnerResims;
	TArray<int32> NumObserverResims;
	/** Resimulations per second of the stage, taken over a second at least. */
	TArray<double> OwnerRates;
	TArray<double> ObserverRates;
	double WorstRate = 0.0;

	/** Opens the first stage. */
	void Begin(const FNetPhysFixture& Fixture)
	{
		StageStartEngineFrame = Fixture.GetEngineFrame();
		StageStartOwnerResims = Fixture.GetRecorder().NumResims(OwnerWorld);
		StageStartObserverResims = Fixture.GetRecorder().NumResims(ObserverWorld);
	}

	/** Closes the open stage under Name and opens the next. */
	void EndStage(const FNetPhysFixture& Fixture, const TCHAR* Name)
	{
		const double Seconds = FMath::Max(1.0, (Fixture.GetEngineFrame() - StageStartEngineFrame) * static_cast<double>(Fixture.GetStepSeconds()));
		const int32 NumOwner = Fixture.GetRecorder().NumResims(OwnerWorld) - StageStartOwnerResims;
		const int32 NumObserver = Fixture.GetRecorder().NumResims(ObserverWorld) - StageStartObserverResims;
		Names.Add(Name);
		NumOwnerResims.Add(NumOwner);
		NumObserverResims.Add(NumObserver);
		OwnerRates.Add(NumOwner / Seconds);
		ObserverRates.Add(NumObserver / Seconds);
		WorstRate = FMath::Max3(WorstRate, NumOwner / Seconds, NumObserver / Seconds);
		Begin(Fixture);
	}

	/** "ride 0 and 1, walk 2 and 3": the resimulations of owner and observer per stage. */
	FString Describe() const
	{
		FString Text;
		for (int32 StageIndex = 0; StageIndex < Names.Num(); ++StageIndex)
		{
			Text += FString::Printf(TEXT("%s%s %d and %d (%.1f and %.1f per second)"), StageIndex > 0 ? TEXT(", ") : TEXT(""), *Names[StageIndex], NumOwnerResims[StageIndex], NumObserverResims[StageIndex], OwnerRates[StageIndex], ObserverRates[StageIndex]);
		}
		return Text;
	}

private:
	int32 StageStartEngineFrame = 0;
	int32 StageStartOwnerResims = 0;
	int32 StageStartObserverResims = 0;
};

} // namespace UE::NetPhysics::Tests::ConsumerStand

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
