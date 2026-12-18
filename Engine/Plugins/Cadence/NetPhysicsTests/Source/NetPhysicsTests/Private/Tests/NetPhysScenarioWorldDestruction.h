// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/NumericLimits.h"
#include "Math/Quat.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "NetPhysScenarioWorldStand.h"
#include "NetPhysTestChecks.h"
#include "NetPhysTestFixture.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * The geometry collection of a destruction stand and its own oracle: a collection replicates through its component, so the
 * recorder and the replication status say nothing about it, and what every machine's game thread shows of it is compared.
 */
namespace UE::NetPhysics::Tests::WorldStand
{

/** One bit per piece that left the cluster it was built in. */
inline uint32 GetReleasedMask(const FNetPhysCollectionState& State)
{
	uint32 Mask = 0;
	for (int32 PieceIndex = 0; PieceIndex < State.Pieces.Num() && PieceIndex < 32; ++PieceIndex)
	{
		Mask |= State.Pieces[PieceIndex].bReleased ? (1u << PieceIndex) : 0u;
	}
	return Mask;
}

/** One bit per released piece that takes part in the simulation, on its own or in a cluster a break left behind. */
inline uint32 GetActiveMask(const FNetPhysCollectionState& State)
{
	uint32 Mask = 0;
	for (int32 PieceIndex = 0; PieceIndex < State.Pieces.Num() && PieceIndex < 32; ++PieceIndex)
	{
		Mask |= State.Pieces[PieceIndex].bActive ? (1u << PieceIndex) : 0u;
	}
	return Mask;
}

/** One bit per piece that is part of a cluster a break left behind. */
inline uint32 GetInternalClusterMask(const FNetPhysCollectionState& State)
{
	uint32 Mask = 0;
	for (int32 PieceIndex = 0; PieceIndex < State.Pieces.Num() && PieceIndex < 32; ++PieceIndex)
	{
		Mask |= State.Pieces[PieceIndex].bInInternalCluster ? (1u << PieceIndex) : 0u;
	}
	return Mask;
}

/** How far the pieces of one reading of a collection are from those of another. */
struct FCollectionDifference
{
	double PositionCm = TNumericLimits<double>::Max();
	double AngleDegrees = TNumericLimits<double>::Max();
	double RootPositionCm = TNumericLimits<double>::Max();
	double RootAngleDegrees = TNumericLimits<double>::Max();
	bool bCompared = false;
};

inline FCollectionDifference MeasureDifference(const FNetPhysCollectionState& Left, const FNetPhysCollectionState& Right)
{
	FCollectionDifference Difference;
	if (!Left.bExists || !Right.bExists || Left.Pieces.Num() != Right.Pieces.Num() || Left.Pieces.Num() == 0)
	{
		return Difference;
	}
	Difference.PositionCm = 0.0;
	Difference.AngleDegrees = 0.0;
	for (int32 PieceIndex = 0; PieceIndex < Left.Pieces.Num(); ++PieceIndex)
	{
		const FTransform& LeftTransform = Left.Pieces[PieceIndex].Transform;
		const FTransform& RightTransform = Right.Pieces[PieceIndex].Transform;
		Difference.PositionCm = FMath::Max(Difference.PositionCm, FVector::Dist(LeftTransform.GetLocation(), RightTransform.GetLocation()));
		Difference.AngleDegrees = FMath::Max(Difference.AngleDegrees, FMath::RadiansToDegrees(LeftTransform.GetRotation().AngularDistance(RightTransform.GetRotation())));
	}
	Difference.RootPositionCm = FVector::Dist(Left.RootTransform.GetLocation(), Right.RootTransform.GetLocation());
	Difference.RootAngleDegrees = FMath::RadiansToDegrees(Left.RootTransform.GetRotation().AngularDistance(Right.RootTransform.GetRotation()));
	Difference.bCompared = true;
	return Difference;
}

class FDestructionStand
{
public:
	FDestructionStand(FWorldStand& InStand, FNetPhysFixture& InFixture)
		: Stand(InStand)
		, Fixture(InFixture)
	{
	}

	/** A piece moving less than this over ten frames counts as at rest: 1 cm/s and 2 degrees per second, the rest speeds of the stands with plain bodies. */
	static constexpr double RestDriftCm = 0.34;
	static constexpr double RestDriftDegrees = 0.67;
	static constexpr int32 NumRestFrames = 10;

	/** Four cubes of 50 cm in a row along X whose centre is at Location; at height 25 the row rests on the stand's floor. */
	static FNetPhysCollectionParams MakeParams(const FVector& Location)
	{
		FNetPhysCollectionParams Params;
		Params.Location = Location;
		return Params;
	}

	/** Spawns the stand's collection, its actor in the stand's mode on every machine. */
	FNetPhysCollectionId Spawn(FNetPhysCollectionParams Params)
	{
		Params.Mode = Stand.GetMode();
		NumPieces = Params.NumPieces;
		Collection = Fixture.GetHost().SpawnCollection(Params);
		return Collection;
	}

	FNetPhysCollectionId GetCollection() const
	{
		return Collection;
	}

	FNetPhysCollectionState Read(int32 WorldIndex) const
	{
		return Fixture.GetHost().GetCollectionState(Collection, WorldIndex);
	}

	static const TCHAR* GetWorldName(int32 WorldIndex)
	{
		return WorldIndex == FNetPhysFixture::ServerWorldIndex ? TEXT("Server") : FWorldStand::GetClientName(WorldIndex - 1);
	}

	/** Check 1: within 120 frames every world has the collection with its physics state, unbroken, no piece released. */
	bool WaitUntilIntactEverywhere()
	{
		const bool bEverywhere = Collection.IsValid() && Fixture.TickUntil([this]() { return CountWorldsWithCollection() == Fixture.NumWorlds(); }, 120) && Fixture.TickPhysicsFrames(5);
		int32 NumIntact = 0;
		FString FirstFailure;
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			const FNetPhysCollectionState State = Read(WorldIndex);
			const bool bIntact = State.bExists && State.bHasPhysicsState && State.Pieces.Num() == NumPieces && !State.bRootBroken && State.NumReleased() == 0;
			NumIntact += bIntact ? 1 : 0;
			if (!bIntact && FirstFailure.IsEmpty())
			{
				FirstFailure = FString::Printf(TEXT(" (first: %s: exists %d, physics state %d, %d pieces, root broken %d, %d pieces released)"), GetWorldName(WorldIndex),
					State.bExists ? 1 : 0, State.bHasPhysicsState ? 1 : 0, State.Pieces.Num(), State.bRootBroken ? 1 : 0, State.NumReleased());
			}
		}
		return Stand.Check(TEXT("1"), bEverywhere && NumIntact == Fixture.NumWorlds(),
			FString::Printf(TEXT("%d of %d worlds have the collection of %d pieces with its physics state, unbroken and no piece released (all expected)%s"), NumIntact, Fixture.NumWorlds(), NumPieces, *FirstFailure));
	}

	/** Reports what every world shows of the collection under a tag: the flags, the counts, and where the server has the root and the pieces. */
	void LogStates(const TCHAR* Tag)
	{
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			const FNetPhysCollectionState State = Read(WorldIndex);
			const FString Prefix = FString::Printf(TEXT("%s.%s"), Tag, GetWorldName(WorldIndex));
			Stand.AddValue(Prefix + TEXT(".RootBroken"), State.bRootBroken ? 1.0 : 0.0);
			Stand.AddValue(Prefix + TEXT(".RootSimulated"), State.bRootActive ? 1.0 : 0.0);
			Stand.AddValue(Prefix + TEXT(".RootSleeping"), State.bRootSleeping ? 1.0 : 0.0);
			Stand.AddValue(Prefix + TEXT(".ReleasedMask"), GetReleasedMask(State));
			Stand.AddValue(Prefix + TEXT(".SimulatedMask"), GetActiveMask(State));
			Stand.AddValue(Prefix + TEXT(".InClusterMask"), GetInternalClusterMask(State));
			Stand.AddValue(Prefix + TEXT(".PiecesSleeping"), State.NumSleeping());
			Stand.AddValue(Prefix + TEXT(".BreakEvents"), State.NumBreakEvents);
			if (WorldIndex != FNetPhysFixture::ServerWorldIndex)
			{
				continue;
			}
			const FVector RootLocation = State.RootTransform.GetLocation();
			Stand.AddValue(Prefix + TEXT(".RootX"), RootLocation.X);
			Stand.AddValue(Prefix + TEXT(".RootY"), RootLocation.Y);
			Stand.AddValue(Prefix + TEXT(".RootZ"), RootLocation.Z);
			Stand.AddValue(Prefix + TEXT(".RootYawDeg"), State.RootTransform.GetRotation().Rotator().Yaw);
			for (int32 PieceIndex = 0; PieceIndex < State.Pieces.Num(); ++PieceIndex)
			{
				const FVector Location = State.Pieces[PieceIndex].Transform.GetLocation();
				Stand.AddValue(FString::Printf(TEXT("%s.Piece%d.X"), *Prefix, PieceIndex), Location.X);
				Stand.AddValue(FString::Printf(TEXT("%s.Piece%d.Y"), *Prefix, PieceIndex), Location.Y);
				Stand.AddValue(FString::Printf(TEXT("%s.Piece%d.Z"), *Prefix, PieceIndex), Location.Z);
			}
		}
	}

	/** Check 2: over ten frames no piece of the server's collection moves; how far each client's pieces move over the same frames is kept for check 3. */
	void JudgeServerAtRest(const TCHAR* CheckSuffix = TEXT("2"))
	{
		TArray<FNetPhysCollectionState> Before;
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			Before.Add(Read(WorldIndex));
		}
		Stand.Tick(NumRestFrames);
		Drifts.Reset();
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			Drifts.Add(MeasureDifference(Before[WorldIndex], Read(WorldIndex)));
			Stand.AddValue(FString::Printf(TEXT("DriftCm.%s"), GetWorldName(WorldIndex)), Drifts[WorldIndex].PositionCm);
			Stand.AddValue(FString::Printf(TEXT("DriftDeg.%s"), GetWorldName(WorldIndex)), Drifts[WorldIndex].AngleDegrees);
		}
		const FCollectionDifference& ServerDrift = Drifts[FNetPhysFixture::ServerWorldIndex];
		Stand.Check(CheckSuffix, ServerDrift.bCompared && ServerDrift.PositionCm <= RestDriftCm && ServerDrift.AngleDegrees <= RestDriftDegrees,
			FString::Printf(TEXT("after the settling time the fastest piece of the server's collection moves %.4f cm and turns %.4f deg in %d frames; at rest is at most %.2f cm and %.2f deg"), ServerDrift.PositionCm, ServerDrift.AngleDegrees, NumRestFrames, RestDriftCm, RestDriftDegrees));
	}

	/** How far the pieces of one world moved over the frames of the last rest check. */
	FCollectionDifference GetDrift(int32 WorldIndex) const
	{
		return Drifts.IsValidIndex(WorldIndex) ? Drifts[WorldIndex] : FCollectionDifference();
	}

	/** Check 3, the state: every machine shows the collection broken or whole as the server does, with the same pieces released, simulated and left in a cluster. */
	void JudgeMachinesAgreeOnState()
	{
		const FNetPhysCollectionState ServerState = Read(FNetPhysFixture::ServerWorldIndex);
		int32 NumAgreeOnBroken = 0;
		int32 NumAgreeOnPieces = 0;
		FString Flags;
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			const FNetPhysCollectionState ClientState = Read(FNetPhysFixture::GetClientWorldIndex(ClientIndex));
			const bool bSamePieces = GetReleasedMask(ClientState) == GetReleasedMask(ServerState) && GetActiveMask(ClientState) == GetActiveMask(ServerState) && GetInternalClusterMask(ClientState) == GetInternalClusterMask(ServerState);
			NumAgreeOnBroken += (ClientState.bExists && ClientState.bRootBroken == ServerState.bRootBroken) ? 1 : 0;
			NumAgreeOnPieces += (ClientState.bExists && bSamePieces) ? 1 : 0;
			Flags += FString::Printf(TEXT(" %s: broken %d, released 0x%x, simulated 0x%x, in a cluster 0x%x;"), FWorldStand::GetClientName(ClientIndex), ClientState.bRootBroken ? 1 : 0, GetReleasedMask(ClientState), GetActiveMask(ClientState), GetInternalClusterMask(ClientState));
		}
		Stand.Check(TEXT("3.Broken"), NumAgreeOnBroken == Fixture.NumClients(),
			FString::Printf(TEXT("%d of %d clients show the collection %s as the server does;%s"), NumAgreeOnBroken, Fixture.NumClients(), ServerState.bRootBroken ? TEXT("broken") : TEXT("whole"), *Flags));
		Stand.Check(TEXT("3.Pieces"), NumAgreeOnPieces == Fixture.NumClients(),
			FString::Printf(TEXT("%d of %d clients have the pieces released (one bit a piece: 0x%x, %d pieces), simulated (0x%x) and left in a cluster (0x%x) that the server has;%s"), NumAgreeOnPieces, Fixture.NumClients(),
				GetReleasedMask(ServerState), ServerState.NumReleased(), GetActiveMask(ServerState), GetInternalClusterMask(ServerState), *Flags));
	}

	/** How far each client's pieces are from the server's, reported for every stand; with bJudge, check 3, the place: every piece within the tolerance of where the server has it, and at rest. */
	void MeasureMachinesAgreeOnPlace(bool bJudge, double ToleranceCm, double ToleranceDegrees)
	{
		const FNetPhysCollectionState ServerState = Read(FNetPhysFixture::ServerWorldIndex);
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			const TCHAR* ClientName = FWorldStand::GetClientName(ClientIndex);
			const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
			const FCollectionDifference Error = MeasureDifference(ServerState, Read(ClientWorld));
			const FCollectionDifference Drift = Drifts.IsValidIndex(ClientWorld) ? Drifts[ClientWorld] : FCollectionDifference();
			Stand.AddValue(FString::Printf(TEXT("ErrorCm.%s"), ClientName), Error.PositionCm);
			Stand.AddValue(FString::Printf(TEXT("ErrorDeg.%s"), ClientName), Error.AngleDegrees);
			Stand.AddValue(FString::Printf(TEXT("RootErrorCm.%s"), ClientName), Error.RootPositionCm);
			Stand.AddValue(FString::Printf(TEXT("RootErrorDeg.%s"), ClientName), Error.RootAngleDegrees);
			if (!bJudge)
			{
				continue;
			}
			const bool bAtRest = Drift.bCompared && Drift.PositionCm <= RestDriftCm && Drift.AngleDegrees <= RestDriftDegrees;
			Stand.Check(*FString::Printf(TEXT("3.%s"), ClientName), Error.bCompared && Error.PositionCm <= ToleranceCm && Error.AngleDegrees <= ToleranceDegrees && bAtRest,
				FString::Printf(TEXT("the piece of the %s's collection furthest from the server's is %.3f cm and %.3f deg off (root %.3f cm, %.3f deg), and its fastest piece moved %.4f cm and %.4f deg in the %d frames before; tolerance %.2f cm and %.2f deg, at rest at most %.2f cm and %.2f deg"),
					ClientName, Error.PositionCm, Error.AngleDegrees, Error.RootPositionCm, Error.RootAngleDegrees, Drift.PositionCm, Drift.AngleDegrees, NumRestFrames, ToleranceCm, ToleranceDegrees, RestDriftCm, RestDriftDegrees));
		}
	}

	/** Feeds what repeats from run to run into the hash of the case: where the server has the pieces, and the flags and counts of every machine. */
	void AddToHash(FNetPhysRecorderHash& Hash) const
	{
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			const FNetPhysCollectionState State = Read(WorldIndex);
			Hash.Add(static_cast<int32>((State.bRootBroken ? 1u : 0u) | (GetReleasedMask(State) << 1)));
			Hash.Add(static_cast<int32>(GetActiveMask(State)));
			Hash.Add(static_cast<int32>(GetInternalClusterMask(State)));
			if (WorldIndex != FNetPhysFixture::ServerWorldIndex)
			{
				continue;
			}
			for (int32 PieceIndex = 0; PieceIndex < State.Pieces.Num(); ++PieceIndex)
			{
				const FVector Location = State.Pieces[PieceIndex].Transform.GetLocation();
				const FQuat Rotation = State.Pieces[PieceIndex].Transform.GetRotation();
				Hash.Add(Location.X);
				Hash.Add(Location.Y);
				Hash.Add(Location.Z);
				Hash.Add(Rotation.X);
				Hash.Add(Rotation.Y);
				Hash.Add(Rotation.Z);
				Hash.Add(Rotation.W);
			}
		}
	}

private:
	int32 CountWorldsWithCollection() const
	{
		int32 NumWorlds = 0;
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			const FNetPhysCollectionState State = Read(WorldIndex);
			NumWorlds += (State.bExists && State.bHasPhysicsState && State.Pieces.Num() > 0) ? 1 : 0;
		}
		return NumWorlds;
	}

	FWorldStand& Stand;
	FNetPhysFixture& Fixture;
	FNetPhysCollectionId Collection;
	/** Indexed by world: how far the pieces moved over the frames of the last rest check. */
	TArray<FCollectionDifference> Drifts;
	int32 NumPieces = 0;
};

} // namespace UE::NetPhysics::Tests::WorldStand

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
