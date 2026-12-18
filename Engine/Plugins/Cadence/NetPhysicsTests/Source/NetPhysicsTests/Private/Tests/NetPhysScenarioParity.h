// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/IntPoint.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "NetPhysTestChecks.h"
#include "NetPhysTestDriver.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"
#include "UObject/NameTypes.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Row SC-PAR-01: one scene run under Stock and again under another driver, and the server's rows of the two runs compared. */
namespace UE::NetPhysics::Tests::ScenarioParity
{

/** How far back from the last server frame the rows of a run are read. */
inline constexpr int32 NumFramesRead = 600;
/** The lead of the owner over the server belongs to the driver, so a script may reach the server a few frames apart. */
inline constexpr int32 MaxFrameShift = 15;

inline bool IsComparedDriver(const FNetPhysCaseContext& Context)
{
	return Context.Driver != GetStockDriverName();
}

inline FNetPhysCaseContext MakeReferenceContext(const FNetPhysCaseContext& Context)
{
	FNetPhysCaseContext Reference = Context;
	Reference.Driver = GetStockDriverName();
	return Reference;
}

/** The server's rows of every body of the scene that is up; TrackedIndex is the body and Frame counts back from the last frame recorded (0 and below). */
inline TArray<FNetPhysScenarioTrajectoryRow> ReadServerRows(FNetPhysFixture& Fixture)
{
	TArray<FNetPhysScenarioTrajectoryRow> Rows;
	if (Fixture.GetServerWorld() == nullptr || !Fixture.HasHost())
	{
		return Rows;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumBodies = Fixture.GetHost().NumBodies();
	int32 LastServerFrame = INDEX_NONE;
	for (int32 BodyIndex = 0; BodyIndex < NumBodies; ++BodyIndex)
	{
		LastServerFrame = FMath::Max(LastServerFrame, Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, BodyIndex));
	}
	for (int32 BodyIndex = 0; BodyIndex < NumBodies; ++BodyIndex)
	{
		for (int32 ServerFrame = FMath::Max(0, LastServerFrame - NumFramesRead + 1); ServerFrame <= LastServerFrame; ++ServerFrame)
		{
			FNetPhysStateRow Row;
			if (Recorder.FindState(FNetPhysFixture::ServerWorldIndex, BodyIndex, ServerFrame, ENetPhysPass::Last, Row))
			{
				Rows.Add({ BodyIndex, ServerFrame - LastServerFrame, Row.Position });
			}
		}
	}
	return Rows;
}

struct FComparison
{
	int32 FrameShift = 0;
	int32 NumRowsCompared = 0;
	int32 NumRowsMissing = 0;
	double MaxDistanceCm = 0.0;
	/** The row of the reference run that is farthest from its row of the driven run, and by how much along each axis. */
	int32 WorstBody = INDEX_NONE;
	int32 WorstFrame = 0;
	FVector WorstDelta = FVector::ZeroVector;
};

/** The first and the last frame a run has a row of one body for. */
struct FBodyFrames
{
	int32 First = MAX_int32;
	int32 Last = MIN_int32;
};

inline TMap<int32, FBodyFrames> ReadBodyFrames(TConstArrayView<FNetPhysScenarioTrajectoryRow> Rows)
{
	TMap<int32, FBodyFrames> Frames;
	for (int32 RowIndex = 0; RowIndex < Rows.Num(); ++RowIndex)
	{
		FBodyFrames& BodyFrames = Frames.FindOrAdd(Rows[RowIndex].TrackedIndex);
		BodyFrames.First = FMath::Min(BodyFrames.First, Rows[RowIndex].Frame);
		BodyFrames.Last = FMath::Max(BodyFrames.Last, Rows[RowIndex].Frame);
	}
	return Frames;
}

/** The two runs of a scene, and the frames each has every body for. */
struct FRuns
{
	TConstArrayView<FNetPhysScenarioTrajectoryRow> Reference;
	TMap<FIntPoint, FVector> DrivenPositions;
	TMap<int32, FBodyFrames> ReferenceFrames;
	TMap<int32, FBodyFrames> DrivenFrames;
};

inline FRuns MakeRuns(TConstArrayView<FNetPhysScenarioTrajectoryRow> Reference, TConstArrayView<FNetPhysScenarioTrajectoryRow> Driven)
{
	FRuns Runs;
	Runs.Reference = Reference;
	Runs.DrivenPositions.Reserve(Driven.Num());
	for (int32 RowIndex = 0; RowIndex < Driven.Num(); ++RowIndex)
	{
		Runs.DrivenPositions.Add(FIntPoint(Driven[RowIndex].TrackedIndex, Driven[RowIndex].Frame), Driven[RowIndex].Position);
	}
	Runs.ReferenceFrames = ReadBodyFrames(Reference);
	Runs.DrivenFrames = ReadBodyFrames(Driven);
	return Runs;
}

/** Compares every row of the reference run that is MaxFrameShift frames inside the frames both runs have its body for with the row of the driven run FrameShift frames later. */
inline FComparison CompareAtShift(const FRuns& Runs, int32 FrameShift)
{
	FComparison Comparison;
	Comparison.FrameShift = FrameShift;
	for (int32 RowIndex = 0; RowIndex < Runs.Reference.Num(); ++RowIndex)
	{
		const FNetPhysScenarioTrajectoryRow& Row = Runs.Reference[RowIndex];
		const FBodyFrames ReferenceFrames = Runs.ReferenceFrames.FindRef(Row.TrackedIndex);
		const FBodyFrames* DrivenFrames = Runs.DrivenFrames.Find(Row.TrackedIndex);
		if (DrivenFrames == nullptr)
		{
			++Comparison.NumRowsMissing;
			continue;
		}
		if (Row.Frame < FMath::Max(ReferenceFrames.First, DrivenFrames->First) + MaxFrameShift || Row.Frame > FMath::Min(ReferenceFrames.Last, DrivenFrames->Last) - MaxFrameShift)
		{
			continue;
		}
		if (const FVector* DrivenPosition = Runs.DrivenPositions.Find(FIntPoint(Row.TrackedIndex, Row.Frame + FrameShift)))
		{
			++Comparison.NumRowsCompared;
			const double DistanceCm = FVector::Dist(Row.Position, *DrivenPosition);
			if (DistanceCm > Comparison.MaxDistanceCm)
			{
				Comparison.MaxDistanceCm = DistanceCm;
				Comparison.WorstBody = Row.TrackedIndex;
				Comparison.WorstFrame = Row.Frame;
				Comparison.WorstDelta = *DrivenPosition - Row.Position;
			}
		}
		else
		{
			++Comparison.NumRowsMissing;
		}
	}
	return Comparison;
}

/** What CheckSameServerRows measured, for the case to log: the comparison at the frame shift that fits best and the one on the same frames. */
struct FParity
{
	FComparison Best;
	FComparison Unshifted;
};

/** Checks Id.Rows and Id.Same: the run under the case's driver has the server rows of the run under Stock, bit for bit, at the frame shift that fits best. */
inline FParity CheckSameServerRows(INetPhysChecks& Checks, const FString& CaseId, FName Driver, TConstArrayView<FNetPhysScenarioTrajectoryRow> Reference, TConstArrayView<FNetPhysScenarioTrajectoryRow> Driven)
{
	const FRuns Runs = MakeRuns(Reference, Driven);
	FParity Parity;
	Parity.Unshifted = CompareAtShift(Runs, 0);
	Parity.Best = Parity.Unshifted;
	for (int32 Distance = 1; Distance <= MaxFrameShift; ++Distance)
	{
		for (int32 Sign = -1; Sign <= 1; Sign += 2)
		{
			const FComparison Shifted = CompareAtShift(Runs, Sign * Distance);
			if (Shifted.NumRowsMissing < Parity.Best.NumRowsMissing || (Shifted.NumRowsMissing == Parity.Best.NumRowsMissing && Shifted.MaxDistanceCm < Parity.Best.MaxDistanceCm))
			{
				Parity.Best = Shifted;
			}
		}
	}
	if (!Checks.Check(*FString::Printf(TEXT("%s.Rows"), *CaseId), Parity.Best.NumRowsCompared > 0 && Parity.Best.NumRowsMissing == 0,
		FString::Printf(TEXT("of the server rows under Stock (%d read) %d have a row of the same body under %s (%d read) and %d have none"), Reference.Num(), Parity.Best.NumRowsCompared, *Driver.ToString(), Driven.Num(), Parity.Best.NumRowsMissing)))
	{
		return Parity;
	}
	Checks.Check(*FString::Printf(TEXT("%s.Same"), *CaseId), Parity.Best.MaxDistanceCm == 0.0,
		FString::Printf(TEXT("the server's bodies under %s are at most %.6f cm from where they are under Stock over %d rows, with the rows of %s taken %d frames later (%.6f cm on the same frames); the farthest is body %d, %d frames before the end, by (%.6f, %.6f, %.6f) cm; the same trajectories expected, bit for bit"),
			*Driver.ToString(), Parity.Best.MaxDistanceCm, Parity.Best.NumRowsCompared, *Driver.ToString(), Parity.Best.FrameShift, Parity.Unshifted.MaxDistanceCm, Parity.Best.WorstBody, -Parity.Best.WorstFrame, Parity.Best.WorstDelta.X, Parity.Best.WorstDelta.Y, Parity.Best.WorstDelta.Z));
	return Parity;
}

} // namespace UE::NetPhysics::Tests::ScenarioParity

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
