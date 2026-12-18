// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Engine/NetConnection.h"
#include "Engine/NetDriver.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "NetPhysTestFixture.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** What the performance cases share: real-time samples reported as median and minimum, what the connections of a fixture sent, and the keys their rows are logged under. */
namespace UE::NetPhysics::Tests::PerfStats
{

/** Real times of one piece of work over the repeats of a case, in milliseconds: machine time, reported and never hashed or judged. */
struct FWallSamples
{
	TArray<double> Milliseconds;

	void Add(double Value)
	{
		Milliseconds.Add(Value);
	}

	int32 Num() const
	{
		return Milliseconds.Num();
	}

	double GetMedian() const
	{
		if (Milliseconds.IsEmpty())
		{
			return 0.0;
		}
		TArray<double> Sorted = Milliseconds;
		Sorted.Sort();
		const int32 Middle = Sorted.Num() / 2;
		return (Sorted.Num() % 2) == 1 ? Sorted[Middle] : 0.5 * (Sorted[Middle - 1] + Sorted[Middle]);
	}

	double GetMin() const
	{
		return Milliseconds.IsEmpty() ? 0.0 : FMath::Min(Milliseconds);
	}
};

inline double GetNowMs()
{
	return FPlatformTime::Seconds() * 1000.0;
}

/** The key of a number that repeats from run to run: "Count.ResimSteps_Bodies050_Lag08". */
inline FString MakeCountKey(const TCHAR* Measure, const FString& Variant)
{
	return FString::Printf(TEXT("Count.%s_%s"), Measure, *Variant);
}

/** The key of a real time, which moves with the machine and its load: "Wall.ResimLoopMsMedian_Bodies050_Lag08". */
inline FString MakeWallKey(const TCHAR* Measure, const TCHAR* Statistic, const FString& Variant)
{
	return FString::Printf(TEXT("Wall.%s%s_%s"), Measure, Statistic, *Variant);
}

/** The key of what a server sent a client: it repeats to within a fraction of a percent, because the connection also carries values measured in real time. */
inline FString MakeNetKey(const TCHAR* Measure, const FString& Variant)
{
	return FString::Printf(TEXT("Net.%s_%s"), Measure, *Variant);
}

/** The server's connection to one client; null without one. */
inline UNetConnection* GetServerConnection(const FNetPhysFixture& Fixture, int32 ClientIndex)
{
	const APlayerController* ServerController = Fixture.GetServerPlayerController(ClientIndex);
	return ServerController ? ServerController->GetNetConnection() : nullptr;
}

/** Bytes the server has sent one client in total: everything the connection carries, packet headers included. */
inline int64 GetServerSentBytes(const FNetPhysFixture& Fixture, int32 ClientIndex)
{
	const UNetConnection* Connection = GetServerConnection(Fixture, ClientIndex);
	return Connection ? static_cast<int64>(Connection->OutTotalBytes) : 0;
}

/** Bytes one client has sent the server in total: everything the connection carries, packet headers included. */
inline int64 GetClientSentBytes(const FNetPhysFixture& Fixture, int32 ClientIndex)
{
	const UWorld* ClientWorld = Fixture.GetClientWorld(ClientIndex);
	const UNetDriver* ClientDriver = ClientWorld ? ClientWorld->GetNetDriver() : nullptr;
	return ClientDriver ? static_cast<int64>(ClientDriver->OutTotalBytes) : 0;
}

/** The data rate the server's connection to one client is limited to, in bytes per second; 0 without the connection. */
inline int32 GetConnectionRate(const FNetPhysFixture& Fixture, int32 ClientIndex)
{
	const UNetConnection* Connection = GetServerConnection(Fixture, ClientIndex);
	return Connection ? Connection->CurrentNetSpeed : 0;
}

/** How many frames a second a fixture ticks. */
inline double GetFramesPerSecond(const FNetPhysFixture& Fixture)
{
	return FMath::RoundToDouble(1.0 / static_cast<double>(Fixture.GetStepSeconds()));
}

} // namespace UE::NetPhysics::Tests::PerfStats

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
