// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The PSO precache key. Precache requests are deduplicated by operator== and GetTypeHash, so a key that folds a
// movable primitive into a static one would drop the PSOs of the movable path.

#if WITH_LOW_LEVEL_TESTS

#include "PSOPrecacheParams.h"
#include "TestHarness.h"

#include <new>

namespace UE::RenderAssets::Tests
{

TEST_CASE("RenderAssets::PSOPrecache::ParamsDefault", "[RenderAssets][PSOPrecache]")
{
	// Construct over memory set to each fill value, so a bit the constructor misses shows up as a difference.
	alignas(FPSOPrecacheParams) uint8 ZeroBuffer[sizeof(FPSOPrecacheParams)];
	alignas(FPSOPrecacheParams) uint8 OneBuffer[sizeof(FPSOPrecacheParams)];
	FMemory::Memset(ZeroBuffer, 0x00, sizeof(ZeroBuffer));
	FMemory::Memset(OneBuffer, 0xFF, sizeof(OneBuffer));
	const FPSOPrecacheParams* FromZero = new (ZeroBuffer) FPSOPrecacheParams();
	const FPSOPrecacheParams* FromOne = new (OneBuffer) FPSOPrecacheParams();

	CHECK(FromZero->Data == FromOne->Data);
	CHECK(*FromZero == *FromOne);
	CHECK(GetTypeHash(*FromZero) == GetTypeHash(*FromOne));

	CHECK_FALSE(FromZero->IsMoveable());
	CHECK_FALSE(FromZero->bUsesIndirectLightingCache);
	CHECK(FromZero->Unused == 0);
}

TEST_CASE("RenderAssets::PSOPrecache::ParamsMobility", "[RenderAssets][PSOPrecache]")
{
	// Each mobility as the Engine helper maps it: Static is not movable, Stationary and Movable are.
	FPSOPrecacheParams StaticParams;
	StaticParams.SetMovable(false);
	FPSOPrecacheParams StationaryParams;
	StationaryParams.SetMovable(true);
	FPSOPrecacheParams MovableParams;
	MovableParams.SetMovable(true);

	SECTION("Static")
	{
		CHECK_FALSE(StaticParams.IsMoveable());
		CHECK(StaticParams == FPSOPrecacheParams());
		CHECK(StaticParams != MovableParams);
		CHECK(GetTypeHash(StaticParams) != GetTypeHash(MovableParams));
	}

	SECTION("Stationary")
	{
		// Every reader takes the movable path for Stationary, so it shares the movable key.
		CHECK(StationaryParams.IsMoveable());
		CHECK(StationaryParams == MovableParams);
		CHECK(GetTypeHash(StationaryParams) == GetTypeHash(MovableParams));
		CHECK(StationaryParams != StaticParams);
		CHECK(GetTypeHash(StationaryParams) != GetTypeHash(StaticParams));
	}

	SECTION("Movable")
	{
		CHECK(MovableParams.IsMoveable());
		CHECK(MovableParams != StaticParams);
		CHECK(GetTypeHash(MovableParams) != GetTypeHash(StaticParams));

		// Clearing the flag gives back the static key.
		MovableParams.SetMovable(false);
		CHECK(MovableParams == StaticParams);
	}
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
