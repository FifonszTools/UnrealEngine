// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "GameFramework/Actor.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestRecorder.h"
#include "Templates/Casts.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** What the cases of the engine consumers share: the worlds by name, the rest bounds, readings of the recorder's rows and the consumer's actor in a world. */
namespace UE::NetPhysics::Tests::ConsumerEngine
{

inline constexpr int32 OwnerClient = 0;
inline constexpr int32 ObserverClient = 1;
inline constexpr int32 ServerWorld = 0;
inline constexpr int32 OwnerWorld = 1;
inline constexpr int32 ObserverWorld = 2;
inline constexpr int32 NumWorlds = 3;

/** How far from the server's a resting Resimulation body may be on a client: twice the 1 cm grid of the wire. */
inline constexpr double RestCm = 2.0;
/** More resimulations of one client per second than this, held over a stage, is a resimulation storm. */
inline constexpr double StormResimsPerSecond = 3.0;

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

/** The consumer's actor that carries a body in one world; null while it is not there or is of another class. */
template <typename ActorType>
ActorType* FindActor(FNetPhysFixture& Fixture, FNetPhysBodyId Body, int32 WorldIndex)
{
	return Body.IsValid() ? Cast<ActorType>(Fixture.GetHost().GetBodyObject(Body, WorldIndex)) : nullptr;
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

/** The largest distance in cm between a client's belief of a body and the server's over a range of server frames; negative when no frame was compared. */
inline double MeasureError(const FNetPhysRecorder& Recorder, int32 ClientWorldIndex, FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame, ENetPhysPass Pass)
{
	int32 NumCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(ClientWorldIndex, ServerWorld, Body.Index, FromServerFrame, ToServerFrame, Pass, NumCompared);
	return NumCompared > 0 ? ErrorCm : -1.0;
}

/** The highest and lowest the server had a body over a range of server frames; false without a row in the range. */
inline bool FindServerHeightRange(const FNetPhysRecorder& Recorder, FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame, double& OutMinZ, double& OutMaxZ)
{
	bool bFound = false;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindState(ServerWorld, Body.Index, ServerFrame, ENetPhysPass::Last, Row))
		{
			OutMinZ = bFound ? FMath::Min(OutMinZ, Row.Position.Z) : Row.Position.Z;
			OutMaxZ = bFound ? FMath::Max(OutMaxZ, Row.Position.Z) : Row.Position.Z;
			bFound = true;
		}
	}
	return bFound;
}

} // namespace UE::NetPhysics::Tests::ConsumerEngine

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
