// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Conformers/SnapConformerRigid.h"

// Core
#include "Algo/Unique.h"
#include "Async/ParallelFor.h"
#include "Math/Box.h"
#include "Math/UnrealMathUtility.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

// GeometryCore
#include "Spatial/PointHashGrid3.h"

namespace UE::CharacterMeshConformer::Private
{
	namespace SnapRigid
	{
		/** Distance under which two vertices share a position: the snap conformer's coincidence test. */
		constexpr float CoincidentDistance = UE_KINDA_SMALL_NUMBER;

		/** Cell size of a point grid over InPositions: about a hundredth of their extent. */
		float ComputeCellSize(TConstArrayView<FVector3f> InPositions)
		{
			const FBox3f Bounds(InPositions.GetData(), InPositions.Num());
			return FMath::Max(Bounds.GetSize().GetMax() / 100.0f, 1.0e-3f);
		}

		/** Union-find over vertex indices with path halving. */
		int32 FindRoot(TArray<int32>& InOutParents, int32 InIndex)
		{
			while (InOutParents[InIndex] != InIndex)
			{
				InOutParents[InIndex] = InOutParents[InOutParents[InIndex]];
				InIndex = InOutParents[InIndex];
			}
			return InIndex;
		}

		void Union(TArray<int32>& InOutParents, int32 InA, int32 InB)
		{
			const int32 RootA = FindRoot(InOutParents, InA);
			const int32 RootB = FindRoot(InOutParents, InB);
			if (RootA != RootB)
			{
				InOutParents[FMath::Max(RootA, RootB)] = FMath::Min(RootA, RootB);
			}
		}

		bool IsValidTriangle(const FIntVector3& InTriangle, int32 InNumVertices)
		{
			return InTriangle.X >= 0 && InTriangle.Y >= 0 && InTriangle.Z >= 0
				&& InTriangle.X < InNumVertices && InTriangle.Y < InNumVertices && InTriangle.Z < InNumVertices;
		}

		/** Area-weighted normal of a triangle (twice its area long). */
		FVector3f TriangleNormal(const FIntVector3& InTriangle, TConstArrayView<FVector3f> InPositions)
		{
			const FVector3f& V0 = InPositions[InTriangle.X];
			return (InPositions[InTriangle.Y] - V0) ^ (InPositions[InTriangle.Z] - V0);
		}

		/**
		 * A valid triangle with an area. Degenerate triangles are dropped by the mesh build, so their vertices may be missing from the target.
		 * Measured by the sine of the angle between two edges, so a small triangle is not taken for a degenerate one.
		 */
		bool IsUsableTriangle(const FIntVector3& InTriangle, TConstArrayView<FVector3f> InPositions)
		{
			if (!IsValidTriangle(InTriangle, InPositions.Num()))
			{
				return false;
			}

			const FVector3f& V0 = InPositions[InTriangle.X];
			const float EdgeLengthsSquared = (InPositions[InTriangle.Y] - V0).SizeSquared() * (InPositions[InTriangle.Z] - V0).SizeSquared();
			return EdgeLengthsSquared > 0.0f && TriangleNormal(InTriangle, InPositions).SizeSquared() > UE_SMALL_NUMBER * EdgeLengthsSquared;
		}

		/**
		 * The triangles around reference vertices, counting every vertex that shares a vertex's position (render data splits
		 * vertices at seams, and a normal from one side of a seam only would tilt).
		 */
		class FReferenceAdjacency
		{
		public:
			FReferenceAdjacency(TConstArrayView<FVector3f> InPositions, TConstArrayView<FIntVector3> InTriangles)
				: Positions(InPositions)
				, Triangles(InTriangles)
				, Grid(ComputeCellSize(InPositions), INDEX_NONE)
			{
				Grid.Reserve(Positions.Num());
				for (int32 VertexIndex = 0; VertexIndex < Positions.Num(); ++VertexIndex)
				{
					Grid.InsertPointUnsafe(VertexIndex, Positions[VertexIndex]);
				}

				// Vertex -> triangles, as offsets into one array
				TriangleStart.Init(0, Positions.Num() + 1);
				for (const FIntVector3& Triangle : Triangles)
				{
					if (IsUsableTriangle(Triangle, Positions))
					{
						++TriangleStart[Triangle.X + 1];
						++TriangleStart[Triangle.Y + 1];
						++TriangleStart[Triangle.Z + 1];
					}
				}
				for (int32 VertexIndex = 0; VertexIndex < Positions.Num(); ++VertexIndex)
				{
					TriangleStart[VertexIndex + 1] += TriangleStart[VertexIndex];
				}

				TArray<int32> Fill(TConstArrayView<int32>(TriangleStart).LeftChop(1));
				VertexTriangles.SetNumUninitialized(TriangleStart.Last());
				for (int32 TriangleIndex = 0; TriangleIndex < Triangles.Num(); ++TriangleIndex)
				{
					const FIntVector3& Triangle = Triangles[TriangleIndex];
					if (IsUsableTriangle(Triangle, Positions))
					{
						VertexTriangles[Fill[Triangle.X]++] = TriangleIndex;
						VertexTriangles[Fill[Triangle.Y]++] = TriangleIndex;
						VertexTriangles[Fill[Triangle.Z]++] = TriangleIndex;
					}
				}
			}

			/** Adds the indices of the triangles around InVertex and around every vertex at its position to OutTriangles (unique). */
			void GatherTriangles(int32 InVertex, TArray<int32>& OutTriangles) const
			{
				TArray<int32> Coincident;
				const FVector3f& Position = Positions[InVertex];
				Grid.FindPointsInBall(Position, CoincidentDistance,
					[this, &Position](int32 InOther)
					{
						return FVector3f::DistSquared(Position, Positions[InOther]);
					},
					Coincident);
				Coincident.AddUnique(InVertex);

				for (const int32 Vertex : Coincident)
				{
					for (int32 Slot = TriangleStart[Vertex]; Slot < TriangleStart[Vertex + 1]; ++Slot)
					{
						OutTriangles.AddUnique(VertexTriangles[Slot]);
					}
				}
			}

			const FIntVector3& GetTriangle(int32 InTriangleIndex) const
			{
				return Triangles[InTriangleIndex];
			}

		private:
			TConstArrayView<FVector3f> Positions;
			TConstArrayView<FIntVector3> Triangles;
			UE::Geometry::TPointHashGrid3<int32, float> Grid;
			TArray<int32> TriangleStart;
			TArray<int32> VertexTriangles;
		};
		/**
		 * Builds a right-handed orthonormal frame at a barycentric point of a surface triangle (X = tangent, Y = bitangent, Z = normal),
		 * following HairStrandsBindingCommon.ush (GetHairMeshBasis). Returns false with OutFrame unchanged if degenerate.
		 */
		bool MakeSurfaceFrame(const FVector3f& InV0, const FVector3f& InV1, const FVector3f& InV2,
			const FVector3f& InN0, const FVector3f& InN1, const FVector3f& InN2,
			const FVector3f& InBarycentrics, UE::Geometry::FFrame3f& OutFrame)
		{
			const FVector3f BlendedNormal = InN0 * InBarycentrics.X + InN1 * InBarycentrics.Y + InN2 * InBarycentrics.Z;
			const FVector3f Normal = BlendedNormal.GetSafeNormal(UE_SMALL_NUMBER, FVector3f::ZeroVector);
			const FVector3f Edge = (InV2 - InV0).GetSafeNormal(TNumericLimits<float>::Min(), FVector3f::ZeroVector);
			const FVector3f Tangent = (Normal ^ Edge).GetSafeNormal(UE_SMALL_NUMBER, FVector3f::ZeroVector);
			const FVector3f Bitangent = (Normal ^ Tangent).GetSafeNormal(UE_SMALL_NUMBER, FVector3f::ZeroVector);
			if (Normal.IsZero() || Tangent.IsZero() || Bitangent.IsZero())
			{
				return false;
			}

			const FVector3f Origin = InV0 * InBarycentrics.X + InV1 * InBarycentrics.Y + InV2 * InBarycentrics.Z;
			OutFrame = UE::Geometry::FFrame3f(Origin, Tangent, Bitangent, Normal);
			return true;
		}
	}

	bool FSnapRigidBinding::FRoot::IsRigid() const
	{
		return RootTriangle.X != INDEX_NONE;
	}

	void FSnapRigidBinding::Reset()
	{
		OriginalPositions.Reset();
		ReferenceIndexByVertex.Reset();
		IslandByVertex.Reset();
		FrameByIsland.Reset();
		InfluenceStart.Reset();
		Influences.Reset();
		Roots.Reset();
		MappedVertices.Reset();
		NormalTriangles.Reset();
		RequiredReferenceVertices.Reset();
		NumRigidIslands = 0;
		NumStripIslands = 0;
		MaxReferenceIndex = INDEX_NONE;
	}

	bool FSnapRigidBinding::Bind(const FBindParams& InParams)
	{
		using namespace SnapRigid;

		TRACE_CPUPROFILER_EVENT_SCOPE(FSnapRigidBinding::Bind);

		Reset();

		const int32 NumVertices = InParams.ConformerPositions.Num();
		if (NumVertices == 0 || InParams.ReferenceIndexByVertex.Num() != NumVertices || InParams.ReferencePositions.IsEmpty())
		{
			return false;
		}

		OriginalPositions = InParams.ConformerPositions;
		ReferenceIndexByVertex = InParams.ReferenceIndexByVertex;

		int32 NumMapped = 0;
		for (int32& ReferenceIndex : ReferenceIndexByVertex)
		{
			if (!InParams.ReferencePositions.IsValidIndex(ReferenceIndex))
			{
				ReferenceIndex = INDEX_NONE;
				continue;
			}
			++NumMapped;
		}

		if (NumMapped == 0)
		{
			Reset();
			return false;
		}

		// 1. Islands: vertices connected by a triangle or sharing a position (render data splits a card's vertices at seams)
		TArray<int32> Parents;
		Parents.SetNumUninitialized(NumVertices);
		for (int32 VertexIndex = 0; VertexIndex < NumVertices; ++VertexIndex)
		{
			Parents[VertexIndex] = VertexIndex;
		}

		TArray<TPair<int32, int32>> WeldedPairs;
		if (!InParams.ConformerTriangles.IsEmpty())
		{
			for (const FIntVector3& Triangle : InParams.ConformerTriangles)
			{
				if (IsValidTriangle(Triangle, NumVertices))
				{
					Union(Parents, Triangle.X, Triangle.Y);
					Union(Parents, Triangle.X, Triangle.Z);
				}
			}

			UE::Geometry::TPointHashGrid3<int32, float> ConformerGrid(ComputeCellSize(OriginalPositions), INDEX_NONE);
			ConformerGrid.Reserve(NumVertices);
			for (int32 VertexIndex = 0; VertexIndex < NumVertices; ++VertexIndex)
			{
				ConformerGrid.InsertPointUnsafe(VertexIndex, OriginalPositions[VertexIndex]);
			}

			TArray<int32> Coincident;
			for (int32 VertexIndex = 0; VertexIndex < NumVertices; ++VertexIndex)
			{
				const FVector3f& Position = OriginalPositions[VertexIndex];
				Coincident.Reset();
				ConformerGrid.FindPointsInBall(Position, CoincidentDistance,
					[this, &Position](int32 InOther)
					{
						return FVector3f::DistSquared(Position, OriginalPositions[InOther]);
					},
					Coincident);
				for (const int32 Other : Coincident)
				{
					if (Other > VertexIndex)
					{
						Union(Parents, VertexIndex, Other);
						WeldedPairs.Emplace(VertexIndex, Other);
					}
				}
			}
		}

		TArray<int32> IslandByRoot;
		IslandByRoot.Init(INDEX_NONE, NumVertices);
		IslandByVertex.SetNumUninitialized(NumVertices);
		int32 NumIslands = 0;
		for (int32 VertexIndex = 0; VertexIndex < NumVertices; ++VertexIndex)
		{
			const int32 Root = FindRoot(Parents, VertexIndex);
			if (IslandByRoot[Root] == INDEX_NONE)
			{
				IslandByRoot[Root] = NumIslands++;
			}
			IslandByVertex[VertexIndex] = IslandByRoot[Root];
		}

		// 2. Each island's vertices and snapped vertices, as ranges of one array each
		TArray<int32> IslandVertexStart;
		TArray<int32> IslandVertices;
		TArray<int32> IslandMappedStart;
		TArray<int32> IslandMapped;
		{
			IslandVertexStart.Init(0, NumIslands + 1);
			IslandMappedStart.Init(0, NumIslands + 1);
			for (int32 VertexIndex = 0; VertexIndex < NumVertices; ++VertexIndex)
			{
				++IslandVertexStart[IslandByVertex[VertexIndex] + 1];
				if (ReferenceIndexByVertex[VertexIndex] != INDEX_NONE)
				{
					++IslandMappedStart[IslandByVertex[VertexIndex] + 1];
				}
			}
			for (int32 IslandIndex = 0; IslandIndex < NumIslands; ++IslandIndex)
			{
				IslandVertexStart[IslandIndex + 1] += IslandVertexStart[IslandIndex];
				IslandMappedStart[IslandIndex + 1] += IslandMappedStart[IslandIndex];
			}

			TArray<int32> VertexFill(TConstArrayView<int32>(IslandVertexStart).LeftChop(1));
			TArray<int32> MappedFill(TConstArrayView<int32>(IslandMappedStart).LeftChop(1));
			IslandVertices.SetNumUninitialized(NumVertices);
			IslandMapped.SetNumUninitialized(NumMapped);
			for (int32 VertexIndex = 0; VertexIndex < NumVertices; ++VertexIndex)
			{
				const int32 IslandIndex = IslandByVertex[VertexIndex];
				IslandVertices[VertexFill[IslandIndex]++] = VertexIndex;
				if (ReferenceIndexByVertex[VertexIndex] != INDEX_NONE)
				{
					IslandMapped[MappedFill[IslandIndex]++] = VertexIndex;
				}
			}
		}

		// 3. Islands without a snapped vertex: their vertex nearest to a snapped vertex, and that snapped vertex
		TArray<int32> IslandSeedVertex;
		TArray<int32> IslandAnchorVertex;
		IslandSeedVertex.Init(INDEX_NONE, NumIslands);
		IslandAnchorVertex.Init(INDEX_NONE, NumIslands);
		{
			const float MappedCellSize = ComputeCellSize(OriginalPositions);
			UE::Geometry::TPointHashGrid3<int32, float> MappedGrid(MappedCellSize, INDEX_NONE);
			for (const int32 MappedVertex : IslandMapped)
			{
				MappedGrid.InsertPointUnsafe(MappedVertex, OriginalPositions[MappedVertex]);
			}

			const FBox3f AllBounds = FBox3f(InParams.ConformerPositions.GetData(), NumVertices) + FBox3f(InParams.ReferencePositions.GetData(), InParams.ReferencePositions.Num());
			const float MaxRadius = 2.0f * FMath::Max(AllBounds.GetSize().Size(), MappedCellSize);

			TArray<float> BestDistanceSquared;
			BestDistanceSquared.Init(TNumericLimits<float>::Max(), NumIslands);
			for (int32 VertexIndex = 0; VertexIndex < NumVertices; ++VertexIndex)
			{
				const int32 IslandIndex = IslandByVertex[VertexIndex];
				if (IslandMappedStart[IslandIndex + 1] > IslandMappedStart[IslandIndex])
				{
					continue;
				}

				const FVector3f& Position = OriginalPositions[VertexIndex];
				for (float Radius = MappedCellSize; Radius <= MaxRadius; Radius *= 2.0f)
				{
					const TPair<int32, float> Nearest = MappedGrid.FindNearestInRadius(Position, Radius,
						[this, &Position](int32 InMapped)
						{
							return FVector3f::DistSquared(Position, OriginalPositions[InMapped]);
						});
					if (Nearest.Key != INDEX_NONE)
					{
						if (Nearest.Value < BestDistanceSquared[IslandIndex])
						{
							BestDistanceSquared[IslandIndex] = Nearest.Value;
							IslandAnchorVertex[IslandIndex] = Nearest.Key;
							IslandSeedVertex[IslandIndex] = VertexIndex;
						}
						break;
					}
				}
			}
		}

		// 4. Roots: one per card; one per snapped reference vertex of a strip, an island whose roots spread along it
		TArray<int32> RootSeedVertex;
		TArray<int32> RootIsland;
		TArray<bool> IslandIsStrip;
		IslandIsStrip.Init(false, NumIslands);
		FrameByIsland.Init(INDEX_NONE, NumIslands);
		{
			TArray<int32> Mapped;
			for (int32 IslandIndex = 0; IslandIndex < NumIslands; ++IslandIndex)
			{
				Mapped.Reset();
				Mapped.Append(TConstArrayView<int32>(IslandMapped).Slice(IslandMappedStart[IslandIndex], IslandMappedStart[IslandIndex + 1] - IslandMappedStart[IslandIndex]));
				Mapped.Sort(
					[this](int32 InA, int32 InB)
					{
						return ReferenceIndexByVertex[InA] < ReferenceIndexByVertex[InB];
					});

				// Groups of snapped vertices on the same reference vertex
				TArray<int32, TInlineAllocator<16>> GroupStarts;
				for (int32 Slot = 0; Slot < Mapped.Num(); ++Slot)
				{
					if (Slot == 0 || ReferenceIndexByVertex[Mapped[Slot]] != ReferenceIndexByVertex[Mapped[Slot - 1]])
					{
						GroupStarts.Add(Slot);
					}
				}
				GroupStarts.Add(Mapped.Num());
				const int32 NumGroups = GroupStarts.Num() - 1;

				if (NumGroups >= 2)
				{
					FBox3f RootBounds(ForceInit);
					FVector3f RootCentroid = FVector3f::ZeroVector;
					for (const int32 MappedVertex : Mapped)
					{
						RootBounds += OriginalPositions[MappedVertex];
						RootCentroid += OriginalPositions[MappedVertex];
					}
					RootCentroid /= static_cast<float>(Mapped.Num());

					float ReachSquared = 0.0f;
					for (int32 Slot = IslandVertexStart[IslandIndex]; Slot < IslandVertexStart[IslandIndex + 1]; ++Slot)
					{
						ReachSquared = FMath::Max(ReachSquared, FVector3f::DistSquared(OriginalPositions[IslandVertices[Slot]], RootCentroid));
					}
					IslandIsStrip[IslandIndex] = RootBounds.GetSize().Size() > StripRootSpread * FMath::Sqrt(ReachSquared);
				}

				const int32 NumIslandRoots = IslandIsStrip[IslandIndex] ? NumGroups : 1;
				for (int32 RootSlot = 0; RootSlot < NumIslandRoots; ++RootSlot)
				{
					FRoot& Root = Roots.AddDefaulted_GetRef();
					RootIsland.Add(IslandIndex);
					RootSeedVertex.Add(IslandSeedVertex[IslandIndex]);
					Root.AnchorVertex = IslandAnchorVertex[IslandIndex];
					Root.MappedStart = MappedVertices.Num();
					const int32 First = IslandIsStrip[IslandIndex] ? GroupStarts[RootSlot] : 0;
					const int32 Last = IslandIsStrip[IslandIndex] ? GroupStarts[RootSlot + 1] : Mapped.Num();
					for (int32 Slot = First; Slot < Last; ++Slot)
					{
						MappedVertices.Add(Mapped[Slot]);
					}
					Root.MappedCount = Last - First;
				}

				if (IslandIsStrip[IslandIndex])
				{
					++NumStripIslands;
				}
				else
				{
					FrameByIsland[IslandIndex] = Roots.Num() - 1;
				}
			}
		}

		// 5. Root frames: the reference triangle nearest to the root, among the triangles around its snapped vertices
		if (!InParams.ReferenceTriangles.IsEmpty())
		{
			const FReferenceAdjacency Adjacency(InParams.ReferencePositions, InParams.ReferenceTriangles);
			TArray<int32> Candidates;
			TArray<int32> CornerTriangles;

			for (int32 RootIndex = 0; RootIndex < Roots.Num(); ++RootIndex)
			{
				FRoot& Root = Roots[RootIndex];
				FVector3f RootPosition = FVector3f::ZeroVector;
				Candidates.Reset();

				if (Root.MappedCount > 0)
				{
					for (int32 Slot = Root.MappedStart; Slot < Root.MappedStart + Root.MappedCount; ++Slot)
					{
						RootPosition += OriginalPositions[MappedVertices[Slot]];
						Adjacency.GatherTriangles(ReferenceIndexByVertex[MappedVertices[Slot]], Candidates);
					}
					RootPosition /= static_cast<float>(Root.MappedCount);
				}
				else if (Root.AnchorVertex != INDEX_NONE)
				{
					RootPosition = OriginalPositions[RootSeedVertex[RootIndex]];
					Adjacency.GatherTriangles(ReferenceIndexByVertex[Root.AnchorVertex], Candidates);
				}

				double BestDistanceSquared = TNumericLimits<double>::Max();
				for (const int32 Candidate : Candidates)
				{
					const FIntVector3& Triangle = Adjacency.GetTriangle(Candidate);
					const FVector A(InParams.ReferencePositions[Triangle.X]);
					const FVector B(InParams.ReferencePositions[Triangle.Y]);
					const FVector C(InParams.ReferencePositions[Triangle.Z]);
					const FVector Closest = FMath::ClosestPointOnTriangleToPoint(FVector(RootPosition), A, B, C);
					const double DistanceSquared = FVector::DistSquared(Closest, FVector(RootPosition));
					if (DistanceSquared < BestDistanceSquared)
					{
						BestDistanceSquared = DistanceSquared;
						Root.RootTriangle = Triangle;
						Root.RootBarycentrics = FVector3f(FMath::ComputeBaryCentric2D(Closest, A, B, C));
					}
				}

				if (!Root.IsRigid())
				{
					continue;
				}

				const int32 Corners[3] = { Root.RootTriangle.X, Root.RootTriangle.Y, Root.RootTriangle.Z };
				for (int32 Corner = 0; Corner < 3; ++Corner)
				{
					CornerTriangles.Reset();
					Adjacency.GatherTriangles(Corners[Corner], CornerTriangles);
					Root.NormalTriangleStart[Corner] = NormalTriangles.Num();
					Root.NormalTriangleCount[Corner] = CornerTriangles.Num();
					for (const int32 CornerTriangle : CornerTriangles)
					{
						NormalTriangles.Add(Adjacency.GetTriangle(CornerTriangle));
					}
				}

				if (!ComputeFrame(Root, InParams.ReferencePositions, Root.RestFrame))
				{
					// A degenerate root: its vertices only translate
					Root.RootTriangle = FIntVector3(INDEX_NONE);
					for (int32 Corner = 0; Corner < 3; ++Corner)
					{
						Root.NormalTriangleCount[Corner] = 0;
					}
				}
			}
		}

		// 6. Each root's snapped centroid at bind time, and the islands that rotate
		{
			TArray<bool> IslandRotates;
			IslandRotates.Init(false, NumIslands);
			for (int32 RootIndex = 0; RootIndex < Roots.Num(); ++RootIndex)
			{
				FRoot& Root = Roots[RootIndex];
				if (Root.MappedCount > 0)
				{
					FVector3f Centroid = FVector3f::ZeroVector;
					for (int32 Slot = Root.MappedStart; Slot < Root.MappedStart + Root.MappedCount; ++Slot)
					{
						Centroid += OriginalPositions[MappedVertices[Slot]];
					}
					Root.RestMappedCentroid = Centroid / static_cast<float>(Root.MappedCount);
					Root.RestMappedCentroidLocal = Root.RestFrame.ToFramePoint(Root.RestMappedCentroid);
				}
				IslandRotates[RootIsland[RootIndex]] |= Root.IsRigid();
			}
			for (const bool bRotates : IslandRotates)
			{
				NumRigidIslands += bRotates ? 1 : 0;
			}
		}

		// 7. Strips: the nearest roots of every vertex along the mesh (triangle edges, welded vertices at no distance)
		constexpr int32 MaxLabels = MaxStripInfluences + 1;
		struct FLabel
		{
			int32 Root = INDEX_NONE;
			float Distance = 0.0f;
		};
		TArray<FLabel> Labels;
		TArray<uint8> NumLabels;
		TArray<int32> NearestParent;
		TArray<int32> SettleOrder;
		TArray<int32> BaseVertex;
		if (NumStripIslands > 0)
		{
			TArray<int32> EdgeStart;
			TArray<TPair<int32, float>> Edges;
			{
				TArray<TPair<int32, int32>> Pairs = WeldedPairs;
				for (const FIntVector3& Triangle : InParams.ConformerTriangles)
				{
					if (IsValidTriangle(Triangle, NumVertices) && IslandIsStrip[IslandByVertex[Triangle.X]])
					{
						Pairs.Emplace(Triangle.X, Triangle.Y);
						Pairs.Emplace(Triangle.Y, Triangle.Z);
						Pairs.Emplace(Triangle.Z, Triangle.X);
					}
				}

				EdgeStart.Init(0, NumVertices + 1);
				for (const TPair<int32, int32>& Pair : Pairs)
				{
					++EdgeStart[Pair.Key + 1];
					++EdgeStart[Pair.Value + 1];
				}
				for (int32 VertexIndex = 0; VertexIndex < NumVertices; ++VertexIndex)
				{
					EdgeStart[VertexIndex + 1] += EdgeStart[VertexIndex];
				}

				TArray<int32> Fill(TConstArrayView<int32>(EdgeStart).LeftChop(1));
				Edges.SetNumUninitialized(EdgeStart.Last());
				for (const TPair<int32, int32>& Pair : Pairs)
				{
					const float Length = FVector3f::Dist(OriginalPositions[Pair.Key], OriginalPositions[Pair.Value]);
					Edges[Fill[Pair.Key]++] = TPair<int32, float>(Pair.Value, Length);
					Edges[Fill[Pair.Value]++] = TPair<int32, float>(Pair.Key, Length);
				}
			}

			struct FQueued
			{
				float Distance = 0.0f;
				int32 Vertex = INDEX_NONE;
				int32 Root = INDEX_NONE;
				int32 From = INDEX_NONE;
			};
			const auto QueueOrder = [](const FQueued& InA, const FQueued& InB)
			{
				return InA.Distance < InB.Distance;
			};

			Labels.SetNum(NumVertices * MaxLabels);
			NumLabels.Init(0, NumVertices);
			NearestParent.Init(INDEX_NONE, NumVertices);
			const auto HasLabel = [&Labels, &NumLabels](int32 InVertex, int32 InRoot)
			{
				for (int32 Slot = 0; Slot < NumLabels[InVertex]; ++Slot)
				{
					if (Labels[InVertex * MaxLabels + Slot].Root == InRoot)
					{
						return true;
					}
				}
				return false;
			};

			TArray<FQueued> Queue;
			for (int32 RootIndex = 0; RootIndex < Roots.Num(); ++RootIndex)
			{
				if (IslandIsStrip[RootIsland[RootIndex]])
				{
					const FRoot& Root = Roots[RootIndex];
					for (int32 Slot = Root.MappedStart; Slot < Root.MappedStart + Root.MappedCount; ++Slot)
					{
						Queue.HeapPush(FQueued{ 0.0f, MappedVertices[Slot], RootIndex, INDEX_NONE }, QueueOrder);
					}
				}
			}

			while (!Queue.IsEmpty())
			{
				FQueued Entry;
				Queue.HeapPop(Entry, QueueOrder, EAllowShrinking::No);
				if (NumLabels[Entry.Vertex] >= MaxLabels || HasLabel(Entry.Vertex, Entry.Root))
				{
					continue;
				}

				if (NumLabels[Entry.Vertex] == 0)
				{
					NearestParent[Entry.Vertex] = Entry.From;
					SettleOrder.Add(Entry.Vertex);
				}
				Labels[Entry.Vertex * MaxLabels + NumLabels[Entry.Vertex]++] = FLabel{ Entry.Root, Entry.Distance };
				for (int32 Slot = EdgeStart[Entry.Vertex]; Slot < EdgeStart[Entry.Vertex + 1]; ++Slot)
				{
					const int32 Neighbor = Edges[Slot].Key;
					if (NumLabels[Neighbor] < MaxLabels && !HasLabel(Neighbor, Entry.Root))
					{
						Queue.HeapPush(FQueued{ Entry.Distance + Edges[Slot].Value, Neighbor, Entry.Root, Entry.Vertex }, QueueOrder);
					}
				}
			}
		}

		// The base of each strip vertex, where its root weights are taken: itself near the roots, where neighboring roots blend
		// across the strip; further out, the base of the previous vertex on its path to its nearest root, so a lash takes the
		// weights at its foot along its whole length and turns as one piece (weights taken at the tip would blend the tips of
		// neighboring lashes, which are about as far from each other's roots as from their own)
		if (NumStripIslands > 0)
		{
			// Per strip island: half the median distance between a root and the nearest other root
			TArray<TArray<float>> RootSpacings;
			RootSpacings.SetNum(NumIslands);
			for (int32 RootIndex = 0; RootIndex < Roots.Num(); ++RootIndex)
			{
				const int32 IslandIndex = RootIsland[RootIndex];
				if (!IslandIsStrip[IslandIndex])
				{
					continue;
				}
				float Nearest = TNumericLimits<float>::Max();
				for (int32 OtherIndex = 0; OtherIndex < Roots.Num(); ++OtherIndex)
				{
					if (OtherIndex != RootIndex && RootIsland[OtherIndex] == IslandIndex)
					{
						Nearest = FMath::Min(Nearest, FVector3f::Distance(Roots[RootIndex].RestMappedCentroid, Roots[OtherIndex].RestMappedCentroid));
					}
				}
				RootSpacings[IslandIndex].Add(Nearest);
			}
			TArray<float> BaseRadius;
			BaseRadius.Init(0.0f, NumIslands);
			for (int32 IslandIndex = 0; IslandIndex < NumIslands; ++IslandIndex)
			{
				if (!RootSpacings[IslandIndex].IsEmpty())
				{
					RootSpacings[IslandIndex].Sort();
					BaseRadius[IslandIndex] = 0.5f * RootSpacings[IslandIndex][RootSpacings[IslandIndex].Num() / 2];
				}
			}

			// In the order the search reached each vertex, so a parent always comes before its children, even across a weld at no distance
			BaseVertex.Init(INDEX_NONE, NumVertices);
			for (const int32 VertexIndex : SettleOrder)
			{
				const int32 Parent = NearestParent[VertexIndex];
				const bool bNearRoots = Labels[VertexIndex * MaxLabels].Distance <= BaseRadius[IslandByVertex[VertexIndex]];
				BaseVertex[VertexIndex] = bNearRoots || Parent == INDEX_NONE || BaseVertex[Parent] == INDEX_NONE ? VertexIndex : BaseVertex[Parent];
			}
		}

		// 8. Per unsnapped vertex, the roots it follows: its card's frame, or the nearest roots of its strip base with weights that
		// reach zero at the next nearest root (Franke-Little inverse distance), so the set of roots changes without a jump
		InfluenceStart.Init(0, NumVertices + 1);
		for (int32 VertexIndex = 0; VertexIndex < NumVertices; ++VertexIndex)
		{
			InfluenceStart[VertexIndex] = Influences.Num();
			if (ReferenceIndexByVertex[VertexIndex] != INDEX_NONE)
			{
				continue;
			}

			const int32 IslandIndex = IslandByVertex[VertexIndex];
			const FVector3f& Position = OriginalPositions[VertexIndex];
			const auto AddInfluence = [this, &Position](int32 InRoot, float InWeight)
			{
				const FRoot& Root = Roots[InRoot];
				Influences.Add(FInfluence{ InRoot, InWeight, Root.IsRigid() ? Root.RestFrame.ToFramePoint(Position) : Position });
			};

			if (!IslandIsStrip[IslandIndex])
			{
				AddInfluence(FrameByIsland[IslandIndex], 1.0f);
				continue;
			}

			const int32 Base = BaseVertex.IsValidIndex(VertexIndex) && BaseVertex[VertexIndex] != INDEX_NONE ? BaseVertex[VertexIndex] : VertexIndex;
			const int32 Count = NumLabels[Base];
			if (Count == 0)
			{
				continue;
			}

			const FLabel* VertexLabels = &Labels[Base * MaxLabels];
			const int32 NumUsed = FMath::Min(Count, MaxStripInfluences);
			const float Cutoff = Count > NumUsed ? VertexLabels[NumUsed].Distance : VertexLabels[Count - 1].Distance * 1.5f + UE_KINDA_SMALL_NUMBER;

			float Weights[MaxStripInfluences] = {};
			float WeightSum = 0.0f;
			for (int32 Slot = 0; Slot < NumUsed; ++Slot)
			{
				const float Distance = FMath::Max(VertexLabels[Slot].Distance, UE_KINDA_SMALL_NUMBER);
				Weights[Slot] = FMath::Square(FMath::Max(Cutoff - Distance, 0.0f) / (Cutoff * Distance));
				WeightSum += Weights[Slot];
			}

			if (WeightSum <= 0.0f)
			{
				// Every used root is as far as the next one (the labels are sorted): no root is nearer, so they share the vertex
				for (int32 Slot = 0; Slot < NumUsed; ++Slot)
				{
					AddInfluence(VertexLabels[Slot].Root, 1.0f / static_cast<float>(NumUsed));
				}
				continue;
			}

			for (int32 Slot = 0; Slot < NumUsed; ++Slot)
			{
				if (Weights[Slot] > 0.0f)
				{
					AddInfluence(VertexLabels[Slot].Root, Weights[Slot] / WeightSum);
				}
			}
		}
		InfluenceStart[NumVertices] = Influences.Num();

		// 9. Every reference vertex Evaluate reads
		for (const int32 ReferenceIndex : ReferenceIndexByVertex)
		{
			if (ReferenceIndex != INDEX_NONE)
			{
				RequiredReferenceVertices.Add(ReferenceIndex);
			}
		}
		for (const FIntVector3& Triangle : NormalTriangles)
		{
			RequiredReferenceVertices.Append({ Triangle.X, Triangle.Y, Triangle.Z });
		}
		RequiredReferenceVertices.Sort();
		RequiredReferenceVertices.SetNum(Algo::Unique(RequiredReferenceVertices));
		MaxReferenceIndex = RequiredReferenceVertices.Last();

		return true;
	}

	FVector3f FSnapRigidBinding::ComputeCornerNormal(const FRoot& InRoot, int32 InCorner, TConstArrayView<FVector3f> InPositions) const
	{
		FVector3f Normal = FVector3f::ZeroVector;
		const int32 Start = InRoot.NormalTriangleStart[InCorner];
		for (int32 Slot = Start; Slot < Start + InRoot.NormalTriangleCount[InCorner]; ++Slot)
		{
			Normal += SnapRigid::TriangleNormal(NormalTriangles[Slot], InPositions);
		}
		// Area-weighted, so the tolerance is the smallest float: a fixed one would drop the normal of a small triangle
		return Normal.GetSafeNormal(TNumericLimits<float>::Min(), FVector3f::ZeroVector);
	}

	bool FSnapRigidBinding::ComputeFrame(const FRoot& InRoot, TConstArrayView<FVector3f> InPositions, UE::Geometry::FFrame3f& OutFrame) const
	{
		if (!InRoot.IsRigid())
		{
			return false;
		}

		return SnapRigid::MakeSurfaceFrame(
			InPositions[InRoot.RootTriangle.X], InPositions[InRoot.RootTriangle.Y], InPositions[InRoot.RootTriangle.Z],
			ComputeCornerNormal(InRoot, 0, InPositions), ComputeCornerNormal(InRoot, 1, InPositions), ComputeCornerNormal(InRoot, 2, InPositions),
			InRoot.RootBarycentrics, OutFrame);
	}

	FVector3f FSnapRigidBinding::ComputeDrivenMappedCentroid(const FRoot& InRoot, TConstArrayView<FVector3f> InDriverPositions) const
	{
		FVector3f Centroid = FVector3f::ZeroVector;
		for (int32 Slot = InRoot.MappedStart; Slot < InRoot.MappedStart + InRoot.MappedCount; ++Slot)
		{
			Centroid += InDriverPositions[ReferenceIndexByVertex[MappedVertices[Slot]]];
		}
		return Centroid / static_cast<float>(FMath::Max(InRoot.MappedCount, 1));
	}

	bool FSnapRigidBinding::Evaluate(TConstArrayView<FVector3f> InDriverPositions, TArray<FVector3f>& OutPositions) const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FSnapRigidBinding::Evaluate);

		if (!IsBound() || InDriverPositions.Num() <= MaxReferenceIndex)
		{
			return false;
		}

		// Per root: the driven frame and the translation that keeps its snapped vertices' centroid, or a plain translation
		struct FRootMotion
		{
			UE::Geometry::FFrame3f Frame;
			FVector3f Translation = FVector3f::ZeroVector;
			bool bRigid = false;
		};

		TArray<FRootMotion> Motions;
		Motions.SetNum(Roots.Num());
		ParallelFor(TEXT("SnapRigidRoots"), Roots.Num(), 64,
			[this, InDriverPositions, &Motions](int32 RootIndex)
			{
				const FRoot& Root = Roots[RootIndex];
				FRootMotion& Motion = Motions[RootIndex];
				Motion.bRigid = ComputeFrame(Root, InDriverPositions, Motion.Frame);
				if (Motion.bRigid)
				{
					if (Root.MappedCount > 0)
					{
						Motion.Translation = ComputeDrivenMappedCentroid(Root, InDriverPositions) - Motion.Frame.FromFramePoint(Root.RestMappedCentroidLocal);
					}
				}
				else if (Root.MappedCount > 0)
				{
					Motion.Translation = ComputeDrivenMappedCentroid(Root, InDriverPositions) - Root.RestMappedCentroid;
				}
				else if (Root.AnchorVertex != INDEX_NONE)
				{
					Motion.Translation = InDriverPositions[ReferenceIndexByVertex[Root.AnchorVertex]] - OriginalPositions[Root.AnchorVertex];
				}
			});

		OutPositions.SetNumUninitialized(OriginalPositions.Num());
		ParallelFor(TEXT("SnapRigidVertices"), OriginalPositions.Num(), 1024,
			[this, InDriverPositions, &Motions, &OutPositions](int32 VertexIndex)
			{
				const int32 ReferenceIndex = ReferenceIndexByVertex[VertexIndex];
				if (ReferenceIndex != INDEX_NONE)
				{
					OutPositions[VertexIndex] = InDriverPositions[ReferenceIndex];
					return;
				}

				const int32 Start = InfluenceStart[VertexIndex];
				const int32 End = InfluenceStart[VertexIndex + 1];
				if (Start == End)
				{
					OutPositions[VertexIndex] = OriginalPositions[VertexIndex];
					return;
				}

				FVector3f Position = FVector3f::ZeroVector;
				for (int32 Slot = Start; Slot < End; ++Slot)
				{
					const FInfluence& Influence = Influences[Slot];
					const FRootMotion& Motion = Motions[Influence.Root];
					const FRoot& Root = Roots[Influence.Root];
					FVector3f Moved;
					if (Motion.bRigid)
					{
						Moved = Motion.Frame.FromFramePoint(Influence.Local) + Motion.Translation;
					}
					else if (Root.IsRigid())
					{
						// The driven root degenerated (e.g. a collapsed triangle): keep the shape at its bind-time orientation
						Moved = Root.RestFrame.FromFramePoint(Influence.Local) + Motion.Translation;
					}
					else
					{
						Moved = Influence.Local + Motion.Translation;
					}
					Position += Moved * Influence.Weight;
				}
				OutPositions[VertexIndex] = Position;
			});

		return true;
	}

	bool FSnapRigidBinding::IsBound() const
	{
		return !OriginalPositions.IsEmpty() && !MappedVertices.IsEmpty();
	}

	int32 FSnapRigidBinding::GetNumVertices() const
	{
		return OriginalPositions.Num();
	}

	int32 FSnapRigidBinding::GetNumIslands() const
	{
		return FrameByIsland.Num();
	}

	int32 FSnapRigidBinding::GetNumRigidIslands() const
	{
		return NumRigidIslands;
	}

	int32 FSnapRigidBinding::GetNumStripIslands() const
	{
		return NumStripIslands;
	}

	int32 FSnapRigidBinding::GetIslandOfVertex(int32 InVertexIndex) const
	{
		return IslandByVertex.IsValidIndex(InVertexIndex) ? IslandByVertex[InVertexIndex] : INDEX_NONE;
	}

	int32 FSnapRigidBinding::GetNumFrames() const
	{
		return Roots.Num();
	}

	int32 FSnapRigidBinding::GetFrameOfIsland(int32 InIslandIndex) const
	{
		return FrameByIsland.IsValidIndex(InIslandIndex) ? FrameByIsland[InIslandIndex] : INDEX_NONE;
	}

	TConstArrayView<int32> FSnapRigidBinding::GetRequiredReferenceVertices() const
	{
		return RequiredReferenceVertices;
	}

	int32 FSnapRigidBinding::GetMaxReferenceIndex() const
	{
		return MaxReferenceIndex;
	}

	bool FSnapRigidBinding::GetRestFrame(int32 InFrameIndex, UE::Geometry::FFrame3f& OutFrame) const
	{
		if (!Roots.IsValidIndex(InFrameIndex) || !Roots[InFrameIndex].IsRigid())
		{
			return false;
		}
		OutFrame = Roots[InFrameIndex].RestFrame;
		return true;
	}

	bool FSnapRigidBinding::ComputeDrivenFrame(int32 InFrameIndex, TConstArrayView<FVector3f> InDriverPositions, UE::Geometry::FFrame3f& OutFrame) const
	{
		if (!Roots.IsValidIndex(InFrameIndex) || InDriverPositions.Num() <= MaxReferenceIndex)
		{
			return false;
		}
		return ComputeFrame(Roots[InFrameIndex], InDriverPositions, OutFrame);
	}
}
