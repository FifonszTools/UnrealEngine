// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Conformers/SnapConformer.h"

// Core
#include "ProfilingDebugging/CpuProfilerTrace.h"

// Engine
#include "Engine/SkeletalMesh.h"
#include "PrimitiveDrawInterface.h"
#include "PrimitiveDrawingUtils.h"

// GeometryCore
#include "Spatial/PointHashGrid3.h"

// CharacterMeshConformer
#include "CharacterMeshConformerLog.h"
#include "Conformers/SnapConformerRigid.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SnapConformer)

namespace
{
	TAutoConsoleVariable<bool> CVarSnapConformerDebugDraw(
		TEXT("MeshConformer.SnapConformer.DebugDraw"),
		false,
		TEXT("Enable debug drawing for USnapConformer. In place: reference vertices (green) and bind-time vertices, snapped (red) or not (blue). ")
		TEXT("Offset along X: target vertices (white) and conformed vertices, snapped (magenta) or not (yellow), with a silver line from each bind-time position, ")
		TEXT("and each root frame on the target, one per card or strip root (tangent red, bitangent green, normal blue)."),
		ECVF_Default);

	TAutoConsoleVariable<bool> CVarSnapConformerDebugDrawGrid(
		TEXT("MeshConformer.SnapConformer.DebugDraw.Grid"),
		false,
		TEXT("Draw the spatial hash grid used during USnapConformer::Bind."),
		ECVF_Default);

	bool IsAnyDebugViewEnabled()
	{
		return CVarSnapConformerDebugDraw.GetValueOnGameThread() || CVarSnapConformerDebugDrawGrid.GetValueOnGameThread();
	}

	float ComputeGridCellSize(const FBoxSphereBounds& InMeshBounds, int32 InSpatialHashDivisions)
	{
		const float SpatialHashDivisionsSafe = static_cast<float>(FMath::Max(InSpatialHashDivisions, 1));
		return FMath::Max(static_cast<float>(InMeshBounds.BoxExtent.GetMax() * 2.0) / SpatialHashDivisionsSafe, UE_KINDA_SMALL_NUMBER);
	}
}

void FSnapConformerDebugData::ResetUpdateData()
{
	TargetVertices.Empty();
	ConformedVertices.Empty();
	CardFrames.Empty();
}

void USnapConformer::BeginDestroy()
{
	if (DebugDrawCVarChangedHandle.IsValid())
	{
		CVarSnapConformerDebugDraw.AsVariable()->OnChangedDelegate().Remove(DebugDrawCVarChangedHandle);
		DebugDrawCVarChangedHandle.Reset();
	}

	if (DebugDrawGridCVarChangedHandle.IsValid())
	{
		CVarSnapConformerDebugDrawGrid.AsVariable()->OnChangedDelegate().Remove(DebugDrawGridCVarChangedHandle);
		DebugDrawGridCVarChangedHandle.Reset();
	}

	Super::BeginDestroy();
}

bool USnapConformer::Bind(USkeletalMesh* InConformerMesh, USkeletalMesh* InReferenceMesh)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(USnapConformer::Bind);

	if (!IsValid(InConformerMesh))
	{
		UE_LOGF(LogCharacterMeshConformer, Error, "USnapConformer::Bind called with invalid conformer mesh");
		return false;
	}

	if (!IsValid(InReferenceMesh))
	{
		UE_LOGF(LogCharacterMeshConformer, Error, "USnapConformer::Bind called with invalid reference mesh");
		return false;
	}

	ConformerMesh = InConformerMesh;

	if (!DebugDrawCVarChangedHandle.IsValid())
	{
		DebugDrawCVarChangedHandle = CVarSnapConformerDebugDraw.AsVariable()->OnChangedDelegate().AddUObject(this, &USnapConformer::OnDebugDrawCVarChanged);
	}

	if (!DebugDrawGridCVarChangedHandle.IsValid())
	{
		DebugDrawGridCVarChangedHandle = CVarSnapConformerDebugDrawGrid.AsVariable()->OnChangedDelegate().AddUObject(this, &USnapConformer::OnDebugDrawCVarChanged);
	}

	VertexMapping.Empty();
	OriginalVertices.Reset();
	RigidBinding.Reset();
	DebugData.Reset();
	ReferenceMesh = InReferenceMesh;
	LastTargetMesh.Reset();

	// Read vertices from mesh description for stable ordering
	TArray<FVector3f> ReferenceMeshVertices;
	if (!GetMeshDescriptionVertices(InReferenceMesh, ReferenceMeshVertices))
	{
		UE_LOGF(LogCharacterMeshConformer, Error, "USnapConformer::Bind failed to read reference mesh vertices from %ls", *InReferenceMesh->GetName());
		return false;
	}

	if (!GetMeshDescriptionVertices(InConformerMesh, OriginalVertices))
	{
		UE_LOGF(LogCharacterMeshConformer, Error, "USnapConformer::Bind failed to read conformer mesh vertices from %ls", *InConformerMesh->GetName());
		return false;
	}

	// Build a spatial hash of the reference mesh vertices for fast coincident lookup
	const FBoxSphereBounds& MeshBounds = InReferenceMesh->GetBounds();
	const float CellSize = ComputeGridCellSize(MeshBounds, SpatialHashDivisions);
	UE::Geometry::TPointHashGrid3<int32, float> SpatialHash(CellSize, INDEX_NONE);
	SpatialHash.Reserve(ReferenceMeshVertices.Num());

	for (int32 ReferenceIndex = 0; ReferenceIndex < ReferenceMeshVertices.Num(); ++ReferenceIndex)
	{
		SpatialHash.InsertPointUnsafe(ReferenceIndex, ReferenceMeshVertices[ReferenceIndex]);
	}

	// Find coincident vertices between the conformer mesh and the reference mesh (in mesh description space)
	for (int32 ConformerIndex = 0; ConformerIndex < OriginalVertices.Num(); ++ConformerIndex)
	{
		const FVector3f& ConformerPosition = OriginalVertices[ConformerIndex];

		const TPair<int32, float> Result = SpatialHash.FindNearestInRadius(
			ConformerPosition,
			UE_KINDA_SMALL_NUMBER,
			[&ReferenceMeshVertices, &ConformerPosition](int32 ReferenceIndex)
			{
				return FVector3f::DistSquared(ConformerPosition, ReferenceMeshVertices[ReferenceIndex]);
			});

		if (Result.Key != INDEX_NONE)
		{
			VertexMapping.Add(ConformerIndex, Result.Key);
		}
	}

	// Split the conformer mesh into islands (cards, or strips with many roots) and bind them to the frames of their roots' reference triangles.
	// Without triangles the binding falls back to the original rule (each unmapped vertex takes its nearest mapped vertex's translation).
	TArray<FIntVector3> ConformerTriangles;
	TArray<FIntVector3> ReferenceTriangles;
	if (!GetMeshDescriptionTriangles(InConformerMesh, ConformerTriangles) || !GetMeshDescriptionTriangles(InReferenceMesh, ReferenceTriangles))
	{
		UE_LOGF(LogCharacterMeshConformer, Warning, "USnapConformer::Bind could not read the triangles of %ls or %ls: cards only translate",
			*InConformerMesh->GetName(), *InReferenceMesh->GetName());
		ConformerTriangles.Reset();
		ReferenceTriangles.Reset();
	}
	else if (ConformerTriangles.IsEmpty() || ReferenceTriangles.IsEmpty())
	{
		// Islands without root frames would move by their roots' mean translation, which is not the original rule
		ConformerTriangles.Reset();
		ReferenceTriangles.Reset();
	}

	TArray<int32> ReferenceIndexByVertex;
	ReferenceIndexByVertex.Init(INDEX_NONE, OriginalVertices.Num());
	for (const TPair<int32, int32>& Pair : VertexMapping)
	{
		ReferenceIndexByVertex[Pair.Key] = Pair.Value;
	}

	RigidBinding = MakePimpl<UE::CharacterMeshConformer::Private::FSnapRigidBinding>();
	const UE::CharacterMeshConformer::Private::FSnapRigidBinding::FBindParams BindParams
	{
		.ConformerPositions = OriginalVertices,
		.ConformerTriangles = ConformerTriangles,
		.ReferencePositions = ReferenceMeshVertices,
		.ReferenceTriangles = ReferenceTriangles,
		.ReferenceIndexByVertex = ReferenceIndexByVertex,
	};
	if (!RigidBinding->Bind(BindParams))
	{
		RigidBinding.Reset();
	}

	if (IsAnyDebugViewEnabled())
	{
		DebugData = MakeUnique<FSnapConformerDebugData>();
		DebugData->ReferenceVertices = MoveTemp(ReferenceMeshVertices);
		DebugData->GridBounds = MeshBounds.GetBox();
		DebugData->GridCellSize = CellSize;
	}

	return true;
}

bool USnapConformer::IsBound() const
{
	return ConformerMesh != nullptr && !VertexMapping.IsEmpty() && !OriginalVertices.IsEmpty() && RigidBinding.IsValid() && RigidBinding->IsBound();
}

void USnapConformer::Update(USkeletalMesh* InTargetMesh, bool bInRebuildRenderData)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(USnapConformer::Update);

	LastTargetMesh = InTargetMesh;
	UpdateInternal(InTargetMesh, bInRebuildRenderData, false);
}

void USnapConformer::OnDebugDrawCVarChanged(IConsoleVariable* InCVar)
{
	// Not gated on IsBound() so a bind that matched no vertices can still be diagnosed
	if (!ReferenceMesh.IsValid())
	{
		return;
	}

	if (IsAnyDebugViewEnabled())
	{
		CaptureMissingDebugData();
	}
	else
	{
		DebugData.Reset();
	}
}

void USnapConformer::CaptureMissingDebugData()
{
	if (!DebugData)
	{
		DebugData = MakeUnique<FSnapConformerDebugData>();
	}

	if (DebugData->ReferenceVertices.IsEmpty())
	{
		if (USkeletalMesh* Reference = ReferenceMesh.Get())
		{
			GetMeshDescriptionVertices(Reference, DebugData->ReferenceVertices);
			DebugData->GridBounds = Reference->GetBounds().GetBox();
			DebugData->GridCellSize = ComputeGridCellSize(Reference->GetBounds(), SpatialHashDivisions);
		}
	}

	if (CVarSnapConformerDebugDraw.GetValueOnGameThread() && DebugData->ConformedVertices.IsEmpty())
	{
		if (USkeletalMesh* TargetMesh = LastTargetMesh.Get())
		{
			UpdateInternal(TargetMesh, false, true);
		}
	}
}

void USnapConformer::UpdateInternal(USkeletalMesh* InTargetMesh, bool bInRebuildRenderData, bool bInDebugRefreshOnly)
{
	if (!IsBound())
	{
		return;
	}

	// Collect the reference mesh description indices we actually need from the target: the snapped vertices, and the cards' root
	// triangles with the triangles around them (their normals)
	const TConstArrayView<int32> RequiredReferenceVertices = RigidBinding->GetRequiredReferenceVertices();
	TSet<int32> RequiredReferenceIndices;
	RequiredReferenceIndices.Reserve(RequiredReferenceVertices.Num());
	RequiredReferenceIndices.Append(RequiredReferenceVertices);

	// Read only the needed target vertices from the import model, mapped to mesh description order.
	// Bail on failure rather than proceeding, which would write the original bind-time positions
	// back and revert any existing deformation.
	TMap<int32, FVector3f> TargetFaceVertices;
	if (!GetImportModelVerticesAtMeshDescIndices(InTargetMesh, RequiredReferenceIndices, TargetFaceVertices))
	{
		UE_LOGF(LogCharacterMeshConformer, Error, "USnapConformer::Update failed to read target mesh vertices from %ls", *InTargetMesh->GetName());
		return;
	}

	// The driver in reference order; only the required vertices are read
	TArray<FVector3f> DriverVertices;
	DriverVertices.SetNumZeroed(RigidBinding->GetMaxReferenceIndex() + 1);
	for (const int32 ReferenceIndex : RequiredReferenceVertices)
	{
		const FVector3f* TargetVertex = TargetFaceVertices.Find(ReferenceIndex);
		if (!TargetVertex)
		{
			UE_LOGF(LogCharacterMeshConformer, Error, "USnapConformer::Update: %ls has no vertex %d", *InTargetMesh->GetName(), ReferenceIndex);
			return;
		}
		DriverVertices[ReferenceIndex] = *TargetVertex;
	}

	// Snap/rigid algorithm:
	// - Mapped vertices (ones that had an exact positional match with the reference mesh during Bind) are snapped directly to the
	//   corresponding target face vertex position. These are the card roots.
	// - Every other vertex moves rigidly with the frame of its root: rotated from the frame of the root on its reference triangle to
	//   the frame of that triangle on the target. A card (connected island with its roots close together) turns as one body and is
	//   translated so its snapped roots keep their centroid; each lash of a strip (roots spread along the lid) turns with the roots
	//   at its foot. This is MetaHuman's rule for groom cards (HairCardsDeformation.usf with a skinned binding): a sculpt that tilts
	//   or curls the lid turns the lashes, so their tips follow, and a card never shears.
	TArray<FVector3f> ConformedVertices;
	if (!RigidBinding->Evaluate(DriverVertices, ConformedVertices))
	{
		UE_LOGF(LogCharacterMeshConformer, Error, "USnapConformer::Update could not evaluate the binding against %ls", *InTargetMesh->GetName());
		return;
	}

	if (!bInDebugRefreshOnly)
	{
		// Write conformed positions back to the import model using MeshToImportVertexMap
		WriteConformedVerticesToImportModel(ConformerMesh, ConformedVertices, bInRebuildRenderData);
	}

	// The snapshots are only read by DrawDebug
	if (bInDebugRefreshOnly || CVarSnapConformerDebugDraw.GetValueOnGameThread())
	{
		if (!DebugData)
		{
			DebugData = MakeUnique<FSnapConformerDebugData>();
		}

		DebugData->TargetVertices = MoveTemp(TargetFaceVertices);
		DebugData->ConformedVertices = MoveTemp(ConformedVertices);
		DebugData->CardFrames.Reset();
		for (int32 FrameIndex = 0; FrameIndex < RigidBinding->GetNumFrames(); ++FrameIndex)
		{
			UE::Geometry::FFrame3f Frame;
			if (RigidBinding->ComputeDrivenFrame(FrameIndex, DriverVertices, Frame))
			{
				FVector3f Tangent;
				FVector3f Bitangent;
				FVector3f Normal;
				Frame.GetAxes(Tangent, Bitangent, Normal);
				DebugData->CardFrames.Append({ Frame.Origin, Tangent, Bitangent, Normal });
			}
		}
	}
	else if (DebugData)
	{
		DebugData->ResetUpdateData();
	}
}

void USnapConformer::DrawDebug(FPrimitiveDrawInterface* PDI, const FTransform& InLocalToWorld) const
{
	const bool bDrawVertices = CVarSnapConformerDebugDraw.GetValueOnGameThread();
	const bool bDrawGrid = CVarSnapConformerDebugDrawGrid.GetValueOnGameThread();
	// Not gated on IsBound(): a bind that matched no vertices still has its reference vertices and grid, and drawing them is
	// how such a bind is diagnosed. Each view below checks the data it draws.
	if (!PDI || !DebugData || !(bDrawVertices || bDrawGrid))
	{
		return;
	}

	const FSnapConformerDebugData& Debug = *DebugData;

	constexpr float PointSize = 3.0f;

	const auto ToWorld = [&InLocalToWorld](const FVector& InPosition)
	{
		return InLocalToWorld.TransformPosition(InPosition);
	};

	if (bDrawGrid && Debug.GridBounds.IsValid && Debug.GridCellSize > 0.0f)
	{
		const FMatrix LocalToWorldMatrix = InLocalToWorld.ToMatrixWithScale();
		const FVector CellSize(Debug.GridCellSize);

		for (double X = Debug.GridBounds.Min.X; X <= Debug.GridBounds.Max.X; X += Debug.GridCellSize)
		{
			for (double Y = Debug.GridBounds.Min.Y; Y <= Debug.GridBounds.Max.Y; Y += Debug.GridCellSize)
			{
				for (double Z = Debug.GridBounds.Min.Z; Z <= Debug.GridBounds.Max.Z; Z += Debug.GridCellSize)
				{
					const FVector CellMin(X, Y, Z);
					DrawWireBox(PDI, LocalToWorldMatrix, FBox(CellMin, CellMin + CellSize), FLinearColor::Yellow, SDPG_Foreground);
				}
			}
		}
	}

	if (!bDrawVertices)
	{
		return;
	}

	// Bind view, in place: reference mesh in green, conformer mesh in blue, matched vertices in red
	for (const FVector3f& ReferenceVertex : Debug.ReferenceVertices)
	{
		PDI->DrawPoint(ToWorld(FVector(ReferenceVertex)), FLinearColor::Green, PointSize, SDPG_Foreground);
	}

	for (int32 Index = 0; Index < OriginalVertices.Num(); ++Index)
	{
		const FLinearColor Color = VertexMapping.Contains(Index) ? FLinearColor::Red : FLinearColor::Blue;
		PDI->DrawPoint(ToWorld(FVector(OriginalVertices[Index])), Color, PointSize, SDPG_Foreground);
	}

	// Update view, offset so it does not overlap the bind view
	if (Debug.ConformedVertices.Num() != OriginalVertices.Num())
	{
		return;
	}

	const FVector DebugOffset(20.0, 0.0, 0.0);

	// Target mesh (the mesh we're conforming to) in white
	for (const TPair<int32, FVector3f>& TargetPair : Debug.TargetVertices)
	{
		PDI->DrawPoint(ToWorld(FVector(TargetPair.Value) + DebugOffset), FLinearColor::White, PointSize, SDPG_Foreground);
	}

	// Conformed vertices in yellow, snapped (mapped) vertices in magenta, with lines from original
	const FLinearColor LineColor(FColor::Silver);
	for (int32 Index = 0; Index < Debug.ConformedVertices.Num(); ++Index)
	{
		const FLinearColor Color = VertexMapping.Contains(Index) ? FLinearColor(FColor::Magenta) : FLinearColor::Yellow;
		const FVector ConformedPos = ToWorld(FVector(Debug.ConformedVertices[Index]) + DebugOffset);
		const FVector OriginalPos = ToWorld(FVector(OriginalVertices[Index]) + DebugOffset);
		PDI->DrawPoint(ConformedPos, Color, PointSize, SDPG_Foreground);
		PDI->DrawLine(OriginalPos, ConformedPos, LineColor, SDPG_Foreground);
	}

	// Each root frame on the target (one per card, one per strip root): the rotation its unmapped vertices take
	constexpr float AxisLength = 0.3f;
	for (int32 Index = 0; Index + 3 < Debug.CardFrames.Num(); Index += 4)
	{
		const FVector3f& Origin = Debug.CardFrames[Index];
		const FVector WorldOrigin = ToWorld(FVector(Origin) + DebugOffset);
		PDI->DrawLine(WorldOrigin, ToWorld(FVector(Origin + Debug.CardFrames[Index + 1] * AxisLength) + DebugOffset), FLinearColor::Red, SDPG_Foreground);
		PDI->DrawLine(WorldOrigin, ToWorld(FVector(Origin + Debug.CardFrames[Index + 2] * AxisLength) + DebugOffset), FLinearColor::Green, SDPG_Foreground);
		PDI->DrawLine(WorldOrigin, ToWorld(FVector(Origin + Debug.CardFrames[Index + 3] * AxisLength) + DebugOffset), FLinearColor::Blue, SDPG_Foreground);
	}
}
