// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Math/PerspectiveMatrix.h"
#include "Math/ScaleMatrix.h"
#include "Math/UnrealMathUtility.h"
#include "RenderMath.h"
#include "TestHarness.h"

TEST_CASE("RenderCore::RenderMath::ComputeBoundsScreenSize is the projected diameter over the larger projection scale", "[RenderCore][RenderMath]")
{
	// The projection scales X by 2 and Y by 1: half the larger one is 1, so a sphere of radius 50 at 500 covers 2 * 50 / 500 of the screen.
	const FMatrix WideProjection = FScaleMatrix(FVector(2.0, 1.0, 1.0));
	CHECK(ComputeBoundsScreenSize(FVector4(0.0, 0.0, 500.0, 1.0), 50.0f, FVector4(0.0, 0.0, 0.0, 1.0), WideProjection) == 0.2f);

	// The Y scale counts when it is the larger one.
	const FMatrix TallProjection = FScaleMatrix(FVector(1.0, 4.0, 1.0));
	CHECK(ComputeBoundsScreenSize(FVector4(0.0, 0.0, 500.0, 1.0), 50.0f, FVector4(0.0, 0.0, 0.0, 1.0), TallProjection) == 0.4f);

	// The distance is between the points, whatever their W.
	CHECK(ComputeBoundsScreenSize(FVector4(300.0, 0.0, 400.0, 7.0), 50.0f, FVector4(0.0, 0.0, 0.0, 3.0), WideProjection) == 0.2f);

	// Closer than 1 the distance counts as 1.
	CHECK(ComputeBoundsScreenSize(FVector4(0.0, 0.0, 0.5, 1.0), 0.25f, FVector4(0.0, 0.0, 0.0, 1.0), WideProjection) == 0.5f);
	CHECK(ComputeBoundsScreenSize(FVector4(0.0, 0.0, 0.0, 1.0), 0.25f, FVector4(0.0, 0.0, 0.0, 1.0), WideProjection) == 0.5f);

	// A 90 degree, 16:9 perspective: the Y scale is 16 / 9, so a sphere of radius 100 at 1000 covers 16 / 9 * 100 / 1000 of the screen.
	const FMatrix Perspective = FPerspectiveMatrix(90.0f * UE_PI / 360.0f, 1920.0f, 1080.0f, 0.01f);
	CHECK(FMath::IsNearlyEqual(ComputeBoundsScreenSize(FVector4(0.0, 0.0, 1000.0, 1.0), 100.0f, FVector4(0.0, 0.0, 0.0, 1.0), Perspective), 16.0f / 9.0f * 0.1f, 1e-6f));
}

#endif // WITH_LOW_LEVEL_TESTS
