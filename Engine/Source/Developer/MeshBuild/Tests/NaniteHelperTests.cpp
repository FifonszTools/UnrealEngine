// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Engine/MeshNaniteSettings.h"
#include "NaniteHelper.h"

#include "TestHarness.h"

// CorrectFallbackSettings reads the r.Nanite.Builder.* console variables that NaniteBuilder registers, which the tests
// program doesn't contain; the editor's Nanite tests cover it.
TEST_CASE("MeshBuild::NaniteHelper::InheritAssemblySettings", "[MeshBuild][Nanite]")
{
	FMeshNaniteSettings Assembly;
	Assembly.ShapePreservation = ENaniteShapePreservation::Voxelize;
	Assembly.bExplicitTangents = true;
	Assembly.bLerpUVs = false;
	Assembly.MaxEdgeLengthFactor = 3.5f;
	Assembly.NumRays = 17;
	Assembly.VoxelLevel = 5;
	Assembly.RayBackUp = 0.25f;
	Assembly.bSeparable = true;
	Assembly.bVoxelNDF = false;
	Assembly.bVoxelOpacity = true;
	Assembly.KeepPercentTriangles = 0.5f;
	Assembly.PositionPrecision = 7;

	FMeshNaniteSettings Part;
	Part.bEnabled = false;
	Part.bLerpUVs = true;
	Part.bVoxelNDF = true;
	Part.KeepPercentTriangles = 0.75f;
	Part.PositionPrecision = 3;

	Nanite::InheritAssemblySettings(Part, Assembly);

	// A part of an assembly is always Nanite
	CHECK(Part.bEnabled);

	// The assembly's shape and voxel settings
	CHECK(Part.ShapePreservation == ENaniteShapePreservation::Voxelize);
	CHECK(Part.bExplicitTangents);
	CHECK_FALSE(Part.bLerpUVs);
	CHECK(Part.MaxEdgeLengthFactor == 3.5f);
	CHECK(Part.NumRays == 17);
	CHECK(Part.VoxelLevel == 5);
	CHECK(Part.RayBackUp == 0.25f);
	CHECK(Part.bSeparable);
	CHECK_FALSE(Part.bVoxelNDF);
	CHECK(Part.bVoxelOpacity);

	// The part keeps the rest
	CHECK(Part.KeepPercentTriangles == 0.75f);
	CHECK(Part.PositionPrecision == 3);
}

#endif // WITH_LOW_LEVEL_TESTS
