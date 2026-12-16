// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_EDITOR
#if WITH_DEV_AUTOMATION_TESTS

#include "Elements/PCGMeshTerrainChannelWeightRasterizer.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "IndexTypes.h"
#include "Math/Box.h"
#include "Math/Box2D.h"
#include "Math/IntPoint.h"
#include "Math/Transform.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "MeshPartitionMeshData.h"
#include "Misc/AutomationTest.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

namespace UE::MeshPartition::PCGMeshTerrainChannelWeightRasterizer::Tests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	const FName ChannelA = FName("A");
	const FName ChannelB = FName("B");
	const FName ChannelMissing = FName("Missing");

	// Appends a flat square from InMin to InMax at InHeight, as two triangles. Returns the ID of its first vertex, the others follow
	// in the order (Max.X, Min.Y), (Max.X, Max.Y), (Min.X, Max.Y).
	int AppendSquare(FMeshData& InOutMesh, const FVector2d& InMin, const FVector2d& InMax, double InHeight, bool bInFlipWinding = false)
	{
		const int V0 = InOutMesh.AppendVertex(FVector3d(InMin.X, InMin.Y, InHeight));
		const int V1 = InOutMesh.AppendVertex(FVector3d(InMax.X, InMin.Y, InHeight));
		const int V2 = InOutMesh.AppendVertex(FVector3d(InMax.X, InMax.Y, InHeight));
		const int V3 = InOutMesh.AppendVertex(FVector3d(InMin.X, InMax.Y, InHeight));

		if (bInFlipWinding)
		{
			InOutMesh.AppendTriangle(UE::Geometry::FIndex3i(V0, V2, V1));
			InOutMesh.AppendTriangle(UE::Geometry::FIndex3i(V0, V3, V2));
		}
		else
		{
			InOutMesh.AppendTriangle(UE::Geometry::FIndex3i(V0, V1, V2));
			InOutMesh.AppendTriangle(UE::Geometry::FIndex3i(V0, V2, V3));
		}

		return V0;
	}

	void SetSquareWeight(FMeshData& InOutMesh, FName InChannel, int InFirstVertex, float InWeight)
	{
		for (int VertexID = InFirstVertex; VertexID < InFirstVertex + 4; ++VertexID)
		{
			InOutMesh.SetWeightLayerValue(InChannel, VertexID, InWeight);
		}
	}

	FRasterMesh MakeRasterMesh(FMeshData&& InMesh, const FTransform& InTransform = FTransform::Identity)
	{
		FRasterMesh RasterMesh;
		RasterMesh.Mesh = MakeShared<const FMeshData>(MoveTemp(InMesh));
		RasterMesh.Transform = InTransform;
		return RasterMesh;
	}

	// Params that give the longest side of the bounds InResolution texels.
	FRasterParams MakeParams(const FVector2d& InMin, const FVector2d& InMax, int32 InResolution, TArray<FName> InChannels = {})
	{
		FRasterParams Params;
		Params.Bounds = FBox(FVector(InMin.X, InMin.Y, -100.0), FVector(InMax.X, InMax.Y, 100.0));
		Params.SizeMode = ESizeMode::Resolution;
		Params.Resolution = InResolution;
		Params.Channels = MoveTemp(InChannels);
		return Params;
	}

	// Params that cover the bounds with texels of InTexelSize.
	FRasterParams MakeTexelSizeParams(const FVector2d& InMin, const FVector2d& InMax, double InTexelSize, TArray<FName> InChannels = {})
	{
		FRasterParams Params = MakeParams(InMin, InMax, 1, MoveTemp(InChannels));
		Params.SizeMode = ESizeMode::TexelSize;
		Params.TexelSize = InTexelSize;
		return Params;
	}

	FRasterResult RunRaster(TConstArrayView<FRasterMesh> InMeshes, const FRasterParams& InParams)
	{
		return Rasterize(InMeshes, InParams, []() { return false; });
	}

	// Number of texels of a slice that differ from what InExpected returns for their column and row.
	int32 CountMismatches(const FRasterResult& InResult, int32 InSlice, TFunctionRef<float(int32, int32)> InExpected)
	{
		int32 NumMismatches = 0;
		for (int32 Row = 0; Row < InResult.Layout.Size.Y; ++Row)
		{
			for (int32 Column = 0; Column < InResult.Layout.Size.X; ++Column)
			{
				const float Value = InResult.Slices[InSlice][Row * InResult.Layout.Size.X + Column];
				NumMismatches += FMath::IsNearlyEqual(Value, InExpected(Column, Row), 1.0e-4f) ? 0 : 1;
			}
		}
		return NumMismatches;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPCGRasterizeMeshTerrainChannelWeightsTest_LayoutResolutionGoesToTheLongestSide, "MeshPartition.PCGInterop.RasterizeChannelWeights.Layout.ResolutionGoesToTheLongestSide", TestFlags)

	bool FPCGRasterizeMeshTerrainChannelWeightsTest_LayoutResolutionGoesToTheLongestSide::RunTest(const FString& Parameters)
	{
		const FRasterLayout Wide = ComputeLayout(MakeParams(FVector2d(0.0, 0.0), FVector2d(100.0, 50.0), 10));
		UTEST_EQUAL(TEXT("Size of wide bounds"), Wide.Size, FIntPoint(10, 5));
		UTEST_TRUE(TEXT("Texel size of wide bounds"), FMath::IsNearlyEqual(Wide.TexelSize, 10.0));
		UTEST_TRUE(TEXT("Covered rectangle of wide bounds"), Wide.CoveredRect.Min.Equals(FVector2D(0.0, 0.0)) && Wide.CoveredRect.Max.Equals(FVector2D(100.0, 50.0)));

		const FRasterLayout Tall = ComputeLayout(MakeParams(FVector2d(0.0, 0.0), FVector2d(50.0, 100.0), 10));
		UTEST_EQUAL(TEXT("Size of tall bounds"), Tall.Size, FIntPoint(5, 10));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPCGRasterizeMeshTerrainChannelWeightsTest_LayoutResolutionRoundsTheShortSideUp, "MeshPartition.PCGInterop.RasterizeChannelWeights.Layout.ResolutionRoundsTheShortSideUpAroundTheBoundsCenter", TestFlags)

	bool FPCGRasterizeMeshTerrainChannelWeightsTest_LayoutResolutionRoundsTheShortSideUp::RunTest(const FString& Parameters)
	{
		const FRasterLayout Layout = ComputeLayout(MakeParams(FVector2d(0.0, 0.0), FVector2d(100.0, 45.0), 10));
		UTEST_EQUAL(TEXT("Size"), Layout.Size, FIntPoint(10, 5));
		UTEST_TRUE(TEXT("Covered rectangle"), Layout.CoveredRect.Min.Equals(FVector2D(0.0, -2.5)) && Layout.CoveredRect.Max.Equals(FVector2D(100.0, 47.5)));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPCGRasterizeMeshTerrainChannelWeightsTest_LayoutTexelSizeSetsTheSizeOfBothSides, "MeshPartition.PCGInterop.RasterizeChannelWeights.Layout.TexelSizeSetsTheSizeOfBothSides", TestFlags)

	bool FPCGRasterizeMeshTerrainChannelWeightsTest_LayoutTexelSizeSetsTheSizeOfBothSides::RunTest(const FString& Parameters)
	{
		const FRasterLayout Whole = ComputeLayout(MakeTexelSizeParams(FVector2d(0.0, 0.0), FVector2d(100.0, 50.0), 10.0));
		UTEST_EQUAL(TEXT("Size of bounds that are a whole number of texels"), Whole.Size, FIntPoint(10, 5));
		UTEST_TRUE(TEXT("Texel size of bounds that are a whole number of texels"), FMath::IsNearlyEqual(Whole.TexelSize, 10.0));
		UTEST_TRUE(TEXT("Covered rectangle of bounds that are a whole number of texels"), Whole.CoveredRect.Min.Equals(FVector2D(0.0, 0.0)) && Whole.CoveredRect.Max.Equals(FVector2D(100.0, 50.0)));

		// Neither side is a whole number of texels, so both round up and the texture reaches past the bounds on each
		const FRasterLayout Partial = ComputeLayout(MakeTexelSizeParams(FVector2d(0.0, 0.0), FVector2d(105.0, 45.0), 10.0));
		UTEST_EQUAL(TEXT("Size of bounds that are not a whole number of texels"), Partial.Size, FIntPoint(11, 5));
		UTEST_TRUE(TEXT("Texel size of bounds that are not a whole number of texels"), FMath::IsNearlyEqual(Partial.TexelSize, 10.0));
		UTEST_TRUE(TEXT("Covered rectangle of bounds that are not a whole number of texels"), Partial.CoveredRect.Min.Equals(FVector2D(-2.5, -2.5)) && Partial.CoveredRect.Max.Equals(FVector2D(107.5, 47.5)));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPCGRasterizeMeshTerrainChannelWeightsTest_LayoutIsNotLimitedToWhatCanBeRasterized, "MeshPartition.PCGInterop.RasterizeChannelWeights.Layout.IsNotLimitedToWhatCanBeRasterized", TestFlags)

	bool FPCGRasterizeMeshTerrainChannelWeightsTest_LayoutIsNotLimitedToWhatCanBeRasterized::RunTest(const FString& Parameters)
	{
		const FRasterLayout TexelSizeLayout = ComputeLayout(MakeTexelSizeParams(FVector2d(0.0, 0.0), FVector2d(100000.0, 100.0), 1.0));
		UTEST_EQUAL(TEXT("Size in the texel size mode"), TexelSizeLayout.Size, FIntPoint(100000, 100));
		UTEST_TRUE(TEXT("Texel size in the texel size mode"), FMath::IsNearlyEqual(TexelSizeLayout.TexelSize, 1.0));

		const FRasterLayout ResolutionLayout = ComputeLayout(MakeParams(FVector2d(0.0, 0.0), FVector2d(100.0, 50.0), 100000));
		UTEST_EQUAL(TEXT("Size in the resolution mode"), ResolutionLayout.Size, FIntPoint(100000, 50000));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPCGRasterizeMeshTerrainChannelWeightsTest_LayoutWithoutAreaTexelSizeOrResolution, "MeshPartition.PCGInterop.RasterizeChannelWeights.Layout.WithoutAreaTexelSizeOrResolutionHasNoTexture", TestFlags)

	bool FPCGRasterizeMeshTerrainChannelWeightsTest_LayoutWithoutAreaTexelSizeOrResolution::RunTest(const FString& Parameters)
	{
		UTEST_EQUAL(TEXT("Size of bounds without area in the resolution mode"), ComputeLayout(MakeParams(FVector2d(0.0, 0.0), FVector2d(100.0, 0.0), 10)).Size, FIntPoint::ZeroValue);
		UTEST_EQUAL(TEXT("Size without a resolution"), ComputeLayout(MakeParams(FVector2d(0.0, 0.0), FVector2d(100.0, 50.0), 0)).Size, FIntPoint::ZeroValue);
		UTEST_EQUAL(TEXT("Size of bounds without area in the texel size mode"), ComputeLayout(MakeTexelSizeParams(FVector2d(0.0, 0.0), FVector2d(100.0, 0.0), 10.0)).Size, FIntPoint::ZeroValue);
		UTEST_EQUAL(TEXT("Size without a texel size"), ComputeLayout(MakeTexelSizeParams(FVector2d(0.0, 0.0), FVector2d(100.0, 50.0), 0.0)).Size, FIntPoint::ZeroValue);

		FRasterParams NoBounds = MakeParams(FVector2d(0.0, 0.0), FVector2d(100.0, 50.0), 10);
		NoBounds.Bounds = FBox(ForceInit);
		UTEST_EQUAL(TEXT("Size without bounds"), ComputeLayout(NoBounds).Size, FIntPoint::ZeroValue);

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPCGRasterizeMeshTerrainChannelWeightsTest_RasterizeWithMoreTexelsThanASliceCanIndexHasNoSlice, "MeshPartition.PCGInterop.RasterizeChannelWeights.Rasterize.WithMoreTexelsThanASliceCanIndexHasNoSlice", TestFlags)

	bool FPCGRasterizeMeshTerrainChannelWeightsTest_RasterizeWithMoreTexelsThanASliceCanIndexHasNoSlice::RunTest(const FString& Parameters)
	{
		const FRasterParams Params = MakeTexelSizeParams(FVector2d(0.0, 0.0), FVector2d(100000.0, 100000.0), 1.0, { ChannelA });
		UTEST_EQUAL(TEXT("Size of the layout"), ComputeLayout(Params).Size, FIntPoint(100000, 100000));

		const FRasterResult Result = RunRaster(TConstArrayView<FRasterMesh>(), Params);
		UTEST_EQUAL(TEXT("Number of slices"), Result.Slices.Num(), 0);

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPCGRasterizeMeshTerrainChannelWeightsTest_RasterizeTopmostSurfaceWins, "MeshPartition.PCGInterop.RasterizeChannelWeights.Rasterize.TopmostSurfaceWinsWhateverTheTriangleOrderAndWinding", TestFlags)

	bool FPCGRasterizeMeshTerrainChannelWeightsTest_RasterizeTopmostSurfaceWins::RunTest(const FString& Parameters)
	{
		// A low square under the whole texture, and a high one over its left half with the opposite winding
		for (const bool bHighFirst : { false, true })
		{
			FMeshData Mesh;
			int LowSquare = 0;
			int HighSquare = 0;
			if (bHighFirst)
			{
				HighSquare = AppendSquare(Mesh, FVector2d(0.0, 0.0), FVector2d(4.0, 8.0), 10.0, /*bInFlipWinding=*/true);
				LowSquare = AppendSquare(Mesh, FVector2d(0.0, 0.0), FVector2d(8.0, 8.0), 0.0);
			}
			else
			{
				LowSquare = AppendSquare(Mesh, FVector2d(0.0, 0.0), FVector2d(8.0, 8.0), 0.0);
				HighSquare = AppendSquare(Mesh, FVector2d(0.0, 0.0), FVector2d(4.0, 8.0), 10.0, /*bInFlipWinding=*/true);
			}
			Mesh.InitializeWeightLayer(ChannelA);
			SetSquareWeight(Mesh, ChannelA, LowSquare, 1.0f);
			SetSquareWeight(Mesh, ChannelA, HighSquare, 5.0f);

			const FRasterMesh RasterMesh = MakeRasterMesh(MoveTemp(Mesh));
			const FRasterResult Result = RunRaster(MakeArrayView(&RasterMesh, 1), MakeParams(FVector2d(0.0, 0.0), FVector2d(8.0, 8.0), 8, { ChannelA }));

			UTEST_EQUAL(TEXT("Size"), Result.Layout.Size, FIntPoint(8, 8));
			UTEST_EQUAL(TEXT("Number of covered texels"), Result.NumCoveredTexels, static_cast<int64>(64));
			UTEST_EQUAL(TEXT("Number of texels that do not hold the weight of the topmost square"), CountMismatches(Result, 0, [](int32 Column, int32 Row) { return Column < 4 ? 5.0f : 1.0f; }), 0);
		}

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPCGRasterizeMeshTerrainChannelWeightsTest_RasterizeTexelsWithoutTerrainAreZero, "MeshPartition.PCGInterop.RasterizeChannelWeights.Rasterize.TexelsWithoutTerrainAndMissingChannelsAreZero", TestFlags)

	bool FPCGRasterizeMeshTerrainChannelWeightsTest_RasterizeTexelsWithoutTerrainAreZero::RunTest(const FString& Parameters)
	{
		FMeshData Mesh;
		const int Square = AppendSquare(Mesh, FVector2d(0.0, 0.0), FVector2d(4.0, 4.0), 0.0);
		Mesh.InitializeWeightLayer(ChannelA);
		SetSquareWeight(Mesh, ChannelA, Square, 2.0f);

		const FRasterMesh RasterMesh = MakeRasterMesh(MoveTemp(Mesh));
		const FRasterResult Result = RunRaster(MakeArrayView(&RasterMesh, 1), MakeParams(FVector2d(0.0, 0.0), FVector2d(8.0, 8.0), 8, { ChannelA, ChannelMissing }));

		UTEST_EQUAL(TEXT("Number of covered texels"), Result.NumCoveredTexels, static_cast<int64>(16));
		UTEST_EQUAL(TEXT("Number of missing channels"), Result.MissingChannels.Num(), 1);
		UTEST_EQUAL(TEXT("Missing channel"), Result.MissingChannels[0], ChannelMissing);
		UTEST_EQUAL(TEXT("Number of wrong texels of the channel the mesh has"), CountMismatches(Result, 0, [](int32 Column, int32 Row) { return Column < 4 && Row < 4 ? 2.0f : 0.0f; }), 0);
		UTEST_EQUAL(TEXT("Number of texels of the missing channel that are not zero"), CountMismatches(Result, 1, [](int32 Column, int32 Row) { return 0.0f; }), 0);

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPCGRasterizeMeshTerrainChannelWeightsTest_RasterizeTexelSizePlacesTheTexels, "MeshPartition.PCGInterop.RasterizeChannelWeights.Rasterize.TexelSizePlacesTheTexelsAroundTheBoundsCenter", TestFlags)

	bool FPCGRasterizeMeshTerrainChannelWeightsTest_RasterizeTexelSizePlacesTheTexels::RunTest(const FString& Parameters)
	{
		// A weight that follows X. The bounds are 3.5 texels wide, so the texture has 4 texels and starts half a unit before the bounds.
		FMeshData Mesh;
		const int Square = AppendSquare(Mesh, FVector2d(-2.0, -2.0), FVector2d(10.0, 10.0), 0.0);
		Mesh.InitializeWeightLayer(ChannelA);
		Mesh.SetWeightLayerValue(ChannelA, Square, -2.0f);
		Mesh.SetWeightLayerValue(ChannelA, Square + 1, 10.0f);
		Mesh.SetWeightLayerValue(ChannelA, Square + 2, 10.0f);
		Mesh.SetWeightLayerValue(ChannelA, Square + 3, -2.0f);

		const FRasterMesh RasterMesh = MakeRasterMesh(MoveTemp(Mesh));
		const FRasterResult Result = RunRaster(MakeArrayView(&RasterMesh, 1), MakeTexelSizeParams(FVector2d(0.0, 0.0), FVector2d(7.0, 7.0), 2.0, { ChannelA }));

		UTEST_EQUAL(TEXT("Size"), Result.Layout.Size, FIntPoint(4, 4));
		UTEST_EQUAL(TEXT("Number of covered texels"), Result.NumCoveredTexels, static_cast<int64>(16));
		UTEST_EQUAL(TEXT("Number of texels that do not hold the weight at their center"), CountMismatches(Result, 0, [](int32 Column, int32 Row) { return 0.5f + 2.0f * Column; }), 0);

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPCGRasterizeMeshTerrainChannelWeightsTest_RasterizeInterpolatesWeightsInWorldSpace, "MeshPartition.PCGInterop.RasterizeChannelWeights.Rasterize.InterpolatesWeightsInWorldSpace", TestFlags)

	bool FPCGRasterizeMeshTerrainChannelWeightsTest_RasterizeInterpolatesWeightsInWorldSpace::RunTest(const FString& Parameters)
	{
		// A weight that follows local X and another that follows local Y, on a mesh that its transform moves under the bounds
		FMeshData Mesh;
		const int Square = AppendSquare(Mesh, FVector2d(0.0, 0.0), FVector2d(8.0, 8.0), 0.0);
		Mesh.InitializeWeightLayer(ChannelA);
		Mesh.InitializeWeightLayer(ChannelB);
		Mesh.SetWeightLayerValue(ChannelA, Square + 1, 8.0f);
		Mesh.SetWeightLayerValue(ChannelA, Square + 2, 8.0f);
		Mesh.SetWeightLayerValue(ChannelB, Square + 2, 8.0f);
		Mesh.SetWeightLayerValue(ChannelB, Square + 3, 8.0f);

		const FRasterMesh RasterMesh = MakeRasterMesh(MoveTemp(Mesh), FTransform(FVector(100.0, 200.0, 0.0)));
		const FRasterResult Result = RunRaster(MakeArrayView(&RasterMesh, 1), MakeParams(FVector2d(100.0, 200.0), FVector2d(108.0, 208.0), 8, { ChannelA, ChannelB }));

		UTEST_EQUAL(TEXT("Number of covered texels"), Result.NumCoveredTexels, static_cast<int64>(64));
		UTEST_EQUAL(TEXT("Number of missing channels"), Result.MissingChannels.Num(), 0);
		UTEST_EQUAL(TEXT("Number of wrong texels of the channel that follows X"), CountMismatches(Result, 0, [](int32 Column, int32 Row) { return Column + 0.5f; }), 0);
		UTEST_EQUAL(TEXT("Number of wrong texels of the channel that follows Y"), CountMismatches(Result, 1, [](int32 Column, int32 Row) { return Row + 0.5f; }), 0);

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPCGRasterizeMeshTerrainChannelWeightsTest_RasterizeSeveralMeshesShareTheTexture, "MeshPartition.PCGInterop.RasterizeChannelWeights.Rasterize.SeveralMeshesShareTheTextureAndMissChannelsPerMesh", TestFlags)

	bool FPCGRasterizeMeshTerrainChannelWeightsTest_RasterizeSeveralMeshesShareTheTexture::RunTest(const FString& Parameters)
	{
		// Two meshes side by side, each with a channel the other does not have. Their shared edge runs between two columns of texels.
		FMeshData LeftMesh;
		const int LeftSquare = AppendSquare(LeftMesh, FVector2d(0.0, 0.0), FVector2d(4.0, 8.0), 0.0);
		LeftMesh.InitializeWeightLayer(ChannelA);
		SetSquareWeight(LeftMesh, ChannelA, LeftSquare, 1.0f);

		FMeshData RightMesh;
		const int RightSquare = AppendSquare(RightMesh, FVector2d(4.0, 0.0), FVector2d(8.0, 8.0), 0.0);
		RightMesh.InitializeWeightLayer(ChannelB);
		SetSquareWeight(RightMesh, ChannelB, RightSquare, 2.0f);

		const FRasterMesh RasterMeshes[] = { MakeRasterMesh(MoveTemp(LeftMesh)), MakeRasterMesh(MoveTemp(RightMesh)) };
		const FRasterResult Result = RunRaster(RasterMeshes, MakeParams(FVector2d(0.0, 0.0), FVector2d(8.0, 8.0), 8, { ChannelA, ChannelB }));

		UTEST_EQUAL(TEXT("Number of covered texels"), Result.NumCoveredTexels, static_cast<int64>(64));
		UTEST_EQUAL(TEXT("Number of missing channels"), Result.MissingChannels.Num(), 0);
		UTEST_EQUAL(TEXT("Number of wrong texels of the channel of the left mesh"), CountMismatches(Result, 0, [](int32 Column, int32 Row) { return Column < 4 ? 1.0f : 0.0f; }), 0);
		UTEST_EQUAL(TEXT("Number of wrong texels of the channel of the right mesh"), CountMismatches(Result, 1, [](int32 Column, int32 Row) { return Column < 4 ? 0.0f : 2.0f; }), 0);

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPCGRasterizeMeshTerrainChannelWeightsTest_RasterizeStopsWhenCancelled, "MeshPartition.PCGInterop.RasterizeChannelWeights.Rasterize.StopsWhenCancelled", TestFlags)

	bool FPCGRasterizeMeshTerrainChannelWeightsTest_RasterizeStopsWhenCancelled::RunTest(const FString& Parameters)
	{
		FMeshData Mesh;
		AppendSquare(Mesh, FVector2d(0.0, 0.0), FVector2d(8.0, 8.0), 0.0);

		const FRasterMesh RasterMesh = MakeRasterMesh(MoveTemp(Mesh));
		const FRasterResult Result = Rasterize(MakeArrayView(&RasterMesh, 1), MakeParams(FVector2d(0.0, 0.0), FVector2d(8.0, 8.0), 8, { ChannelA }), []() { return true; });

		UTEST_TRUE(TEXT("The rasterization was cancelled"), Result.bCancelled);

		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
#endif // WITH_EDITOR
