// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GridSampleGrassComponent.h"
#include "ShowFlags/EditorShowFlags.h"
#include "GridSampleGrassExclusionComponent.h"
#include "Math/ConvexHull2d.h"

#include "Algo/MinElement.h"
#include "Camera/PlayerCameraManager.h"
#include "Chaos/HeightField.h"
#include "Chaos/TriangleMeshImplicitObject.h"
#include "Components/SplineComponent.h"
#include "Curve/CurveUtil.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/MeshComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/LocalPlayer.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GeomTools.h"
#include "HAL/IConsoleManager.h"
#include "GameFramework/PlayerController.h"
#include "Engine/TextureRenderTarget2D.h"
#include "LandscapeComponent.h"
#include "LandscapeDataAccess.h"
#include "LandscapeHeightfieldCollisionComponent.h"
#include "LandscapeLayerInfoObject.h"
#include "LandscapeNaniteComponent.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderUtils.h"
#include "LandscapeMaterialConstants.h"
#include "LandscapeProxy.h"
#include "PhysicsEngine/BodySetup.h"
#include "Polygon2.h"
#include "PrimitiveSceneProxy.h"
#include "SceneManagement.h"
#include "StaticMeshEngineData.h"
#include "UObject/UObjectIterator.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#if WITH_EDITORONLY_DATA
#include "Materials/Material.h"
#endif
#if WITH_EDITOR
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionTextureObjectParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionTextureSampleParameter.h"
#include "Misc/DataValidation.h"
#include "Logging/MessageLog.h"
#include "Misc/UObjectToken.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Editor.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "Editor/IEditorViewportProvider.h"
#endif
#include "Misc/App.h"
#include "Misc/Crc.h"
#include "RHIGlobals.h"
#include "RHITextureReference.h"
#include "TextureResource.h"
#include "UObject/ConstructorHelpers.h"
#include "GridSampleGrassSettings.h"
#include "GridSampleGrassPreset.h"
#include "GridSampleGrassRenderer.h"
#include "GridSampleGrassSceneProxy.h"
#include "GridSampleGrassShaders.h"

DEFINE_LOG_CATEGORY(LogGridSampleGrass);

namespace
{

// Smaller distances would refill the window every few frames while the camera moves.
constexpr float MinLandscapeRecaptureDistanceCm = 100.0f;
// Unbounded axes re-centre once the camera crosses this share of the grid half extent.
constexpr double FollowMarginFraction = 0.5;

TAutoConsoleVariable<float> CVarGridSampleGrassHeightRecaptureDistance(
	TEXT("r.GridSampleGrass.Height.RecaptureDistance"),
	1200.0f,
	TEXT("Camera movement in cm that re-centres the Landscape height window, at least 100. The window margin is never smaller than this, so grass cannot outrun the window."),
	ECVF_Default);

TAutoConsoleVariable<float> CVarGridSampleGrassHeightWindowMargin(
	TEXT("r.GridSampleGrass.Height.WindowMargin"),
	2400.0f,
	TEXT("Extra Landscape coverage in cm beyond each side of the grass grid, raised to the recapture distance when smaller."),
	ECVF_Default);

TAutoConsoleVariable<float> CVarGridSampleGrassHeightRefreshInterval(
	TEXT("r.GridSampleGrass.Height.RefreshInterval"),
	0.0f,
	TEXT("Seconds between periodic Landscape height refills. 0 refills only on movement, streaming and Landscape edits."),
	ECVF_Default);

// Keep enough margin for the camera to move until the next refill.
float GetLandscapeWindowMarginCm()
{
	return FMath::Max3(CVarGridSampleGrassHeightWindowMargin.GetValueOnGameThread(), CVarGridSampleGrassHeightRecaptureDistance.GetValueOnGameThread(), MinLandscapeRecaptureDistanceCm);
}

class FGridSampleGrassAtlasResource final : public FTextureResource
{
public:
	explicit FGridSampleGrassAtlasResource(UGridSampleGrassImpostorAtlas* InOwner)
		: Owner(InOwner)
	{
	}

	virtual uint32 GetSizeX() const override { return Owner->SizeX; }
	virtual uint32 GetSizeY() const override { return Owner->SizeY; }

	virtual void InitRHI(FRHICommandListBase& RHICmdList) override
	{
		const FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D(TEXT("GridSampleGrass.ImpostorAtlas"), GetSizeX(), GetSizeY(), PF_R8G8B8A8)
			.SetNumMips(Owner->NumMips)
			.SetFlags(TexCreate_ShaderResource | TexCreate_UAV)
			.SetInitialState(ERHIAccess::SRVMask)
			.SetClearValue(FClearValueBinding::Transparent);
		TextureRHI = RHICmdList.CreateTexture(Desc);
		// Explicit trilinear filtering: the one-texel mip guards do not cover anisotropic footprints.
		SamplerStateRHI = GetOrCreateSamplerState(FSamplerStateInitializerRHI(SF_Trilinear, AM_Clamp, AM_Clamp, AM_Clamp));
		RHICmdList.UpdateTextureReference(Owner->TextureReference.TextureReferenceRHI, TextureRHI);
	}

	virtual void ReleaseRHI() override
	{
		RHIClearTextureReference(Owner->TextureReference.TextureReferenceRHI);
		FTextureResource::ReleaseRHI();
	}

private:
	UGridSampleGrassImpostorAtlas* Owner;
};

#if WITH_EDITOR
bool GridSampleGrassDataValidationTextureSampleUsesAtlasParameter(const UMaterialExpressionTextureSample* TextureSample)
{
	static const FName GrassAtlasParameterName("GrassAtlas");
	if (const UMaterialExpressionTextureObjectParameter* TextureObjectParameter = Cast<UMaterialExpressionTextureObjectParameter>(TextureSample->TextureObject.GetTracedInput().Expression))
	{
		return TextureObjectParameter->ParameterName == GrassAtlasParameterName;
	}
	if (!TextureSample->IsA<UMaterialExpressionTextureObjectParameter>())
	{
		if (const UMaterialExpressionTextureSampleParameter* SampleParameter = Cast<UMaterialExpressionTextureSampleParameter>(TextureSample))
		{
			return SampleParameter->ParameterName == GrassAtlasParameterName;
		}
	}
	return false;
}
#endif

/** Edge with its direction precomputed, so the per-texel loops do no redundant work. */
struct FCoverageEdge
{
	FVector2f Start;
	FVector2f End;
	FVector2f Direction;
	float InvLengthSquared;
	float MinY;
	float MaxY;
};

/** Writes the distance to the outline into each channel, 0.5 on the outline and higher inside, each over its own range. A plain inside or outside mask would blur the edge across a whole texel. */
static void RasterizeSignedDistance(
	TConstArrayView<FVector2f> PolygonCm,
	const FVector2f& MaskCenterCm,
	const FVector2f& MaskHalfExtentCm,
	int32 Resolution,
	const FVector4f& ChannelRangesCm,
	TArray<FColor>& OutTexels)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(GridSampleGrass_RasterizeSignedDistance);
	Resolution = FMath::Max(Resolution, 1);
	OutTexels.SetNumUninitialized(Resolution * Resolution);

	const int32 NumPoints = PolygonCm.Num();
	if (NumPoints < 3)
	{
		// Fully inside, so a half-authored spline never silently deletes every blade.
		FMemory::Memset(OutTexels.GetData(), 0xff, OutTexels.Num() * sizeof(FColor));
		return;
	}

	TArray<FCoverageEdge> Edges;
	Edges.Reserve(NumPoints);
	for (int32 Index = 0, Previous = NumPoints - 1; Index < NumPoints; Previous = Index++)
	{
		FCoverageEdge& Edge = Edges.AddDefaulted_GetRef();
		Edge.Start = PolygonCm[Previous];
		Edge.End = PolygonCm[Index];
		Edge.Direction = Edge.End - Edge.Start;
		const float LengthSquared = Edge.Direction.SizeSquared();
		Edge.InvLengthSquared = (LengthSquared > UE_SMALL_NUMBER) ? 1.0f / LengthSquared : 0.0f;
		Edge.MinY = FMath::Min(Edge.Start.Y, Edge.End.Y);
		Edge.MaxY = FMath::Max(Edge.Start.Y, Edge.End.Y);
	}

	// Measure distances once, as far out as the widest channel needs, then let each channel cut them to its own range.
	const float RangeCm = FMath::Max(FMath::Max(FMath::Max3(ChannelRangesCm.X, ChannelRangesCm.Y, ChannelRangesCm.Z), ChannelRangesCm.W), UE_SMALL_NUMBER);
	const float RangeSquared = RangeCm * RangeCm;
	const float InvResolution = 1.0f / (float)Resolution;
	const float TexelsPerCmX = 0.5f * (float)Resolution / MaskHalfExtentCm.X;
	const int32 PaddedResolution = Align(Resolution, 4);
	// Turns a position in the level (X, in cm) into a mask column number.
	auto CmToTexelX = [&MaskCenterCm, TexelsPerCmX, Resolution](float Cm)
	{
		return (Cm - MaskCenterCm.X) * TexelsPerCmX + 0.5f * (float)Resolution - 0.5f;
	};

	// Where each mask column's center is, worked out once for every row. The extra padding columns are so far away they never count as close.
	TArray<float> TexelCentersX;
	TexelCentersX.SetNumUninitialized(PaddedResolution);
	for (int32 X = 0; X < Resolution; ++X)
	{
		TexelCentersX[X] = MaskCenterCm.X + (((float)X + 0.5f) * InvResolution * 2.0f - 1.0f) * MaskHalfExtentCm.X;
	}
	for (int32 X = Resolution; X < PaddedResolution; ++X)
	{
		TexelCentersX[X] = TexelCentersX[Resolution - 1] + 1.0e6f;
	}

	const VectorRegister4Float RangeSquaredVec = VectorSetFloat1(RangeSquared);
	const VectorRegister4Float ZeroVec = VectorSetFloat1(0.0f);
	const VectorRegister4Float OneVec = VectorSetFloat1(1.0f);
	const VectorRegister4Float MinusOneVec = VectorSetFloat1(-1.0f);
	const VectorRegister4Float HalfVec = VectorSetFloat1(0.5f);
	const VectorRegister4Float ByteMaxVec = VectorSetFloat1(255.0f);
	const VectorRegister4Float InvRangeVecs[4] = { VectorSetFloat1(1.0f / FMath::Max(ChannelRangesCm.X, UE_SMALL_NUMBER)), VectorSetFloat1(1.0f / FMath::Max(ChannelRangesCm.Y, UE_SMALL_NUMBER)), VectorSetFloat1(1.0f / FMath::Max(ChannelRangesCm.Z, UE_SMALL_NUMBER)), VectorSetFloat1(1.0f / FMath::Max(ChannelRangesCm.W, UE_SMALL_NUMBER)) };

	// Each row finds inside/outside from where the outline crosses it, and measures distances only near the outline.
	TArray<float> Crossings;
	TArray<float> RowClosestSquared;
	RowClosestSquared.SetNumUninitialized(PaddedResolution);
	for (int32 Y = 0; Y < Resolution; ++Y)
	{
		// Where this row's center is.
		const float RowCenterY = MaskCenterCm.Y + (((float)Y + 0.5f) * InvResolution * 2.0f - 1.0f) * MaskHalfExtentCm.Y;
		FColor* Row = OutTexels.GetData() + (SIZE_T)Y * Resolution;
		float* ClosestSquared = RowClosestSquared.GetData();

		// Every texel starts as far from the outline, only nearby edges bring it closer.
		Crossings.Reset();
		for (int32 X = 0; X < PaddedResolution; X += 4)
		{
			VectorStore(RangeSquaredVec, ClosestSquared + X);
		}

		for (const FCoverageEdge& Edge : Edges)
		{
			// Inside/outside needs every crossing, even from edges far away.
			if ((Edge.End.Y > RowCenterY) != (Edge.Start.Y > RowCenterY))
			{
				Crossings.Add((Edge.Start.X - Edge.End.X) * (RowCenterY - Edge.End.Y) / (Edge.Start.Y - Edge.End.Y) + Edge.End.X);
			}

			// Distances only matter within range of this row.
			if (RowCenterY < Edge.MinY - RangeCm || RowCenterY > Edge.MaxY + RangeCm)
			{
				continue;
			}

			// Only the part of the edge near this row can be close to its texels.
			float SpanMinX = FMath::Min(Edge.Start.X, Edge.End.X);
			float SpanMaxX = FMath::Max(Edge.Start.X, Edge.End.X);
			if (FMath::Abs(Edge.Direction.Y) > UE_SMALL_NUMBER)
			{
				const float FractionAtBandLow = FMath::Clamp((RowCenterY - RangeCm - Edge.Start.Y) / Edge.Direction.Y, 0.0f, 1.0f);
				const float FractionAtBandHigh = FMath::Clamp((RowCenterY + RangeCm - Edge.Start.Y) / Edge.Direction.Y, 0.0f, 1.0f);
				const float XAtBandLow = Edge.Start.X + Edge.Direction.X * FractionAtBandLow;
				const float XAtBandHigh = Edge.Start.X + Edge.Direction.X * FractionAtBandHigh;
				SpanMinX = FMath::Min(XAtBandLow, XAtBandHigh);
				SpanMaxX = FMath::Max(XAtBandLow, XAtBandHigh);
			}
			// Texels that part of the edge can reach, plus one spare texel each side for rounding.
			const int32 SlackFirstX = FMath::FloorToInt32(CmToTexelX(SpanMinX - RangeCm)) - 1;
			const int32 SlackLastX = FMath::CeilToInt32(CmToTexelX(SpanMaxX + RangeCm)) + 1;
			const int32 FirstX = FMath::Max(SlackFirstX, 0);
			const int32 LastX = FMath::Min(SlackLastX, Resolution - 1);
			if (FirstX > LastX)
			{
				continue;
			}

			const VectorRegister4Float EdgeStartX = VectorSetFloat1(Edge.Start.X);
			const VectorRegister4Float EdgeDirectionX = VectorSetFloat1(Edge.Direction.X);
			const VectorRegister4Float EdgeDirectionY = VectorSetFloat1(Edge.Direction.Y);
			const VectorRegister4Float EdgeInvLengthSquared = VectorSetFloat1(Edge.InvLengthSquared);
			const VectorRegister4Float RowOffsetY = VectorSetFloat1(RowCenterY - Edge.Start.Y);
			const VectorRegister4Float RowOffsetAlongEdge = VectorMultiply(RowOffsetY, EdgeDirectionY);
			// Distance to the edge for four texels at a time. Starting on a multiple of four keeps every group inside the arrays.
			for (int32 X = FirstX & ~3; X <= LastX; X += 4)
			{
				const VectorRegister4Float TexelOffsetX = VectorSubtract(VectorLoad(TexelCentersX.GetData() + X), EdgeStartX);
				const VectorRegister4Float AlongEdge = VectorAdd(VectorMultiply(TexelOffsetX, EdgeDirectionX), RowOffsetAlongEdge);
				const VectorRegister4Float NearestFraction = VectorMin(VectorMax(VectorMultiply(AlongEdge, EdgeInvLengthSquared), ZeroVec), OneVec);
				const VectorRegister4Float GapX = VectorSubtract(TexelOffsetX, VectorMultiply(EdgeDirectionX, NearestFraction));
				const VectorRegister4Float GapY = VectorSubtract(RowOffsetY, VectorMultiply(EdgeDirectionY, NearestFraction));
				const VectorRegister4Float EdgeDistanceSquared = VectorAdd(VectorMultiply(GapX, GapX), VectorMultiply(GapY, GapY));
				VectorStore(VectorMin(VectorLoad(ClosestSquared + X), EdgeDistanceSquared), ClosestSquared + X);
			}
		}

		// Fill inside/outside in runs: a texel is inside when an odd number of crossings lie to its right.
		Crossings.Sort();
		const int32 NumCrossings = Crossings.Num();
		int32 RunStart = 0;
		for (int32 CrossingIndex = 0; CrossingIndex <= NumCrossings && RunStart < Resolution; ++CrossingIndex)
		{
			int32 RunEnd = Resolution;
			if (CrossingIndex < NumCrossings)
			{
				const float CrossingX = Crossings[CrossingIndex];
				// Guess where the run ends, then step to the exact texel below.
				const int32 GuessedRunEnd = FMath::CeilToInt32(CmToTexelX(CrossingX));
				RunEnd = FMath::Clamp(GuessedRunEnd, RunStart, Resolution);
				while (RunEnd > RunStart && TexelCentersX[RunEnd - 1] >= CrossingX)
				{
					--RunEnd;
				}
				while (RunEnd < Resolution && TexelCentersX[RunEnd] < CrossingX)
				{
					++RunEnd;
				}
			}
			const bool bInside = ((NumCrossings - CrossingIndex) & 1) != 0;
			FMemory::Memset(Row + RunStart, bInside ? 0xff : 0x00, (RunEnd - RunStart) * sizeof(FColor));
			RunStart = RunEnd;
		}

		// Only texels near the outline need a real value, the rest keep the inside/outside fill.
		for (int32 X = 0; X < Resolution; X += 4)
		{
			const VectorRegister4Float GroupClosestSquared = VectorLoad(ClosestSquared + X);
			const int32 NearOutlineMask = (int32)VectorMaskBits(VectorCompareLT(GroupClosestSquared, RangeSquaredVec));
			if (NearOutlineMask == 0)
			{
				continue;
			}
			// The last group of a row can be shorter than four, so only real texels are read and written.
			const int32 NumLanes = FMath::Min(4, Resolution - X);
			alignas(16) float Signs[4] = { -1.0f, -1.0f, -1.0f, -1.0f };
			for (int32 Lane = 0; Lane < NumLanes; ++Lane)
			{
				Signs[Lane] = Row[X + Lane].R ? 1.0f : -1.0f;
			}
			const VectorRegister4Float SignVec = VectorLoadAligned(Signs);
			const VectorRegister4Float SignedDistance = VectorMultiply(SignVec, VectorSqrt(GroupClosestSquared));
			alignas(16) int32 EncodedBytes[4][4];
			for (int32 Channel = 0; Channel < 4; ++Channel)
			{
				const VectorRegister4Float NormalizedDistance = VectorMin(VectorMax(VectorMultiply(SignedDistance, InvRangeVecs[Channel]), MinusOneVec), OneVec);
				const VectorRegister4Float EncodedZeroToOne = VectorAdd(HalfVec, VectorMultiply(HalfVec, NormalizedDistance));
				// Same rounding as FMath::RoundToInt, since the value is never negative.
				VectorIntStore(VectorFloatToInt(VectorAdd(VectorMultiply(EncodedZeroToOne, ByteMaxVec), HalfVec)), EncodedBytes[Channel]);
			}
			for (int32 Lane = 0; Lane < NumLanes; ++Lane)
			{
				if (NearOutlineMask & (1 << Lane))
				{
					Row[X + Lane].R = (uint8)EncodedBytes[0][Lane];
					Row[X + Lane].G = (uint8)EncodedBytes[1][Lane];
					Row[X + Lane].B = (uint8)EncodedBytes[2][Lane];
					Row[X + Lane].A = (uint8)EncodedBytes[3][Lane];
				}
			}
		}
	}
}

// Warn once per spline or setting change, so moving props do not repeat the same warning.
bool ShouldWarnExclusionSpline(const USplineComponent& Spline, int32 NumPoints, int32 SamplesPerSegment)
{
	// Keyed by live spline, so destroyed splines and old settings do not keep entries forever.
	static TMap<TWeakObjectPtr<const USplineComponent>, FIntPoint> WarnedSplines;
	for (auto It = WarnedSplines.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid())
		{
			It.RemoveCurrent();
		}
	}
	const FIntPoint Settings(NumPoints, SamplesPerSegment);
	const FIntPoint* Warned = WarnedSplines.Find(&Spline);
	if (Warned && *Warned == Settings)
	{
		return false;
	}
	WarnedSplines.Add(&Spline, Settings);
	return true;
}

GridSampleGrassExclusion::FFootprint SampleExclusionSpline(USplineComponent* Spline, int32 SamplesPerSegment)
{
	GridSampleGrassExclusion::FFootprint Footprint;
	if (IsValid(Spline) && Spline->GetNumberOfSplinePoints() >= 3 && Spline->GetSplineLength() > UE_SMALL_NUMBER)
	{
		Spline->UpdateComponentToWorld();
		const int32 NumPoints = Spline->GetNumberOfSplinePoints();
		const int32 MaxSamplesPerSegment = GridSampleGrassExclusion::MaxCoverageVertices / NumPoints;
		const bool bWarn = (MaxSamplesPerSegment == 0 || SamplesPerSegment > MaxSamplesPerSegment) && ShouldWarnExclusionSpline(*Spline, NumPoints, SamplesPerSegment);
		if (MaxSamplesPerSegment == 0)
		{
			UE_CLOGF(bWarn, LogGridSampleGrass, Warning, "Exclusion spline %ls has %d control points, exceeding the %d-vertex coverage limit. Reduce its control points. This spline is not applied.", *Spline->GetPathName(), NumPoints, GridSampleGrassExclusion::MaxCoverageVertices);
			return Footprint;
		}
		if (SamplesPerSegment > MaxSamplesPerSegment)
		{
			UE_CLOGF(bWarn, LogGridSampleGrass, Warning, "Exclusion spline %ls reduced from %d to %d samples per segment to fit the %d-vertex coverage limit. Every control point is retained.", *Spline->GetPathName(), SamplesPerSegment, MaxSamplesPerSegment, GridSampleGrassExclusion::MaxCoverageVertices);
			SamplesPerSegment = MaxSamplesPerSegment;
		}
		// An open spline closes back to its first point, like the coverage outline.
		const bool bClosedLoop = Spline->IsClosedLoop();
		const int32 NumSegments = bClosedLoop ? NumPoints : NumPoints - 1;
		const float SplineLengthCm = Spline->GetSplineLength();
		Footprint.PolygonCm.Reserve(NumSegments * SamplesPerSegment + (bClosedLoop ? 0 : 1));
		// Sample each segment by distance between its own control points, so custom input keys still keep every control point and corner.
		for (int32 Segment = 0; Segment < NumSegments; ++Segment)
		{
			const float StartCm = Spline->GetDistanceAlongSplineAtSplinePoint(Segment);
			const float EndCm = (Segment + 1 < NumPoints) ? Spline->GetDistanceAlongSplineAtSplinePoint(Segment + 1) : SplineLengthCm;
			for (int32 Sample = 0; Sample < SamplesPerSegment; ++Sample)
			{
				const FVector Location = Spline->GetLocationAtDistanceAlongSpline(FMath::Lerp(StartCm, EndCm, (float)Sample / SamplesPerSegment), ESplineCoordinateSpace::World);
				Footprint.PolygonCm.Add(FVector2f(Location.X, Location.Y));
			}
		}
		if (!bClosedLoop)
		{
			const FVector Last = Spline->GetLocationAtSplinePoint(NumPoints - 1, ESplineCoordinateSpace::World);
			Footprint.PolygonCm.Add(FVector2f(Last.X, Last.Y));
		}
		Footprint.BoundsCm = FBox2f(Footprint.PolygonCm);
	}
	return Footprint;
}

/** Simple collision in mesh space, one piece per collision element. Keep round shapes as spheres until we build the footprint. */
struct FCollisionOutline
{
	struct FPiece
	{
		TArray<FVector> Points;
		/** Centre in XYZ and radius in W. A capsule is one piece with a sphere per end. */
		TArray<FVector4> Spheres;
	};
	TArray<FPiece> Pieces;
	/** Real outlines of the mesh seen from above in its own space, one per separate part. Traced on first use. */
	TArray<TArray<FVector2D>> MeshOutlines;
	bool bMeshOutlinesTraced = false;
	FBox MeshBounds = FBox(ForceInit);
	FGuid CollisionGuid;

	bool IsEmpty() const
	{
		return Pieces.IsEmpty();
	}
};

// Area seen from above of the hull around some collision, with spheres as circles.
double GetOutlineArea(TConstArrayView<FVector> Points, TConstArrayView<FVector4> Spheres)
{
	TArray<FVector2D> Projected;
	for (const FVector& Point : Points)
	{
		Projected.Add(FVector2D(Point));
	}
	constexpr int32 CirclePoints = 8;
	for (const FVector4& Sphere : Spheres)
	{
		for (int32 Index = 0; Index < CirclePoints; ++Index)
		{
			double Sin = 0.0;
			double Cos = 0.0;
			FMath::SinCos(&Sin, &Cos, 2.0 * UE_DOUBLE_PI * Index / CirclePoints);
			Projected.Add(FVector2D(Sphere.X, Sphere.Y) + Sphere.W * FVector2D(Cos, Sin));
		}
	}
	TArray<int32> Hull;
	ConvexHull2D::ComputeConvexHull(Projected, Hull);
	double TwiceArea = 0.0;
	for (int32 Index = 0, Previous = Hull.Num() - 1; Index < Hull.Num(); Previous = Index++)
	{
		TwiceArea += FVector2D::CrossProduct(Projected[Hull[Previous]], Projected[Hull[Index]]);
	}
	return 0.5 * FMath::Abs(TwiceArea);
}

// Fall back to mesh bounds if simple collision is missing or contains unsupported shapes.
FCollisionOutline GatherSimpleCollision(const UStaticMesh& StaticMesh)
{
	FCollisionOutline Outline;
	Outline.MeshBounds = StaticMesh.GetBoundingBox();
	const UBodySetup* BodySetup = StaticMesh.GetPartial<FStaticMeshEngineData>().GetBodySetup();
	if (!BodySetup)
	{
		return Outline;
	}
	Outline.CollisionGuid = BodySetup->BodySetupGuid;
	const FKAggregateGeom& Geom = BodySetup->AggGeom;
	if (!Geom.LevelSetElems.IsEmpty() || !Geom.SkinnedLevelSetElems.IsEmpty() || !Geom.MLLevelSetElems.IsEmpty() || !Geom.SkinnedTriangleMeshElems.IsEmpty())
	{
		return Outline;
	}
	// One outline per element, so the gaps between the pieces of a U-shaped prop keep their grass.
	for (const FKBoxElem& Box : Geom.BoxElems)
	{
		const FTransform Transform = Box.GetTransform();
		const FVector HalfExtent(0.5 * Box.X, 0.5 * Box.Y, 0.5 * Box.Z);
		FVector Corners[8];
		FBox(-HalfExtent, HalfExtent).GetVertices(Corners);
		FCollisionOutline::FPiece& Piece = Outline.Pieces.AddDefaulted_GetRef();
		for (const FVector& Corner : Corners)
		{
			Piece.Points.Add(Transform.TransformPosition(Corner));
		}
	}
	for (const FKConvexElem& Convex : Geom.ConvexElems)
	{
		const FTransform Transform = Convex.GetTransform();
		FCollisionOutline::FPiece& Piece = Outline.Pieces.AddDefaulted_GetRef();
		for (const FVector& Vertex : Convex.VertexData)
		{
			Piece.Points.Add(Transform.TransformPosition(Vertex));
		}
	}
	for (const FKSphereElem& Sphere : Geom.SphereElems)
	{
		Outline.Pieces.AddDefaulted_GetRef().Spheres.Emplace(Sphere.Center, Sphere.Radius);
	}
	for (const FKSphylElem& Sphyl : Geom.SphylElems)
	{
		const FTransform Transform = Sphyl.GetTransform();
		FCollisionOutline::FPiece& Piece = Outline.Pieces.AddDefaulted_GetRef();
		Piece.Spheres.Emplace(Transform.TransformPosition(FVector(0.0, 0.0, -0.5 * Sphyl.Length)), Sphyl.Radius);
		Piece.Spheres.Emplace(Transform.TransformPosition(FVector(0.0, 0.0, 0.5 * Sphyl.Length)), Sphyl.Radius);
	}
	for (const FKTaperedCapsuleElem& Capsule : Geom.TaperedCapsuleElems)
	{
		const FTransform Transform = Capsule.GetTransform();
		const double Radius = FMath::Max(Capsule.Radius0, Capsule.Radius1);
		FCollisionOutline::FPiece& Piece = Outline.Pieces.AddDefaulted_GetRef();
		Piece.Spheres.Emplace(Transform.TransformPosition(FVector(0.0, 0.0, -0.5 * Capsule.Length)), Radius);
		Piece.Spheres.Emplace(Transform.TransformPosition(FVector(0.0, 0.0, 0.5 * Capsule.Length)), Radius);
	}
	// Decided once per mesh in its own space, which matches props standing upright.
	if (Outline.Pieces.Num() > 1)
	{
		double PiecesArea = 0.0;
		FCollisionOutline::FPiece Merged;
		for (const FCollisionOutline::FPiece& Piece : Outline.Pieces)
		{
			PiecesArea += GetOutlineArea(Piece.Points, Piece.Spheres);
			Merged.Points.Append(Piece.Points);
			Merged.Spheres.Append(Piece.Spheres);
		}
		// Only a merged outline much larger than its pieces covers a real gap, like the inside of a U shape. A rock made of many pieces stays one shape.
		constexpr double GapAreaRatio = 1.25;
		if (GetOutlineArea(Merged.Points, Merged.Spheres) <= GapAreaRatio * PiecesArea)
		{
			Outline.Pieces.Reset();
			Outline.Pieces.Add(MoveTemp(Merged));
		}
	}
	return Outline;
}

// The outline mask holds 0 for empty, 1 for mesh and 2 for mesh that is already traced. Only the value 1 has its lowest bit set.
constexpr uint64 FilledTexelWord = 0x0101010101010101ull;

// The first texel holding 1 from Index up to End, or End when there is none. Steps eight texels at a time where it can.
int32 FindFilledTexel(const uint8* Row, int32 Index, int32 End)
{
	uint64 Word = 0;
	for (; Index + 8 <= End; Index += 8)
	{
		FMemory::Memcpy(&Word, Row + Index, sizeof(Word));
		if ((Word & FilledTexelWord) != 0)
		{
			break;
		}
	}
	while (Index < End && Row[Index] != 1)
	{
		++Index;
	}
	return Index;
}

// Just past the run of texels holding 1 that starts at Index, never past End.
int32 FindFilledRunEnd(const uint8* Row, int32 Index, int32 End)
{
	uint64 Word = 0;
	for (; Index + 8 <= End; Index += 8)
	{
		FMemory::Memcpy(&Word, Row + Index, sizeof(Word));
		if (Word != FilledTexelWord)
		{
			break;
		}
	}
	while (Index < End && Row[Index] == 1)
	{
		++Index;
	}
	return Index;
}

// Outlines seen from above of some triangles, three corners each. One per separate part, largest first.
void TraceTopDownOutlines(TConstArrayView<FVector2D> Corners, TArray<TArray<FVector2D>>& OutParts)
{
	OutParts.Reset();
	FBox2D Bounds(ForceInit);
	for (const FVector2D& Corner : Corners)
	{
		Bounds += Corner;
	}
	const FVector2D Extent = Corners.IsEmpty() ? FVector2D::ZeroVector : Bounds.GetSize();
	if (Extent.GetMin() <= UE_DOUBLE_KINDA_SMALL_NUMBER)
	{
		return;
	}
	// Paint the triangles into a top-down mask. It aims at ten centimetre texels, so shapes many metres across are not off by a metre or more.
	// Small shapes keep at least 128 texels. The cap keeps one trace to about a megabyte, and callers only trace again when a mesh changes.
	constexpr double TargetTexelCm = 10.0;
	const int32 MaskResolution = (int32)FMath::Clamp(FMath::CeilToDouble(Extent.GetMax() / TargetTexelCm), 128.0, 1024.0);
	const double TexelCm = Extent.GetMax() / MaskResolution;
	// One empty texel all around, so the outline never touches the mask border.
	const FIntPoint MaskSize(FMath::CeilToInt32(Extent.X / TexelCm) + 2, FMath::CeilToInt32(Extent.Y / TexelCm) + 2);
	TArray<uint8> Mask;
	Mask.SetNumZeroed(MaskSize.X * MaskSize.Y);
	const auto ToMask = [&Bounds, TexelCm](const FVector2D& Point)
	{
		return (Point - Bounds.Min) / TexelCm + FVector2D(1.0, 1.0);
	};
	for (int32 First = 0; First + 2 < Corners.Num(); First += 3)
	{
		const FVector2D A = ToMask(Corners[First]);
		const FVector2D B = ToMask(Corners[First + 1]);
		const FVector2D C = ToMask(Corners[First + 2]);
		const double TwiceArea = FVector2D::CrossProduct(B - A, C - A);
		if (FMath::Abs(TwiceArea) <= UE_DOUBLE_KINDA_SMALL_NUMBER)
		{
			continue;
		}
		const FIntPoint Min(FMath::Clamp(FMath::FloorToInt32(FMath::Min3(A.X, B.X, C.X)), 0, MaskSize.X - 1), FMath::Clamp(FMath::FloorToInt32(FMath::Min3(A.Y, B.Y, C.Y)), 0, MaskSize.Y - 1));
		const FIntPoint Max(FMath::Clamp(FMath::FloorToInt32(FMath::Max3(A.X, B.X, C.X)), 0, MaskSize.X - 1), FMath::Clamp(FMath::FloorToInt32(FMath::Max3(A.Y, B.Y, C.Y)), 0, MaskSize.Y - 1));
		const double Sign = TwiceArea > 0.0 ? 1.0 : -1.0;
		// Just under half a texel, so thin parts are not lost and edges on a texel border do not grow.
		constexpr double Slack = 0.49;
		const FVector2D Starts[3] = { A, B, C };
		const FVector2D Edges[3] = { B - A, C - B, A - C };
		const double Limits[3] = { -Slack * Edges[0].Size(), -Slack * Edges[1].Size(), -Slack * Edges[2].Size() };
		const auto IsInside = [&Starts, &Edges, &Limits, Sign](int32 X, int32 Y)
		{
			const FVector2D Center(X + 0.5, Y + 0.5);
			return Sign * FVector2D::CrossProduct(Edges[0], Center - Starts[0]) >= Limits[0] && Sign * FVector2D::CrossProduct(Edges[1], Center - Starts[1]) >= Limits[1] && Sign * FVector2D::CrossProduct(Edges[2], Center - Starts[2]) >= Limits[2];
		};
		for (int32 Y = Min.Y; Y <= Max.Y; ++Y)
		{
			// A triangle covers one unbroken run of texels on a row. Work out roughly where it starts and ends, then let the exact test settle the two ends.
			double RunStart = Min.X;
			double RunEnd = Max.X;
			for (int32 Edge = 0; Edge < 3; ++Edge)
			{
				const double AtRowStart = Sign * FVector2D::CrossProduct(Edges[Edge], FVector2D(0.5, Y + 0.5) - Starts[Edge]) - Limits[Edge];
				const double PerTexel = -Sign * Edges[Edge].Y;
				if (PerTexel > 0.0)
				{
					RunStart = FMath::Max(RunStart, -AtRowStart / PerTexel);
				}
				else if (PerTexel < 0.0)
				{
					RunEnd = FMath::Min(RunEnd, -AtRowStart / PerTexel);
				}
			}
			// Kept inside the row before rounding, an edge that is almost level gives a huge number here.
			int32 FirstX = FMath::Max(Min.X, FMath::FloorToInt32(FMath::Min(RunStart, Max.X + 2.0)) - 1);
			int32 LastX = FMath::Min(Max.X, FMath::CeilToInt32(FMath::Max(RunEnd, Min.X - 2.0)) + 1);
			while (FirstX <= LastX && !IsInside(FirstX, Y))
			{
				++FirstX;
			}
			while (LastX >= FirstX && !IsInside(LastX, Y))
			{
				--LastX;
			}
			if (FirstX <= LastX)
			{
				FMemory::Memset(&Mask[Y * MaskSize.X + FirstX], 1, LastX - FirstX + 1);
			}
		}
	}
	const auto IsFilled = [&Mask, &MaskSize](int32 X, int32 Y)
	{
		return X >= 0 && Y >= 0 && X < MaskSize.X && Y < MaskSize.Y && Mask[Y * MaskSize.X + X] == 1;
	};
	// Walk around each separate part with the mesh on the left, adding a point at every turn.
	static const FIntPoint Steps[4] = { FIntPoint(1, 0), FIntPoint(0, 1), FIntPoint(-1, 0), FIntPoint(0, -1) };
	static const FIntPoint FrontLeft[4] = { FIntPoint(0, 0), FIntPoint(-1, 0), FIntPoint(-1, -1), FIntPoint(0, -1) };
	static const FIntPoint FrontRight[4] = { FIntPoint(0, -1), FIntPoint(0, 0), FIntPoint(-1, 0), FIntPoint(-1, -1) };
	struct FPart
	{
		UE::Geometry::FPolygon2d Polygon;
		int32 FilledTexels = 0;
	};
	TArray<FPart> Parts;
	TArray<FIntPoint> Pending;
	for (int32 StartY = 0; StartY < MaskSize.Y; ++StartY)
	{
		for (int32 StartX = FindFilledTexel(&Mask[StartY * MaskSize.X], 0, MaskSize.X); StartX < MaskSize.X; StartX = FindFilledTexel(&Mask[StartY * MaskSize.X], StartX + 1, MaskSize.X))
		{
			UE::Geometry::FPolygon2d Polygon;
			const FIntPoint Start(StartX, StartY);
			FIntPoint Position = Start;
			int32 Direction = 0;
			while (true)
			{
				const FIntPoint Left = Position + FrontLeft[Direction];
				const FIntPoint Right = Position + FrontRight[Direction];
				const int32 NewDirection = !IsFilled(Left.X, Left.Y) ? (Direction + 1) % 4 : IsFilled(Right.X, Right.Y) ? (Direction + 3) % 4 : Direction;
				if (NewDirection != Direction)
				{
					Polygon.AppendVertex(Bounds.Min + (FVector2D(Position) - FVector2D(1.0, 1.0)) * TexelCm);
					Direction = NewDirection;
				}
				// Back at the first corner and heading the first way again, so the loop is closed.
				if (Position == Start && Direction == 0 && Polygon.VertexCount() > 0)
				{
					break;
				}
				Position += Steps[Direction];
			}
			// Mark this part as done, parts joined only by a corner count as separate. Whole runs of a row are marked at once.
			int32 FilledTexels = 0;
			Pending.Reset();
			Pending.Add(Start);
			while (!Pending.IsEmpty())
			{
				const FIntPoint Seed = Pending.Pop(EAllowShrinking::No);
				if (!IsFilled(Seed.X, Seed.Y))
				{
					continue;
				}
				uint8* Row = &Mask[Seed.Y * MaskSize.X];
				int32 Left = Seed.X;
				while (Left > 0 && Row[Left - 1] == 1)
				{
					--Left;
				}
				const int32 PastRight = FindFilledRunEnd(Row, Seed.X, MaskSize.X);
				FMemory::Memset(Row + Left, 2, PastRight - Left);
				FilledTexels += PastRight - Left;
				for (const int32 NextY : { Seed.Y - 1, Seed.Y + 1 })
				{
					if (NextY < 0 || NextY >= MaskSize.Y)
					{
						continue;
					}
					const uint8* NextRow = &Mask[NextY * MaskSize.X];
					// One seed at the start of each run above and below is enough.
					for (int32 X = FindFilledTexel(NextRow, Left, PastRight); X < PastRight; X = FindFilledTexel(NextRow, FindFilledRunEnd(NextRow, X, PastRight), PastRight))
					{
						Pending.Add(FIntPoint(X, NextY));
					}
				}
			}
			// Specks of a few texels come from thin triangles, they are not parts of the mesh.
			constexpr int32 MinPartTexels = 4;
			if (FilledTexels >= MinPartTexels)
			{
				Parts.Add({ MoveTemp(Polygon), FilledTexels });
			}
		}
	}
	Parts.Sort([](const FPart& A, const FPart& B) { return A.FilledTexels > B.FilledTexels; });
	// Smooth away the texel stair steps until each outline is within its point limit.
	// The same limit for coarse and fine, so a fine outline never takes more of the shared vertex budget than a coarse one.
	constexpr int32 MaxOutlineVertices = 48;
	constexpr int32 MaxSimplifyPasses = 6;
	constexpr int32 MaxParts = 8;
	for (FPart& Part : Parts)
	{
		if (OutParts.Num() >= MaxParts)
		{
			break;
		}
		double ToleranceCm = 1.5 * TexelCm;
		for (int32 Pass = 0; Pass < MaxSimplifyPasses && (Pass == 0 || Part.Polygon.VertexCount() > MaxOutlineVertices); ++Pass)
		{
			Part.Polygon.Simplify(0.5 * TexelCm, ToleranceCm);
			ToleranceCm *= 2.0;
		}
		if (Part.Polygon.VertexCount() >= 3 && Part.Polygon.VertexCount() <= MaxOutlineVertices)
		{
			OutParts.Emplace(Part.Polygon.GetVertices());
		}
	}
}

// Hand over every complex collision triangle corner of a mesh, in mesh space. False when the mesh has none.
bool ForEachCollisionTriangleCorner(const UStaticMesh* StaticMesh, TFunctionRef<void(const FVector&)> AddCorner)
{
	bool bAnyCorner = false;
	const auto AddTriangles = [&AddCorner, &bAnyCorner](const Chaos::FTriangleMeshImplicitObject& TriMesh, const auto& Indices)
	{
		const Chaos::FTriangleMeshImplicitObject::ParticlesType& Particles = TriMesh.Particles();
		for (const auto& Triangle : Indices)
		{
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				AddCorner(FVector(Particles.GetX((int32)Triangle[Corner])));
				bAnyCorner = true;
			}
		}
	};
	if (const UBodySetup* BodySetup = StaticMesh ? StaticMesh->GetPartial<FStaticMeshEngineData>().GetBodySetup() : nullptr)
	{
		for (const Chaos::FTriangleMeshImplicitObjectPtr& TriMesh : BodySetup->TriMeshGeometries)
		{
			if (!TriMesh)
			{
				continue;
			}
			if (TriMesh->Elements().RequiresLargeIndices())
			{
				AddTriangles(*TriMesh, TriMesh->Elements().GetLargeIndexBuffer());
			}
			else
			{
				AddTriangles(*TriMesh, TriMesh->Elements().GetSmallIndexBuffer());
			}
		}
	}
	return bAnyCorner;
}

// A custom outline replaces whatever the meshes would give.
void AppendOutlineFootprint(const GridSampleGrassExclusion::FSettings& Settings, TArray<GridSampleGrassExclusion::FFootprint>& Footprints)
{
	if (Settings.OutlineCm.IsEmpty())
	{
		return;
	}
	GridSampleGrassExclusion::FFootprint& Footprint = Footprints.AddDefaulted_GetRef();
	Footprint.EdgeOffsetCm = Settings.EdgeOffsetCm;
	Footprint.MaxGroundGapCm = Settings.MaxGroundGapCm;
	Footprint.FadeStartGapCm = Settings.FadeStartGapCm;
	double MinZCm = TNumericLimits<double>::Max();
	Footprint.PolygonCm.Reserve(Settings.OutlineCm.Num());
	for (const FVector& Point : Settings.OutlineCm)
	{
		Footprint.PolygonCm.Add(FVector2f(FVector2D(Point)));
		Footprint.BoundsCm += FVector2f(FVector2D(Point));
		MinZCm = FMath::Min(MinZCm, Point.Z);
	}
	Footprint.MinZCm = (float)MinZCm;
}

/** Exclusion footprints of one world, kept between updates so only changed sources rebuild. */
struct FWorldExclusionCache
{
	GridSampleGrassExclusion::FFootprintsBySource FootprintsBySource;
	/** Simple collision reused until mesh bounds change or a full rebuild picks up asset edits. */
	TMap<TWeakObjectPtr<const UStaticMesh>, FCollisionOutline> CollisionByMesh;
	bool bFootprintsValid = false;
};

TMap<TWeakObjectPtr<const UWorld>, FWorldExclusionCache> WorldExclusionCaches;

struct FMeshExclusionSource
{
	TWeakObjectPtr<const UWorld> World;
	GridSampleGrassExclusion::FSettings Settings;
	TArray<GridSampleGrassExclusion::FMeshInstance> Meshes;
	bool bDirty = true;
};

TMap<TWeakObjectPtr<const UObject>, FMeshExclusionSource> MeshExclusionSources;

void AppendMeshFootprints(FWorldExclusionCache& Cache, UStaticMesh* StaticMesh, const FBox& LocalBounds, const FTransform& Transform, const GridSampleGrassExclusion::FSettings& Settings, TArray<GridSampleGrassExclusion::FFootprint>& Footprints, TArray<FVector2D>& Projected, TArray<int32>& Hull)
{
	// Transform the 3D points before flattening them to XY, so tilt and scale are applied correctly.
	const auto AddHullFootprint = [&Footprints, &Projected, &Hull, &Transform, &Settings](TConstArrayView<FVector> LocalPoints, TConstArrayView<FVector4> LocalSpheres)
	{
		Projected.Reset(LocalPoints.Num());
		double MinZCm = TNumericLimits<double>::Max();
		for (const FVector& Point : LocalPoints)
		{
			const FVector WorldPoint = Transform.TransformPosition(Point);
			Projected.Add(FVector2D(WorldPoint));
			MinZCm = FMath::Min(MinZCm, WorldPoint.Z);
		}
		// The circle covers the sphere's outline seen from above, so stretching a sphere only in height keeps its radius.
		const FMatrix Matrix = Transform.ToMatrixWithScale();
		// X and Y parts of the three scaled local axes.
		const FVector AxesX(Matrix.M[0][0], Matrix.M[1][0], Matrix.M[2][0]);
		const FVector AxesY(Matrix.M[0][1], Matrix.M[1][1], Matrix.M[2][1]);
		// Longest radius of the outline, which is an ellipse when the scale is uneven.
		const double MeanSqr = 0.5 * (AxesX.SizeSquared() + AxesY.SizeSquared());
		const double HalfDiffSqr = 0.5 * (AxesX.SizeSquared() - AxesY.SizeSquared());
		const double OutlineScale = FMath::Sqrt(MeanSqr + FMath::Sqrt(FMath::Square(HalfDiffSqr) + FMath::Square(AxesX | AxesY)));
		// Enlarge the circle slightly so the polygon fully covers it.
		constexpr int32 CirclePoints = 16;
		const double RadiusScale = OutlineScale / FMath::Cos(UE_DOUBLE_PI / CirclePoints);
		// Use the actual bottom of the scaled sphere for ground checks.
		const double VerticalScale = FVector(Matrix.M[0][2], Matrix.M[1][2], Matrix.M[2][2]).Size();
		for (const FVector4& Sphere : LocalSpheres)
		{
			const FVector CenterCm = Transform.TransformPosition(FVector(Sphere));
			const double RadiusCm = Sphere.W * RadiusScale;
			MinZCm = FMath::Min(MinZCm, CenterCm.Z - Sphere.W * VerticalScale);
			for (int32 Index = 0; Index < CirclePoints; ++Index)
			{
				double Sin = 0.0;
				double Cos = 0.0;
				FMath::SinCos(&Sin, &Cos, 2.0 * UE_DOUBLE_PI * Index / CirclePoints);
				Projected.Add(FVector2D(CenterCm) + RadiusCm * FVector2D(Cos, Sin));
			}
		}
		Hull.Reset();
		ConvexHull2D::ComputeConvexHull(Projected, Hull);
		if (Hull.Num() >= 3)
		{
			GridSampleGrassExclusion::FFootprint& Footprint = Footprints.AddDefaulted_GetRef();
			Footprint.EdgeOffsetCm = Settings.EdgeOffsetCm;
			Footprint.MinZCm = (float)MinZCm;
			Footprint.MaxGroundGapCm = Settings.MaxGroundGapCm;
			Footprint.FadeStartGapCm = Settings.FadeStartGapCm;
			Footprint.PolygonCm.Reserve(Hull.Num());
			for (const int32 PointIndex : Hull)
			{
				const FVector2D& Point = Projected[PointIndex];
				Footprint.PolygonCm.Add(FVector2f(Point));
				Footprint.BoundsCm += FVector2f(Point);
			}
		}
	};
	const FCollisionOutline* Collision = nullptr;
	if (StaticMesh && Settings.bTightFootprint)
	{
		FCollisionOutline* Cached = Cache.CollisionByMesh.Find(StaticMesh);
		const UBodySetup* BodySetup = StaticMesh->GetPartial<FStaticMeshEngineData>().GetBodySetup();
		const FGuid CollisionGuid = BodySetup ? BodySetup->BodySetupGuid : FGuid();
		// Physics invalidation changes this revision even when the render bounds stay the same.
		FCollisionOutline* Current = Cached && Cached->CollisionGuid == CollisionGuid && Cached->MeshBounds == StaticMesh->GetBoundingBox() ? Cached : &Cache.CollisionByMesh.Add(StaticMesh, GatherSimpleCollision(*StaticMesh));
		// Seen from above, a mesh standing upright has the same outline wherever it is placed, so one trace serves every copy. Tilted meshes use the hull below.
		// Half a degree of lean, which moves the top of a three metre prop by under three centimetres.
		constexpr double UprightTolerance = 0.99996;
		if (FMath::Abs(Transform.GetUnitAxis(EAxis::Z).Z) >= UprightTolerance)
		{
			if (!Current->bMeshOutlinesTraced)
			{
				TArray<FVector2D> Corners;
				ForEachCollisionTriangleCorner(StaticMesh, [&Corners](const FVector& Corner) { Corners.Add(FVector2D(Corner)); });
				TraceTopDownOutlines(Corners, Current->MeshOutlines);
				Current->bMeshOutlinesTraced = true;
			}
			if (!Current->MeshOutlines.IsEmpty())
			{
				const float MinZCm = (float)LocalBounds.TransformBy(Transform).Min.Z;
				for (const TArray<FVector2D>& Outline : Current->MeshOutlines)
				{
					GridSampleGrassExclusion::FFootprint& Footprint = Footprints.AddDefaulted_GetRef();
					Footprint.EdgeOffsetCm = Settings.EdgeOffsetCm;
					Footprint.MinZCm = MinZCm;
					Footprint.MaxGroundGapCm = Settings.MaxGroundGapCm;
					Footprint.FadeStartGapCm = Settings.FadeStartGapCm;
					Footprint.PolygonCm.Reserve(Outline.Num());
					for (const FVector2D& Point : Outline)
					{
						const FVector2f WorldPoint(FVector2D(Transform.TransformPosition(FVector(Point, 0.0))));
						Footprint.PolygonCm.Add(WorldPoint);
						Footprint.BoundsCm += WorldPoint;
					}
				}
				return;
			}
		}
		Collision = Current->IsEmpty() ? nullptr : Current;
	}
	if (Collision)
	{
		for (const FCollisionOutline::FPiece& Piece : Collision->Pieces)
		{
			AddHullFootprint(Piece.Points, Piece.Spheres);
		}
	}
	else if (LocalBounds.IsValid)
	{
		FVector Corners[8];
		LocalBounds.GetVertices(Corners);
		AddHullFootprint(Corners, {});
	}
}

/** Rebuild one actor's footprints from its meshes, or forget the actor when no enabled exclusion is left on it. */
void BuildActorFootprints(FWorldExclusionCache& Cache, const TWeakObjectPtr<const AActor>& WeakActor, TSet<TWeakObjectPtr<UStaticMesh>>* InOutStaticMeshes)
{
	const AActor* Actor = WeakActor.Get();
	TArray<GridSampleGrassExclusion::FSettings, TInlineAllocator<1>> SettingsList;
	if (IsValid(Actor) && !Actor->IsActorBeingDestroyed())
	{
		TInlineComponentArray<UGridSampleGrassExclusionComponent*> Exclusions(Actor);
		for (const UGridSampleGrassExclusionComponent* Exclusion : Exclusions)
		{
			if (Exclusion->IsRegistered() && !Exclusion->IsEditorOnly() && Exclusion->bEnabled)
			{
				const float MaxGroundGapCm = Exclusion->bOnlyNearGround ? Exclusion->MaxGroundGapCm : TNumericLimits<float>::Max();
				// A fade start that is not in use counts as 0, otherwise two components that cut the same shape would both be added.
				const float FadeStartGapCm = (Exclusion->bOnlyNearGround && FMath::IsFinite(Exclusion->FadeStartGapCm) && Exclusion->FadeStartGapCm > Exclusion->MaxGroundGapCm) ? Exclusion->FadeStartGapCm : 0.0f;
				GridSampleGrassExclusion::FSettings Settings{ Exclusion->EdgeOffsetCm, MaxGroundGapCm, FadeStartGapCm };
				if (Exclusion->Shape == EGridSampleGrassExclusionShape::CustomOutline)
				{
					// The near ground test measures from the lowest mesh point, as it does for mesh footprints.
					TOptional<double> BottomZCm;
					TInlineComponentArray<UMeshComponent*> OutlineMeshes(Actor);
					for (const UMeshComponent* Mesh : OutlineMeshes)
					{
						if (GridSampleGrassExclusion::IsFootprintMesh(Mesh))
						{
							const double MeshBottomZCm = Mesh->Bounds.GetBox().Min.Z;
							BottomZCm = FMath::Min(BottomZCm.Get(MeshBottomZCm), MeshBottomZCm);
						}
					}
					// An authored outline does not depend on what is visible, same as on an entity. Disable the exclusion to bring the grass back under a hidden actor.
					Settings.SetOutline(Exclusion->OutlinePoints, Actor->GetActorTransform(), BottomZCm);
				}
				SettingsList.AddUnique(MoveTemp(Settings));
			}
		}
	}
	if (SettingsList.IsEmpty())
	{
		Cache.FootprintsBySource.Remove(WeakActor);
		return;
	}
	TArray<GridSampleGrassExclusion::FFootprint>& Footprints = Cache.FootprintsBySource.FindOrAdd(WeakActor);
	Footprints.Reset();
	for (const GridSampleGrassExclusion::FSettings& Settings : SettingsList)
	{
		AppendOutlineFootprint(Settings, Footprints);
	}
	TArray<FVector2D> Projected;
	TArray<int32> Hull;
	TInlineComponentArray<UMeshComponent*> Meshes(Actor);
	for (UMeshComponent* Mesh : Meshes)
	{
		// Wait for a valid world transform. The exclusion component asks again once meshes added in BeginPlay have registered.
		if (!GridSampleGrassExclusion::IsFootprintMesh(Mesh))
		{
			continue;
		}
		const UStaticMeshComponent* StaticMeshComponent = Cast<UStaticMeshComponent>(Mesh);
		UStaticMesh* StaticMesh = StaticMeshComponent ? StaticMeshComponent->GetStaticMesh().Get() : nullptr;
		if (InOutStaticMeshes && StaticMesh)
		{
			InOutStaticMeshes->Add(StaticMesh);
		}
		for (const GridSampleGrassExclusion::FSettings& Settings : SettingsList)
		{
			if (!Settings.OutlineCm.IsEmpty())
			{
				continue;
			}
			const auto AddFootprint = [&Cache, &Footprints, &Projected, &Hull, &Settings, StaticMesh, Mesh](const FBox& LocalBounds, const FTransform& Transform)
			{
				AppendMeshFootprints(Cache, Mesh->IsA<USplineMeshComponent>() ? nullptr : StaticMesh, LocalBounds, Transform, Settings, Footprints, Projected, Hull);
			};
			if (const UInstancedStaticMeshComponent* Instances = Cast<UInstancedStaticMeshComponent>(Mesh))
			{
				if (StaticMesh)
				{
					for (int32 InstanceIndex = 0; InstanceIndex < Instances->GetInstanceCount(); ++InstanceIndex)
					{
						FTransform Transform;
						if (Instances->GetInstanceTransform(InstanceIndex, Transform, true))
						{
							AddFootprint(StaticMesh->GetBoundingBox(), Transform);
						}
					}
				}
			}
			else
			{
				AddFootprint(Mesh->CalcBounds(FTransform::Identity).GetBox(), Mesh->GetComponentTransform());
			}
		}
	}
}

} // namespace

GridSampleGrassExclusion::FMeshInstance::FMeshInstance(UStaticMesh* Mesh, const FBox& Bounds, const FTransform& WorldTransform)
	: StaticMesh(Mesh), LocalBounds(Bounds), Transform(WorldTransform)
{
	if (const UBodySetup* BodySetup = Mesh ? Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup() : nullptr)
	{
		CollisionGuid = BodySetup->BodySetupGuid;
	}
}

bool GridSampleGrassExclusion::IsFootprintMesh(const UMeshComponent* Mesh)
{
	if (!IsValid(Mesh))
	{
		return false;
	}
	// A mesh hidden in game is skipped in the editor too, so the editor shows the grass the game will have.
	const AActor* Owner = Mesh->GetOwner();
	return Owner && CountsTowardShape(Mesh->IsRegistered(), Mesh->GetVisibleFlag() && !Mesh->bHiddenInGame && !Owner->IsHidden(), Mesh->IsEditorOnly());
}

bool GridSampleGrassExclusion::TraceMeshOutline(TConstArrayView<FMeshInstance> Meshes, const FTransform& OutlineSpace, TArray<FVector2D>& OutPoints)
{
	// The largest part only, for an outline that is edited as one loop.
	TArray<TArray<FVector2D>> Parts;
	TraceMeshOutlines(Meshes, OutlineSpace, Parts);
	OutPoints = Parts.IsEmpty() ? TArray<FVector2D>() : MoveTemp(Parts[0]);
	return !OutPoints.IsEmpty();
}

bool GridSampleGrassExclusion::TraceMeshOutlines(TConstArrayView<FMeshInstance> Meshes, const FTransform& OutlineSpace, TArray<TArray<FVector2D>>& OutParts)
{
	TArray<FVector2D> Corners;
	for (const FMeshInstance& Mesh : Meshes)
	{
		// Go through world space, one combined transform cannot hold the skew of uneven scale under rotation.
		const auto AddCorner = [&Corners, &Mesh, &OutlineSpace](const FVector& LocalPosition)
		{
			Corners.Add(FVector2D(OutlineSpace.InverseTransformPosition(Mesh.Transform.TransformPosition(LocalPosition))));
		};
		// A mesh without complex collision still gives its box, so there is always a starting point.
		if (!ForEachCollisionTriangleCorner(Mesh.StaticMesh.Get(), AddCorner) && Mesh.LocalBounds.IsValid)
		{
			// All six faces, so a box lying on its side still has an area seen from above. Each index bit picks min or max on one axis.
			static constexpr int32 BoxTriangles[] = { 0, 1, 3, 0, 3, 2, 4, 5, 7, 4, 7, 6, 0, 2, 6, 0, 6, 4, 1, 3, 7, 1, 7, 5, 0, 1, 5, 0, 5, 4, 2, 3, 7, 2, 7, 6 };
			const FVector& Min = Mesh.LocalBounds.Min;
			const FVector& Max = Mesh.LocalBounds.Max;
			for (const int32 Index : BoxTriangles)
			{
				AddCorner(FVector((Index & 1) ? Max.X : Min.X, (Index & 2) ? Max.Y : Min.Y, (Index & 4) ? Max.Z : Min.Z));
			}
		}
	}
	TraceTopDownOutlines(Corners, OutParts);
	return !OutParts.IsEmpty();
}

void GridSampleGrassExclusion::SetMeshSource(const UObject* Source, const FSettings& Settings, const TArray<FMeshInstance>& Meshes, int32 UpdateFrameInterval)
{
	check(IsInGameThread());
	const UWorld* World = Source ? Source->GetWorld() : nullptr;
	if (!World || !FApp::CanEverRender() || World->GetNetMode() == NM_DedicatedServer)
	{
		return;
	}
	FMeshExclusionSource* Existing = MeshExclusionSources.Find(Source);
	if (Existing && Existing->World == World && Existing->Settings == Settings && Existing->Meshes == Meshes)
	{
		return;
	}
	if (Existing && Existing->World != World)
	{
		RemoveMeshSource(Source);
	}
	FMeshExclusionSource& Entry = MeshExclusionSources.FindOrAdd(Source);
	Entry.World = World;
	Entry.Settings = Settings;
	Entry.Meshes = Meshes;
	Entry.bDirty = true;
	RequestMovementRebuild(World, UpdateFrameInterval);
}

void GridSampleGrassExclusion::RemoveMeshSource(const UObject* Source)
{
	check(IsInGameThread());
	FMeshExclusionSource Removed;
	if (MeshExclusionSources.RemoveAndCopyValue(Source, Removed))
	{
		if (FWorldExclusionCache* Cache = WorldExclusionCaches.Find(Removed.World))
		{
			Cache->FootprintsBySource.Remove(Source);
		}
		RequestMovementRebuild(Removed.World.Get());
	}
}

const GridSampleGrassExclusion::FFootprintsBySource& GridSampleGrassExclusion::UpdateFootprints(const UWorld* World, bool bAll, TConstArrayView<TWeakObjectPtr<const AActor>> Actors, TSet<TWeakObjectPtr<UStaticMesh>>* InOutStaticMeshes)
{
	check(IsInGameThread());
	FWorldExclusionCache& Cache = WorldExclusionCaches.FindOrAdd(World);
	const bool bRebuildAll = bAll || !Cache.bFootprintsValid;
	if (bRebuildAll)
	{
		Cache.FootprintsBySource.Reset();
		Cache.CollisionByMesh.Reset();
		if (InOutStaticMeshes)
		{
			InOutStaticMeshes->Reset();
		}
		// Only full rebuilds walk every exclusion. Moving props and streaming update their own actors.
		TSet<TWeakObjectPtr<const AActor>> Owners;
		for (const UGridSampleGrassExclusionComponent* Exclusion : TObjectRange<UGridSampleGrassExclusionComponent>())
		{
			if (Exclusion->IsRegistered() && Exclusion->GetWorld() == World)
			{
				Owners.Add(Exclusion->GetOwner());
			}
		}
		for (const TWeakObjectPtr<const AActor>& Owner : Owners)
		{
			BuildActorFootprints(Cache, Owner, InOutStaticMeshes);
		}
		Cache.bFootprintsValid = true;
	}
	else
	{
		for (const TWeakObjectPtr<const AActor>& Actor : Actors)
		{
			BuildActorFootprints(Cache, Actor, InOutStaticMeshes);
		}
	}
	for (auto It = MeshExclusionSources.CreateIterator(); It; ++It)
	{
		FMeshExclusionSource& Source = It.Value();
		if (!It.Key().IsValid() || !Source.World.IsValid())
		{
			It.RemoveCurrent();
			continue;
		}
		if (Source.World == World && (bRebuildAll || Source.bDirty))
		{
			TArray<FFootprint>& Footprints = Cache.FootprintsBySource.FindOrAdd(It.Key());
			Footprints.Reset();
			TArray<FVector2D> Projected;
			TArray<int32> Hull;
			for (const FMeshInstance& Mesh : Source.Meshes)
			{
				UStaticMesh* StaticMesh = Mesh.StaticMesh.Get();
				if (InOutStaticMeshes && StaticMesh)
				{
					InOutStaticMeshes->Add(StaticMesh);
				}
				if (Source.Settings.OutlineCm.IsEmpty())
				{
					AppendMeshFootprints(Cache, StaticMesh, Mesh.LocalBounds, Mesh.Transform, Source.Settings, Footprints, Projected, Hull);
				}
			}
			AppendOutlineFootprint(Source.Settings, Footprints);
			Source.bDirty = false;
		}
	}
	// Sources destroyed without a final update would otherwise keep their footprints.
	for (auto It = Cache.FootprintsBySource.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid())
		{
			It.RemoveCurrent();
		}
	}
	return Cache.FootprintsBySource;
}

void GridSampleGrassExclusion::ForgetWorld(const UWorld* World)
{
	if (World)
	{
		WorldExclusionCaches.Remove(World);
	}
	else
	{
		WorldExclusionCaches.Reset();
		MeshExclusionSources.Reset();
	}
}

#if WITH_EDITOR

namespace GridSampleGrassMaterialValidation
{
bool UsesSharedGrassAtlasSampler(UMaterialInterface* Material)
{
	UMaterial* BaseMaterial = Material ? Material->GetMaterial() : nullptr;
	if (!BaseMaterial)
	{
		return false;
	}

	TArray<UMaterialExpressionTextureSample*> TextureSamples;
	BaseMaterial->GetPartial<FMaterialBuildEngineData>().GetAllExpressionsInMaterialAndFunctionsOfType<UMaterialExpressionTextureSample>(TextureSamples);
	for (const UMaterialExpressionTextureSample* TextureSample : TextureSamples)
	{
		if (TextureSample && GridSampleGrassDataValidationTextureSampleUsesAtlasParameter(TextureSample) && TextureSample->SamplerSource != SSM_FromTextureAsset)
		{
			return true;
		}
	}
	return false;
}
}
#endif

void UGridSampleGrassImpostorAtlas::InitAtlas(int32 InCaptureSize, int32 NumAzimuths, int32 NumTypes)
{
	const FGridSampleGrassAtlasLayout Layout(InCaptureSize);
	CaptureSize = Layout.CaptureSize;
	SizeX = Layout.Stride * NumAzimuths;
	SizeY = Layout.Stride * NumTypes;
	NumMips = Layout.NumMips;
	Format = PF_R8G8B8A8;
	SRGB = false;
	NeverStream = true;
	Filter = TF_Trilinear;
	SamplerAddressMode = AM_Clamp;
	UpdateResource();
}

FTextureResource* UGridSampleGrassImpostorAtlas::CreateResource()
{
	// A duplicated actor copies this without its size, and a zero-size texture asserts in the RHI.
	if (SizeX <= 0 || SizeY <= 0 || NumMips <= 0)
	{
		return nullptr;
	}
	return new FGridSampleGrassAtlasResource(this);
}

void UGridSampleGrassImpostorAtlas::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	Super::GetResourceSizeEx(CumulativeResourceSize);
	for (int32 Mip = 0; Mip < NumMips; ++Mip)
	{
		CumulativeResourceSize.AddDedicatedVideoMemoryBytes(uint64(FMath::Max(SizeX >> Mip, 1)) * FMath::Max(SizeY >> Mip, 1) * 4);
	}
}

void FGridSampleGrassLodTuning::PostSerialize(const FArchive& Ar)
{
#if WITH_EDITORONLY_DATA
	if (Ar.IsLoading() && MaxTrianglesPerBlade_DEPRECATED.Default != INDEX_NONE)
	{
		MaxBladeTriangles = MaxTrianglesPerBlade_DEPRECATED.Default;
		MaxTrianglesPerBlade_DEPRECATED = INDEX_NONE;
	}
	if (Ar.IsLoading() && Rings_DEPRECATED.bLoadedFromAsset)
	{
		RingSet = Rings_DEPRECATED.Default;
		Rings_DEPRECATED.bLoadedFromAsset = false;
	}
#endif
	if (Ar.IsLoading())
	{
		RingSet.MigrateLegacyDensity();
	}
	if (Ar.IsLoading() && Ar.IsPersistent() && GeoShrinkFadeCm != -1.0f)
	{
		const float FadeCm = FMath::IsFinite(GeoShrinkFadeCm) ? FMath::Max(GeoShrinkFadeCm, 1.0f) : 150.0f;
		// Clear the legacy value so later loads preserve per-quality edits.
		GeoShrinkFadeCm = -1.0f;
		// Preserve the authored fade at every quality until the setup is retuned.
		for (int32 Quality = 0; Quality < GridSampleGrassNumQualityLevels; ++Quality)
		{
			RingSet.QualitySettings.GetLevel(Quality).ShrinkFadeDistance = FadeCm;
		}
	}
}

FGridSampleGrassLodTuning::FGridSampleGrassLodTuning()
{
	RingSet.Rings.Add({ 300.0f, EGridSampleGrassRingContent::Clump, 0, GridSampleGrassBladesPerClumpLod0 });
	RingSet.Rings.Add({ 600.0f, EGridSampleGrassRingContent::Clump, 1, 4 });
	RingSet.Rings.Add({ 900.0f, EGridSampleGrassRingContent::MergedClump, 2, GridSampleGrassBladesPerClumpCheap, 1.5f });
#if WITH_EDITORONLY_DATA
	// Old assets only stored what differed from these defaults, so the old-shape copy has to start from them too.
	Rings_DEPRECATED.Default = RingSet;
#endif
}

int32 FGridSampleGrassQualityLevel::ResolveGridResolution(int32 AuthoredResolution) const
{
	// The compute grid uses groups of eight cells and needs at least four groups per axis.
	constexpr int32 CellsPerGroup = 8;
	constexpr int32 MinGridResolution = 4 * CellsPerGroup;
	return FMath::Max(MinGridResolution, (FMath::RoundToInt32(AuthoredResolution * GridScale) / CellsPerGroup) * CellsPerGroup);
}

FGridSampleGrassQualityLevel FGridSampleGrassQualitySettings::Resolve(int32 Quality) const
{
	FGridSampleGrassQualityLevel Result = GetLevel(Quality);
	static const FGridSampleGrassQualitySettings Defaults;
	const FGridSampleGrassQualityLevel& Default = Defaults.GetLevel(Quality);
	const auto SafeScale = [](float Value, float Fallback) { return FMath::IsFinite(Value) ? FMath::Clamp(Value, 0.0f, 1.0f) : Fallback; };
	Result.GridScale = SafeScale(Result.GridScale, Default.GridScale);
	Result.RingScale = SafeScale(Result.RingScale, Default.RingScale);
	Result.BladeTriangleScale = SafeScale(Result.BladeTriangleScale, Default.BladeTriangleScale);
	Result.ShrinkFadeDistance = FMath::IsFinite(Result.ShrinkFadeDistance) ? FMath::Max(Result.ShrinkFadeDistance, 1.0f) : Default.ShrinkFadeDistance;
	Result.MaxDistance = FMath::IsFinite(Result.MaxDistance) ? FMath::Max(Result.MaxDistance, 0.0f) : Default.MaxDistance;
	Result.CardFadeDistance = FMath::IsFinite(Result.CardFadeDistance) ? FMath::Max(Result.CardFadeDistance, 1.0f) : Default.CardFadeDistance;
	// Own rings are authored for this level alone, so the reductions meant for the default rings do not touch them.
	if (Result.HasOwnRings())
	{
		Result.RingScale = 1.0f;
		Result.bDemoteRings = false;
	}
	return Result;
}

static bool SanitizeRingList(TArray<FGridSampleGrassRing>& Rings)
{
	bool bChanged = false;
	if (Rings.Num() > GridSampleGrassMaxRings)
	{
		Rings.SetNum(GridSampleGrassMaxRings);
		bChanged = true;
	}
	if (Rings.IsEmpty())
	{
		Rings.Add({ 500.0f, EGridSampleGrassRingContent::Clump });
		bChanged = true;
	}
	for (FGridSampleGrassRing& Ring : Rings)
	{
		const float Jitter = FMath::IsFinite(Ring.BoundaryJitterCm) && Ring.BoundaryJitterCm >= 0.0f ? Ring.BoundaryJitterCm : -1.0f;
		bChanged |= Jitter != Ring.BoundaryJitterCm;
		Ring.BoundaryJitterCm = Jitter;
		const float CardWidth = FMath::IsFinite(Ring.CardWidthScale) ? FMath::Clamp(Ring.CardWidthScale, 1.0f, GridSampleGrassMaxCardWidthScale) : 1.0f;
		bChanged |= CardWidth != Ring.CardWidthScale;
		Ring.CardWidthScale = CardWidth;
		const float ClampedDensity = FMath::IsFinite(Ring.DensityScale) ? FMath::Clamp(Ring.DensityScale, 0.0f, 1.0f) : 1.0f;
		bChanged |= ClampedDensity != Ring.DensityScale;
		Ring.DensityScale = ClampedDensity;
		if ((uint8)Ring.Content > (uint8)EGridSampleGrassRingContent::ImpostorCards)
		{
			UE_LOGF(LogGridSampleGrass, Warning, "Ring content %u is not a valid EGridSampleGrassRingContent (failed enum load or Blueprint data); falling back to Clump.", (uint32)Ring.Content);
			Ring.Content = EGridSampleGrassRingContent::Clump;
			bChanged = true;
		}
		const int32 ClampedLod = FMath::Clamp(Ring.ClumpLod, 0, 31);
		bChanged |= ClampedLod != Ring.ClumpLod;
		Ring.ClumpLod = ClampedLod;
		const int32 ClampedBlades = (Ring.BladesPerClump > 0) ? FMath::Min(Ring.BladesPerClump, GridSampleGrassBladesPerClumpLod0) : GridSampleGrassDefaultBladesPerClump(Ring.Content, Ring.ClumpLod);
		bChanged |= ClampedBlades != Ring.BladesPerClump;
		Ring.BladesPerClump = ClampedBlades;
	}
	for (int32 Index = 1; Index < Rings.Num(); ++Index)
	{
		// The enum is ordered most detailed first, so Content may never drop below the ring inside.
		if (Rings[Index].EndCm < Rings[Index - 1].EndCm)
		{
			Rings[Index].EndCm = Rings[Index - 1].EndCm;
			bChanged = true;
		}
		if (Rings[Index].Content < Rings[Index - 1].Content)
		{
			Rings[Index].Content = Rings[Index - 1].Content;
			bChanged = true;
		}
		if (Rings[Index].Content != EGridSampleGrassRingContent::ImpostorCards && Rings[Index - 1].Content != EGridSampleGrassRingContent::ImpostorCards && Rings[Index].ClumpLod < Rings[Index - 1].ClumpLod)
		{
			Rings[Index].ClumpLod = Rings[Index - 1].ClumpLod;
			bChanged = true;
		}
	}
	return bChanged;
}

static bool HasLegacyRingDensity(const FGridSampleGrassRing& Ring)
{
	const FGridSampleGrassRingDensitySettings& Legacy = Ring.DensityScaleByQuality;
	return Legacy.Quality0 != 1.0f || Legacy.Quality1 != 1.0f || Legacy.Quality2 != 1.0f || Legacy.Quality3 != 1.0f;
}

static void TakeLegacyRingDensity(FGridSampleGrassRing& Ring, int32 Quality)
{
	// A ring without old values already holds its density, so it is left alone.
	if (!HasLegacyRingDensity(Ring))
	{
		return;
	}
	if (Ring.bOverrideDensityScale)
	{
		const float Density = Ring.DensityScaleByQuality.GetLevel(Quality);
		Ring.DensityScale = FMath::IsFinite(Density) ? FMath::Clamp(Density, 0.0f, 1.0f) : 1.0f;
	}
	// Back to defaults, so the old values are never applied twice and equal setups still compare equal.
	Ring.DensityScaleByQuality = FGridSampleGrassRingDensitySettings();
}

// A level with its own rings ignores its distance scale and lower blade detail, so both are written into the copied rings to keep what the level draws.
static void BakeLevelIntoRings(TArray<FGridSampleGrassRing>& LevelRings, const FGridSampleGrassQualityLevel& Resolved)
{
	for (FGridSampleGrassRing& Ring : LevelRings)
	{
		Ring.EndCm *= Resolved.RingScale;
		if (Resolved.bDemoteRings && Ring.Content != EGridSampleGrassRingContent::ImpostorCards)
		{
			++Ring.ClumpLod;
			Ring.BladesPerClump = FMath::Min(Ring.BladesPerClump, GridSampleGrassDefaultBladesPerClump(Ring.Content, Ring.ClumpLod));
		}
	}
}

void FGridSampleGrassRingSet::CopyDefaultRingsToLevel(int32 Quality)
{
	FGridSampleGrassQualityLevel& Level = QualitySettings.GetLevel(Quality);
	// Resolved as a level without own rings, so the scale and detail it applied to the default rings are the ones written in.
	Level.OverrideRings.Reset();
	const FGridSampleGrassQualityLevel Resolved = QualitySettings.Resolve(Quality);
	Level.OverrideRings = Rings;
	BakeLevelIntoRings(Level.OverrideRings, Resolved);
}

bool FGridSampleGrassRingSet::MigrateLegacyDensity()
{
	bool bChanged = false;
	for (int32 Quality = 0; Quality < GridSampleGrassNumQualityLevels; ++Quality)
	{
		for (FGridSampleGrassRing& Ring : QualitySettings.GetLevel(Quality).OverrideRings)
		{
			if (HasLegacyRingDensity(Ring))
			{
				TakeLegacyRingDensity(Ring, Quality);
				bChanged = true;
			}
		}
	}
	if (!Rings.ContainsByPredicate(&HasLegacyRingDensity))
	{
		return bChanged;
	}
	// Levels are converted from the list that actually renders, so fix it up first.
	SanitizeRingList(Rings);
	// The default rings keep the densities of the best quality level that draws them.
	int32 KeptQuality = GridSampleGrassNumQualityLevels - 1;
	while (KeptQuality > 0 && QualitySettings.GetLevel(KeptQuality).HasOwnRings())
	{
		--KeptQuality;
	}
	for (int32 Quality = 0; Quality < GridSampleGrassNumQualityLevels; ++Quality)
	{
		FGridSampleGrassQualityLevel& Level = QualitySettings.GetLevel(Quality);
		if (Quality == KeptQuality || Level.HasOwnRings())
		{
			continue;
		}
		const bool bDiffers = Rings.ContainsByPredicate([Quality, KeptQuality](const FGridSampleGrassRing& Ring)
		{
			return Ring.bOverrideDensityScale && Ring.DensityScaleByQuality.GetLevel(Quality) != Ring.DensityScaleByQuality.GetLevel(KeptQuality);
		});
		if (!bDiffers)
		{
			continue;
		}
		// A level with other densities gets its own copy of the rings, with its distance scale and lower blade detail written into them.
		const FGridSampleGrassQualityLevel Resolved = QualitySettings.Resolve(Quality);
		Level.OverrideRings = Rings;
		for (FGridSampleGrassRing& Ring : Level.OverrideRings)
		{
			TakeLegacyRingDensity(Ring, Quality);
		}
		BakeLevelIntoRings(Level.OverrideRings, Resolved);
	}
	for (FGridSampleGrassRing& Ring : Rings)
	{
		TakeLegacyRingDensity(Ring, KeptQuality);
	}
	return true;
}

bool FGridSampleGrassRingSet::Sanitize()
{
	bool bChanged = MigrateLegacyDensity();
	bChanged |= SanitizeRingList(Rings);
	for (int32 Quality = 0; Quality < GridSampleGrassNumQualityLevels; ++Quality)
	{
		// An empty list means the level draws the shared rings, so it must not be handed a default ring.
		TArray<FGridSampleGrassRing>& LevelRings = QualitySettings.GetLevel(Quality).OverrideRings;
		if (!LevelRings.IsEmpty())
		{
			bChanged |= SanitizeRingList(LevelRings);
		}
	}
	return bChanged;
}

const TArray<FGridSampleGrassRing>& FGridSampleGrassRingSet::GetRings(int32 Quality) const
{
	const FGridSampleGrassQualityLevel& Level = QualitySettings.GetLevel(Quality);
	return Level.HasOwnRings() ? Level.OverrideRings : Rings;
}

FGridSampleGrassRingSet FGridSampleGrassRingSet::ResolveForQuality(int32 Quality) const
{
	FGridSampleGrassRingSet Result = *this;
	// Old data can give a level its own rings here, so this runs before the list is picked.
	Result.MigrateLegacyDensity();
	const FGridSampleGrassQualityLevel& Level = Result.QualitySettings.GetLevel(Quality);
	if (Level.HasOwnRings())
	{
		// The copy keeps this level's own list, so its ring distance scale and lower blade detail stay off for the rings it now draws.
		Result.Rings = Level.OverrideRings;
	}
	return Result;
}

// Uses each ring's jitter override, or the default if none is set.
// Limits jitter so neighboring ring boundaries cannot cross after distances are scaled and capped.
FVector4f FGridSampleGrassRingSet::ResolveBoundaryJitter(float DefaultJitterCm, float DistanceScale, float MaxEndCm) const
{
	DefaultJitterCm = FMath::IsFinite(DefaultJitterCm) ? FMath::Max(DefaultJitterCm, 0.0f) : GridSampleGrassDefaultBoundaryJitterCm;
	FVector4f Jitter(DefaultJitterCm, DefaultJitterCm, DefaultJitterCm, DefaultJitterCm);
	FVector4f Ends(0.0f, 0.0f, 0.0f, 0.0f);
	const int32 NumRings = FMath::Min(Rings.Num(), GridSampleGrassMaxRings);
	for (int32 Index = 0; Index < NumRings; ++Index)
	{
		const FGridSampleGrassRing& Ring = Rings[Index];
		Ends[Index] = FMath::Max(FMath::Min(Ring.EndCm * DistanceScale, MaxEndCm), Index > 0 ? Ends[Index - 1] : 0.0f);
		Jitter[Index] = Ring.BoundaryJitterCm >= 0.0f ? Ring.BoundaryJitterCm : DefaultJitterCm;
		if (Index > 0)
		{
			Jitter[Index] = FMath::Min(Jitter[Index], Jitter[Index - 1] + (Ends[Index] - Ends[Index - 1]));
		}
	}
	// Both roll signs must preserve order: abs(Jitter[i+1] - Jitter[i]) <= End[i+1] - End[i]. Only reduce amplitudes.
	for (int32 Index = NumRings - 2; Index >= 0; --Index)
	{
		Jitter[Index] = FMath::Min(Jitter[Index], Jitter[Index + 1] + (Ends[Index + 1] - Ends[Index]));
	}
	for (int32 Index = NumRings; Index < GridSampleGrassMaxRings && NumRings > 0; ++Index)
	{
		Jitter[Index] = Jitter[NumRings - 1];
	}
	return Jitter;
}

bool FGridSampleGrassRingSet::UsesImpostorCards() const
{
	for (const FGridSampleGrassRing& Ring : Rings)
	{
		if (Ring.Content == EGridSampleGrassRingContent::ImpostorCards)
		{
			return true;
		}
	}
	for (int32 Quality = 0; Quality < GridSampleGrassNumQualityLevels; ++Quality)
	{
		const FGridSampleGrassQualityLevel& Level = QualitySettings.GetLevel(Quality);
		for (const FGridSampleGrassRing& Ring : Level.OverrideRings)
		{
			if (Ring.Content == EGridSampleGrassRingContent::ImpostorCards)
			{
				return true;
			}
		}
	}
	return false;
}

bool FGridSampleGrassRingSet::UsesImpostorCards(int32 Quality, int32 GridResolution, float CellSizeCm, float DefaultJitterCm, int32 ForceRing) const
{
	FGridSampleGrassRingSet SafeRings = ResolveForQuality(Quality);
	SafeRings.Sanitize();
	const FGridSampleGrassQualityLevel QualityLevel = SafeRings.QualitySettings.Resolve(Quality);
	const float ClipHalfExtentCm = 0.5f * QualityLevel.ResolveGridResolution(GridResolution) * CellSizeCm - 2.0f * CellSizeCm;
	const FVector4f JitterCm = SafeRings.ResolveBoundaryJitter(DefaultJitterCm, QualityLevel.RingScale, ClipHalfExtentCm);
	const int32 ForcedRing = ForceRing >= 0 ? FMath::Min(ForceRing, SafeRings.Rings.Num() - 1) : -1;
	GridSampleGrassBinSizing::FRingDemandArgs Range;
	Range.MaxDrawDistanceCm = QualityLevel.MaxDistance;
	Range.StartJitterCm = 0.0f;
	for (int32 RingIndex = 0; RingIndex < SafeRings.Rings.Num(); ++RingIndex)
	{
		const FGridSampleGrassRing& Ring = SafeRings.Rings[RingIndex];
		Range.RingEndCm = FMath::Max(FMath::Min(Ring.EndCm * QualityLevel.RingScale, ClipHalfExtentCm), Range.RingStartCm);
		Range.EndJitterCm = JitterCm[RingIndex];
		if (Ring.Content == EGridSampleGrassRingContent::ImpostorCards && (RingIndex == ForcedRing || Range.HasVisibleRange()))
		{
			return true;
		}
		Range.RingStartCm = Range.RingEndCm;
		Range.StartJitterCm = Range.EndJitterCm;
	}
	return false;
}

void FGridSampleGrassImpostorTuning::Sanitize()
{
	CaptureBladesPerClump = FMath::Clamp(CaptureBladesPerClump, 1, GridSampleGrassBladesPerClumpLod0);
	NearRampStartCm = FMath::IsFinite(NearRampStartCm) ? FMath::Max(NearRampStartCm, -1.0f) : -1.0f;
	DistanceScale = FMath::IsFinite(DistanceScale) ? FMath::Clamp(DistanceScale, 1.0f, GridSampleGrassMaxCardDistanceScale) : 1.0f;
	DistanceScaleStartCm = FMath::IsFinite(DistanceScaleStartCm) ? FMath::Clamp(DistanceScaleStartCm, 0.0f, 1000000.0f) : 0.0f;
	DistanceScaleEndCm = FMath::Clamp(FMath::IsFinite(DistanceScaleEndCm) ? DistanceScaleEndCm : DistanceScaleStartCm + 4000.0f, DistanceScaleStartCm + GridSampleGrassMinCardDistanceScaleRangeCm, 1000000.0f + GridSampleGrassMinCardDistanceScaleRangeCm);
}

void FGridSampleGrassDynamicDensityTuning::Sanitize()
{
	const FGridSampleGrassDynamicDensityTuning Defaults;
	MinDensityScale = FMath::IsFinite(MinDensityScale) ? FMath::Clamp(MinDensityScale, 0.25f, 1.0f) : Defaults.MinDensityScale;
	StartSpeed = FMath::IsFinite(StartSpeed) ? FMath::Max(StartSpeed, 0.0f) : Defaults.StartSpeed;
	FullSpeed = FMath::Max(FMath::IsFinite(FullSpeed) ? FullSpeed : Defaults.FullSpeed, StartSpeed + MinSpeedRangeCmPerSec);
	RampDownSeconds = FMath::IsFinite(RampDownSeconds) ? FMath::Max(RampDownSeconds, 0.01f) : Defaults.RampDownSeconds;
	RampUpSeconds = FMath::IsFinite(RampUpSeconds) ? FMath::Max(RampUpSeconds, 0.01f) : Defaults.RampUpSeconds;
	SpeedSmoothingSeconds = FMath::IsFinite(SpeedSmoothingSeconds) ? FMath::Clamp(SpeedSmoothingSeconds, 0.01f, 2.0f) : Defaults.SpeedSmoothingSeconds;
}

/** Defaults that make a freshly placed component render out of the box. */
FGridSampleGrassTuning::FGridSampleGrassTuning()
{
	GrassTypes.Add(FGridSampleGrassTypeDesc());
}

UGridSampleGrassComponent::UGridSampleGrassComponent()
{
	// UpdateLandscapeFeed enables ticking only while Landscape height or an unbounded axis needs the camera.
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = false;
	// Refill after streaming and camera updates, using the current camera and loaded Landscape.
	PrimaryComponentTick.TickGroup = TG_PostUpdateWork;
	bTickInEditor = true;
	Mobility = EComponentMobility::Movable;
	CastShadow = false;
	SetCollisionEnabled(ECollisionEnabled::NoCollision);
	// In the component ctor, not the struct ctor: ConstructorHelpers is only legal inside UObject construction.
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> DefaultBladeMaterial(TEXT("/GridSampleGrass/M_GridSampleGrassBlade.M_GridSampleGrassBlade"));
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> DefaultImpostorMaterial(TEXT("/GridSampleGrass/M_GridSampleGrassImpostorMasked.M_GridSampleGrassImpostorMasked"));
	Tuning.BladeMaterial = DefaultBladeMaterial.Object;
	Tuning.ImpostorMaterial = DefaultImpostorMaterial.Object;
}

namespace
{
	/** Editor outline for a grass actor with a preset, whose grass the shared field draws. Clicking it selects the actor. */
	class FGridSampleGrassOutlineSceneProxy final : public FPrimitiveSceneProxy
	{
	public:
		FGridSampleGrassOutlineSceneProxy(const UGridSampleGrassComponent* Component, TArray<FVector2D>&& InOutlineCm, bool bInHasIssue)
			: FPrimitiveSceneProxy(Component)
			, OutlineCm(MoveTemp(InOutlineCm))
			, bHasIssue(bInHasIssue)
		{
			bWillEverBeLit = false;
		}

		virtual SIZE_T GetTypeHash() const override
		{
			static size_t UniquePointer;
			return reinterpret_cast<size_t>(&UniquePointer);
		}

		virtual void GetDynamicMeshElements(const TArray<const FSceneView*>& Views, const FSceneViewFamily& ViewFamily, uint32 VisibilityMap, FMeshElementCollector& Collector) const override
		{
			// The outline ignores scale, see GetMemberOutlineLocal.
			const FMatrix OutlineToWorld = GetLocalToWorld().GetMatrixWithoutScale();
			// Red when it grows nothing. Map Check says why.
			const FLinearColor BaseColor = bHasIssue ? FLinearColor(0.9f, 0.1f, 0.1f) : FLinearColor(0.2f, 0.9f, 0.2f);
			// Thin until selected, so lots of actors don't clutter the viewport.
			const float ThicknessPx = (IsSelected() || IsHovered()) ? 3.0f : 1.0f;
			for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
			{
				if ((VisibilityMap & (1 << ViewIndex)) == 0)
				{
					continue;
				}
				const FLinearColor Color = GetViewSelectionColor(BaseColor, *Views[ViewIndex], IsSelected(), IsHovered(), false, IsIndividuallySelected());
				FPrimitiveDrawInterface* PDI = Collector.GetPDI(ViewIndex);
				for (int32 Index = 0, Previous = OutlineCm.Num() - 1; Index < OutlineCm.Num(); Previous = Index++)
				{
					// Width in pixels. A world-space width vanishes a few metres away.
					PDI->DrawLine(OutlineToWorld.TransformPosition(FVector(OutlineCm[Previous], 0.0)), OutlineToWorld.TransformPosition(FVector(OutlineCm[Index], 0.0)), Color, SDPG_World, ThicknessPx, 0.0f, true);
				}
			}
		}

		virtual FPrimitiveViewRelevance GetViewRelevance(const FSceneView* View) const override
		{
			FPrimitiveViewRelevance Result;
			// Hidden in game view, where artists judge the final look.
			Result.bDrawRelevance = IsShown(View) && View->Family->EngineShowFlags.As<FEditorShowFlags>().Editor;
			Result.bDynamicRelevance = true;
			Result.bShadowRelevance = false;
			Result.bEditorPrimitiveRelevance = UseEditorCompositing(View);
			return Result;
		}

		virtual uint32 GetMemoryFootprint() const override
		{
			return sizeof(*this) + GetAllocatedSize();
		}

	private:
		TArray<FVector2D> OutlineCm;
		bool bHasIssue = false;
	};

	// Grass actors with a preset only have the outline proxy, not a grass proxy.
	FGridSampleGrassSceneProxy* GetGrassProxy(const UGridSampleGrassComponent& Component)
	{
		return Component.IsPresetMember() ? nullptr : static_cast<FGridSampleGrassSceneProxy*>(Component.SceneProxy);
	}

	// The component whose proxy draws this grass: the shared field for a member, otherwise the component itself.
	const UGridSampleGrassComponent* FindDrawingComponent(const UGridSampleGrassComponent& Component)
	{
		if (!Component.IsPresetMember())
		{
			return &Component;
		}
		UGridSampleGrassFieldSubsystem* Fields = UWorld::GetSubsystem<UGridSampleGrassFieldSubsystem>(Component.GetWorld());
		return Fields ? Fields->FindMemberField(Component) : nullptr;
	}
}

FPrimitiveSceneProxy* UGridSampleGrassComponent::CreateSceneProxy()
{
	if (IsPresetMember())
	{
		// The shared field draws the grass. The editor still gets the outline, so the actor can be seen and clicked.
		const UWorld* World = GetWorld();
		if (!World || World->IsGameWorld())
		{
			return nullptr;
		}
		TArray<FVector2D> OutlineCm;
		GetMemberOutlineLocal(OutlineCm);
		return new FGridSampleGrassOutlineSceneProxy(this, MoveTemp(OutlineCm), MemberIssue != EGridSampleGrassMemberIssue::None);
	}
	if (GetDrawTuning().GrassTypes.IsEmpty())
	{
		return nullptr;
	}
	return new FGridSampleGrassSceneProxy(this);
}

void UGridSampleGrassComponent::SetLandscapeHeightEnabled(bool bEnabled)
{
	if (bLandscapeHeightEnabled != bEnabled)
	{
		bLandscapeHeightEnabled = bEnabled;
		UpdateLandscapeFeed();
		UpdateBounds();
		// Rebuild the proxy because height mode changes the shaders and vertex placement.
		MarkRenderStateDirty();
		// A member switches to the shared field for its new ground.
		MarkPresetFieldDirty();
	}
}

FGridSampleGrassHeightWindow UGridSampleGrassComponent::GetHeightWindow() const
{
	FGridSampleGrassHeightWindow Window;
	const FLandscapeFeedState& Feed = LandscapeFeed;
	if (Feed.bPublished)
	{
		Window.Texture = LandscapeFeedTexture;
		Window.CenterCm = Feed.WindowOriginCm + FVector2D(0.5 * (Feed.WindowTexels - 1) * Feed.SpacingCm);
		Window.HalfExtentCm = FVector2D(0.5 * Feed.WindowTexels * Feed.SpacingCm);
		Window.MinWorldZCm = Feed.MinZCm;
		Window.MaxWorldZCm = Feed.MaxZCm;
		if (Feed.LodLayout.IsValid() && LandscapeLodPackedTexture)
		{
			Window.LandscapeLodPackedTexture = LandscapeLodPackedTexture;
			Window.LandscapeLod = Feed.LodLayout;
		}
	}
	return Window;
}

void UGridSampleGrassComponent::SendRenderDynamicData_Concurrent()
{
	Super::SendRenderDynamicData_Concurrent();
	FGridSampleGrassSceneProxy* GrassProxy = GetGrassProxy(*this);
	if (GrassProxy && bLandscapeHeightEnabled)
	{
		GrassProxy->SetHeightWindow_Concurrent(GetHeightWindow(), HeightRevision);
	}
}

#if WITH_EDITOR
EDataValidationResult UGridSampleGrassComponent::IsDataValid(FDataValidationContext& Context) const
{
	const FGridSampleGrassTuning& DrawTuning = GetDrawTuning();
	EDataValidationResult Result = EDataValidationResult::Valid;
#if WITH_EDITORONLY_DATA
	UMaterialInterface* Material = DrawTuning.ImpostorMaterial;
	if (Material && DrawTuning.Lod.RingSet.UsesImpostorCards() && GridSampleGrassMaterialValidation::UsesSharedGrassAtlasSampler(Material))
	{
		Context.AddError(FText::Format(
			NSLOCTEXT("GridSampleGrass", "InvalidImpostorGrassAtlasSampler", "Impostor material '{0}' samples GrassAtlas with a shared sampler while at least one ring set uses impostor cards. Set the GrassAtlas texture sample's Sampler Source to From Texture Asset so cooked impostor atlases use the atlas clamp sampler."),
			FText::FromString(Material->GetPathName())));
		Result = EDataValidationResult::Invalid;
	}
#endif
	const FText Issue = GetPlacementIssue();
	if (!Issue.IsEmpty())
	{
		Context.AddWarning(Issue);
	}
	return CombineDataValidationResults(Super::IsDataValid(Context), Result);
}
#endif

void UGridSampleGrassComponent::BeginPlay()
{
	Super::BeginPlay();
	if (!FApp::CanEverRender())
	{
		return;
	}
	// Pick up the exclusion footprints that are already known for this world.
	GridSampleGrassExclusion::RequestMovementRebuild(GetWorld());
}

void UGridSampleGrassComponent::OnUpdateTransform(EUpdateTransformFlags UpdateTransformFlags, ETeleportType Teleport)
{
	Super::OnUpdateTransform(UpdateTransformFlags, Teleport);
	if (IsPresetMember())
	{
		MarkPresetFieldDirty();
	}
	else if (DrawsOwnOutline() || bDrawingOwnOutline)
	{
		RebuildCoverageMask();
	}
	// Moving the field changes its spline positions and which props can affect it. Members' exclusion splines feed the shared field too.
	GridSampleGrassExclusion::RequestMovementRebuild(GetWorld());
}

void UGridSampleGrassComponent::GatherFieldMember(FGridSampleGrassMemberData& Data) const
{
	Data.Preset = Preset;
	Data.bEnabled = IsRegistered() && IsPresetMember() && ShouldRender();
	Data.bLandscape = IsLandscapeHeightEnabled();
	Data.bHideBelowField = bHideBelowField;
	Data.HideBelowFieldOffsetCm = HideBelowFieldOffsetCm;
	for (USplineComponent* Spline : ExclusionSplines)
	{
		Data.ExclusionSplines.Add(Spline);
	}
	if (Data.bEnabled)
	{
		Data.Issue = BuildMemberOutline(Data.Outline);
	}
}

void UGridSampleGrassComponent::MarkPresetFieldDirty()
{
	if (UGridSampleGrassFieldSubsystem* Fields = UWorld::GetSubsystem<UGridSampleGrassFieldSubsystem>(GetWorld()))
	{
		Fields->MarkMemberDirty(this);
	}
}

void UGridSampleGrassComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
	// Wait until the field has a proxy before capturing heights. Pending updates are kept until then.
	if (!SceneProxy)
	{
		return;
	}
	const bool bFeedActive = IsLandscapeFeedActive();
	// Grass that is never drawn needs no heights. Capture fresh ones as soon as rendering turns on.
	if (!GridSampleGrassCVars::IsEnabled())
	{
		if (bFeedActive)
		{
			LandscapeFeed.bRefillRequested = true;
			LandscapeFeed.bRetryPending = false;
			LandscapeFeed.bContentChanged = true;
		}
		return;
	}
	const FBox2D ViewsXY = GetViewAreaXY();
	const double FollowMarginCm = FollowMarginFraction * GetGridHalfExtentCm();
	const FBox2D AllowedXY = FollowAreaXY.ExpandBy(FollowMarginCm);
	bool bRecentre = false;
	for (int32 Axis = 0; Axis < 2; ++Axis)
	{
		if (PlaneHalfExtentCm[Axis] > 0.0)
		{
			continue;
		}
		// A camera left the margin, or the cameras drew together and the area is larger than they need.
		const bool bLeft = ViewsXY.Min[Axis] < AllowedXY.Min[Axis] || ViewsXY.Max[Axis] > AllowedXY.Max[Axis];
		bRecentre |= bLeft || FollowAreaXY.GetSize()[Axis] > ViewsXY.GetSize()[Axis] + 2.0 * FollowMarginCm;
	}
	if (bRecentre)
	{
		FollowAreaXY = ViewsXY;
		UpdateBounds();
		MarkRenderTransformDirty();
		// Keep only the exclusions that can reach the grass around the new centre.
		GridSampleGrassExclusion::RequestMovementRebuild(GetWorld());
	}
	if (!bFeedActive)
	{
		return;
	}
	if (LandscapeFeed.CopySkipped && LandscapeFeed.CopySkipped->exchange(false))
	{
		LandscapeFeed.bRefillRequested = true;
		LandscapeFeed.bRetryPending = true;
		LandscapeFeed.bContentChanged = true;
	}
	LandscapeFeed.SecondsSinceRefill += DeltaTime;
	const bool bMoved = FMath::Max(FVector2D::Distance(ViewsXY.Min, LandscapeFeed.LastViewsXY.Min), FVector2D::Distance(ViewsXY.Max, LandscapeFeed.LastViewsXY.Max)) >= FMath::Max(CVarGridSampleGrassHeightRecaptureDistance.GetValueOnGameThread(), MinLandscapeRecaptureDistanceCm);
	const float IntervalSeconds = CVarGridSampleGrassHeightRefreshInterval.GetValueOnGameThread();
	const bool bPeriodic = IntervalSeconds > 0.0f && LandscapeFeed.SecondsSinceRefill >= IntervalSeconds;
	// Refill if a larger recapture distance needs more margin than this window has.
	const bool bMarginChanged = GetLandscapeWindowMarginCm() != LandscapeFeed.MarginCm;
	// Space out heightmap streaming retries regardless of frame rate or new streaming requests.
	constexpr float RetrySeconds = 1.0f;
	const bool bRequested = LandscapeFeed.bRefillRequested && (!LandscapeFeed.bRetryPending || LandscapeFeed.SecondsSinceRefill >= RetrySeconds);
	if (bRequested || bMoved || bPeriodic || bMarginChanged)
	{
		LandscapeFeed.bContentChanged |= bPeriodic;
		RefillLandscapeFeed(ViewsXY);
	}
}

namespace
{
	// Cap the window at 16 MiB of R32F, even with very dense Landscapes.
	constexpr int32 MaxWindowTexels = 2048;

	/** One Landscape component's part of the height window, copied on the GPU. */
	struct FLandscapeHeightCopyJob
	{
		FTextureResource* Heightmap = nullptr;
		FIntPoint HeightmapSize = FIntPoint::ZeroValue;
		FIntPoint HeightmapTexelBase = FIntPoint::ZeroValue;
		FIntPoint WindowTexelMin = FIntPoint::ZeroValue;
		FIntPoint WindowTexelCount = FIntPoint::ZeroValue;
		FIntPoint VertexOffset = FIntPoint::ZeroValue;
		int32 ComponentSizeQuads = 1;
		int32 SubsectionSizeQuads = 1;
		int32 NumSubsections = 1;
		FVector2f HeightEncode = FVector2f::ZeroVector;
		/** Weightmap holding painted holes, null when the component has none. */
		FTextureResource* Weightmap = nullptr;
		FIntPoint WeightmapSize = FIntPoint::ZeroValue;
		int32 HoleChannel = INDEX_NONE;
		/** Finest mips that were loaded and not about to be dropped when the job was built. The copy never reads finer mips than these. */
		int32 HeightmapMip = 0;
		int32 WeightmapMip = 0;
		/** This component's tile in the packed LOD texture, INDEX_NONE when it is not copied. */
		FIntPoint LodTile = FIntPoint(INDEX_NONE, INDEX_NONE);
	};

	/** Mip of the full-size layout that a texture's own mip 0 stands for, and the mip to copy from. INDEX_NONE when the sizes do not line up. */
	int32 GetLoadedMip(const FRHITexture& Texture, const FIntPoint& FullSize, int32 GameThreadMip, int32& OutMipBias)
	{
		const FRHITextureDesc& Desc = Texture.GetDesc();
		OutMipBias = INDEX_NONE;
		for (int32 Mip = 0; Mip < MAX_TEXTURE_MIP_COUNT && OutMipBias == INDEX_NONE; ++Mip)
		{
			if (FIntPoint(FMath::Max(FullSize.X >> Mip, 1), FMath::Max(FullSize.Y >> Mip, 1)) == Desc.Extent)
			{
				OutMipBias = Mip;
			}
		}
		if (OutMipBias == INDEX_NONE)
		{
			return INDEX_NONE;
		}
		// Partially resident textures keep their whole mip chain, and their render-thread state counts every mip as loaded. The game thread's count decides.
		return FMath::Clamp(GameThreadMip, OutMipBias, OutMipBias + Desc.NumMips - 1);
	}

	/** Find the weightmap and channel that store painted holes, or null when the component has none. */
	UTexture2D* FindLandscapeHoleWeightmap(const ULandscapeComponent& Component, int32& OutChannel)
	{
		// Mobile cooks strip the desktop weightmaps, and the mobile renderer only streams its own copies.
		const UWorld* World = Component.GetWorld();
		const bool bMobile = Component.GetWeightmapTextures().IsEmpty() || (World && World->GetFeatureLevel() <= ERHIFeatureLevel::ES3_1 && !Component.MobileWeightmapTextures.IsEmpty());
		const TArray<FWeightmapLayerAllocationInfo>& Allocations = bMobile ? Component.MobileWeightmapLayerAllocations : Component.GetWeightmapLayerAllocations();
		constexpr int32 WeightmapChannels = 4;
		for (const FWeightmapLayerAllocationInfo& Allocation : Allocations)
		{
			// Match by name like the Landscape renderer, the visibility layer object only exists in editor builds.
			if (Allocation.LayerInfo && Allocation.LayerInfo->GetLayerName() == UE::Landscape::GetVisibilityLayerName() && Allocation.WeightmapTextureChannel < WeightmapChannels)
			{
				const int32 Index = Allocation.WeightmapTextureIndex;
				OutChannel = Allocation.WeightmapTextureChannel;
				if (bMobile)
				{
					return Component.MobileWeightmapTextures.IsValidIndex(Index) ? Component.MobileWeightmapTextures[Index].Get() : nullptr;
				}
				return Component.GetWeightmapTextures().IsValidIndex(Index) ? Component.GetWeightmapTextures()[Index] : nullptr;
			}
		}
		return nullptr;
	}

	void EnqueueLandscapeHeightCopy(FTextureRenderTargetResource* Window, int32 SampleStride, FTextureRenderTargetResource* LodPacked, const FGridSampleGrassLandscapeLodPackedLayout& LodLayout, TArray<FLandscapeHeightCopyJob>&& Jobs, TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe> CopySkipped)
	{
		ENQUEUE_RENDER_COMMAND(CopyGridSampleGrassHeights)([Window, SampleStride, LodPacked, LodLayout, Jobs = MoveTemp(Jobs), CopySkipped = MoveTemp(CopySkipped)](FRHICommandListImmediate& RHICmdList)
		{
			FRDGBuilder GraphBuilder(RHICmdList);
			const FRDGTextureRef WindowTexture = GraphBuilder.RegisterExternalTexture(CreateRenderTarget(Window->GetRenderTargetTexture(), TEXT("GridSampleGrass.HeightWindow")));
			const FRDGTextureUAVRef WindowUAV = GraphBuilder.CreateUAV(WindowTexture);
			// Texels that no loaded component covers keep the missing-terrain marker.
			AddClearUAVPass(GraphBuilder, WindowUAV, -1.0f);
			const TShaderMapRef<FGridSampleGrassHeightCopyCS> Shader(GetGlobalShaderMap(GMaxRHIShaderPlatform));
			const TShaderMapRef<FGridSampleGrassLodPackCS> LodShader(GetGlobalShaderMap(GMaxRHIShaderPlatform));
			const FRDGTextureRef LodTexture = (LodPacked && LodLayout.IsValid()) ? GraphBuilder.RegisterExternalTexture(CreateRenderTarget(LodPacked->GetRenderTargetTexture(), TEXT("GridSampleGrass.LandscapeLodPacked"))) : nullptr;
			const FRDGTextureUAVRef LodUAV = LodTexture ? GraphBuilder.CreateUAV(LodTexture) : nullptr;
			if (LodUAV)
			{
				// Tiles of components that were not ready to copy must read as missing, not as heights from an older window.
				AddClearUAVPass(GraphBuilder, LodUAV, -1.0f);
			}
			const int32 LodOneTileTexels = LodLayout.NumSubsections * ((LodLayout.SubsectionSizeQuads + 1) >> 1);
			// Components share heightmap textures, so register each texture once.
			TMap<FRHITexture*, FRDGTextureRef> Sources;
			const auto RegisterSource = [&GraphBuilder, &Sources](FRHITexture* Texture, const TCHAR* Name)
			{
				FRDGTextureRef& Source = Sources.FindOrAdd(Texture);
				if (!Source)
				{
					Source = GraphBuilder.RegisterExternalTexture(CreateRenderTarget(Texture, Name));
				}
				return Source;
			};
			for (const FLandscapeHeightCopyJob& Job : Jobs)
			{
				FRHITexture* HeightmapRHI = Job.Heightmap->GetTextureRHI();
				FRHITexture* WeightmapRHI = Job.Weightmap ? Job.Weightmap->GetTextureRHI().GetReference() : GBlackTexture->TextureRHI.GetReference();
				// Streaming can change the loaded mips after the job was built, so take them from the textures the GPU reads.
				int32 HeightmapMipBias = 0;
				int32 WeightmapMipBias = 0;
				const int32 HeightmapMip = HeightmapRHI ? GetLoadedMip(*HeightmapRHI, Job.HeightmapSize, Job.HeightmapMip, HeightmapMipBias) : INDEX_NONE;
				const int32 WeightmapMip = !Job.Weightmap ? 0 : (WeightmapRHI ? GetLoadedMip(*WeightmapRHI, Job.WeightmapSize, Job.WeightmapMip, WeightmapMipBias) : INDEX_NONE);
				if (HeightmapMip == INDEX_NONE || !WeightmapRHI || WeightmapMip == INDEX_NONE)
				{
					CopySkipped->store(true);
					continue;
				}
				FVector4f HoleChannelMask = FVector4f::Zero();
				if (Job.HoleChannel != INDEX_NONE)
				{
					HoleChannelMask[Job.HoleChannel] = 1.0f;
				}
				FGridSampleGrassHeightCopyCS::FParameters* Parameters = GraphBuilder.AllocParameters<FGridSampleGrassHeightCopyCS::FParameters>();
				Parameters->LandscapeHeightmap = RegisterSource(HeightmapRHI, TEXT("GridSampleGrass.LandscapeHeightmap"));
				Parameters->LandscapeWeightmap = RegisterSource(WeightmapRHI, TEXT("GridSampleGrass.LandscapeWeightmap"));
				Parameters->HoleChannelMask = HoleChannelMask;
				Parameters->RWHeightWindow = WindowUAV;
				Parameters->HeightmapTexelBase = Job.HeightmapTexelBase;
				Parameters->WindowTexelMin = Job.WindowTexelMin;
				Parameters->WindowTexelCount = Job.WindowTexelCount;
				Parameters->VertexOffset = Job.VertexOffset;
				Parameters->SampleStride = SampleStride;
				Parameters->SubsectionSizeQuads = Job.SubsectionSizeQuads;
				Parameters->NumSubsections = Job.NumSubsections;
				Parameters->HeightmapMip = HeightmapMip;
				Parameters->HeightmapMipBias = HeightmapMipBias;
				Parameters->WeightmapMip = WeightmapMip;
				Parameters->WeightmapMipBias = WeightmapMipBias;
				Parameters->HeightEncode = Job.HeightEncode;
				FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("GridSampleGrass.HeightCopy"), Shader, Parameters, FComputeShaderUtils::GetGroupCount(Job.WindowTexelCount, FGridSampleGrassHeightCopyCS::ThreadGroupSize));
				if (LodUAV && Job.LodTile.X != INDEX_NONE)
				{
					FGridSampleGrassLodPackCS::FParameters* LodParameters = GraphBuilder.AllocParameters<FGridSampleGrassLodPackCS::FParameters>();
					LodParameters->LandscapeHeightmap = Parameters->LandscapeHeightmap;
					LodParameters->RWLodPacked = LodUAV;
					LodParameters->HeightmapTexelBase = Job.HeightmapTexelBase;
					LodParameters->LodTile = Job.LodTile;
					LodParameters->HeightmapMip = HeightmapMip;
					LodParameters->HeightmapMipBias = HeightmapMipBias;
					LodParameters->LandscapeLodGrid = FIntVector4(LodLayout.NumTiles.X, LodLayout.NumTiles.Y, LodLayout.WindowTexelOrigin.X, LodLayout.WindowTexelOrigin.Y);
					LodParameters->LandscapeLodShape = FIntVector4(LodLayout.ComponentSizeQuads, LodLayout.SubsectionSizeQuads, LodLayout.NumSubsections, LodLayout.NumLods);
					LodParameters->HeightEncode = Job.HeightEncode;
					FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("GridSampleGrass.LodPack"), LodShader, LodParameters, FComputeShaderUtils::GetGroupCount(FIntPoint(LodOneTileTexels), FGridSampleGrassLodPackCS::ThreadGroupSize));
				}
			}
			GraphBuilder.Execute();
		});
	}

}

bool UGridSampleGrassComponent::CanWorldRender() const
{
	// PIE can run a dedicated server inside the editor process, where FApp::CanEverRender is still true.
	const UWorld* World = GetWorld();
	return World && FApp::CanEverRender() && World->GetNetMode() != NM_DedicatedServer;
}

bool UGridSampleGrassComponent::IsLandscapeFeedActive() const
{
	return bLandscapeHeightEnabled && IsRegistered() && CanWorldRender() && !IsPresetMember();
}

void UGridSampleGrassComponent::UpdateLandscapeFeed()
{
	const bool bActive = IsLandscapeFeedActive();
	if (bActive)
	{
		RequestHeightRefresh();
	}
	else
	{
		// Drop the old window and its texture, so enabling height again never starts from stale terrain.
		LandscapeFeed = FLandscapeFeedState();
		LandscapeFeedTexture = nullptr;
		LandscapeLodPackedTexture = nullptr;
		// Ground-tested exclusions switch back to the grass plane, on the setter and the re-register path alike.
		if (bHasGroundTestedExclusions)
		{
			PublishExclusions();
		}
	}
	// Unbounded axes follow the camera even when height is off.
	const bool bFollowCamera = HasUnboundedAxis() && IsRegistered() && CanWorldRender();
	if (bFollowCamera)
	{
		FollowAreaXY = GetViewAreaXY();
		UpdateBounds();
	}
	SetComponentTickEnabled(bActive || bFollowCamera);
}

void UGridSampleGrassComponent::RequestHeightRefresh()
{
	LandscapeFeed.bRefillRequested = true;
	LandscapeFeed.bContentChanged = true;
}

void UGridSampleGrassComponent::NotifyLandscapeCollisionChanged(TConstArrayView<FBox2f> ChangedAreasXY)
{
	// Only the exclusion ground test reads Landscape collision. Heights come from the heightmaps and need no refill.
	if (!bHasGroundTestedExclusions || !bLandscapeHeightEnabled)
	{
		return;
	}
	const FBox2f ReachXY = GetExclusionReachAreaXY();
	if (ChangedAreasXY.ContainsByPredicate([&ReachXY](const FBox2f& AreaXY) { return ReachXY.Intersect(AreaXY); }))
	{
		NearGroundCache.Reset();
		PublishExclusions();
	}
}

double UGridSampleGrassComponent::GetGridHalfExtentCm() const
{
	const FGridSampleGrassTuning& DrawTuning = GetDrawTuning();
	// Cover both the authored grid size and the size used by the renderer at this quality level.
	const FGridSampleGrassQualityLevel QualityLevel = DrawTuning.Lod.RingSet.QualitySettings.Resolve(GridSampleGrassCVars::GetQualityAnyThread());
	const int32 GridResolution = FMath::Max(DrawTuning.GridResolution, QualityLevel.ResolveGridResolution(DrawTuning.GridResolution));
	return 0.5 * GridResolution * DrawTuning.CellSizeCm;
}

FBox2D UGridSampleGrassComponent::GetGrassAreaXY(const FVector2D& ComponentXY, double PaddingCm) const
{
	if (UsesChunkShapes())
	{
		// No outline at all still sits where the component is, not at the world origin.
		return (ChunkShapes.BoundsCm.IsValid ? FBox2D(FVector2D(ChunkShapes.BoundsCm.Min), FVector2D(ChunkShapes.BoundsCm.Max)) : FBox2D(ComponentXY, ComponentXY)).ExpandBy(PaddingCm);
	}
	// Cover the grid, the camera travel before the next re-centre, the same again while the throttled exclusion refresh catches up, and one cell of grid snapping.
	const double FollowHalfCm = (1.0 + 2.0 * FollowMarginFraction) * GetGridHalfExtentCm() + GetDrawTuning().CellSizeCm;
	FVector2D Min;
	FVector2D Max;
	for (int32 Axis = 0; Axis < 2; ++Axis)
	{
		const bool bBounded = PlaneHalfExtentCm[Axis] > 0.0;
		const double HalfCm = (bBounded ? PlaneHalfExtentCm[Axis] : FollowHalfCm) + PaddingCm;
		Min[Axis] = (bBounded ? ComponentXY[Axis] : FollowAreaXY.Min[Axis]) - HalfCm;
		Max[Axis] = (bBounded ? ComponentXY[Axis] : FollowAreaXY.Max[Axis]) + HalfCm;
	}
	return FBox2D(Min, Max);
}

FBox2D UGridSampleGrassComponent::GetViewAreaXY() const
{
	const UWorld* World = GetWorld();
#if WITH_EDITOR
	// In Simulate or after ejecting from PIE, follow the editor viewport instead of the parked player camera.
	const bool bPlayerDrivesView = !(GEditor && GEditor->bIsSimulatingInEditor);
#else
	constexpr bool bPlayerDrivesView = true;
#endif
	// Cameras have updated before this tick. Each local player also tracks its debug camera.
	FBox2D CamerasXY(ForceInit);
	const UGameInstance* GameInstance = (bPlayerDrivesView && World) ? World->GetGameInstance() : nullptr;
	if (GameInstance)
	{
		for (const ULocalPlayer* LocalPlayer : GameInstance->GetLocalPlayers())
		{
			const APlayerController* Player = LocalPlayer ? LocalPlayer->PlayerController.Get() : nullptr;
			if (Player && Player->GetWorld() == World && Player->PlayerCameraManager)
			{
				CamerasXY += FVector2D(Player->PlayerCameraManager->GetCameraLocation());
			}
		}
	}
	if (CamerasXY.bIsValid)
	{
		return CamerasXY;
	}
	const auto PointXY = [](const FVector& Location) { return FBox2D(FVector2D(Location), FVector2D(Location)); };
	// Only the first viewport drawn, the current editing one. The whole list changes whenever Slate skips drawing, which would keep refilling the height window.
	if (World && !World->ViewLocationsRenderedLastFrame.IsEmpty())
	{
		return PointXY(World->ViewLocationsRenderedLastFrame[0]);
	}
#if WITH_EDITOR
	if (World && World->WorldType == EWorldType::Editor)
	{
		if (IEditorViewportProvider* ViewportProvider = GetEditorViewportProvider())
		{
			FVector ViewLocation;
			FRotator ViewRotation;
			if (ViewportProvider->GetActiveViewportViewTransform(ViewLocation, ViewRotation))
			{
				return PointXY(ViewLocation);
			}
		}
	}
#endif
	return PointXY(GetComponentLocation());
}

void UGridSampleGrassComponent::WarnSkippedLandscape(const ALandscapeProxy& Proxy, const TCHAR* Reason)
{
	bool bAlreadyWarned = false;
	LandscapeFeed.WarnedLandscapes.Add(Proxy.GetPathName() + TEXT(": ") + Reason, &bAlreadyWarned);
	if (!bAlreadyWarned)
	{
		UE_LOGF(LogGridSampleGrass, Warning, "Height feed skips Landscape '%ls': %ls.", *Proxy.GetPathName(), Reason);
	}
}

bool UGridSampleGrassComponent::IsLandscapeSupported(const ALandscapeProxy& Proxy)
{
	const FTransform& LandscapeTransform = Proxy.GetActorTransform();
	const FVector Scale = LandscapeTransform.GetScale3D();
	// Mirrored XY is unsupported because the window expects the grid to run along +X and +Y.
	if (!LandscapeTransform.GetRotation().IsIdentity(UE_KINDA_SMALL_NUMBER) || Scale.X <= 0.0 || !FMath::IsNearlyEqual(Scale.X, Scale.Y))
	{
		WarnSkippedLandscape(Proxy, TEXT("only axis-aligned Landscapes with equal, positive X and Y scale are supported"));
		return false;
	}
	return true;
}

TArray<const ULandscapeHeightfieldCollisionComponent*> UGridSampleGrassComponent::GatherLandscapeCollision()
{
	// Skip Landscapes with collision disabled, since the exclusion ground test cannot read them.
	TArray<const ULandscapeHeightfieldCollisionComponent*> Candidates;
	for (TActorIterator<ALandscapeProxy> It(GetWorld()); It; ++It)
	{
		if (!IsLandscapeSupported(**It))
		{
			continue;
		}
		for (const ULandscapeHeightfieldCollisionComponent* Collision : It->CollisionComponents)
		{
			if (IsValid(Collision) && Collision->IsRegistered() && Collision->GetCollisionEnabled() != ECollisionEnabled::NoCollision)
			{
				Candidates.Add(Collision);
			}
		}
	}
	return Candidates;
}

TArray<const ULandscapeComponent*> UGridSampleGrassComponent::GatherLandscapeComponents()
{
	TArray<const ULandscapeComponent*> Candidates;
	for (TActorIterator<ALandscapeProxy> It(GetWorld()); It; ++It)
	{
		if (!IsLandscapeSupported(**It))
		{
			continue;
		}
		for (const ULandscapeComponent* Component : It->LandscapeComponents)
		{
			if (IsValid(Component) && Component->IsRegistered())
			{
				Candidates.Add(Component);
			}
		}
	}
	return Candidates;
}

void UGridSampleGrassComponent::RefillLandscapeFeed(const FBox2D& ViewsXY)
{
	FLandscapeFeedState& Feed = LandscapeFeed;
	Feed.bRefillRequested = false;
	Feed.SecondsSinceRefill = 0.0f;
	Feed.LastViewsXY = ViewsXY;
	// One window covers every local camera, so split screen players all get heights.
	const FVector2D ViewXY = ViewsXY.GetCenter();
	Feed.MarginCm = GetLandscapeWindowMarginCm();
	// Re-test ground-gated exclusions once per paced refill instead of on every refresh request.
	if (Feed.bContentChanged && bHasGroundTestedExclusions)
	{
		NearGroundCache.Reset();
		PublishExclusions();
	}

	const TArray<const ULandscapeComponent*> Candidates = GatherLandscapeComponents();
	const auto BoundsXY = [](const ULandscapeComponent* Component)
	{
		const FBox Bounds = Component->Bounds.GetBox();
		return FBox2D(FVector2D(Bounds.Min), FVector2D(Bounds.Max));
	};
	const auto SpacingCm = [](const ULandscapeComponent* Component) { return Component->GetComponentTransform().GetScale3D().X; };
	// The component nearest the camera sets the window grid.
	const auto* Reference = Algo::MinElementBy(Candidates, [&](const auto* Component) { return BoundsXY(Component).ComputeSquaredDistanceToPoint(ViewXY); });
	if (!Reference)
	{
		// Level visibility events wake the feed when terrain becomes available.
		Feed.bRetryPending = false;
		// The ground re-test above already ran for this change, so later refills without terrain skip it.
		Feed.bContentChanged = false;
		PublishLandscapeFeed(false);
		return;
	}
	const double VertexSpacingCm = SpacingCm(*Reference);
	const FVector2D GridAnchorCm((*Reference)->GetComponentLocation());

	// Grow by the camera spread in whole steps, so split screen players drifting apart keep the same texture size between refills.
	const double SpreadStepCm = 64.0 * VertexSpacingCm;
	const double SpreadCm = FMath::CeilToDouble(ViewsXY.GetExtent().GetMax() / SpreadStepCm) * SpreadStepCm;
	const double HalfExtentCm = GetGridHalfExtentCm() + Feed.MarginCm + SpreadCm;
	// Increase the sample spacing by whole vertex steps to fit the texture limit without shrinking the covered area.
	// Leave room for the first vertex and for snapping the origin to the vertex grid.
	const int32 SampleStride = FMath::Max(1, FMath::CeilToInt32(2.0 * HalfExtentCm / ((MaxWindowTexels - 2) * VertexSpacingCm)));
	const double GridSpacingCm = VertexSpacingCm * SampleStride;
	const int32 Texels = FMath::Clamp(FMath::CeilToInt32(2.0 * HalfExtentCm / GridSpacingCm) + 2, 2, MaxWindowTexels);
	const FVector2D OriginCm = GridAnchorCm + FVector2D(FMath::FloorToDouble((ViewXY.X - HalfExtentCm - GridAnchorCm.X) / GridSpacingCm), FMath::FloorToDouble((ViewXY.Y - HalfExtentCm - GridAnchorCm.Y) / GridSpacingCm)) * GridSpacingCm;
	const FBox2D WindowCm(OriginCm, OriginCm + FVector2D((Texels - 1) * GridSpacingCm));

	TArray<FLandscapeHeightCopyJob> Jobs;
	// Per job, x: world Z of raw height 0, y: world Z per raw height step.
	TArray<FVector2D> RawHeightToWorldZ;
	float MinZ = TNumericLimits<float>::Max();
	float MaxZ = TNumericLimits<float>::Lowest();
	int32 MinHeightmapMips = MAX_int32;
	bool bAnyFailed = false;
	bool bAnyCoarse = false;
	// Allow small rounding errors. Offsets use vertex steps, spacing uses cm.
	constexpr double GridAlignmentTolerance = 0.01;
	// Warn after roughly ten seconds of waiting for a heightmap, with one retry per second.
	constexpr int32 FailedRefillsBeforeWarning = 10;
	// Longer than the retry interval, so requested textures stay resident between retries.
	constexpr float TextureResidencySeconds = 5.0f;
	// Copy the finest loaded mip without waiting for streaming, the render thread reads the mips the GPU texture really has. A mip coarser than the texture's own LOD bias allows means finer ones can still arrive.
	const auto GetCopyMip = [](const UTexture2D* Texture, const FIntPoint& FullSize, int32& OutNumMips, bool& bOutFinal) -> int32
	{
		bOutFinal = false;
		const int32 SizeX = Texture->GetSizeX();
		if (!Texture->GetResource() || SizeX <= 0 || FullSize.X % SizeX != 0 || !FMath::IsPowerOfTwo(FullSize.X / SizeX))
		{
			return INDEX_NONE;
		}
		// Cooks can drop the finest mips, which leaves the asset smaller than the layout the component's offsets use.
		const int32 CookedOutMips = FMath::FloorLog2((uint32)(FullSize.X / SizeX));
		OutNumMips = CookedOutMips + Texture->GetNumMips();
		// Counting a requested stream-out already, so the copy never reads mips that are being dropped.
		const FStreamableRenderResourceState& State = Texture->GetStreamableResourceState();
		const int32 Mip = CookedOutMips + (State.IsValid() ? State.LODCountToAssetFirstLODIdx(FMath::Min(State.NumResidentLODs, State.NumRequestedLODs)) : 0);
		bOutFinal = Mip <= FMath::Max(CookedOutMips, Texture->GetCachedLODBias());
		return Mip;
	};
	for (const ULandscapeComponent* Component : Candidates)
	{
		if (!BoundsXY(Component).Intersect(WindowCm))
		{
			continue;
		}
		const int32 NumVerts = Component->ComponentSizeQuads + 1;
		const FVector2D VertexOffset = (FVector2D(Component->GetComponentLocation()) - OriginCm) / VertexSpacingCm;
		const FIntPoint Offset(FMath::RoundToInt32(VertexOffset.X), FMath::RoundToInt32(VertexOffset.Y));
		if (!FMath::IsNearlyEqual(SpacingCm(Component), VertexSpacingCm, GridAlignmentTolerance) || !FMath::IsNearlyEqual(VertexOffset.X, (double)Offset.X, GridAlignmentTolerance) || !FMath::IsNearlyEqual(VertexOffset.Y, (double)Offset.Y, GridAlignmentTolerance))
		{
			WarnSkippedLandscape(*Component->GetLandscapeProxy(), TEXT("its vertex grid does not line up with the Landscape nearest the camera"));
			continue;
		}
		const FIntPoint Start(FMath::Max(0, FMath::DivideAndRoundUp(Offset.X, SampleStride)), FMath::Max(0, FMath::DivideAndRoundUp(Offset.Y, SampleStride)));
		const FIntPoint End(FMath::Min(Texels, FMath::DivideAndRoundUp(Offset.X + NumVerts, SampleStride)), FMath::Min(Texels, FMath::DivideAndRoundUp(Offset.Y + NumVerts, SampleStride)));
		if (End.X <= Start.X || End.Y <= Start.Y)
		{
			continue;
		}
		UTexture2D* Heightmap = Component->GetHeightmap();
		const FIntPoint FullSize(FMath::RoundToInt32(1.0 / Component->HeightmapScaleBias.X), FMath::RoundToInt32(1.0 / Component->HeightmapScaleBias.Y));
		int32 HoleChannel = INDEX_NONE;
		UTexture2D* HoleWeightmap = FindLandscapeHoleWeightmap(*Component, HoleChannel);
		// Each component owns its weightmaps, laid out per subsection like its heightmap region.
		const FIntPoint WeightmapSize(Component->NumSubsections * (Component->SubsectionSizeQuads + 1));
		int32 HeightmapNumMips = 0;
		int32 WeightmapNumMips = 0;
		bool bHeightmapFinal = false;
		bool bWeightmapFinal = true;
		const int32 HeightmapMip = Heightmap ? GetCopyMip(Heightmap, FullSize, HeightmapNumMips, bHeightmapFinal) : INDEX_NONE;
		const int32 WeightmapMip = HoleWeightmap ? GetCopyMip(HoleWeightmap, WeightmapSize, WeightmapNumMips, bWeightmapFinal) : 0;
		if (!bHeightmapFinal || !bWeightmapFinal)
		{
			// Keep asking for the finer mips. A coarse copy meanwhile still puts grass on the terrain the Landscape draws from them.
			bAnyCoarse = true;
			for (UTexture2D* Texture : { Heightmap, HoleWeightmap })
			{
				if (Texture)
				{
					Texture->SetForceMipLevelsToBeResident(TextureResidencySeconds);
				}
			}
		}
		if (HeightmapMip == INDEX_NONE || WeightmapMip == INDEX_NONE)
		{
			bAnyFailed = true;
			if (Feed.FailedRefills >= FailedRefillsBeforeWarning)
			{
				WarnSkippedLandscape(*Component->GetLandscapeProxy(), TEXT("its heightmap or hole weightmap is not loaded yet, retrying every second"));
			}
			continue;
		}
		const FBox ComponentBounds = Component->Bounds.GetBox();
		MinHeightmapMips = FMath::Min(MinHeightmapMips, HeightmapNumMips);
		MinZ = FMath::Min(MinZ, (float)ComponentBounds.Min.Z);
		MaxZ = FMath::Max(MaxZ, (float)ComponentBounds.Max.Z);
		FLandscapeHeightCopyJob& Job = Jobs.AddDefaulted_GetRef();
		Job.Heightmap = Heightmap->GetResource();
		Job.HeightmapSize = FullSize;
		Job.HeightmapTexelBase = FIntPoint(FMath::RoundToInt32(Component->HeightmapScaleBias.Z * Job.HeightmapSize.X), FMath::RoundToInt32(Component->HeightmapScaleBias.W * Job.HeightmapSize.Y));
		Job.WindowTexelMin = Start;
		Job.WindowTexelCount = End - Start;
		Job.VertexOffset = Offset;
		Job.ComponentSizeQuads = Component->ComponentSizeQuads;
		Job.SubsectionSizeQuads = Component->SubsectionSizeQuads;
		Job.NumSubsections = Component->NumSubsections;
		Job.HeightmapMip = HeightmapMip;
		if (HoleWeightmap)
		{
			Job.Weightmap = HoleWeightmap->GetResource();
			Job.WeightmapSize = WeightmapSize;
			Job.HoleChannel = HoleChannel;
			Job.WeightmapMip = WeightmapMip;
		}
		const double ZPerStepCm = Component->GetComponentTransform().GetScale3D().Z * LANDSCAPE_ZSCALE;
		RawHeightToWorldZ.Add(FVector2D(Component->GetComponentLocation().Z - LandscapeDataAccess::MidValue * ZPerStepCm, ZPerStepCm));
	}
	Feed.bRetryPending = bAnyFailed || bAnyCoarse;
	Feed.bRefillRequested = bAnyFailed || bAnyCoarse;
	Feed.FailedRefills = bAnyFailed ? Feed.FailedRefills + 1 : 0;
	if (Jobs.IsEmpty())
	{
		Feed.bContentChanged = false;
		PublishLandscapeFeed(false);
		return;
	}

	// Component bounds give the range without reading heights back. Keep it above zero for flat terrain.
	Feed.MinZCm = MinZ;
	Feed.MaxZCm = FMath::Max(MaxZ, MinZ + 1.0f);
	const double InvRange = 1.0 / (Feed.MaxZCm - Feed.MinZCm);
	for (int32 Index = 0; Index < Jobs.Num(); ++Index)
	{
		Jobs[Index].HeightEncode = FVector2f(RawHeightToWorldZ[Index].Y * InvRange, (RawHeightToWorldZ[Index].X - Feed.MinZCm) * InvRange);
	}
	Feed.WindowOriginCm = OriginCm;
	Feed.SpacingCm = GridSpacingCm;
	Feed.WindowTexels = Texels;

	// Far grass follows the Landscape's coarse LODs, which needs every vertex in the window and one tile grid for all components.
	FGridSampleGrassLandscapeLodPackedLayout LodLayout;
	const ALandscapeProxy* ReferenceProxy = (*Reference)->GetLandscapeProxy();
	// Nanite draws the Landscape close to full detail, so the full-detail heights already match it.
	const ULandscapeNaniteComponent* NaniteComponent = ReferenceProxy ? ReferenceProxy->FindComponentByClass<ULandscapeNaniteComponent>() : nullptr;
	const bool bNaniteLandscape = NaniteComponent && NaniteComponent->IsVisible() && UseNanite(GMaxRHIShaderPlatform);
	if (SampleStride == 1 && ReferenceProxy && !bNaniteLandscape)
	{
		const FLandscapeHeightCopyJob& First = Jobs[0];
		FIntPoint MinOffset = First.VertexOffset;
		FIntPoint MaxOffset = First.VertexOffset;
		bool bSharedGrid = FMath::IsPowerOfTwo(First.SubsectionSizeQuads + 1);
		for (const FLandscapeHeightCopyJob& Job : Jobs)
		{
			bSharedGrid &= Job.ComponentSizeQuads == First.ComponentSizeQuads && Job.SubsectionSizeQuads == First.SubsectionSizeQuads && Job.NumSubsections == First.NumSubsections;
			MinOffset = MinOffset.ComponentMin(Job.VertexOffset);
			MaxOffset = MaxOffset.ComponentMax(Job.VertexOffset);
		}
		for (const FLandscapeHeightCopyJob& Job : Jobs)
		{
			const FIntPoint FromMin = Job.VertexOffset - MinOffset;
			bSharedGrid &= FromMin.X % First.ComponentSizeQuads == 0 && FromMin.Y % First.ComponentSizeQuads == 0;
		}
		if (bSharedGrid)
		{
			LodLayout.WindowTexelOrigin = MinOffset;
			LodLayout.NumTiles = (MaxOffset - MinOffset) / First.ComponentSizeQuads + FIntPoint(1, 1);
			LodLayout.ComponentSizeQuads = First.ComponentSizeQuads;
			LodLayout.SubsectionSizeQuads = First.SubsectionSizeQuads;
			LodLayout.NumSubsections = First.NumSubsections;
			// LOD N is drawn from heightmap mip N, so the mip chain decides how many coarse LODs exist.
			LodLayout.NumLods = FMath::Min((int32)FMath::FloorLog2(First.SubsectionSizeQuads + 1), MinHeightmapMips - 1);
			for (FLandscapeHeightCopyJob& Job : Jobs)
			{
				Job.LodTile = (Job.VertexOffset - MinOffset) / First.ComponentSizeQuads;
			}
		}
	}
	Feed.LodLayout = LodLayout;

	uint32 JobsHash = HashCombine(GetTypeHash(OriginCm), HashCombine(GetTypeHash(GridSpacingCm), GetTypeHash(Texels)));
	JobsHash = HashCombine(JobsHash, HashCombine(GetTypeHash(Feed.MinZCm), GetTypeHash(Feed.MaxZCm)));
	JobsHash = HashCombine(JobsHash, HashCombine(GetTypeHash(LodLayout.NumTiles), HashCombine(GetTypeHash(LodLayout.WindowTexelOrigin), GetTypeHash(LodLayout.NumLods))));
	for (const FLandscapeHeightCopyJob& Job : Jobs)
	{
		JobsHash = HashCombine(JobsHash, HashCombine(PointerHash(Job.Heightmap), HashCombine(GetTypeHash(Job.HeightmapTexelBase), GetTypeHash(Job.WindowTexelMin))));
		JobsHash = HashCombine(JobsHash, HashCombine(GetTypeHash(Job.WindowTexelCount), GetTypeHash(Job.HeightEncode)));
		JobsHash = HashCombine(JobsHash, HashCombine(PointerHash(Job.Weightmap), GetTypeHash(Job.HoleChannel)));
		JobsHash = HashCombine(JobsHash, HashCombine(GetTypeHash(Job.HeightmapMip), GetTypeHash(Job.WeightmapMip)));
	}
	// A retry that finds the same heightmaps would copy the same heights, so it must not republish and force a re-expansion.
	if (Feed.bPublished && !Feed.bContentChanged && JobsHash == Feed.PublishedJobsHash && LandscapeFeedTexture)
	{
		return;
	}
	Feed.bContentChanged = false;
	Feed.PublishedJobsHash = JobsHash;

	const auto EnsureHeightTarget = [this](TObjectPtr<UTextureRenderTarget2D>& Target, const FIntPoint& Size, const TCHAR* BaseName)
	{
		if (!Target || Target->SizeX != Size.X || Target->SizeY != Size.Y)
		{
			Target = NewObject<UTextureRenderTarget2D>(this, MakeUniqueObjectName(this, UTextureRenderTarget2D::StaticClass(), BaseName), RF_Transient);
			Target->RenderTargetFormat = RTF_R32f;
			Target->bCanCreateUAV = true;
			Target->ClearColor = FLinearColor(-1.0f, -1.0f, -1.0f, -1.0f);
			Target->Filter = TF_Nearest;
			Target->AddressX = TA_Clamp;
			Target->AddressY = TA_Clamp;
			Target->InitAutoFormat(Size.X, Size.Y);
			Target->UpdateResourceImmediate(true);
		}
		return Target.Get();
	};
	UTextureRenderTarget2D* Window = EnsureHeightTarget(LandscapeFeedTexture, FIntPoint(Texels), TEXT("GridSampleGrassHeightWindow"));
	FTextureRenderTargetResource* LodPacked = nullptr;
	if (LodLayout.IsValid())
	{
		const int32 SubsectionSizeVerts = LodLayout.SubsectionSizeQuads + 1;
		const int32 LodOneTileTexels = LodLayout.NumSubsections * (SubsectionSizeVerts >> 1);
		const int32 CoarserWidth = (LodLayout.NumLods > 1) ? LodLayout.NumTiles.X * LodLayout.NumSubsections * (SubsectionSizeVerts >> 2) : 0;
		const FIntPoint LodSize(LodLayout.NumTiles.X * LodOneTileTexels + CoarserWidth, LodLayout.NumTiles.Y * LodOneTileTexels);
		LodPacked = EnsureHeightTarget(LandscapeLodPackedTexture, LodSize, TEXT("GridSampleGrassLandscapeLodPacked"))->GameThread_GetRenderTargetResource();
	}
	else
	{
		LandscapeLodPackedTexture = nullptr;
	}
	if (!Feed.CopySkipped)
	{
		Feed.CopySkipped = MakeShared<std::atomic<bool>, ESPMode::ThreadSafe>(false);
	}
	EnqueueLandscapeHeightCopy(Window->GameThread_GetRenderTargetResource(), SampleStride, LodPacked, LodLayout, MoveTemp(Jobs), Feed.CopySkipped);
	PublishLandscapeFeed(true);
}

void UGridSampleGrassComponent::PublishLandscapeFeed(bool bHasTerrain)
{
	FLandscapeFeedState& Feed = LandscapeFeed;
	if (!bHasTerrain && !Feed.bPublished)
	{
		return;
	}
	Feed.bPublished = bHasTerrain;
	++HeightRevision;
	UpdateBounds();
	MarkRenderTransformDirty();
	MarkRenderDynamicDataDirty();
}

void UGridSampleGrassComponent::OnRegister()
{
	const FGridSampleGrassTuning& DrawTuning = GetDrawTuning();
	Super::OnRegister();
	UpdateLandscapeFeed();
	if (IsPresetMember())
	{
		// The shared field draws this grass, so free what our own field would use.
		BladeMID = nullptr;
		ImpostorMID = nullptr;
		ImpostorAtlasRT = nullptr;
		PreviousSplineMaskTexture = SplineMaskTexture;
		SplineMaskTexture = nullptr;
		// Preset and extent edits re-register the component, so this is where it joins or leaves.
		if (UGridSampleGrassFieldSubsystem* Fields = UWorld::GetSubsystem<UGridSampleGrassFieldSubsystem>(GetWorld()))
		{
			Fields->AddMember(this, FGridSampleGrassGatherMember::CreateUObject(this, &ThisClass::GatherFieldMember), FGridSampleGrassReportIssue::CreateUObject(this, &ThisClass::SetMemberIssue));
		}
		return;
	}
#if WITH_EDITOR
	if (GIsEditor && !IsRunningCommandlet())
	{
		GridSampleGrassEditing::RefreshResolvedSummaries(Tuning);
	}
#endif
	if (!FApp::CanEverRender())
	{
		return;
	}
	FGridSampleGrassSceneRegistry::Get().EnsureViewExtension_GameThread();
	if (!BladeMID || BladeMID->Parent != DrawTuning.BladeMaterial)
	{
		UMaterialInterface* BladeBase = DrawTuning.BladeMaterial;
		BladeMID = BladeBase ? UMaterialInstanceDynamic::Create(BladeBase, this) : nullptr;
	}

	RebuildCoverageMask();
	// No card ring means nothing to capture into, and the atlas is the largest allocation here.
	const int32 Quality = GridSampleGrassCVars::GetQualityAnyThread();
	const bool bUsesCards = DrawTuning.Lod.RingSet.UsesImpostorCards(Quality, DrawTuning.GridResolution, DrawTuning.CellSizeCm, DrawTuning.Lod.RingBoundaryJitterCm, GridSampleGrassCVars::GetForceRing());
	const int32 AtlasTilePx = DrawTuning.Impostor.CaptureTileSizePx;
	const int32 NumTypes = FMath::Clamp(DrawTuning.GrassTypes.Num(), 1, GridSampleGrassMaxTypes);
	const int32 NumAzimuths = FMath::Clamp(DrawTuning.Impostor.AzimuthCount, GridSampleGrassMinAzimuths, GridSampleGrassMaxAzimuths);
	const int32 MaxTileStride = GMaxTextureDimensions / FMath::Max(NumAzimuths, NumTypes);
	FGridSampleGrassAtlasLayout AtlasLayout(AtlasTilePx);
	// Include mip padding when fitting both atlas dimensions to the device limit.
	while (AtlasLayout.Stride > MaxTileStride && AtlasLayout.CaptureSize > 1)
	{
		AtlasLayout = FGridSampleGrassAtlasLayout(AtlasLayout.CaptureSize / 2);
	}
	const FIntPoint RequiredAtlasSize(AtlasLayout.Stride * NumAzimuths, AtlasLayout.Stride * NumTypes);
	// Different tile/type combinations can have the same atlas extent, so validate the layout too.
	const UGridSampleGrassImpostorAtlas* ExistingAtlas = Cast<UGridSampleGrassImpostorAtlas>(ImpostorAtlasRT);
	const bool bAtlasCaptureSizeMismatch = ImpostorAtlasRT && (!ExistingAtlas || ExistingAtlas->CaptureSize != AtlasLayout.CaptureSize);
	const bool bAtlasSizeMismatch = ImpostorAtlasRT && FIntPoint(ImpostorAtlasRT->SizeX, ImpostorAtlasRT->SizeY) != RequiredAtlasSize;
	if (!bUsesCards || bAtlasCaptureSizeMismatch || bAtlasSizeMismatch)
	{
		ImpostorAtlasRT = nullptr;
		// Its GrassAtlas parameter points at the outgoing target.
		ImpostorMID = nullptr;
	}
	if (bUsesCards && !ImpostorAtlasRT)
	{
		UGridSampleGrassImpostorAtlas* Atlas = NewObject<UGridSampleGrassImpostorAtlas>(this, NAME_None, RF_Transient);
		Atlas->InitAtlas(AtlasLayout.CaptureSize, NumAzimuths, NumTypes);
		ImpostorAtlasRT = Atlas;
	}
	// Never keep a card material made from other settings, such as the actor's own before a preset was set.
	if (ImpostorMID && ImpostorMID->Parent != DrawTuning.ImpostorMaterial)
	{
		ImpostorMID = nullptr;
	}
	if (bUsesCards && !ImpostorMID)
	{
		if (UMaterialInterface* ImpostorBase = DrawTuning.ImpostorMaterial)
		{
			// Masked, so between-blade texels are discarded and the real terrain shows through.
			ImpostorMID = UMaterialInstanceDynamic::Create(ImpostorBase, this);
			ImpostorMID->SetTextureParameterValue(TEXT("GrassAtlas"), ImpostorAtlasRT);
		}
	}
}

#if WITH_EDITOR
void GridSampleGrassEditing::SanitizeTuning(FGridSampleGrassTuning& Tuning)
{
	Tuning.DynamicDensity.Sanitize();
	Tuning.Impostor.Sanitize();
	// Fix an illegal ring list in place, so the panel shows what will actually render.
	Tuning.Lod.RingSet.Sanitize();
	Tuning.Lod.MaxBladeTriangles = GridSampleGrassBladeTopology::SnapToPowerOfTwo(Tuning.Lod.MaxBladeTriangles);
	const int32 SnappedRate = GridSampleGrassBladeTopology::SnapToPowerOfTwo(FMath::Clamp(Tuning.Lod.LodSimplifyRate, 2, GridSampleGrassBladeTopology::MaxTrianglesPerBlade));
	Tuning.Lod.LodSimplifyRate = (Tuning.Lod.MaxBladeTriangles > 1) ? FMath::Min(SnappedRate, Tuning.Lod.MaxBladeTriangles) : 2;
	// Floor at step 1 so blades still halve when the chain has only one step.
	const int32 LastClumpLod = FMath::Max(GridSampleGrassBladeTopology::NumBladeLodLevels(Tuning.Lod.MaxBladeTriangles, Tuning.Lod.LodSimplifyRate) - 1, 1);
	for (FGridSampleGrassRing& Ring : Tuning.Lod.RingSet.Rings)
	{
		Ring.ClumpLod = FMath::Min(Ring.ClumpLod, LastClumpLod);
	}
	for (int32 Quality = 0; Quality < GridSampleGrassNumQualityLevels; ++Quality)
	{
		for (FGridSampleGrassRing& Ring : Tuning.Lod.RingSet.QualitySettings.GetLevel(Quality).OverrideRings)
		{
			Ring.ClumpLod = FMath::Min(Ring.ClumpLod, LastClumpLod);
		}
	}
	if (Tuning.GrassTypes.Num() > GridSampleGrassMaxTypes)
	{
		Tuning.GrassTypes.SetNum(GridSampleGrassMaxTypes);
	}
}

void UGridSampleGrassComponent::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	GridSampleGrassEditing::SanitizeTuning(Tuning);
	// OnRegister only fills the MIDs when null, so a details-panel swap needs them dropped first.
	BladeMID = nullptr;
	ImpostorMID = nullptr;
	RebuildCoverageMask();
	GridSampleGrassEditing::RefreshResolvedSummaries(Tuning);
	Super::PostEditChangeProperty(PropertyChangedEvent);
}

void UGridSampleGrassComponent::PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent)
{
	const FName ChangedProperty = PropertyChangedEvent.GetPropertyName();
	const int32 EditedSharedRing = PropertyChangedEvent.GetArrayIndex(TEXT("Rings"));
	const int32 EditedLevelRing = PropertyChangedEvent.GetArrayIndex(GET_MEMBER_NAME_CHECKED(FGridSampleGrassQualityLevel, OverrideRings).ToString());
	const int32 EditedRing = FMath::Max(EditedSharedRing, EditedLevelRing);
	if (EditedRing >= 0 && (ChangedProperty == GET_MEMBER_NAME_CHECKED(FGridSampleGrassRing, ClumpLod) || ChangedProperty == GET_MEMBER_NAME_CHECKED(FGridSampleGrassRing, Content)))
	{
		Tuning.Lod.RingSet.Sanitize();
		TArray<FGridSampleGrassRing>* EditedRings = EditedSharedRing >= 0 ? &Tuning.Lod.RingSet.Rings : nullptr;
		// A quality level's own ring only says which level it sits in through the names on the edited property path.
		const FName LevelNames[GridSampleGrassNumQualityLevels] = { GET_MEMBER_NAME_CHECKED(FGridSampleGrassQualitySettings, Quality0), GET_MEMBER_NAME_CHECKED(FGridSampleGrassQualitySettings, Quality1), GET_MEMBER_NAME_CHECKED(FGridSampleGrassQualitySettings, Quality2), GET_MEMBER_NAME_CHECKED(FGridSampleGrassQualitySettings, Quality3) };
		for (int32 Quality = 0; !EditedRings && Quality < GridSampleGrassNumQualityLevels; ++Quality)
		{
			const FName LevelName = LevelNames[Quality];
			for (const FEditPropertyChain::TDoubleLinkedListNode* Node = PropertyChangedEvent.PropertyChain.GetHead(); Node; Node = Node->GetNextNode())
			{
				if (Node->GetValue() && Node->GetValue()->GetFName() == LevelName)
				{
					EditedRings = &Tuning.Lod.RingSet.QualitySettings.GetLevel(Quality).OverrideRings;
					break;
				}
			}
		}
		if (EditedRings && EditedRings->IsValidIndex(EditedRing))
		{
			FGridSampleGrassRing& Ring = (*EditedRings)[EditedRing];
			if (Ring.BladesPerClump == GridSampleGrassBladesPerClumpLod0 || Ring.BladesPerClump == GridSampleGrassBladesPerClumpCheap)
			{
				Ring.BladesPerClump = GridSampleGrassDefaultBladesPerClump(Ring.Content, Ring.ClumpLod);
			}
		}
	}
	Super::PostEditChangeChainProperty(PropertyChangedEvent);
}

// Whole percent when it is one, otherwise up to two decimals, so 4.5% does not read as 5%.
static FString FormatRingPercent(float Fraction)
{
	return FString::SanitizeFloat(FMath::RoundToDouble((double)Fraction * 10000.0) / 100.0, 0);
}

// Fills the readout of one ring list with what it draws at the given quality level.
static void FillRingSummaries(const FGridSampleGrassTuning& Tuning, int32 Quality, TArray<FGridSampleGrassRing>& ShownRings, const FString& Prefix)
{
	FGridSampleGrassRingSet SafeRings = Tuning.Lod.RingSet.ResolveForQuality(Quality);
	SafeRings.Sanitize();
	// Read from the converted copy, like the proxy does. Old data can hand the level its own rings there, which turns its distance scale off.
	const FGridSampleGrassQualityLevel QualityLevel = SafeRings.QualitySettings.Resolve(Quality);
	const int32 GridResolution = QualityLevel.ResolveGridResolution(Tuning.GridResolution);
	const float ClipHalfExtentCm = 0.5f * GridResolution * Tuning.CellSizeCm - 2.0f * Tuning.CellSizeCm;
	const int32 SlotsPerCellAxis = FMath::Max(1, FMath::FloorToInt32(FMath::Sqrt((float)Tuning.MaxSlotsPerCell)));
	float TypeFootprint = 1.0f;
	for (const FGridSampleGrassTypeDesc& Type : Tuning.GrassTypes)
	{
		TypeFootprint = FMath::Max(TypeFootprint, Type.Advanced.MergedFootprintScale);
	}
	const bool bDemoteRings = QualityLevel.bDemoteRings;
	const FVector4f RingJitterCm = SafeRings.ResolveBoundaryJitter(Tuning.Lod.RingBoundaryJitterCm, QualityLevel.RingScale, ClipHalfExtentCm);
	// The console cap stands in for the field's own limit, so the quality level scales the capped value.
	const int32 AuthoredMaxTris = FMath::Min(GridSampleGrassBladeTopology::SnapToPowerOfTwo(Tuning.Lod.MaxBladeTriangles), GridSampleGrassCVars::GetMaxBladeTrianglesAnyThread());
	const int32 EffectiveMaxTris = FMath::Max(1, FMath::FloorToInt32((float)AuthoredMaxTris * QualityLevel.BladeTriangleScale));
	const int32 SimplifyRate = (AuthoredMaxTris > 1) ? FMath::Min(GridSampleGrassBladeTopology::SnapToPowerOfTwo(FMath::Clamp(Tuning.Lod.LodSimplifyRate, 2, GridSampleGrassBladeTopology::MaxTrianglesPerBlade)), AuthoredMaxTris) : 2;
	const int32 LastBladeLod = GridSampleGrassBladeTopology::NumBladeLodLevels(EffectiveMaxTris, SimplifyRate) - 1;

	GridSampleGrassBinSizing::FRingDemandArgs DemandArgs;
	const float SlotsPerCm = (float)SlotsPerCellAxis / Tuning.CellSizeCm;
	DemandArgs.SlotsPerCmSqr = SlotsPerCm * SlotsPerCm;
	DemandArgs.MaxCandidateInstances = FMath::Square((uint32)GridResolution * (uint32)SlotsPerCellAxis);
	DemandArgs.MaxDrawDistanceCm = QualityLevel.MaxDistance;
	DemandArgs.ImpostorDensityScale = Tuning.Impostor.DensityScale;
	DemandArgs.NearBoost = Tuning.Impostor.NearBoost;
	DemandArgs.AzimuthDitherFraction = Tuning.Impostor.AzimuthDitherFraction;
	DemandArgs.NumAzimuths = (uint32)FMath::Clamp(Tuning.Impostor.AzimuthCount, GridSampleGrassMinAzimuths, GridSampleGrassMaxAzimuths);
	const int32 NumBudgetTypes = FMath::Clamp(Tuning.GrassTypes.Num(), 1, GridSampleGrassMaxTypes);

	float PreviousEndCm = 0.0f;
	int32 PreviousTriangles = GridSampleGrassBladeTopology::MaxTrianglesPerBlade;
	for (int32 RingIndex = 0; RingIndex < ShownRings.Num(); ++RingIndex)
	{
		if (RingIndex >= SafeRings.Rings.Num())
		{
			ShownRings[RingIndex].ResolvedSummary = FString::Printf(TEXT("Ignored: over the %d-ring limit."), GridSampleGrassMaxRings);
			continue;
		}
		const FGridSampleGrassRing& Ring = SafeRings.Rings[RingIndex];
		const float StartCm = PreviousEndCm;
		const float EndCm = FMath::Max(FMath::Min(Ring.EndCm * QualityLevel.RingScale, ClipHalfExtentCm), PreviousEndCm);
		PreviousEndCm = EndCm;
		const bool bCardRing = Ring.Content == EGridSampleGrassRingContent::ImpostorCards;
		FString Line = Prefix;
		if (bCardRing || Tuning.GrassTypes.IsEmpty())
		{
			Line += FString::Printf(TEXT("%.0f-%.0f cm"), StartCm, EndCm);
		}
		else
		{
			const int32 RingLod = Ring.ClumpLod + (bDemoteRings ? 1 : 0);
			const int32 Triangles = FMath::Min(GridSampleGrassBladeTopology::TrianglesForLod(EffectiveMaxTris, SimplifyRate, FMath::Min(RingLod, LastBladeLod)), PreviousTriangles);
			PreviousTriangles = Triangles;
			const int32 StepBlades = GridSampleGrassDefaultBladesPerClump(Ring.Content, RingLod);
			const int32 UncappedBlades = (Ring.BladesPerClump > 0) ? Ring.BladesPerClump : StepBlades;
			const int32 Blades = bDemoteRings ? FMath::Min(UncappedBlades, StepBlades) : UncappedBlades;
			const bool bMerged = Ring.Content == EGridSampleGrassRingContent::MergedClump;
			const float Footprint = bMerged ? FMath::Max(Ring.MergedFootprintScale > 0.0f ? Ring.MergedFootprintScale : TypeFootprint, 1.0f) : 1.0f;
			float WidthCmMin = TNumericLimits<float>::Max();
			float WidthCmMax = 0.0f;
			for (const FGridSampleGrassTypeDesc& Type : Tuning.GrassTypes)
			{
				// The width law from GridSampleGrassClumpMesh::Build.
				const float CountRatio = (float)GridSampleGrassBladesPerClumpLod0 / (float)FMath::Clamp(Blades, 1, GridSampleGrassBladesPerClumpLod0);
				const float BladeRatio = (1.0f + (CountRatio - 1.0f) * FMath::Clamp(Type.Advanced.WidthCompensation, 0.0f, 1.0f)) * Footprint * Footprint;
				const float WidthMul = BladeRatio * (Triangles == 1 ? 1.0f + FMath::Clamp(Type.Advanced.TipWidthFraction, 0.0f, 1.0f) : 1.0f);
				WidthCmMin = FMath::Min(WidthCmMin, FMath::Min(Type.BladeWidthCm.X, Type.BladeWidthCm.Y) * WidthMul);
				WidthCmMax = FMath::Max(WidthCmMax, FMath::Max(Type.BladeWidthCm.X, Type.BladeWidthCm.Y) * WidthMul);
			}
			Line += FString::Printf(TEXT("%.0f-%.0f cm, blade width %.1f-%.1f cm"), StartCm, EndCm, WidthCmMin, WidthCmMax);
		}
		Line += FString::Printf(TEXT(", density %s%%"), *FormatRingPercent(Ring.ResolveDensityScale(Tuning.DensityScale)));
		if (bCardRing)
		{
			Line += FString::Printf(TEXT(" x %s%% cards per clump"), *FormatRingPercent(Tuning.Impostor.DensityScale));
		}
		Line += TEXT(" before scalability");
		// Deliberately ignores debug forcing (ForceRing/ForceType): the readout shows the runtime budget.
		DemandArgs.RingStartCm = StartCm;
		DemandArgs.RingEndCm = EndCm;
		DemandArgs.StartJitterCm = RingIndex > 0 ? RingJitterCm[RingIndex - 1] : 0.0f;
		DemandArgs.EndJitterCm = RingJitterCm[RingIndex];
		if (bCardRing && Ring.CardWidthScale > 1.0f)
		{
			Line += FString::Printf(TEXT(", card width %.2fx"), Ring.CardWidthScale);
		}
		const uint32 BinCapacity = bCardRing ? GridSampleGrassBinSizing::CardBinCapacity(DemandArgs) : GridSampleGrassBinSizing::GeoBinCapacity(DemandArgs);
		const int32 RingBins = NumBudgetTypes * (bCardRing ? (int32)DemandArgs.NumAzimuths : 1);
		Line += FString::Printf(TEXT(", jitter %.0f cm, %.1f MB GPU"), RingJitterCm[RingIndex], (double)BinCapacity * (double)RingBins * (double)GridSampleGrassInstanceRecordBytes / (1024.0 * 1024.0));
		if (EndCm - StartCm <= 1.0f)
		{
			Line += FString::Printf(TEXT("\nZERO WIDTH, draws nothing: clamped to the %.0f cm reach. Raise Grid Resolution or Cell Size Cm."), ClipHalfExtentCm);
		}
		else if (Ring.EndCm * QualityLevel.RingScale > ClipHalfExtentCm)
		{
			Line += FString::Printf(TEXT("\nCut short at the %.0f cm grid reach. Raise Grid Scale, Grid Resolution or Cell Size Cm to reach the End Distance."), ClipHalfExtentCm);
		}
		if (QualityLevel.MaxDistance > 0.0f && StartCm - (RingIndex > 0 ? RingJitterCm[RingIndex - 1] : 0.0f) >= QualityLevel.MaxDistance)
		{
			Line += FString::Printf(TEXT("\nDraws nothing: starts beyond the %.0f cm distance limit of quality %d."), QualityLevel.MaxDistance, Quality);
		}
		else if (QualityLevel.MaxDistance > 0.0f)
		{
			Line += FString::Printf(TEXT("\nQuality %d distance limit: %.0f cm from camera. Nothing renders beyond it."), Quality, QualityLevel.MaxDistance);
		}
		ShownRings[RingIndex].ResolvedSummary = MoveTemp(Line);
	}
}

void GridSampleGrassEditing::RefreshResolvedSummaries(FGridSampleGrassTuning& Tuning)
{
	// Match the proxy so the readouts include the active setup's quality reductions.
	const int32 Quality = FMath::Clamp(GridSampleGrassCVars::GetQualityAnyThread(), 0, GridSampleGrassNumQualityLevels - 1);
	const FGridSampleGrassQualityLevel QualityLevel = Tuning.Lod.RingSet.QualitySettings.Resolve(Quality);
	const int32 GridResolution = QualityLevel.ResolveGridResolution(Tuning.GridResolution);
	const float ClipHalfExtentCm = 0.5f * GridResolution * Tuning.CellSizeCm - 2.0f * Tuning.CellSizeCm;
	const int32 SlotsPerCellAxis = FMath::Max(1, FMath::FloorToInt32(FMath::Sqrt((float)Tuning.MaxSlotsPerCell)));
	Tuning.ResolvedGridSummary = FString::Printf(TEXT("Reach %.0f cm (%d cells x %.0f cm), clump spacing %.1f cm (%dx%d slots per cell)"),
		ClipHalfExtentCm, GridResolution, Tuning.CellSizeCm, Tuning.CellSizeCm / (float)SlotsPerCellAxis, SlotsPerCellAxis, SlotsPerCellAxis);

	if (Tuning.GrassTypes.IsEmpty())
	{
		Tuning.ResolvedBladeSummary = TEXT("No grass types: nothing renders.");
	}
	else
	{
		float AuthoredMinCm = TNumericLimits<float>::Max();
		float AuthoredMaxCm = 0.0f;
		float AuthoredWidthMinCm = TNumericLimits<float>::Max();
		float AuthoredWidthMaxCm = 0.0f;
		for (const FGridSampleGrassTypeDesc& Type : Tuning.GrassTypes)
		{
			AuthoredMinCm = FMath::Min3(AuthoredMinCm, Type.BladeHeightCm.X, Type.BladeHeightCm.Y);
			AuthoredMaxCm = FMath::Max3(AuthoredMaxCm, Type.BladeHeightCm.X, Type.BladeHeightCm.Y);
			AuthoredWidthMinCm = FMath::Min3(AuthoredWidthMinCm, Type.BladeWidthCm.X, Type.BladeWidthCm.Y);
			AuthoredWidthMaxCm = FMath::Max3(AuthoredWidthMaxCm, Type.BladeWidthCm.X, Type.BladeWidthCm.Y);
		}
		const float SizeMin = FMath::Min(Tuning.Lod.InstanceScaleRange.X, Tuning.Lod.InstanceScaleRange.Y);
		const float SizeMax = FMath::Max(Tuning.Lod.InstanceScaleRange.X, Tuning.Lod.InstanceScaleRange.Y);
		const float HeightMin = FMath::Min(Tuning.Lod.InstanceHeightScaleRange.X, Tuning.Lod.InstanceHeightScaleRange.Y);
		const float HeightMax = FMath::Max(Tuning.Lod.InstanceHeightScaleRange.X, Tuning.Lod.InstanceHeightScaleRange.Y);
		Tuning.ResolvedBladeSummary = FString::Printf(TEXT("Blades %.1f-%.1f cm tall, %.1f-%.1f cm wide"),
			AuthoredMinCm * SizeMin * HeightMin, AuthoredMaxCm * SizeMax * HeightMax, AuthoredWidthMinCm * SizeMin, AuthoredWidthMaxCm * SizeMax);
	}

	FGridSampleGrassRingSet& RingSet = Tuning.Lod.RingSet;
	// The default rings show the running quality level when it draws them, otherwise the best level that does.
	int32 DefaultRingsQuality = INDEX_NONE;
	for (int32 Level = GridSampleGrassNumQualityLevels - 1; Level >= 0; --Level)
	{
		if (!RingSet.QualitySettings.GetLevel(Level).HasOwnRings() && (DefaultRingsQuality == INDEX_NONE || Level == Quality))
		{
			DefaultRingsQuality = Level;
		}
	}
	for (FGridSampleGrassRing& Ring : RingSet.Rings)
	{
		Ring.ResolvedSummary = TEXT("Not drawn: every quality level has its own rings.");
	}
	if (DefaultRingsQuality != INDEX_NONE)
	{
		FillRingSummaries(Tuning, DefaultRingsQuality, RingSet.Rings, FString::Printf(TEXT("At quality %d: "), DefaultRingsQuality));
	}
	for (int32 Level = 0; Level < GridSampleGrassNumQualityLevels; ++Level)
	{
		FGridSampleGrassQualityLevel& QualityRings = RingSet.QualitySettings.GetLevel(Level);
		if (QualityRings.HasOwnRings())
		{
			FillRingSummaries(Tuning, Level, QualityRings.OverrideRings, FString());
		}
	}
}
#endif

void UGridSampleGrassComponent::CreateDefaultCoverageShape()
{
	if (!CoverageSpline)
	{
		return;
	}

	const FVector Center = GetComponentLocation();
	// An unbounded axis has no rectangle to fit, so size the outline to the grid instead.
	const double HalfX = (PlaneHalfExtentCm.X > 0.0 ? PlaneHalfExtentCm.X : GetGridHalfExtentCm()) * 0.8;
	const double HalfY = (PlaneHalfExtentCm.Y > 0.0 ? PlaneHalfExtentCm.Y : GetGridHalfExtentCm()) * 0.8;
	FVector Corners[4] = {
		FVector(Center.X - HalfX, Center.Y - HalfY, Center.Z),
		FVector(Center.X + HalfX, Center.Y - HalfY, Center.Z),
		FVector(Center.X + HalfX, Center.Y + HalfY, Center.Z),
		FVector(Center.X - HalfX, Center.Y + HalfY, Center.Z) };
	if (!HasUnboundedAxis())
	{
		// Bounded grass tilts with the actor, so put the starting outline in the actor's plane.
		for (FVector& Corner : Corners)
		{
			Corner = GetComponentTransform().TransformPositionNoScale(Corner - Center);
		}
	}

	CoverageSpline->Modify();
	CoverageSpline->ClearSplinePoints(false);
	for (const FVector& Corner : Corners)
	{
		CoverageSpline->AddSplinePoint(Corner, ESplineCoordinateSpace::World, false);
	}
	CoverageSpline->SetClosedLoop(true, false);
	CoverageSpline->UpdateSpline();
	RebuildCoverageMask();
}

void UGridSampleGrassComponent::ClearCoverageShape()
{
	if (CoverageSpline)
	{
		CoverageSpline->Modify();
		CoverageSpline->ClearSplinePoints(true);
	}
	// An empty spline is what RebuildCoverageMask treats as "no shape", so this needs no other state.
	RebuildCoverageMask();
}

UMaterialInstanceDynamic* UGridSampleGrassComponent::GetBladeMaterial() const
{
	const UGridSampleGrassComponent* Drawing = FindDrawingComponent(*this);
	return Drawing ? Drawing->BladeMID.Get() : nullptr;
}

FString UGridSampleGrassComponent::GetDebugFieldName() const
{
	const AActor* Owner = GetOwner();
	return Owner ? Owner->GetActorNameOrLabel() : GetName();
}

UMaterialInstanceDynamic* UGridSampleGrassComponent::GetImpostorMaterial() const
{
	const UGridSampleGrassComponent* Drawing = FindDrawingComponent(*this);
	return Drawing ? Drawing->ImpostorMID.Get() : nullptr;
}

void UGridSampleGrassComponent::CreatePreset()
{
#if WITH_EDITOR
	if (UGridSampleGrassPreset* NewPreset = Preset ? nullptr : CreatePresetAsset(Tuning))
	{
		Modify();
		Preset = NewPreset;
		// Re-register so it joins the preset's field.
		ReregisterComponent();
	}
#endif
}

void UGridSampleGrassComponent::EditPreset()
{
#if WITH_EDITOR
	if (Preset && GEditor)
	{
		GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAsset(Preset);
	}
#endif
}

void UGridSampleGrassComponent::MakePresetUnique()
{
#if WITH_EDITOR
	if (UGridSampleGrassPreset* Copy = Preset ? CreatePresetAsset(Preset->Tuning) : nullptr)
	{
		Modify();
		Preset = Copy;
		ReregisterComponent();
	}
#endif
}

#if WITH_EDITOR
UGridSampleGrassPreset* UGridSampleGrassComponent::CreatePresetAsset(const FGridSampleGrassTuning& SourceTuning)
{
	const AActor* Owner = GetOwner();
	return Owner ? GridSampleGrassEditing::CreatePresetAsset(*this, Owner->GetActorLabel(), SourceTuning) : nullptr;
}

FText UGridSampleGrassComponent::GetPlacementIssue() const
{
	if (!IsPresetMember() && !DrawsOwnOutline())
	{
		return FText::GetEmpty();
	}
	return GridSampleGrassEditing::GetMemberIssueText(MemberIssue);
}

void UGridSampleGrassComponent::PreSave(FObjectPreSaveContext ObjectSaveContext)
{
	Super::PreSave(ObjectSaveContext);
	// Until a save the actor keeps its own settings, so clearing the preset goes back to them. Saving commits the preset's values instead.
	if (Preset && !(ObjectSaveContext.GetSaveFlags() & SAVE_FromAutosave))
	{
		Tuning = Preset->Tuning;
	}
}

void UGridSampleGrassComponent::CheckForErrors()
{
	Super::CheckForErrors();
	const FText Issue = GetPlacementIssue();
	if (!Issue.IsEmpty())
	{
		FMessageLog(TEXT("MapCheck")).Warning()->AddToken(FUObjectToken::Create(GetOwner()))->AddToken(FTextToken::Create(Issue));
	}
}
#endif

const FGridSampleGrassTuning& UGridSampleGrassComponent::GetDrawTuning() const
{
	return Preset ? Preset->Tuning : Tuning;
}

void UGridSampleGrassComponent::SetMemberIssue(EGridSampleGrassMemberIssue Issue)
{
	if (MemberIssue != Issue)
	{
		MemberIssue = Issue;
		// Only the editor outline shows it, so redraw that.
		if (SceneProxy)
		{
			MarkRenderStateDirty();
		}
	}
}

void UGridSampleGrassComponent::OnUnregister()
{
	if (UGridSampleGrassFieldSubsystem* Fields = UWorld::GetSubsystem<UGridSampleGrassFieldSubsystem>(GetWorld()))
	{
		Fields->RemoveMember(this);
	}
	Super::OnUnregister();
}

void UGridSampleGrassComponent::CreateRenderState_Concurrent(FRegisterComponentContext* Context)
{
	Super::CreateRenderState_Concurrent(Context);
	// Every way of hiding or showing an actor rebuilds its render state, so tell the shared field here.
	if (IsPresetMember())
	{
		MarkPresetFieldDirty();
	}
}

bool UGridSampleGrassComponent::RequiresGameThreadEndOfFrameRecreate() const
{
	// Members talk to the field registry when their render state is rebuilt, which is only safe on the game thread.
	return IsPresetMember() || Super::RequiresGameThreadEndOfFrameRecreate();
}

void UGridSampleGrassComponent::RebuildCoverageMask()
{
	check(IsInGameThread());
	// Skip mask and exclusion work on processes that cannot render.
	if (!FApp::CanEverRender())
	{
		return;
	}
	const bool bOwnOutline = DrawsOwnOutline();
	if (IsPresetMember())
	{
		MarkPresetFieldDirty();
		// Redraw the outline for the new shape. Moves don't need this, the outline is in component space.
		if (SceneProxy)
		{
			MarkRenderStateDirty();
		}
	}
	else if (bOwnOutline)
	{
		// Moves call this every frame, so only the first one may hand the mask over to the outgoing proxy.
		if (SplineMaskTexture)
		{
			PreviousSplineMaskTexture = SplineMaskTexture;
			SplineMaskTexture = nullptr;
		}
		RefreshOwnOutline();
	}
	else
	{
		BakeOutlineMask();
	}
	// Turning to or from level swaps the baked mask for the outline, which needs a new proxy.
	if (bDrawingOwnOutline != bOwnOutline)
	{
		bDrawingOwnOutline = bOwnOutline;
		// The cached ground checks were measured against the other ground.
		NearGroundCache.Reset();
		MarkRenderStateDirty();
	}
	GridSampleGrassExclusion::RequestMovementRebuild(GetWorld());
}

void UGridSampleGrassComponent::BakeOutlineMask()
{
	const FGridSampleGrassTuning& DrawTuning = GetDrawTuning();
	check(IsInGameThread());
	const USplineComponent* Spline = CoverageSpline;
	if (!Spline || Spline->GetNumberOfSplinePoints() < 3)
	{
		PreviousSplineMaskTexture = SplineMaskTexture;
		SplineMaskTexture = nullptr;
		MarkRenderStateDirty();
		return;
	}

	// At load this runs from the root's OnRegister, before the spline child has computed its ComponentToWorld, so refresh it or the bake lands in local space.
	CoverageSpline->UpdateComponentToWorld();

	const int32 Resolution = FMath::Clamp(DrawTuning.CoverageSplineResolution, 32, 1024);
	const int32 SamplesPerSegment = FMath::Clamp(DrawTuning.CoverageSplineSamplesPerSegment, 1, 32);

	// Walk at a fixed arc-length step, or curved segments collapse to their control points.
	const int32 NumSegments = Spline->GetNumberOfSplinePoints() * SamplesPerSegment;
	const float Length = Spline->GetSplineLength();
	TArray<FVector2f> PolygonCm;
	PolygonCm.Reserve(NumSegments);
	for (int32 Index = 0; Index < NumSegments; ++Index)
	{
		const float Distance = Length * ((float)Index / (float)NumSegments);
		const FVector Location = Spline->GetLocationAtDistanceAlongSpline(Distance, ESplineCoordinateSpace::World);
		PolygonCm.Add(FVector2f((float)Location.X, (float)Location.Y));
	}

	// Spans the OUTLINE's bounds, not the plane rect, plus a margin so clamped sampling never reads as inside.
	FBox2f OutlineBounds(ForceInit);
	for (const FVector2f& Point : PolygonCm)
	{
		OutlineBounds += Point;
	}
	constexpr float MarginTexels = 4.0f;
	const float MarginScale = 1.0f / FMath::Max(1.0f - 2.0f * MarginTexels / (float)Resolution, 0.5f);
	const FVector2f MaskCenterCm = 0.5f * (OutlineBounds.Min + OutlineBounds.Max);
	const FVector2f MaskHalfExtentCm(
		FMath::Max(0.5f * (OutlineBounds.Max.X - OutlineBounds.Min.X) * MarginScale, 1.0f),
		FMath::Max(0.5f * (OutlineBounds.Max.Y - OutlineBounds.Min.Y) * MarginScale, 1.0f));
	// Each channel only covers the distance it needs, so a wide fade never makes the outline itself less precise. Ranges are capped in texels because baking cost grows with the widest one.
	const float TexelCm = 2.0f * FMath::Max(MaskHalfExtentCm.X, MaskHalfExtentCm.Y) / (float)Resolution;
	const float MinRangeCm = FMath::Max(MarginTexels * TexelCm, 1.0f);
	constexpr float MaxRangeTexels = 128.0f;
	const float MaxRangeCm = FMath::Max(MaxRangeTexels * TexelCm, MinRangeCm);
	const float RangeCm = MinRangeCm;
	const float FeatherRangeCm = FMath::Clamp(DrawTuning.CoverageSplineFeatherCm, MinRangeCm, MaxRangeCm);
	const float FalloffRangeCm = FMath::Clamp(DrawTuning.CoverageEdgeFalloffCm, MinRangeCm, MaxRangeCm);

	uint32 CoverageHash = GetTypeHash(MaskCenterCm);
	CoverageHash = HashCombine(CoverageHash, GetTypeHash(MaskHalfExtentCm));
	CoverageHash = HashCombine(CoverageHash, (uint32)Resolution);
	CoverageHash = HashCombine(CoverageHash, GetTypeHash(RangeCm));
	CoverageHash = HashCombine(CoverageHash, GetTypeHash(FeatherRangeCm));
	CoverageHash = HashCombine(CoverageHash, GetTypeHash(FalloffRangeCm));
	for (const FVector2f& Point : PolygonCm)
	{
		CoverageHash = HashCombine(CoverageHash, GetTypeHash(Point));
	}
	SplineMaskCenterCm = MaskCenterCm;
	SplineMaskHalfExtentCm = MaskHalfExtentCm;
	SplineMaskFeatherRangeCm = FeatherRangeCm;
	SplineMaskFalloffRangeCm = FalloffRangeCm;
	if (CoverageHash == BakedCoverageHash && (SplineMaskTexture || bBakedCoverageIsEmpty))
	{
		return;
	}
	BakedCoverageHash = CoverageHash;
	bBakedCoverageIsEmpty = false;

	TArray<FColor> Texels;
	RasterizeSignedDistance(PolygonCm, MaskCenterCm, MaskHalfExtentCm, Resolution, FVector4f(RangeCm, FeatherRangeCm, FalloffRangeCm, MinRangeCm), Texels);

	int64 CoveredTexels = 0;
	for (const FColor& Texel : Texels)
	{
		CoveredTexels += (Texel.A > 127) ? 1 : 0;
	}
	UE_LOGF(LogGridSampleGrass, Verbose, "Coverage bake: %d spline points, %.0f cm long, %dx%d mask over +/-(%.0f,%.0f) at (%.0f,%.0f), %.1f cm per texel -> %.1f%% inside",
		PolygonCm.Num(), Length, Resolution, Resolution, MaskHalfExtentCm.X, MaskHalfExtentCm.Y,
		MaskCenterCm.X, MaskCenterCm.Y, TexelCm,
		100.0 * (double)CoveredTexels / (double)FMath::Max(Texels.Num(), 1));

	// Coincident points enclose nothing, and a mask inside nowhere would delete every blade.
	if (CoveredTexels == 0)
	{
		UE_LOGF(LogGridSampleGrass, Warning, "Coverage spline encloses no area; ignoring it. Check that its points are not coincident or collinear.");
		bBakedCoverageIsEmpty = true;
		PreviousSplineMaskTexture = SplineMaskTexture;
		SplineMaskTexture = nullptr;
		MarkRenderStateDirty();
		return;
	}

	if (FMath::Max(DrawTuning.CoverageSplineFeatherCm, DrawTuning.CoverageEdgeFalloffCm) > MaxRangeCm)
	{
		UE_LOGF(LogGridSampleGrass, Warning, "Coverage feather or edge falloff is wider than %.0f cm (%.0f texels of the %dx%d mask) and is clamped to it.", MaxRangeCm, MaxRangeTexels, Resolution, Resolution);
	}

	// The plane rect is a separate hard clip, so an outline past it is cut by the rect instead.
	const FVector ComponentLocation = GetComponentLocation();
	if ((PlaneHalfExtentCm.X > 0.0 && FMath::Abs(MaskCenterCm.X - (float)ComponentLocation.X) + MaskHalfExtentCm.X > (float)PlaneHalfExtentCm.X) ||
		(PlaneHalfExtentCm.Y > 0.0 && FMath::Abs(MaskCenterCm.Y - (float)ComponentLocation.Y) + MaskHalfExtentCm.Y > (float)PlaneHalfExtentCm.Y))
	{
		UE_LOGF(LogGridSampleGrass, Warning, "Coverage spline reaches outside the plane rect (+/-(%.0f,%.0f) at (%.0f,%.0f)); the rect clips it. Grow PlaneHalfExtentCm to respect the whole outline.",
			PlaneHalfExtentCm.X, PlaneHalfExtentCm.Y, ComponentLocation.X, ComponentLocation.Y);
	}

	// Always a fresh texture: UpdateResource on the live one deletes the FTextureResource the current proxy still binds. PreviousSplineMaskTexture keeps the outgoing one alive; only the next bake replaces it.
	PreviousSplineMaskTexture = SplineMaskTexture;
	// BGRA, not G8: a single-channel transient texture does not reliably reach the GPU here.
	SplineMaskTexture = UTexture2D::CreateTransient(Resolution, Resolution, PF_B8G8R8A8);
	if (!SplineMaskTexture)
	{
		// The proxy must match the now-null mask; the cleared cache state retries the bake on the next call.
		MarkRenderStateDirty();
		return;
	}
	SplineMaskTexture->SRGB = false;
	SplineMaskTexture->NeverStream = true;
	SplineMaskTexture->Filter = TF_Bilinear;
	SplineMaskTexture->AddressX = TA_Clamp;
	SplineMaskTexture->AddressY = TA_Clamp;
	if (FTexturePlatformData* PlatformData = SplineMaskTexture->GetPlatformData())
	{
		if (PlatformData->Mips.Num() > 0)
		{
			FByteBulkData& BulkData = PlatformData->Mips[0].BulkData;
			if (void* Destination = BulkData.Lock(LOCK_READ_WRITE))
			{
				FMemory::Memcpy(Destination, Texels.GetData(), Texels.Num() * sizeof(FColor));
			}
			BulkData.Unlock();
		}
	}
	SplineMaskTexture->UpdateResource();
	MarkRenderStateDirty();
}

static_assert(sizeof(GridSampleGrassExclusion::FPackedShape) == 32, "FPackedShape must match the HLSL struct.");

FBox2f UGridSampleGrassComponent::GetExclusionReachAreaXY() const
{
	// Match the shader coverage range so we keep every shape close enough to affect the grass. Unbounded axes keep only shapes near the camera.
	const float ReachCm = GridSampleGrassExclusion::CoverageRangeCells * GetDrawTuning().CellSizeCm;
	const FBox2D Area = GetGrassAreaXY(FVector2D(GetComponentLocation()), ReachCm);
	return FBox2f(FVector2f(Area.Min), FVector2f(Area.Max));
}

void UGridSampleGrassComponent::RefreshExclusionsFromFootprints(const GridSampleGrassExclusion::FFootprintsBySource& FootprintsBySource)
{
	check(IsInGameThread());
	if (!FApp::CanEverRender() || IsPresetMember())
	{
		return;
	}
	const FBox2f PlaneBounds = GetExclusionReachAreaXY();
	ReachingFootprints.Reset();
	// Test before copying, since most world footprints miss this field.
	const auto Reaches = [&PlaneBounds](const GridSampleGrassExclusion::FFootprint& Footprint)
	{
		return Footprint.PolygonCm.Num() >= 3 && Footprint.BoundsCm.bIsValid && Footprint.BoundsCm.ExpandBy(Footprint.EdgeOffsetCm).Intersect(PlaneBounds);
	};
	const int32 SamplesPerSegment = FMath::Clamp(GetDrawTuning().CoverageSplineSamplesPerSegment, 1, 32);
	for (USplineComponent* Exclusion : ExclusionSplines)
	{
		GridSampleGrassExclusion::FFootprint Footprint = SampleExclusionSpline(Exclusion, SamplesPerSegment);
		if (Reaches(Footprint))
		{
			ReachingFootprints.Add(MoveTemp(Footprint));
		}
	}
	for (const TPair<TWeakObjectPtr<const UObject>, TArray<GridSampleGrassExclusion::FFootprint>>& Entry : FootprintsBySource)
	{
		for (const GridSampleGrassExclusion::FFootprint& Footprint : Entry.Value)
		{
			if (Reaches(Footprint))
			{
				ReachingFootprints.Add(Footprint);
			}
		}
	}
	bHasGroundTestedExclusions = ReachingFootprints.ContainsByPredicate([](const GridSampleGrassExclusion::FFootprint& Footprint) { return Footprint.MaxGroundGapCm != TNumericLimits<float>::Max(); });
	PublishExclusions();
}

namespace
{
	constexpr float MissingHeightCm = TNumericLimits<float>::Lowest();

	/** Pick the heightfield this world's physics uses. Editor sculpting updates only the editor copy until collision is rebuilt. */
	const Chaos::FHeightField* GetLandscapeHeightfield(const ULandscapeHeightfieldCollisionComponent& Collision)
	{
		if (!IsValidRef(Collision.HeightfieldRef))
		{
			return nullptr;
		}
#if WITH_EDITORONLY_DATA
		const UWorld* World = Collision.GetWorld();
		if (World && !World->IsGameWorld() && Collision.HeightfieldRef->EditorHeightfieldGeometry.IsValid())
		{
			return Collision.HeightfieldRef->EditorHeightfieldGeometry.GetReference();
		}
#endif
		return Collision.HeightfieldRef->HeightfieldGeometry.GetReference();
	}

	/** Same world heights as FillHeightTile, but read from GetLandscapeHeightfield. */
	bool FillLandscapeHeightTile(const ULandscapeHeightfieldCollisionComponent& Collision, TArrayView<float> HeightsCm, int32 NumVerts)
	{
		const Chaos::FHeightField* Geometry = GetLandscapeHeightfield(Collision);
		if (!Geometry || Geometry->GetNumCols() != NumVerts || Geometry->GetNumRows() != NumVerts)
		{
			return false;
		}
		const FTransform& WorldTransform = Collision.GetComponentToWorld();
		const double ZScale = WorldTransform.GetScale3D().Z * LANDSCAPE_ZSCALE;
		for (int32 Y = 0; Y < NumVerts; ++Y)
		{
			for (int32 X = 0; X < NumVerts; ++X)
			{
				HeightsCm[Y * NumVerts + X] = static_cast<float>(WorldTransform.TransformPositionNoScale(FVector(0.0, 0.0, Geometry->GetHeight(X, Y) * ZScale)).Z);
			}
		}
		return true;
	}

	/** Sample using the Landscape triangle split. Return unset outside the grid or on missing terrain, which includes hole corners. */
	TOptional<float> SampleHeightGrid(TConstArrayView<float> HeightsCm, int32 NumVerts, const FVector2D& GridPos)
	{
		const int32 X0 = FMath::FloorToInt32(GridPos.X);
		const int32 Y0 = FMath::FloorToInt32(GridPos.Y);
		if (X0 < 0 || Y0 < 0 || X0 + 1 >= NumVerts || Y0 + 1 >= NumVerts)
		{
			return {};
		}
		const float H00 = HeightsCm[Y0 * NumVerts + X0];
		const float H10 = HeightsCm[Y0 * NumVerts + X0 + 1];
		const float H01 = HeightsCm[(Y0 + 1) * NumVerts + X0];
		const float H11 = HeightsCm[(Y0 + 1) * NumVerts + X0 + 1];
		if (H00 == MissingHeightCm || H10 == MissingHeightCm || H01 == MissingHeightCm || H11 == MissingHeightCm)
		{
			return {};
		}
		const float FracX = (float)(GridPos.X - X0);
		const float FracY = (float)(GridPos.Y - Y0);
		return (FracX < FracY) ? H00 + FracY * (H01 - H00) + FracX * (H11 - H01) : H00 + FracX * (H10 - H00) + FracY * (H11 - H10);
	}

	/** Mark the lower corner vertex of each hole quad as missing in a collision tile of NumVerts x NumVerts. */
	void MarkLandscapeHoles(const Chaos::FHeightField& Geometry, int32 NumVerts, TArrayView<float> HeightsCm)
	{
		// Materials are stored per cell, or as one shared entry when no cell is a hole. Chaos skips holes with the same test.
		const TArray<uint8>& CellMaterials = Geometry.GeomData.MaterialIndices;
		const int32 QuadsX = FMath::Min(Geometry.GetNumCols(), NumVerts) - 1;
		const int32 QuadsY = FMath::Min(Geometry.GetNumRows(), NumVerts) - 1;
		for (int32 Y = 0; Y < QuadsY; ++Y)
		{
			for (int32 X = 0; X < QuadsX; ++X)
			{
				const int32 Cell = Y * (Geometry.GetNumCols() - 1) + X;
				if (CellMaterials.IsValidIndex(Cell) && CellMaterials[Cell] == TNumericLimits<uint8>::Max())
				{
					HeightsCm[Y * NumVerts + X] = MissingHeightCm;
				}
			}
		}
	}

	/** Read ground heights from Landscape collision, the surface props rest on. Cache each tile for reuse across footprints. */
	class FLandscapeGroundSampler
	{
	public:
		explicit FLandscapeGroundSampler(TArray<const ULandscapeHeightfieldCollisionComponent*>&& InCandidates)
			: Candidates(MoveTemp(InCandidates))
		{
		}

		/** Limits sampling to the tiles that overlap one footprint. */
		void Focus(const FBox2f& BoundsCm)
		{
			Focused.Reset();
			for (const ULandscapeHeightfieldCollisionComponent* Collision : Candidates)
			{
				const FBox Bounds = Collision->Bounds.GetBox();
				if (FBox2f(FVector2f(FVector2D(Bounds.Min)), FVector2f(FVector2D(Bounds.Max))).Intersect(BoundsCm))
				{
					Focused.Add(Collision);
				}
			}
		}

		/** Lowest height at this point across the selected tiles. Return unset for unloaded terrain or holes. */
		TOptional<float> Sample(const FVector2f& PointCm)
		{
			TOptional<float> GroundZCm;
			for (const ULandscapeHeightfieldCollisionComponent* Collision : Focused)
			{
				const FTile& Tile = ReadTile(*Collision);
				const double SpacingCm = Collision->GetComponentTransform().GetScale3D().X * Collision->CollisionScale;
				if (const TOptional<float> HeightCm = SampleHeightGrid(Tile.HeightsCm, Tile.NumVerts, (FVector2D(PointCm) - FVector2D(Collision->GetComponentLocation())) / SpacingCm))
				{
					GroundZCm = GroundZCm ? FMath::Min(*GroundZCm, *HeightCm) : *HeightCm;
				}
			}
			return GroundZCm;
		}

	private:
		struct FTile
		{
			TArray<float> HeightsCm;
			int32 NumVerts = 0;
		};

		const FTile& ReadTile(const ULandscapeHeightfieldCollisionComponent& Collision)
		{
			if (const FTile* Cached = Tiles.Find(&Collision))
			{
				return *Cached;
			}
			FTile& Tile = Tiles.Add(&Collision);
			Tile.NumVerts = Collision.CollisionSizeQuads + 1;
			Tile.HeightsCm.Init(MissingHeightCm, Tile.NumVerts * Tile.NumVerts);
			if (Collision.IsPhysicsStateCreated() && FillLandscapeHeightTile(Collision, Tile.HeightsCm, Tile.NumVerts))
			{
				// The editor heightfield stores no hole materials, so read holes from the runtime one.
				if (const Chaos::FHeightField* RuntimeGeometry = Collision.HeightfieldRef->HeightfieldGeometry.GetReference())
				{
					MarkLandscapeHoles(*RuntimeGeometry, Tile.NumVerts, Tile.HeightsCm);
				}
			}
			return Tile;
		}

		TArray<const ULandscapeHeightfieldCollisionComponent*> Candidates;
		TArray<const ULandscapeHeightfieldCollisionComponent*> Focused;
		TMap<const ULandscapeHeightfieldCollisionComponent*, FTile> Tiles;
	};

	/** How much of the cut applies at a gap above ground: all of it up to the max gap, less and less up to the fade start, none above. */
	float GetCutStrength(const GridSampleGrassExclusion::FFootprint& Footprint, double GapCm)
	{
		if (GapCm <= Footprint.MaxGroundGapCm)
		{
			return 1.0f;
		}
		if (GapCm >= Footprint.FadeStartGapCm)
		{
			return 0.0f;
		}
		return (float)((Footprint.FadeStartGapCm - GapCm) / (Footprint.FadeStartGapCm - Footprint.MaxGroundGapCm));
	}

	/** True when a straight line from the point reaches every part of the outline without leaving it, which convex outlines always allow from their middle. */
	bool CanSeeWholeOutlineFrom(TConstArrayView<FVector2f> PolygonCm, const FVector2f& PointCm)
	{
		float Winding = 0.0f;
		for (int32 Index = 0, Previous = PolygonCm.Num() - 1; Index < PolygonCm.Num(); Previous = Index++)
		{
			const float Side = FVector2f::CrossProduct(PolygonCm[Index] - PolygonCm[Previous], PointCm - PolygonCm[Previous]);
			if (Side * Winding < 0.0f)
			{
				return false;
			}
			Winding = Side != 0.0f ? Side : Winding;
		}
		return PolygonCm.Num() >= 3;
	}

	/** Measure the mesh against the grass plane, or the lowest loaded Landscape collision beneath its outline. Returns how much of the cut applies, from 0 to 1. */
	float GetFootprintCutStrength(const GridSampleGrassExclusion::FFootprint& Footprint, double PlaneZCm, FLandscapeGroundSampler* LandscapeGround)
	{
		if (Footprint.MaxGroundGapCm == TNumericLimits<float>::Max())
		{
			return 1.0f;
		}
		if (!LandscapeGround)
		{
			return GetCutStrength(Footprint, Footprint.MinZCm - PlaneZCm);
		}
		LandscapeGround->Focus(Footprint.BoundsCm);
		TOptional<float> GroundZCm;
		const auto SampleGround = [LandscapeGround, &GroundZCm](const FVector2f& PointCm)
		{
			if (const TOptional<float> HeightCm = LandscapeGround->Sample(PointCm))
			{
				GroundZCm = GroundZCm ? FMath::Min(*GroundZCm, *HeightCm) : *HeightCm;
			}
		};
		constexpr int32 SamplesPerEdge = 8;
		for (int32 Index = 0, Previous = Footprint.PolygonCm.Num() - 1; Index < Footprint.PolygonCm.Num(); Previous = Index++)
		{
			for (int32 Sample = 0; Sample < SamplesPerEdge; ++Sample)
			{
				SampleGround(FMath::Lerp(Footprint.PolygonCm[Previous], Footprint.PolygonCm[Index], (float)Sample / SamplesPerEdge));
			}
		}
		constexpr int32 SamplesPerAxis = 8;
		for (int32 Y = 0; Y < SamplesPerAxis; ++Y)
		{
			for (int32 X = 0; X < SamplesPerAxis; ++X)
			{
				const FVector2f PointCm = Footprint.BoundsCm.Min + Footprint.BoundsCm.GetSize() * FVector2f((X + 0.5f) / SamplesPerAxis, (Y + 0.5f) / SamplesPerAxis);
				if (UE::Geometry::CurveUtil::Contains2<float, FVector2f>(Footprint.PolygonCm, PointCm))
				{
					SampleGround(PointCm);
				}
			}
		}
		// Wait for collision before deciding whether this footprint is close enough to the ground to clear grass.
		return GroundZCm.IsSet() ? GetCutStrength(Footprint, Footprint.MinZCm - *GroundZCm) : 0.0f;
	}
}

void UGridSampleGrassComponent::PublishExclusions()
{
	const bool bLandscapeGround = bHasGroundTestedExclusions && bLandscapeHeightEnabled;
	const double PlaneZCm = GetComponentLocation().Z;
	// Ground answers only hold for the same ground source and grass plane height.
	if (bLandscapeGround != bNearGroundCacheUsesLandscape || PlaneZCm != NearGroundCachePlaneZCm)
	{
		NearGroundCache.Reset();
		bNearGroundCacheUsesLandscape = bLandscapeGround;
		NearGroundCachePlaneZCm = PlaneZCm;
	}
	TOptional<FLandscapeGroundSampler> LandscapeGround;
	// Measure props against the highest grass actor under their centre. Props hanging over an edge use any actor their bounds touch.
	const auto GetChunkGroundZCm = [this](const FBox2f& FootprintBoundsCm)
	{
		const FVector2f CenterCm = FootprintBoundsCm.GetCenter();
		float CenterGroundZCm = TNumericLimits<float>::Lowest();
		float EdgeGroundZCm = TNumericLimits<float>::Lowest();
		for (int32 Index = 0; Index < ChunkShapes.Planes.Num(); ++Index)
		{
			const GridSampleGrassExclusion::FPackedShape& Shape = ChunkShapes.Outlines.Shapes[Index];
			if (FBox2f(Shape.BoundsMinCm, Shape.BoundsMaxCm).Intersect(FootprintBoundsCm))
			{
				const TArrayView<const FVector2f> OutlineCm = MakeArrayView(ChunkShapes.Outlines.VerticesCm).Slice(Shape.VertexOffset, Shape.VertexCount);
				float& GroundZCm = UE::Geometry::CurveUtil::Contains2<float, FVector2f>(OutlineCm, CenterCm) ? CenterGroundZCm : EdgeGroundZCm;
				GroundZCm = FMath::Max(GroundZCm, ChunkShapes.Planes[Index].GetHeightCm(CenterCm));
			}
		}
		// No grass actor under the prop means no grass to clear.
		return (double)(CenterGroundZCm != TNumericLimits<float>::Lowest() ? CenterGroundZCm : EdgeGroundZCm);
	};
	TMap<uint32, float> UsedGroundResults;
	GridSampleGrassExclusion::FPackedShapes Packed;
	for (const GridSampleGrassExclusion::FFootprint& Footprint : ReachingFootprints)
	{
		float CutStrength = 1.0f;
		if (Footprint.MaxGroundGapCm != TNumericLimits<float>::Max())
		{
			// Unchanged footprints keep their last answer, so one moving prop does not re-sample the ground under every other one.
			const uint32 Key = FCrc::MemCrc32(Footprint.PolygonCm.GetData(), Footprint.PolygonCm.Num() * sizeof(FVector2f), HashCombine(GetTypeHash(Footprint.MinZCm), HashCombine(GetTypeHash(Footprint.MaxGroundGapCm), GetTypeHash(Footprint.FadeStartGapCm))));
			if (const float* Cached = NearGroundCache.Find(Key))
			{
				CutStrength = *Cached;
			}
			else
			{
				if (bLandscapeGround && !LandscapeGround.IsSet())
				{
					LandscapeGround.Emplace(GatherLandscapeCollision());
				}
				const bool bChunkPlaneGround = UsesChunkShapes() && !bLandscapeGround;
				CutStrength = GetFootprintCutStrength(Footprint, bChunkPlaneGround ? GetChunkGroundZCm(Footprint.BoundsCm) : PlaneZCm, LandscapeGround.GetPtrOrNull());
			}
			UsedGroundResults.Add(Key, CutStrength);
		}
		if (CutStrength <= 0.0f)
		{
			continue;
		}
		if (CutStrength == 1.0f)
		{
			Packed.Add(Footprint.PolygonCm, Footprint.BoundsCm, Footprint.EdgeOffsetCm);
			continue;
		}
		// A partial cut is the same outline scaled down around its middle, a point at zero strength.
		FVector2d PointSumCm = FVector2d::ZeroVector;
		for (const FVector2f& PointCm : Footprint.PolygonCm)
		{
			PointSumCm += FVector2d(PointCm);
		}
		const FVector2f CenterCm = FVector2f(PointSumCm / (double)FMath::Max(Footprint.PolygonCm.Num(), 1));
		// An outline that bends around its own middle would be scaled into places it never covered, so it waits for the full cut.
		if (!CanSeeWholeOutlineFrom(Footprint.PolygonCm, CenterCm))
		{
			continue;
		}
		TArray<FVector2f, TInlineAllocator<64>> ScaledPolygonCm;
		ScaledPolygonCm.Reserve(Footprint.PolygonCm.Num());
		FBox2f ScaledBoundsCm(ForceInit);
		for (const FVector2f& PointCm : Footprint.PolygonCm)
		{
			ScaledBoundsCm += ScaledPolygonCm.Add_GetRef(CenterCm + (PointCm - CenterCm) * CutStrength);
		}
		Packed.Add(ScaledPolygonCm, ScaledBoundsCm, Footprint.EdgeOffsetCm * CutStrength);
	}
	// Keep only answers for current footprints, so moving props do not grow the cache.
	NearGroundCache = MoveTemp(UsedGroundResults);
	if (Packed == PublishedExclusions)
	{
		return;
	}
	PublishedExclusions = MoveTemp(Packed);
	if (FGridSampleGrassSceneProxy* GrassProxy = GetGrassProxy(*this))
	{
		GrassProxy->SetExclusions_GameThread(PublishedExclusions);
	}
}

void UGridSampleGrassComponent::InitChunkField(UGridSampleGrassPreset& FieldPresetAsset, bool bLandscape, bool bHideBelow, float HideBelowOffsetCm, FGridSampleGrassChunkShapes&& Shapes)
{
	check(!IsRegistered());
	// Designers select the grass actors, never the hidden field.
	bSelectable = false;
	bRegistryField = true;
	Preset = &FieldPresetAsset;
	Tuning = FieldPresetAsset.Tuning;
	bLandscapeHeightEnabled = bLandscape;
	bHideBelowField = bHideBelow;
	HideBelowFieldOffsetCm = HideBelowOffsetCm;
	ChunkShapes = MoveTemp(Shapes);
}

void UGridSampleGrassComponent::SetChunkShapes(FGridSampleGrassChunkShapes&& Shapes)
{
	check(UsesChunkShapes());
	if (Shapes == ChunkShapes)
	{
		return;
	}
	ChunkShapes = MoveTemp(Shapes);
	// The cached ground checks used the old planes. Landscape fields never use them.
	if (!bLandscapeHeightEnabled)
	{
		NearGroundCache.Reset();
	}
	UpdateBounds();
	MarkRenderTransformDirty();
	if (FGridSampleGrassSceneProxy* GrassProxy = GetGrassProxy(*this))
	{
		GrassProxy->SetChunkShapes_GameThread(ChunkShapes);
	}
	// The field's area decides which exclusions reach it.
	GridSampleGrassExclusion::RequestMovementRebuild(GetWorld());
}

bool UGridSampleGrassComponent::DrawsOwnOutline() const
{
	// Level grass keeps the baked mask, which is what every existing level uses.
	return !Preset && !IsChunkField() && !HasUnboundedAxis() && !GetComponentRotation().IsNearlyZero(UE_KINDA_SMALL_NUMBER);
}

void UGridSampleGrassComponent::RefreshOwnOutline()
{
	FGridSampleGrassMemberOutline Outline;
	MemberIssue = BuildMemberOutline(Outline);
	FGridSampleGrassChunkShapes Shapes;
	if (MemberIssue == EGridSampleGrassMemberIssue::None)
	{
		Outline.AppendTo(Shapes);
	}
	SetChunkShapes(MoveTemp(Shapes));
}

void UGridSampleGrassComponent::GetMemberOutlineLocal(TArray<FVector2D>& OutOutlineCm, bool bCropToRectangle) const
{
	OutOutlineCm.Reset();
	// At load the root registers before its spline child has a world transform, and bounds read this outline right then.
	if (CoverageSpline)
	{
		CoverageSpline->ConditionalUpdateComponentToWorld();
	}
	const USplineComponent* Spline = CoverageSpline;
	const int32 NumPoints = Spline ? Spline->GetNumberOfSplinePoints() : 0;
	if (NumPoints < 3)
	{
		OutOutlineCm = { FVector2D(-PlaneHalfExtentCm.X, -PlaneHalfExtentCm.Y), FVector2D(PlaneHalfExtentCm.X, -PlaneHalfExtentCm.Y), FVector2D(PlaneHalfExtentCm.X, PlaneHalfExtentCm.Y), FVector2D(-PlaneHalfExtentCm.X, PlaneHalfExtentCm.Y) };
		return;
	}
	// Straight edges only need their corners, which keeps square patches cheap. Past the vertex cap they are sampled like curves.
	bool bLinear = NumPoints <= (int32)GridSampleGrassExclusion::MaxCoverageVertices;
	for (int32 Index = 0; bLinear && Index < NumPoints; ++Index)
	{
		bLinear = Spline->GetSplinePointType(Index) == ESplinePointType::Linear;
	}
	const int32 SamplesPerSegment = FMath::Clamp(GetDrawTuning().CoverageSplineSamplesPerSegment, 1, 32);
	const int32 NumSamples = bLinear ? NumPoints : FMath::Min(NumPoints * SamplesPerSegment, (int32)GridSampleGrassExclusion::MaxCoverageVertices);
	const float LengthCm = Spline->GetSplineLength();
	// Scale is ignored so sizes stay in cm. Point heights are dropped, the grass lies on the component's plane.
	const FTransform& Frame = GetComponentTransform();
	OutOutlineCm.Reserve(NumSamples);
	for (int32 Index = 0; Index < NumSamples; ++Index)
	{
		// Same sampling as the baked mask of grass without a preset.
		const FVector WorldCm = bLinear ? Spline->GetLocationAtSplinePoint(Index, ESplineCoordinateSpace::World) : Spline->GetLocationAtDistanceAlongSpline(LengthCm * ((float)Index / (float)NumSamples), ESplineCoordinateSpace::World);
		OutOutlineCm.Add(FVector2D(Frame.InverseTransformPositionNoScale(WorldCm)));
	}
	if (bCropToRectangle)
	{
		UE::Geometry::CurveUtil::ClipConvexToBounds<double, FVector2D>(OutOutlineCm, -PlaneHalfExtentCm, PlaneHalfExtentCm);
	}
}

EGridSampleGrassMemberIssue UGridSampleGrassComponent::BuildMemberOutline(FGridSampleGrassMemberOutline& OutOutline) const
{
	TArray<FVector2D> LocalOutlineCm;
	GetMemberOutlineLocal(LocalOutlineCm, false);
	return OutOutline.Build(GetComponentTransform(), PlaneHalfExtentCm, MoveTemp(LocalOutlineCm));
}

void UGridSampleGrassComponent::AddExclusionShape()
{
	AActor* Owner = GetOwner();
	if (!Owner)
	{
		return;
	}
	Owner->Modify();
	Modify();
	USplineComponent* Spline = NewObject<USplineComponent>(Owner, MakeUniqueObjectName(Owner, USplineComponent::StaticClass(), TEXT("GrassExclusion")), RF_Transactional);
	Owner->AddInstanceComponent(Spline);
	Spline->SetupAttachment(this);
	Spline->ClearSplinePoints(false);
	constexpr double DefaultHalfExtentCm = 500.0;
	const FVector Corners[] = { FVector(-DefaultHalfExtentCm, -DefaultHalfExtentCm, 0.0), FVector(DefaultHalfExtentCm, -DefaultHalfExtentCm, 0.0), FVector(DefaultHalfExtentCm, DefaultHalfExtentCm, 0.0), FVector(-DefaultHalfExtentCm, DefaultHalfExtentCm, 0.0) };
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(Corners); ++Index)
	{
		Spline->AddSplinePoint(Corners[Index], ESplineCoordinateSpace::Local, false);
		Spline->SetSplinePointType(Index, ESplinePointType::Linear, false);
	}
	Spline->SetClosedLoop(true, true);
	Spline->RegisterComponent();
	ExclusionSplines.Add(Spline);
	RebuildCoverageMask();
}

// How far one clump or card of this ring list can reach from its root.
static float RingListPlacementRadiusCm(const FGridSampleGrassTuning& DrawTuning, const TArray<FGridSampleGrassRing>& Rings)
{
	float TypeFootprint = 1.0f;
	for (const FGridSampleGrassTypeDesc& Type : DrawTuning.GrassTypes)
	{
		TypeFootprint = FMath::Max(TypeFootprint, Type.Advanced.MergedFootprintScale);
	}
	float Footprint = 1.0f;
	float CardWidthScale = 1.0f;
	bool bAnyCardRing = false;
	int32 MinBlades = GridSampleGrassBladesPerClumpCheap;
	for (const FGridSampleGrassRing& Ring : Rings)
	{
		if (Ring.Content == EGridSampleGrassRingContent::MergedClump)
		{
			Footprint = FMath::Max(Footprint, Ring.MergedFootprintScale > 0.0f ? Ring.MergedFootprintScale : TypeFootprint);
		}
		// Rings after the first card ring are drawn as cards too, whatever they were authored as.
		bAnyCardRing |= Ring.Content == EGridSampleGrassRingContent::ImpostorCards;
		if (bAnyCardRing && FMath::IsFinite(Ring.CardWidthScale))
		{
			CardWidthScale = FMath::Max(CardWidthScale, FMath::Clamp(Ring.CardWidthScale, 1.0f, GridSampleGrassMaxCardWidthScale));
		}
		if (Ring.Content != EGridSampleGrassRingContent::ImpostorCards && Ring.BladesPerClump > 0)
		{
			MinBlades = FMath::Min(MinBlades, Ring.BladesPerClump);
		}
	}
	// A captured clump with fewer blades draws them wider by each type's width compensation, and the capture can widen them again.
	const float CaptureBladeRatio = (float)GridSampleGrassBladesPerClumpLod0 / FMath::Clamp(DrawTuning.Impostor.CaptureBladesPerClump, 1, GridSampleGrassBladesPerClumpLod0);
	const float CaptureWidthScale = FMath::IsFinite(DrawTuning.Impostor.CaptureBladeWidthScale) ? FMath::Max(DrawTuning.Impostor.CaptureBladeWidthScale, 1.0f) : 1.0f;
	const float MaxScale = FMath::Max3(DrawTuning.Lod.InstanceScaleRange.X, DrawTuning.Lod.InstanceScaleRange.Y, 1.0f);
	const float MaxHeightScale = FMath::Max3(DrawTuning.Lod.InstanceHeightScaleRange.X, DrawTuning.Lod.InstanceHeightScaleRange.Y, 1.0f);
	// A negative scale only flips a card, so cards are sized by how large the scale is either way. Lifted corners stay on the same pixel, so they need no extra room.
	const float CardMaxScale = FMath::Max3(FMath::Abs(DrawTuning.Lod.InstanceScaleRange.X), FMath::Abs(DrawTuning.Lod.InstanceScaleRange.Y), 1.0f);
	const float CardMaxHeightScale = FMath::Max3(FMath::Abs(DrawTuning.Lod.InstanceHeightScaleRange.X), FMath::Abs(DrawTuning.Lod.InstanceHeightScaleRange.Y), 1.0f);
	float Radius = 0.0f;
	float CardRadius = 0.0f;
	for (const FGridSampleGrassTypeDesc& Type : DrawTuning.GrassTypes)
	{
		const float Height = FMath::Max(Type.BladeHeightCm.X, Type.BladeHeightCm.Y);
		const float Width = FMath::Max(Type.BladeWidthCm.X, Type.BladeWidthCm.Y);
		// Bezier controls can reach 1.5 times the tip offset, and single triangles can double blade width.
		const float CurveReach = 1.5f * Height * (1.0f + FMath::Abs(Type.BladeLeanFraction));
		const float WidthReach = Width * ((float)GridSampleGrassBladesPerClumpLod0 / MinBlades) * Footprint * Footprint;
		// Capture volume adds 8 cm vertically and 3 cm horizontally. Their sum also bounds cards.
		constexpr float CapturePaddingCm = 11.0f;
		const float LocalRadius = Type.ClumpRadiusCm * Footprint + CurveReach + WidthReach + CapturePaddingCm;
		Radius = FMath::Max(Radius, LocalRadius * MaxScale * MaxHeightScale + UE_SQRT_2 * Height * FMath::Max(DrawTuning.Deformation.BendReach, 0.0f));
		// A card captures one unmerged clump, so its own size controls must not multiply the merged footprint.
		const float CardBladeWidth = Width * (1.0f + (CaptureBladeRatio - 1.0f) * FMath::Clamp(Type.Advanced.WidthCompensation, 0.0f, 1.0f)) * CaptureWidthScale;
		CardRadius = FMath::Max(CardRadius, (Type.ClumpRadiusCm + CurveReach + CardBladeWidth + CapturePaddingCm) * CardMaxScale * CardMaxHeightScale);
	}
	if (bAnyCardRing)
	{
		const float DistanceScale = FMath::IsFinite(DrawTuning.Impostor.DistanceScale) ? FMath::Clamp(DrawTuning.Impostor.DistanceScale, 1.0f, GridSampleGrassMaxCardDistanceScale) : 1.0f;
		Radius = FMath::Max(Radius, CardRadius * GridSampleGrassRoundUpCardScale(CardWidthScale, GridSampleGrassMaxCardWidthScale) * GridSampleGrassRoundUpCardScale(DistanceScale, GridSampleGrassMaxCardDistanceScale));
	}
	return Radius;
}

float UGridSampleGrassComponent::GetHeightPlacementRadiusCm() const
{
	const FGridSampleGrassTuning& DrawTuning = GetDrawTuning();
	return RingListPlacementRadiusCm(DrawTuning, DrawTuning.Lod.RingSet.GetRings(GridSampleGrassCVars::GetQualityAnyThread()));
}

FBoxSphereBounds UGridSampleGrassComponent::CalcBounds(const FTransform& LocalToWorld) const
{
	const FGridSampleGrassTuning& DrawTuning = GetDrawTuning();
	if (IsPresetMember())
	{
		// The shared field draws the grass, so these bounds only cover the editor outline.
		TArray<FVector2D> OutlineCm;
		GetMemberOutlineLocal(OutlineCm);
		FBox BoundsCm(ForceInit);
		for (const FVector2D& PointCm : OutlineCm)
		{
			BoundsCm += LocalToWorld.TransformPositionNoScale(FVector(PointCm, 0.0));
		}
		return FBoxSphereBounds(BoundsCm.ExpandBy(10.0));
	}
	float MaxBladeHeightCm = 0.0f;
	for (const FGridSampleGrassTypeDesc& Type : DrawTuning.GrassTypes)
	{
		// Max of both components: the pair is authored freely, and an inverted pair must not shrink the bounds.
		MaxBladeHeightCm = FMath::Max3(MaxBladeHeightCm, Type.BladeHeightCm.X, Type.BladeHeightCm.Y);
	}
	float ReachCm = MaxBladeHeightCm * FMath::Max3(DrawTuning.Lod.InstanceScaleRange.X, DrawTuning.Lod.InstanceScaleRange.Y, 1.0f) * FMath::Max3(DrawTuning.Lod.InstanceHeightScaleRange.X, DrawTuning.Lod.InstanceHeightScaleRange.Y, 1.0f) + 10.0f;
	// Bounds are not rebuilt when the quality level changes, so they cover the rings of every level.
	const FGridSampleGrassRingSet& RingSet = DrawTuning.Lod.RingSet;
	float PlacementRadiusCm = RingListPlacementRadiusCm(DrawTuning, RingSet.Rings);
	for (int32 Quality = 0; Quality < GridSampleGrassNumQualityLevels; ++Quality)
	{
		const FGridSampleGrassQualityLevel& Level = RingSet.QualitySettings.GetLevel(Quality);
		if (Level.HasOwnRings())
		{
			PlacementRadiusCm = FMath::Max(PlacementRadiusCm, RingListPlacementRadiusCm(DrawTuning, Level.OverrideRings));
		}
	}
	if (RingSet.UsesImpostorCards())
	{
		// A card reaches past its root, so it can remain visible after the root leaves the view.
		ReachCm = FMath::Max(ReachCm, PlacementRadiusCm);
	}
	const FVector BoxExtent(PlaneHalfExtentCm.X + ReachCm, PlaneHalfExtentCm.Y + ReachCm, FMath::Max(100.0f, ReachCm));
	// Placement is a world-axis rect in absolute cm that ignores rotation and scale, so the bounds must too or a scaled component culls visible grass.
	const FVector Center = LocalToWorld.GetLocation();
	if (bLandscapeHeightEnabled && LandscapeFeed.bPublished)
	{
		const double Radius = FMath::Max(ReachCm, PlacementRadiusCm);
		const FBox2D Area = GetGrassAreaXY(FVector2D(Center), Radius);
		return FBoxSphereBounds(FBox(FVector(Area.Min, LandscapeFeed.MinZCm - Radius), FVector(Area.Max, LandscapeFeed.MaxZCm + Radius)));
	}
	if (UsesChunkShapes())
	{
		// Grass actors tilt and sit at their own heights, so bound them, not the component.
		const FBox ShapesBoundsCm = ChunkShapes.BoundsCm.IsValid ? ChunkShapes.BoundsCm : FBox(Center, Center);
		return FBoxSphereBounds(ShapesBoundsCm.ExpandBy(FMath::Max(ReachCm, PlacementRadiusCm)));
	}
	if (HasUnboundedAxis())
	{
		const FBox2D Area = GetGrassAreaXY(FVector2D(Center), ReachCm);
		return FBoxSphereBounds(FBox(FVector(Area.Min, Center.Z - BoxExtent.Z), FVector(Area.Max, Center.Z + BoxExtent.Z)));
	}
	return FBoxSphereBounds(FBox(Center - BoxExtent, Center + BoxExtent));
}

void UGridSampleGrassComponent::GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials) const
{
	if (BladeMID)
	{
		OutMaterials.Add(BladeMID);
	}
	if (ImpostorMID)
	{
		OutMaterials.Add(ImpostorMID);
	}
}

AGridSampleGrassActor::AGridSampleGrassActor()
{
	GrassComponent = CreateDefaultSubobject<UGridSampleGrassComponent>(TEXT("GrassComponent"));
	RootComponent = GrassComponent;

	// Ships collapsed, so grass covers the whole plane until an artist shapes it.
	CoverageSpline = CreateDefaultSubobject<USplineComponent>(TEXT("CoverageSpline"));
	CoverageSpline->SetupAttachment(GrassComponent);
	CoverageSpline->SetClosedLoop(true);
	CoverageSpline->ClearSplinePoints();
	GrassComponent->CoverageSpline = CoverageSpline;
}

void AGridSampleGrassActor::CreateDefaultCoverageShape()
{
	if (GrassComponent)
	{
		GrassComponent->CreateDefaultCoverageShape();
	}
}

void AGridSampleGrassActor::ClearCoverageShape()
{
	if (GrassComponent)
	{
		GrassComponent->ClearCoverageShape();
	}
}

void AGridSampleGrassActor::RebuildCoverageMask()
{
	if (GrassComponent)
	{
		GrassComponent->RebuildCoverageMask();
	}
}

void AGridSampleGrassActor::AddExclusionShape()
{
	if (GrassComponent)
	{
		GrassComponent->AddExclusionShape();
	}
}

#if WITH_EDITOR
void AGridSampleGrassActor::PostEditMove(bool bFinished)
{
	Super::PostEditMove(bFinished);
	// Catches spline point drags as well as moving the actor, both of which change where the mask lands.
	if (bFinished && GrassComponent)
	{
		GrassComponent->RebuildCoverageMask();
	}
}
#endif
