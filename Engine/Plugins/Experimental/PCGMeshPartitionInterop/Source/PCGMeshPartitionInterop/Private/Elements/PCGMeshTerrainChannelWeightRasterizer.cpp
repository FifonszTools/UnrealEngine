// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Elements/PCGMeshTerrainChannelWeightRasterizer.h"

#if WITH_EDITOR

#include "Async/ParallelFor.h"
#include "IndexTypes.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace UE::MeshPartition::PCGMeshTerrainChannelWeightRasterizer
{
	// Depth of the texels that no surface covers.
	constexpr float UncoveredDepth = -TNumericLimits<float>::Max();

	// Most bands of rows that the texture is split into to rasterize it on several threads.
	constexpr int32 MaxNumBands = 256;

	/** Number of whole texels it takes to cover a length of InNumTexels texels. At least one. */
	int32 CountTexels(double InNumTexels)
	{
		// The tolerance keeps a length that is a whole number of texels, short of a rounding error, from getting one more texel.
		return static_cast<int32>(FMath::Clamp(FMath::CeilToDouble(InNumTexels - UE_KINDA_SMALL_NUMBER), 1.0, static_cast<double>(MAX_int32)));
	}

	/** A mesh with its vertices projected to the texture. */
	struct FProjectedMesh
	{
		const FMeshData* Mesh = nullptr;

		// Per vertex ID. X and Y are in texels from the minimum corner of the covered rectangle, Z is the world height.
		TArray<FVector3d> Vertices;

		// Per channel of the rasterization, the weight layer of the mesh. Empty when the mesh does not have the channel.
		TArray<TConstArrayView<float>> ChannelWeights;

		// Per band, the triangles that cover the center of a texel of the band, in triangle order.
		TArray<TArray<int32>> BandTriangles;
	};

	double EdgeFunction(const FVector3d& InA, const FVector3d& InB, double InX, double InY)
	{
		return (InB.X - InA.X) * (InY - InA.Y) - (InB.Y - InA.Y) * (InX - InA.X);
	}

	double EdgeLength(const FVector3d& InA, const FVector3d& InB)
	{
		return FMath::Sqrt(FMath::Square(InB.X - InA.X) + FMath::Square(InB.Y - InA.Y));
	}

	/** Gets the texels whose center is in [InMin, InMax] along an axis that has InCount texels. Texel N has its center on N + 0.5. Returns false when there is none. */
	bool GetCoveredTexels(double InMin, double InMax, int32 InCount, int32& OutFirst, int32& OutLast)
	{
		const double First = FMath::CeilToDouble(InMin - 0.5);
		const double Last = FMath::FloorToDouble(InMax - 0.5);

		// Written so that a NaN fails it.
		if (!(First <= Last) || Last < 0.0 || First > InCount - 1)
		{
			return false;
		}

		OutFirst = static_cast<int32>(FMath::Max(First, 0.0));
		OutLast = static_cast<int32>(FMath::Min(Last, static_cast<double>(InCount - 1)));
		return true;
	}

	/** Projects the vertices of a mesh to the texture, resolves its channels, and sorts its triangles into the bands they cover. */
	void ProjectMesh(const FRasterMesh& InRasterMesh, const FRasterParams& InParams, const FRasterLayout& InLayout, int32 InRowsPerBand, int32 InNumBands, FProjectedMesh& OutProjectedMesh)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(PCGMeshTerrainChannelWeightRasterizer::ProjectMesh);

		const FMeshData& Mesh = *InRasterMesh.Mesh;
		OutProjectedMesh.Mesh = &Mesh;

		const double InvTexelSize = 1.0 / InLayout.TexelSize;
		const FVector2D RectMin = InLayout.CoveredRect.Min;

		OutProjectedMesh.Vertices.SetNumZeroed(Mesh.MaxVertexID());
		for (int VertexID : Mesh.VertexIndicesItr())
		{
			const FVector WorldPosition = InRasterMesh.Transform.TransformPosition(Mesh.GetVertex(VertexID));
			OutProjectedMesh.Vertices[VertexID] = FVector3d((WorldPosition.X - RectMin.X) * InvTexelSize, (WorldPosition.Y - RectMin.Y) * InvTexelSize, WorldPosition.Z);
		}

		OutProjectedMesh.ChannelWeights.SetNum(InParams.Channels.Num());
		for (int32 ChannelIndex = 0; ChannelIndex < InParams.Channels.Num(); ++ChannelIndex)
		{
			const FName ChannelName = InParams.Channels[ChannelIndex];
			if (ChannelName.IsNone() || !Mesh.HasWeightLayer(ChannelName))
			{
				continue;
			}

			const TArray<float>& Weights = Mesh.GetWeightLayerValues(ChannelName);
			if (Weights.Num() >= Mesh.MaxVertexID())
			{
				OutProjectedMesh.ChannelWeights[ChannelIndex] = Weights;
			}
		}

		OutProjectedMesh.BandTriangles.SetNum(InNumBands);
		for (int TriangleID : Mesh.TriangleIndicesItr())
		{
			const Geometry::FIndex3i Triangle = Mesh.GetTriangle(TriangleID);
			const FVector3d& A = OutProjectedMesh.Vertices[Triangle.A];
			const FVector3d& B = OutProjectedMesh.Vertices[Triangle.B];
			const FVector3d& C = OutProjectedMesh.Vertices[Triangle.C];

			int32 FirstColumn = 0;
			int32 LastColumn = 0;
			int32 FirstRow = 0;
			int32 LastRow = 0;
			if (!GetCoveredTexels(FMath::Min3(A.X, B.X, C.X), FMath::Max3(A.X, B.X, C.X), InLayout.Size.X, FirstColumn, LastColumn)
				|| !GetCoveredTexels(FMath::Min3(A.Y, B.Y, C.Y), FMath::Max3(A.Y, B.Y, C.Y), InLayout.Size.Y, FirstRow, LastRow))
			{
				continue;
			}

			for (int32 Band = FirstRow / InRowsPerBand; Band <= LastRow / InRowsPerBand; ++Band)
			{
				OutProjectedMesh.BandTriangles[Band].Add(TriangleID);
			}
		}
	}

	/** Rasterizes the rows [InFirstBandRow, InLastBandRow] of a triangle. A texel takes the triangle when it is above what the texel has so far. */
	void RasterizeTriangle(const FProjectedMesh& InMesh, int32 InTriangleID, int32 InFirstBandRow, int32 InLastBandRow, const FIntPoint& InSize, TArrayView<float> InOutDepth, TArrayView<TArray<float>> InOutSlices)
	{
		const Geometry::FIndex3i Triangle = InMesh.Mesh->GetTriangle(InTriangleID);
		const FVector3d& A = InMesh.Vertices[Triangle.A];
		const FVector3d& B = InMesh.Vertices[Triangle.B];
		const FVector3d& C = InMesh.Vertices[Triangle.C];

		// A triangle seen edge on, like the face of a vertical cliff, has no area to interpolate over.
		const double SignedArea = EdgeFunction(A, B, C.X, C.Y);
		if (SignedArea == 0.0)
		{
			return;
		}

		int32 FirstColumn = 0;
		int32 LastColumn = 0;
		int32 FirstRow = 0;
		int32 LastRow = 0;
		if (!GetCoveredTexels(FMath::Min3(A.X, B.X, C.X), FMath::Max3(A.X, B.X, C.X), InSize.X, FirstColumn, LastColumn)
			|| !GetCoveredTexels(FMath::Min3(A.Y, B.Y, C.Y), FMath::Max3(A.Y, B.Y, C.Y), InSize.Y, FirstRow, LastRow))
		{
			return;
		}

		FirstRow = FMath::Max(FirstRow, InFirstBandRow);
		LastRow = FMath::Min(LastRow, InLastBandRow);

		// The terrain is seen from both sides, so that the winding of a triangle does not matter.
		const double Sign = SignedArea > 0.0 ? 1.0 : -1.0;

		// A texel center that is just outside an edge still counts as inside. It closes the hairline gaps that rounding leaves between
		// triangles that share an edge. The overlap it creates is harmless, since the depth test keeps one of the two.
		const double ToleranceA = UE_DOUBLE_KINDA_SMALL_NUMBER * EdgeLength(B, C);
		const double ToleranceB = UE_DOUBLE_KINDA_SMALL_NUMBER * EdgeLength(C, A);
		const double ToleranceC = UE_DOUBLE_KINDA_SMALL_NUMBER * EdgeLength(A, B);

		for (int32 Row = FirstRow; Row <= LastRow; ++Row)
		{
			const double Y = Row + 0.5;

			for (int32 Column = FirstColumn; Column <= LastColumn; ++Column)
			{
				const double X = Column + 0.5;

				// Each edge function is the weight of the vertex opposite to the edge, before normalization.
				double WeightA = Sign * EdgeFunction(B, C, X, Y);
				double WeightB = Sign * EdgeFunction(C, A, X, Y);
				double WeightC = Sign * EdgeFunction(A, B, X, Y);

				if (WeightA < -ToleranceA || WeightB < -ToleranceB || WeightC < -ToleranceC)
				{
					continue;
				}

				WeightA = FMath::Max(WeightA, 0.0);
				WeightB = FMath::Max(WeightB, 0.0);
				WeightC = FMath::Max(WeightC, 0.0);

				const double WeightSum = WeightA + WeightB + WeightC;
				if (WeightSum <= 0.0)
				{
					continue;
				}

				WeightA /= WeightSum;
				WeightB /= WeightSum;
				WeightC /= WeightSum;

				const float Depth = static_cast<float>(WeightA * A.Z + WeightB * B.Z + WeightC * C.Z);

				const int32 TexelIndex = Row * InSize.X + Column;
				if (Depth <= InOutDepth[TexelIndex])
				{
					continue;
				}

				InOutDepth[TexelIndex] = Depth;

				for (int32 ChannelIndex = 0; ChannelIndex < InOutSlices.Num(); ++ChannelIndex)
				{
					const TConstArrayView<float> Weights = InMesh.ChannelWeights[ChannelIndex];

					InOutSlices[ChannelIndex][TexelIndex] = Weights.IsEmpty()
						? 0.0f
						: static_cast<float>(WeightA * Weights[Triangle.A] + WeightB * Weights[Triangle.B] + WeightC * Weights[Triangle.C]);
				}
			}
		}
	}

	FRasterLayout ComputeLayout(const FRasterParams& InParams)
	{
		FRasterLayout Layout;

		if (!InParams.Bounds.IsValid)
		{
			return Layout;
		}

		const FVector BoundsSize = InParams.Bounds.GetSize();
		const double LongSide = FMath::Max(BoundsSize.X, BoundsSize.Y);
		const double ShortSide = FMath::Min(BoundsSize.X, BoundsSize.Y);

		if (!(ShortSide > UE_KINDA_SMALL_NUMBER))
		{
			return Layout;
		}

		if (InParams.SizeMode == ESizeMode::TexelSize)
		{
			if (!(InParams.TexelSize > UE_KINDA_SMALL_NUMBER))
			{
				return Layout;
			}

			Layout.TexelSize = InParams.TexelSize;
			Layout.Size = FIntPoint(CountTexels(BoundsSize.X / Layout.TexelSize), CountTexels(BoundsSize.Y / Layout.TexelSize));
		}
		else
		{
			if (InParams.Resolution < 1)
			{
				return Layout;
			}

			Layout.TexelSize = LongSide / InParams.Resolution;

			const int32 ShortResolution = FMath::Min(CountTexels(ShortSide / Layout.TexelSize), InParams.Resolution);
			Layout.Size = BoundsSize.X >= BoundsSize.Y ? FIntPoint(InParams.Resolution, ShortResolution) : FIntPoint(ShortResolution, InParams.Resolution);
		}

		const FVector2D Center(InParams.Bounds.GetCenter());
		const FVector2D HalfSize = FVector2D(Layout.Size) * (0.5 * Layout.TexelSize);
		Layout.CoveredRect = FBox2D(Center - HalfSize, Center + HalfSize);

		return Layout;
	}

	FRasterResult Rasterize(TConstArrayView<FRasterMesh> InMeshes, const FRasterParams& InParams, TFunctionRef<bool()> InShouldCancel)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(PCGMeshTerrainChannelWeightRasterizer::Rasterize);

		FRasterResult Result;
		Result.Layout = ComputeLayout(InParams);

		const FIntPoint Size = Result.Layout.Size;
		if (Size.X <= 0 || Size.Y <= 0 || static_cast<int64>(Size.X) * Size.Y > MAX_int32)
		{
			return Result;
		}

		// The texture is rasterized in bands of rows, each by a single thread, so that no two threads write the same texel.
		const int32 RowsPerBand = FMath::DivideAndRoundUp(Size.Y, MaxNumBands);
		const int32 NumBands = FMath::DivideAndRoundUp(Size.Y, RowsPerBand);

		TArray<FProjectedMesh> ProjectedMeshes;
		ProjectedMeshes.SetNum(InMeshes.Num());

		ParallelFor(InMeshes.Num(), [InMeshes, &InParams, &Result, RowsPerBand, NumBands, &ProjectedMeshes, &InShouldCancel](int32 MeshIndex)
		{
			if (InMeshes[MeshIndex].Mesh && !InShouldCancel())
			{
				ProjectMesh(InMeshes[MeshIndex], InParams, Result.Layout, RowsPerBand, NumBands, ProjectedMeshes[MeshIndex]);
			}
		});

		if (InShouldCancel())
		{
			Result.bCancelled = true;
			return Result;
		}

		for (int32 ChannelIndex = 0; ChannelIndex < InParams.Channels.Num(); ++ChannelIndex)
		{
			const bool bHasChannel = ProjectedMeshes.ContainsByPredicate([ChannelIndex](const FProjectedMesh& ProjectedMesh)
			{
				return ProjectedMesh.Mesh && !ProjectedMesh.ChannelWeights[ChannelIndex].IsEmpty();
			});

			if (!bHasChannel)
			{
				Result.MissingChannels.AddUnique(InParams.Channels[ChannelIndex]);
			}
		}

		const int32 NumTexels = Size.X * Size.Y;

		TArray<float> Depth;
		Depth.Init(UncoveredDepth, NumTexels);

		Result.Slices.SetNum(InParams.Channels.Num());
		for (TArray<float>& Slice : Result.Slices)
		{
			Slice.SetNumZeroed(NumTexels);
		}

		TArray<int64> NumCoveredTexelsPerBand;
		NumCoveredTexelsPerBand.SetNumZeroed(NumBands);

		ParallelFor(NumBands, [&ProjectedMeshes, &Depth, &Result, &NumCoveredTexelsPerBand, &InShouldCancel, Size, RowsPerBand](int32 Band)
		{
			if (InShouldCancel())
			{
				return;
			}

			const int32 FirstRow = Band * RowsPerBand;
			const int32 LastRow = FMath::Min(FirstRow + RowsPerBand, Size.Y) - 1;

			// The meshes and their triangles are always visited in the same order, so that surfaces at the same height resolve the same way on every rasterization.
			for (const FProjectedMesh& ProjectedMesh : ProjectedMeshes)
			{
				if (!ProjectedMesh.Mesh)
				{
					continue;
				}

				for (const int32 TriangleID : ProjectedMesh.BandTriangles[Band])
				{
					RasterizeTriangle(ProjectedMesh, TriangleID, FirstRow, LastRow, Size, Depth, Result.Slices);
				}
			}

			int64 NumCoveredTexels = 0;
			for (int32 TexelIndex = FirstRow * Size.X; TexelIndex < (LastRow + 1) * Size.X; ++TexelIndex)
			{
				NumCoveredTexels += Depth[TexelIndex] > UncoveredDepth ? 1 : 0;
			}

			NumCoveredTexelsPerBand[Band] = NumCoveredTexels;
		});

		if (InShouldCancel())
		{
			Result.bCancelled = true;
			return Result;
		}

		for (const int64 NumCoveredTexels : NumCoveredTexelsPerBand)
		{
			Result.NumCoveredTexels += NumCoveredTexels;
		}

		return Result;
	}
}

#endif // WITH_EDITOR
