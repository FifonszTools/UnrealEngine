// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Streaming/UVChannelDensity.h"
#include "MeshDescription.h"
#include "StaticMeshAttributes.h"

#include "TestHarness.h"

namespace UE::MeshBuild::Tests
{

/**
 * Adds a Size x Size square in the XY plane as two triangles to a new polygon group for MaterialSlotName. UV channel 0 maps
 * the square to 0..1, and channel 1 to 0..0.5, so channel 0 has Size world units per UV unit and channel 1 has 2 * Size.
 */
static void AddSquare(FMeshDescription& MeshDescription, FName MaterialSlotName, float Size)
{
	FStaticMeshAttributes Attributes(MeshDescription);
	const FPolygonGroupID PolygonGroup = MeshDescription.CreatePolygonGroup();
	Attributes.GetPolygonGroupMaterialSlotNames()[PolygonGroup] = MaterialSlotName;

	const FVector3f Positions[4] = { {0, 0, 0}, {Size, 0, 0}, {Size, Size, 0}, {0, Size, 0} };
	const FVector2f UVs[4] = { {0, 0}, {1, 0}, {1, 1}, {0, 1} };
	FVertexInstanceID Instances[4];
	for (int32 Corner = 0; Corner < 4; ++Corner)
	{
		const FVertexID Vertex = MeshDescription.CreateVertex();
		Attributes.GetVertexPositions()[Vertex] = Positions[Corner];
		Instances[Corner] = MeshDescription.CreateVertexInstance(Vertex);
		Attributes.GetVertexInstanceUVs().Set(Instances[Corner], 0, UVs[Corner]);
		Attributes.GetVertexInstanceUVs().Set(Instances[Corner], 1, UVs[Corner] * 0.5f);
	}
	MeshDescription.CreateTriangle(PolygonGroup, { Instances[0], Instances[1], Instances[2] });
	MeshDescription.CreateTriangle(PolygonGroup, { Instances[0], Instances[2], Instances[3] });
}

static void MakeMesh(FMeshDescription& MeshDescription)
{
	FStaticMeshAttributes Attributes(MeshDescription);
	Attributes.Register();
	Attributes.GetVertexInstanceUVs().SetNumChannels(2);
	AddSquare(MeshDescription, TEXT("Cell"), 2.f);
	AddSquare(MeshDescription, TEXT("Other"), 4.f); // other densities and weights, so counting it changes every result
}

} // namespace UE::MeshBuild::Tests

// Catches: a change to the UV densities that static and skinned mesh builds store for texture streaming (the triangle
// weights, the density per triangle, the material slot filter, or the instance scale weighting). Each triangle of the
// 2 x 2 square has a doubled area of 4 (weight sqrt(4) = 2) and a doubled UV area of 1 on channel 0 (density sqrt(4 / 1) = 2)
// and 0.25 on channel 1 (density 4); the 4 x 4 square has weight 4 and densities 4 and 8. With two triangles, the 10%
// discard at each end drops none.
TEST_CASE("MeshBuild::UVChannelDensity::Densities of a square per UV channel", "[MeshBuild][UVChannelDensity]")
{
	FMeshDescription MeshDescription;
	UE::MeshBuild::Tests::MakeMesh(MeshDescription);

	SECTION("One instance: only the slot's polygon group counts")
	{
		float WeightedDensities[2] = {};
		float Weights[2] = {};
		FUVDensityAccumulatorSourceMesh Source(MeshDescription);
		CHECK(Source.AccumulateDensitiesForMaterial(TEXT("Cell"), WeightedDensities, Weights));
		CHECK(WeightedDensities[0] == 8.f);
		CHECK(Weights[0] == 4.f);
		CHECK(WeightedDensities[1] == 16.f);
		CHECK(Weights[1] == 4.f);

		float OtherWeightedDensities[2] = {};
		float OtherWeights[2] = {};
		CHECK(Source.AccumulateDensitiesForMaterial(TEXT("Other"), OtherWeightedDensities, OtherWeights));
		CHECK(OtherWeightedDensities[0] == 32.f);
		CHECK(OtherWeights[0] == 8.f);
		CHECK(OtherWeightedDensities[1] == 64.f);
		CHECK(OtherWeights[1] == 8.f);
	}

	SECTION("Instances: densities weighted by the scale squared, weights by the scale")
	{
		float WeightedDensities[1] = {};
		float Weights[1] = {};
		FUVDensityAccumulatorSourceMesh Source(MeshDescription, { 1.f, 2.f });
		CHECK(Source.AccumulateDensitiesForMaterial(TEXT("Cell"), WeightedDensities, Weights));
		CHECK(WeightedDensities[0] == 8.f * 1.f + 8.f * 4.f);
		CHECK(Weights[0] == 4.f * 1.f + 4.f * 2.f);
	}

	SECTION("A slot with no polygon group adds nothing")
	{
		float WeightedDensities[2] = {};
		float Weights[2] = {};
		FUVDensityAccumulatorSourceMesh Source(MeshDescription);
		CHECK_FALSE(Source.AccumulateDensitiesForMaterial(TEXT("Missing"), WeightedDensities, Weights));
		CHECK(WeightedDensities[0] == 0.f);
		CHECK(WeightedDensities[1] == 0.f);
		CHECK(Weights[0] == 0.f);
		CHECK(Weights[1] == 0.f);
	}

	SECTION("Accumulator: drops the lowest and highest 10% of densities")
	{
		FUVDensityAccumulator Accumulator;
		Accumulator.PushTriangle(1.f, 100.f); // density 0.1
		for (int32 Index = 0; Index < 8; ++Index)
		{
			Accumulator.PushTriangle(1.f, 1.f); // density 1
		}
		Accumulator.PushTriangle(1.f, 0.01f); // density 10
		CHECK(Accumulator.GetDensity() == 1.f);
	}
}

#endif // WITH_LOW_LEVEL_TESTS
