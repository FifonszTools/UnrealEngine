// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GridSampleGrassSceneProxy.h"
#include "ShowFlags/PrimitiveShowFlags.h"
#include "ShowFlags/EditorShowFlags.h"

#include "ConvexVolume.h"
#include "Engine/Engine.h"
#include "Engine/Texture2D.h"
#include "Misc/Crc.h"
#include "Math/Box2D.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialRenderProxy.h"
#include "UObject/StrongObjectPtr.h"
#include "MeshBatch.h"
#include "GridSampleGrassComponent.h"
#include "GridSampleGrassRenderer.h"
#include "LandscapeRender.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RHIResourceUtils.h"
#include "RHITextureReference.h"
#include "TextureResource.h"
#include "SceneManagement.h"
#include "SceneView.h"
#include "GlobalRenderResources.h"
#include "GridSampleGrassShaders.h"
#include "PipelineStateCache.h"
#include "RHIStaticStates.h"
#include "ShaderCore.h"
#include "ProfilingDebugging/RealtimeGPUProfiler.h"

DECLARE_GPU_STAT_NAMED(GridSampleGrassCompute, TEXT("Grid Sample Grass Compute"));

// Deterministic rand for laying out blades when a clump mesh is built.
namespace GridSampleGrass
{
	FORCEINLINE uint32 Hash(uint32 Value)
	{
		const uint32 State = Value * 747796405u + 2891336453u;
		const uint32 Word = ((State >> ((State >> 28u) + 4u)) ^ State) * 277803737u;
		return (Word >> 22u) ^ Word;
	}

	FORCEINLINE uint32 HashCombine2(uint32 A, uint32 B)
	{
		return Hash(A ^ (B * 0x9E3779B9u));
	}

	FORCEINLINE uint32 CellSlotSeed(FIntPoint Cell, uint32 Slot, uint32 Seed, uint32 Salt)
	{
		const uint32 CellHash = HashCombine2((uint32)Cell.X, (uint32)Cell.Y);
		return Hash(CellHash ^ Hash(Slot * 668265263u) ^ Hash(Seed + Salt));
	}

	/** Deterministic per-(cell,slot,salt) random in [0,1). */
	FORCEINLINE float SlotRand(FIntPoint Cell, uint32 Slot, uint32 Seed, uint32 Salt)
	{
		return (float)(CellSlotSeed(Cell, Slot, Seed, Salt) & 0x00FFFFFFu) / 16777216.0f;
	}
}

namespace GridSampleGrassClumpMesh
{

void Build(const FGridSampleGrassTypeDesc& Type, int32 Lod, float InFootprintScale, uint32 Seed, int32 TrianglesPerBlade, int32 BladesPerClump, FGridSampleGrassClumpGeometry& OutGeometry)
{
	const int32 NumBlades = FMath::Clamp(BladesPerClump, 1, GridSampleGrassBladesPerClumpLod0);
	// LOD2 is a merged aggregate: it covers FootprintScale^2 clumps' worth of ground in one mesh.
	const float FootprintScale = (Lod >= 2) ? FMath::Max(InFootprintScale, 1.0f) : 1.0f;
	const float ClumpRadiusCm = Type.ClumpRadiusCm * FootprintScale;
	const int32 Triangles = FMath::Clamp(TrianglesPerBlade, 1, GridSampleGrassBladeTopology::MaxTrianglesPerBlade);
	const int32 VertsPerBlade = GridSampleGrassBladeTopology::VertsPerBlade(Triangles);
	// Widen by blade count and by the extra ground covered, or an aggregate reads as thin ribbons.
	const float CountRatio = (float)GridSampleGrassBladesPerClumpLod0 / (float)NumBlades;
	const float WidthCompensation = FMath::Clamp(Type.Advanced.WidthCompensation, 0.0f, 1.0f);
	const float BladeRatio = (1.0f + (CountRatio - 1.0f) * WidthCompensation) * FootprintScale * FootprintScale;
	const float TipFrac = FMath::Clamp(Type.Advanced.TipWidthFraction, 0.0f, 1.0f);
	// A pointed triangle covers less ground than a strip, so widen it to match.
	const float WidthScale = BladeRatio * (Triangles == 1 ? 1.0f + TipFrac : 1.0f);

	OutGeometry.Positions.Reset(NumBlades * VertsPerBlade);
	OutGeometry.Normals.Reset(NumBlades * VertsPerBlade);
	OutGeometry.Colors.Reset(NumBlades * VertsPerBlade);
	OutGeometry.UVs.Reset(NumBlades * VertsPerBlade);
	OutGeometry.Indices.Reset(NumBlades * GridSampleGrassBladeTopology::IndicesPerBlade(Triangles));

	const FColor TipColor = Type.TipColor.ToFColor(false);

	const FLinearColor RootLinear = Type.BaseColor * Type.Advanced.RootShadeScale;
	const int32 NumPairRows = GridSampleGrassBladeTopology::PairRows(Triangles);
	const bool bPointedTip = GridSampleGrassBladeTopology::HasPointedTip(Triangles);
	// Pointed strips end one step below the tip vertex; flat strips end at t = 1.
	const int32 NumSteps = bPointedTip ? NumPairRows : NumPairRows - 1;
	const float StepT = 1.0f / (float)NumSteps;

	for (int32 BladeIndex = 0; BladeIndex < NumBlades; ++BladeIndex)
	{
		const FIntPoint Key(Lod, BladeIndex);
		constexpr float GoldenAngleRad = 2.39996323f;
		const float AngleRad = (float)BladeIndex * GoldenAngleRad + GridSampleGrass::SlotRand(Key, (uint32)BladeIndex, Seed, 101u) * 0.4f;
		const float RadialNorm = ((float)BladeIndex + 0.5f + 0.4f * (GridSampleGrass::SlotRand(Key, (uint32)BladeIndex, Seed, 103u) - 0.5f)) / (float)NumBlades;
		const float RadialCm = ClumpRadiusCm * FMath::Sqrt(FMath::Clamp(RadialNorm, 0.0f, 1.0f));
		const float HeightCm = FMath::Lerp(Type.BladeHeightCm.X, Type.BladeHeightCm.Y, GridSampleGrass::SlotRand(Key, (uint32)BladeIndex, Seed, 107u));
		const float WidthCm = FMath::Lerp(Type.BladeWidthCm.X, Type.BladeWidthCm.Y, GridSampleGrass::SlotRand(Key, (uint32)BladeIndex, Seed, 109u)) * WidthScale;
		const float FacingRad = GridSampleGrass::SlotRand(Key, (uint32)BladeIndex, Seed, 113u) * 2.0f * UE_PI;
		// Lean is biased away from zero: a near-upright blade is edge-on from above and covers nothing.
		const float LeanSign = (GridSampleGrass::SlotRand(Key, (uint32)BladeIndex, Seed, 131u) < 0.5f) ? -1.0f : 1.0f;
		const float LeanMag = FMath::Lerp(Type.Advanced.LeanMinFraction, 1.0f, GridSampleGrass::SlotRand(Key, (uint32)BladeIndex, Seed, 127u));
		const float LeanCm = LeanSign * LeanMag * Type.BladeLeanFraction * HeightCm;
		const float DroopedHeightCm = HeightCm * (1.0f - Type.Advanced.DroopFraction * LeanMag);
		// Vertex alpha carries a per-blade random for blade materials.
		const uint8 BladeRandom = (uint8)(GridSampleGrass::SlotRand(Key, (uint32)BladeIndex, Seed, 137u) * 256.0f);

		const FVector2f Root2D(FMath::Cos(AngleRad) * RadialCm, FMath::Sin(AngleRad) * RadialCm);
		const FVector2f Across(FMath::Cos(FacingRad), FMath::Sin(FacingRad));
		const FVector2f LeanDir(-Across.Y, Across.X);

		const FVector3f RootCenter(Root2D.X, Root2D.Y, 0.0f);
		const FVector3f TipCenter(Root2D.X + LeanDir.X * LeanCm, Root2D.Y + LeanDir.Y * LeanCm, DroopedHeightCm);
		// Quadratic bezier whose midpoint passes through the authored bow position.
		const FVector3f BowMid(Root2D.X + LeanDir.X * LeanCm * Type.Advanced.BowLeanFraction, Root2D.Y + LeanDir.Y * LeanCm * Type.Advanced.BowLeanFraction, DroopedHeightCm * Type.Advanced.BowHeightFraction);
		const FVector3f BezierControl = BowMid * 2.0f - (RootCenter + TipCenter) * 0.5f;

		auto BezierAt = [&RootCenter, &BezierControl, &TipCenter](float CurveT)
		{
			const float OneMinusT = 1.0f - CurveT;
			return RootCenter * (OneMinusT * OneMinusT) + BezierControl * (2.0f * OneMinusT * CurveT) + TipCenter * (CurveT * CurveT);
		};

		const uint16 BaseVertex = (uint16)OutGeometry.Positions.Num();
		FVector3f PreviousChord = TipCenter - RootCenter;
		for (int32 Row = 0; Row < NumPairRows; ++Row)
		{
			const float RowT = (float)Row * StepT;
			const FVector3f RowCenter = BezierAt(RowT);
			const float RowHalfWidthCm = WidthCm * FMath::Lerp(1.0f, TipFrac, RowT) * 0.5f;
			const FVector3f AcrossRow(Across.X * RowHalfWidthCm, Across.Y * RowHalfWidthCm, 0.0f);
			// Chord to the next row, not the true tangent, which points at the control point at the ends.
			FVector3f Chord = BezierAt(FMath::Min(RowT + StepT, 1.0f)) - RowCenter;
			if (Chord.IsNearlyZero())
			{
				Chord = PreviousChord;
			}
			PreviousChord = Chord;

			const float LateralCm = Chord.X * LeanDir.X + Chord.Y * LeanDir.Y;
			const float ChordLenCm = FMath::Sqrt(LateralCm * LateralCm + Chord.Z * Chord.Z);
			const float RowLeanFrac = (ChordLenCm > UE_SMALL_NUMBER) ? LateralCm / ChordLenCm : 0.0f;
			const float RowVertFrac = (ChordLenCm > UE_SMALL_NUMBER) ? Chord.Z / ChordLenCm : 1.0f;
			const FVector3f RowNormal(-LeanDir.X * RowVertFrac * LeanSign, -LeanDir.Y * RowVertFrac * LeanSign, FMath::Abs(RowLeanFrac));
			const FPackedNormal PackedRowNormal((RowNormal + FVector3f(0.0f, 0.0f, Type.Advanced.NormalUpBias)).GetSafeNormal());

			FColor RowColor = (RootLinear + (Type.TipColor - RootLinear) * RowT).ToFColor(false);
			RowColor.A = BladeRandom;
			OutGeometry.Positions.Add(RowCenter - AcrossRow);
			OutGeometry.Positions.Add(RowCenter + AcrossRow);
			for (int32 Side = 0; Side < 2; ++Side)
			{
				OutGeometry.Normals.Add(PackedRowNormal);
				OutGeometry.Colors.Add(RowColor);
				// Match the cards: V=1 at the root, V=0 at the tip.
				OutGeometry.UVs.Add(FVector2DHalf(Side ? 1.0f : 0.0f, 1.0f - RowT));
			}
		}
		if (bPointedTip)
		{
			// Copy first: Add(Normals.Last()) points into the array it grows.
			const FPackedNormal TipNormal = OutGeometry.Normals.Last();
			OutGeometry.Positions.Add(TipCenter);
			OutGeometry.Normals.Add(TipNormal);
			OutGeometry.Colors.Add(FColor(TipColor.R, TipColor.G, TipColor.B, BladeRandom));
			OutGeometry.UVs.Add(FVector2DHalf(0.5f, 0.0f));
		}

		for (int32 Segment = 0; Segment < NumPairRows - 1; ++Segment)
		{
			const uint16 SegmentBase = BaseVertex + (uint16)(Segment * 2);
			OutGeometry.Indices.Add(SegmentBase + 0);
			OutGeometry.Indices.Add(SegmentBase + 1);
			OutGeometry.Indices.Add(SegmentBase + 2);
			OutGeometry.Indices.Add(SegmentBase + 1);
			OutGeometry.Indices.Add(SegmentBase + 3);
			OutGeometry.Indices.Add(SegmentBase + 2);
		}
		if (bPointedTip)
		{
			const uint16 LastPairBase = BaseVertex + (uint16)((NumPairRows - 1) * 2);
			OutGeometry.Indices.Add(LastPairBase + 0);
			OutGeometry.Indices.Add(LastPairBase + 1);
			OutGeometry.Indices.Add(BaseVertex + (uint16)(VertsPerBlade - 1));
		}
	}

	check(OutGeometry.Positions.Num() == NumBlades * VertsPerBlade);
	check(OutGeometry.Indices.Num() == NumBlades * GridSampleGrassBladeTopology::IndicesPerBlade(Triangles));
}

} // namespace GridSampleGrassClumpMesh

void FGridSampleGrassClumpBuffers::Create(FRHICommandListBase& RHICmdList, const TCHAR* DebugName, const FGridSampleGrassClumpGeometry& Geometry, bool bManualVertexFetch)
{
	PositionBuffer.InitResource(RHICmdList);
	NormalBuffer.InitResource(RHICmdList);
	ColorBuffer.InitResource(RHICmdList);
	UVBuffer.InitResource(RHICmdList);
	IndexBuffer.InitResource(RHICmdList);

	const EBufferUsageFlags FetchFlags = bManualVertexFetch ? EBufferUsageFlags::ShaderResource : EBufferUsageFlags::None;
	PositionBuffer.VertexBufferRHI = UE::RHIResourceUtils::CreateVertexBufferFromArray<FVector3f>(RHICmdList, DebugName, FetchFlags, MakeConstArrayView(Geometry.Positions));
	NormalBuffer.VertexBufferRHI = UE::RHIResourceUtils::CreateVertexBufferFromArray<FPackedNormal>(RHICmdList, DebugName, FetchFlags, MakeConstArrayView(Geometry.Normals));
	ColorBuffer.VertexBufferRHI = UE::RHIResourceUtils::CreateVertexBufferFromArray<FColor>(RHICmdList, DebugName, FetchFlags, MakeConstArrayView(Geometry.Colors));
	UVBuffer.VertexBufferRHI = UE::RHIResourceUtils::CreateVertexBufferFromArray<FVector2DHalf>(RHICmdList, DebugName, FetchFlags, MakeConstArrayView(Geometry.UVs));
	if (bManualVertexFetch)
	{
		PositionBuffer.ShaderResourceViewRHI = RHICmdList.CreateShaderResourceView(PositionBuffer.VertexBufferRHI, FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(PF_R32_FLOAT));
		NormalBuffer.ShaderResourceViewRHI = RHICmdList.CreateShaderResourceView(NormalBuffer.VertexBufferRHI, FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(PF_R8G8B8A8_SNORM));
		ColorBuffer.ShaderResourceViewRHI = RHICmdList.CreateShaderResourceView(ColorBuffer.VertexBufferRHI, FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(PF_R8G8B8A8));
		UVBuffer.ShaderResourceViewRHI = RHICmdList.CreateShaderResourceView(UVBuffer.VertexBufferRHI, FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(PF_R32_UINT));
	}
	TArray<uint16> Indices = Geometry.Indices;
	Indices.AddZeroed(3);
	IndexBuffer.IndexBufferRHI = UE::RHIResourceUtils::CreateIndexBufferFromArray<uint16>(RHICmdList, DebugName, MakeConstArrayView(Indices));
	NumVertices = (uint32)Geometry.Positions.Num();
	NumIndices = (uint32)Geometry.Indices.Num();
}

void FGridSampleGrassClumpBuffers::Release()
{
	PositionBuffer.ReleaseResource();
	NormalBuffer.ReleaseResource();
	ColorBuffer.ReleaseResource();
	UVBuffer.ReleaseResource();
	IndexBuffer.ReleaseResource();
}

namespace GridSampleGrassBinSizing
{

static double JitteredRingAreaCmSqr(const FRingDemandArgs& Args)
{
	// Ring selection jitters each clump's switch-over distance, so the reachable ring is wider than authored.
	const double OuterCm = Args.GetOuterRadiusCm();
	const double InnerCm = FMath::Max((double)Args.RingStartCm - Args.StartJitterCm, 0.0);
	return Args.HasVisibleRange() ? UE_PI * (OuterCm * OuterCm - InnerCm * InnerCm) : 0.0;
}

uint32 GeoBinCapacity(const FRingDemandArgs& Args)
{
	const double DemandInstances = JitteredRingAreaCmSqr(Args) * Args.SlotsPerCmSqr;
	return (uint32)FMath::CeilToInt64(FMath::Min(DemandInstances, (double)Args.MaxCandidateInstances));
}

float CardPassRateMax(const FRingDemandArgs& Args)
{
	return FMath::Min(Args.ImpostorDensityScale * FMath::Max(Args.NearBoost, 1.0f), 1.0f);
}

uint32 CardBinCapacity(const FRingDemandArgs& Args)
{
	const double DemandInstances = JitteredRingAreaCmSqr(Args) * Args.SlotsPerCmSqr * CardPassRateMax(Args);
	const float WedgeShare = (1.0f + Args.AzimuthDitherFraction) / (float)FMath::Max(Args.NumAzimuths, 1u);
	// Cards pick their view from the clump rotation, so a bin holds a random share and needs headroom above the average.
	const double BinInstances = DemandInstances * WedgeShare;
	return (uint32)FMath::CeilToInt64(FMath::Min(BinInstances + 4.0 * FMath::Sqrt(BinInstances), (double)Args.MaxCandidateInstances));
}

} // namespace GridSampleGrassBinSizing

// How far past its tip a bowed blade curve reaches, as a fraction of the tip offset. Zero for a gentle bow.
static float GetBowOvershoot(float BowFraction)
{
	const float Control = 2.0f * BowFraction - 0.5f;
	return Control > 1.0f ? Control * Control / (2.0f * Control - 1.0f) - 1.0f : 0.0f;
}

// Without the usage flag the vertex factory compiles no permutation for the material, so the pass gets no shaders.
static UMaterialInterface* ValidateGrassMaterial(UMaterialInterface* Material, const TCHAR* SlotName, bool bRequireMasked = false, bool bRequireGrassAtlasSampler = false)
{
	if (Material && !Material->CheckMaterialUsage_Concurrent(MATUSAGE_GridSampleGrass))
	{
		UE_LOGF(LogGridSampleGrass, Warning, "%ls material '%ls' does not have 'Used with Grid Sample Grass' enabled, so the grass vertex factory has no shaders for it. Falling back to the default material.", SlotName, *Material->GetPathName());
		return nullptr;
	}
	if (Material && bRequireMasked && Material->GetBlendMode() != BLEND_Masked)
	{
		UE_LOGF(LogGridSampleGrass, Warning, "%ls material '%ls' is not Masked, so the impostor atlas alpha cannot cut out cards correctly. Falling back to the default material.", SlotName, *Material->GetPathName());
		return nullptr;
	}
#if WITH_EDITOR
	if (Material && bRequireGrassAtlasSampler && GridSampleGrassMaterialValidation::UsesSharedGrassAtlasSampler(Material))
	{
		UE_LOGF(LogGridSampleGrass, Warning, "%ls material '%ls' samples GrassAtlas with a shared sampler, so coarse impostor mips can bleed between atlas tiles. Falling back to the default material.", SlotName, *Material->GetPathName());
		return nullptr;
	}
#endif
	return Material;
}

// Turns fade widths in cm into the scales the shader multiplies stored distances by.
static FVector3f MakeEdgeFadeParams(const FGridSampleGrassTuning& Tuning, float FeatherRangeCm, float FalloffRangeCm)
{
	const float FeatherCm = FMath::Min(Tuning.CoverageSplineFeatherCm, FeatherRangeCm);
	const float FalloffCm = FMath::Min(Tuning.CoverageEdgeFalloffCm, FalloffRangeCm);
	return FVector3f(
		FeatherCm > UE_SMALL_NUMBER ? 2.0f * FeatherRangeCm / FeatherCm : 0.0f,
		FalloffCm > UE_SMALL_NUMBER ? 2.0f * FalloffRangeCm / FalloffCm : 0.0f,
		FMath::Clamp(Tuning.CoverageEdgeTargetSize, 0.0f, 1.0f));
}

// A preset field's rectangle is the box around all its grass actors, so cells outside it are skipped early.
static void SetChunkPlaneRect(const FBox& ChunkBoundsCm, FGridSampleGrassSceneProxy::FConfig& Config)
{
	Config.PlaneCenterCm = FVector2f(FVector2D(ChunkBoundsCm.GetCenter()));
	Config.PlaneHalfExtentCm = FVector2f(FVector2D(ChunkBoundsCm.GetExtent()));
}

// No blade can be placed farther than this from the camera. Used by both the expansion and the reach check.
static float GetCoarseRejectCm(const FVector4f& RingEndsCm, const FVector4f& RingJitterCm, uint32 NumRings, float MarginCm, float CellSizeCm, float MaxDrawDistanceCm)
{
	for (uint32 RingIndex = 0; RingIndex < NumRings; ++RingIndex)
	{
		MarginCm = FMath::Max(MarginCm, RingJitterCm[RingIndex]);
	}
	const float ReachCm = RingEndsCm[NumRings - 1] + MarginCm;
	return (MaxDrawDistanceCm > 0.0f ? FMath::Min(ReachCm, MaxDrawDistanceCm + FMath::Max(MarginCm, 0.0f)) : ReachCm) + CellSizeCm * UE_SQRT_2;
}

FGridSampleGrassSceneProxy::FGridSampleGrassSceneProxy(UGridSampleGrassComponent* Component)
	: FPrimitiveSceneProxy(Component, TEXT("GridSampleGrass"))
{
	bVFRequiresPrimitiveUniformBuffer = true;
	// A field is tens of thousands of blades, so the per-silhouette outline turns it solid orange.
	bWantsSelectionOutline = false;

	const FGridSampleGrassTuning& Tuning = Component->GetDrawTuning();

	DebugName = Component->GetDebugFieldName();
	Config.Tuning = Tuning;
	Config.Tuning.Impostor.Sanitize();
	bChunkField = Component->UsesChunkShapes();
	bChunkPlanes = bChunkField && !Component->IsLandscapeHeightEnabled();
	bUseHeight = Component->IsLandscapeHeightEnabled() || bChunkPlanes;
	if (Component->IsLandscapeHeightEnabled())
	{
		SetHeightWindow_Concurrent(Component->GetHeightWindow(), Component->GetHeightRevision());
	}
	Exclusions = Component->GetPublishedExclusions();
	ChunkShapes = Component->GetChunkShapes();
	Config.Tuning.DynamicDensity.Sanitize();

	Config.CellSizeCm = Tuning.CellSizeCm;
	Config.GridResolution = Tuning.GridResolution;
	Config.PlacementSeed = (uint32)Tuning.PlacementSeed;
	int32 RingClumpLods[GridSampleGrassMaxRings] = {};
	int32 RingAuthoredBlades[GridSampleGrassMaxRings] = {};
	// Sanitize a copy: tuning can arrive from Blueprint, and the shader assumes rings only grow outward and only lose detail.
	const int32 Quality = FMath::Clamp(GridSampleGrassCVars::GetQualityAnyThread(), 0, GridSampleGrassNumQualityLevels - 1);
	FGridSampleGrassRingSet SafeRings = Tuning.Lod.RingSet.ResolveForQuality(Quality);
	SafeRings.Sanitize();
	{
		Config.NumRings = (uint32)SafeRings.Rings.Num();
		float LastEnd = 0.0f;
		for (uint32 RingIndex = 0; RingIndex < (uint32)GridSampleGrassMaxRings; ++RingIndex)
		{
			const bool bValid = RingIndex < Config.NumRings;
			const FGridSampleGrassRing& Ring = SafeRings.Rings[bValid ? (int32)RingIndex : SafeRings.Rings.Num() - 1];
			Config.RingContents[RingIndex] = Ring.Content;
			Config.RingCardWidthScales[RingIndex] = bValid && Ring.Content == EGridSampleGrassRingContent::ImpostorCards ? Ring.CardWidthScale : 1.0f;
			Config.RingMergedFootprintOverrides[RingIndex] = bValid ? Ring.MergedFootprintScale : 0.0f;
			RingClumpLods[RingIndex] = bValid ? Ring.ClumpLod : 0;
			RingAuthoredBlades[RingIndex] = bValid ? Ring.BladesPerClump : 0;
			LastEnd = bValid ? Ring.EndCm : LastEnd;
			Config.RingEndsCm[RingIndex] = LastEnd;
		}
	}
	Config.bAnyCardRing = SafeRings.UsesImpostorCards(Quality, Tuning.GridResolution, Tuning.CellSizeCm, Tuning.Lod.RingBoundaryJitterCm, GridSampleGrassCVars::GetForceRing());
	const float CaptureWidth = Tuning.Impostor.CaptureBladeWidthScale;
	Config.Tuning.Impostor.CaptureBladeWidthScale = Config.bAnyCardRing && FMath::IsFinite(CaptureWidth) ? FMath::Max(CaptureWidth, 0.01f) : 1.0f;
	Config.RingEndsCm.Y = FMath::Max(Config.RingEndsCm.Y, Config.RingEndsCm.X);
	Config.RingEndsCm.Z = FMath::Max(Config.RingEndsCm.Z, Config.RingEndsCm.Y);
	Config.RingEndsCm.W = FMath::Max(Config.RingEndsCm.W, Config.RingEndsCm.Z);
	Config.RecoverySeconds = Tuning.Deformation.RecoverySeconds;
	const FVector Location = Component->GetComponentLocation();
	Config.PlaneCenterCm = FVector2f((float)Location.X, (float)Location.Y);
	// An axis left at 0 is unbounded, so the rectangle test never rejects grass along it.
	const auto RectHalfExtent = [](double HalfExtentCm) { return HalfExtentCm > 0.0 ? (float)HalfExtentCm : TNumericLimits<float>::Max(); };
	Config.PlaneHalfExtentCm = FVector2f(RectHalfExtent(Component->PlaneHalfExtentCm.X), RectHalfExtent(Component->PlaneHalfExtentCm.Y));
	Config.PlaneZCm = (float)Location.Z;
	// Landscape fields have no plane to compare against, only a height window that follows the camera.
	Config.bHideBelowField = Component->bHideBelowField && !Component->IsLandscapeHeightEnabled();
	Config.HideBelowFieldOffsetCm = FMath::IsFinite(Component->HideBelowFieldOffsetCm) ? Component->HideBelowFieldOffsetCm : 0.0f;
	if (bChunkField)
	{
		SetChunkPlaneRect(ChunkShapes.BoundsCm, Config);
	}
	Config.NumTypes = (uint32)FMath::Clamp(Tuning.GrassTypes.Num(), 1, GridSampleGrassMaxTypes);
	Config.NumAzimuths = (uint32)FMath::Clamp(Tuning.Impostor.AzimuthCount, GridSampleGrassMinAzimuths, GridSampleGrassMaxAzimuths);
	Config.ImpostorDensityScale = Tuning.Impostor.DensityScale;

	float ClipHalfExtentCm = 0.0f;
	float ForcedRingReachCm = 0.0f;
	{
		const FGridSampleGrassQualityLevel QualityLevel = SafeRings.QualitySettings.Resolve(Quality);
		Config.QualityMaxDistanceCm = QualityLevel.MaxDistance;
		Config.QualityShrinkFadeCm = QualityLevel.ShrinkFadeDistance;
		Config.bDrawInMotionPass = QualityLevel.bDrawInMotionPass;
		if (QualityLevel.bOverrideCardFade)
		{
			Config.Tuning.Impostor.OuterFadeCm = QualityLevel.CardFadeDistance;
			Config.Tuning.Impostor.ShrinkFadeCm = QualityLevel.CardFadeDistance;
		}
		// Slots per cell set the placement pitch, so they are a look property, not a tier lever.
		Config.SlotsPerCellAxis = (uint32)FMath::Max(1, FMath::FloorToInt32(FMath::Sqrt((float)Tuning.MaxSlotsPerCell)));
		Config.GridResolution = QualityLevel.ResolveGridResolution(Config.GridResolution);
		// Clamped to the clipmap, which is what actually pulls the far rings in.
		ClipHalfExtentCm = 0.5f * Config.GridResolution * Config.CellSizeCm - 2.0f * Config.CellSizeCm;
		Config.RingBoundaryJitterCm = SafeRings.ResolveBoundaryJitter(Tuning.Lod.RingBoundaryJitterCm, QualityLevel.RingScale, ClipHalfExtentCm);
		float PreviousEnd = 0.0f;
		for (uint32 RingIndex = 0; RingIndex < (uint32)GridSampleGrassMaxRings; ++RingIndex)
		{
			const float Scaled = FMath::Min(Config.RingEndsCm[RingIndex] * QualityLevel.RingScale, ClipHalfExtentCm);
			// The clamp can flatten neighbours together, so re-assert the ordering the shader relies on.
			Config.RingEndsCm[RingIndex] = FMath::Max(Scaled, PreviousEnd);
			PreviousEnd = Config.RingEndsCm[RingIndex];
			ForcedRingReachCm = FMath::Max(ForcedRingReachCm, Config.RingEndsCm[RingIndex] + Config.RingBoundaryJitterCm[RingIndex]);
		}
		const bool bDemoteRings = QualityLevel.bDemoteRings;
		// The console cap stands in for the field's own limit, so the quality level scales the capped value.
		const int32 AuthoredMaxTris = FMath::Min(GridSampleGrassBladeTopology::SnapToPowerOfTwo(Tuning.Lod.MaxBladeTriangles), GridSampleGrassCVars::GetMaxBladeTrianglesAnyThread());
		const int32 EffectiveMaxTris = FMath::Max(1, FMath::FloorToInt32((float)AuthoredMaxTris * QualityLevel.BladeTriangleScale));
		const int32 SimplifyRate = (AuthoredMaxTris > 1) ? FMath::Min(GridSampleGrassBladeTopology::SnapToPowerOfTwo(FMath::Clamp(Tuning.Lod.LodSimplifyRate, 2, GridSampleGrassBladeTopology::MaxTrianglesPerBlade)), AuthoredMaxTris) : 2;
		// Full-detail capture can keep curved blades when the quality tier simplifies them.
		Config.CaptureTrianglesPerBlade = Config.bAnyCardRing && Config.Tuning.Impostor.bCaptureFullDetail ? AuthoredMaxTris : EffectiveMaxTris;
		Config.CaptureBladesPerClump = Config.bAnyCardRing ? Config.Tuning.Impostor.CaptureBladesPerClump : GridSampleGrassBladesPerClumpLod0;
		const int32 LastBladeLod = GridSampleGrassBladeTopology::NumBladeLodLevels(EffectiveMaxTris, SimplifyRate) - 1;
		int32 PreviousRingTriangles = GridSampleGrassBladeTopology::MaxTrianglesPerBlade;
		for (uint32 RingIndex = 0; RingIndex < Config.NumRings; ++RingIndex)
		{
			const EGridSampleGrassRingContent Content = Config.RingContents[RingIndex];
			if (Content == EGridSampleGrassRingContent::ImpostorCards)
			{
				Config.RingTrianglesPerBlade[RingIndex] = 1;
				Config.RingBladesPerClump[RingIndex] = 0;
				RingClumpLods[RingIndex] = 0;
				continue;
			}
			// Written back so the log and the blade step below both read the demoted step.
			const int32 RingLod = RingClumpLods[RingIndex] + (bDemoteRings ? 1 : 0);
			RingClumpLods[RingIndex] = RingLod;
			// Never more detailed than the ring inside it, whatever the chain says.
			const int32 RingTriangles = FMath::Min(GridSampleGrassBladeTopology::TrianglesForLod(EffectiveMaxTris, SimplifyRate, FMath::Min(RingLod, LastBladeLod)), PreviousRingTriangles);
			Config.RingTrianglesPerBlade[RingIndex] = RingTriangles;
			PreviousRingTriangles = RingTriangles;
			// Use the raw step: demotion must still halve blades when the chain has one step.
			const int32 StepBlades = GridSampleGrassDefaultBladesPerClump(Content, RingLod);
			const int32 Blades = (RingAuthoredBlades[RingIndex] > 0) ? RingAuthoredBlades[RingIndex] : StepBlades;
			// Cap blades here too, or the demotion would not lower cost.
			Config.RingBladesPerClump[RingIndex] = bDemoteRings ? FMath::Min(Blades, StepBlades) : Blades;
		}
	}
	ReachCm = GetCoarseRejectCm(Config.RingEndsCm, Config.RingBoundaryJitterCm, Config.NumRings, Tuning.Lod.CoarseRejectMarginCm, Config.CellSizeCm, Config.QualityMaxDistanceCm);

	float MaxBladeHeightCm = 0.0f;
	float MaxClumpExtentCm = 0.0f;
	float CaptureWidthPaddingCm = 0.0f;
	FVector2f CaptureBowReachCm = FVector2f::ZeroVector;
	for (uint32 TypeIndex = 0; TypeIndex < Config.NumTypes; ++TypeIndex)
	{
		FGridSampleGrassTypeDesc Type = Tuning.GrassTypes[TypeIndex];
		// The pair components are authored independently; an inverted pair must not put blades outside the bounds and the capture volume.
		Type.BladeHeightCm = FVector2f(FMath::Min(Type.BladeHeightCm.X, Type.BladeHeightCm.Y), FMath::Max(Type.BladeHeightCm.X, Type.BladeHeightCm.Y));
		Type.BladeWidthCm = FVector2f(FMath::Min(Type.BladeWidthCm.X, Type.BladeWidthCm.Y), FMath::Max(Type.BladeWidthCm.X, Type.BladeWidthCm.Y));
		Type.Advanced.BowLeanFraction = FMath::Clamp(Type.Advanced.BowLeanFraction, 0.0f, 1.0f);
		Type.Advanced.BowHeightFraction = FMath::Clamp(Type.Advanced.BowHeightFraction, 0.1f, 0.95f);
		Config.TypeWeights.Add(Type.Weight);
		Config.Types.Add(Type);
		MaxBladeHeightCm = FMath::Max(MaxBladeHeightCm, Type.BladeHeightCm.Y);
		// Leaning tips reach past the clump radius; both the capture volume and the cull margin need it.
		MaxClumpExtentCm = FMath::Max(MaxClumpExtentCm, Type.ClumpRadiusCm + Type.BladeLeanFraction * Type.BladeHeightCm.Y);
		const float TipWidthScale = Config.CaptureTrianglesPerBlade == 1 ? 1.0f + FMath::Clamp(Type.Advanced.TipWidthFraction, 0.0f, 1.0f) : 1.0f;
		const float CaptureCountScale = 1.0f + (float(GridSampleGrassBladesPerClumpLod0) / Config.CaptureBladesPerClump - 1.0f) * FMath::Clamp(Type.Advanced.WidthCompensation, 0.0f, 1.0f);
		CaptureWidthPaddingCm = FMath::Max(CaptureWidthPaddingCm, 0.5f * Type.BladeWidthCm.Y * TipWidthScale * (Config.Tuning.Impostor.CaptureBladeWidthScale * CaptureCountScale - 1.0f));
		if (Config.bAnyCardRing && Config.CaptureTrianglesPerBlade > 1)
		{
			// A strongly bowed blade swings past its tip part way up, so the capture needs that extra room.
			CaptureBowReachCm = FVector2f::Max(CaptureBowReachCm, FVector2f(GetBowOvershoot(Type.Advanced.BowLeanFraction) * FMath::Abs(Type.BladeLeanFraction), GetBowOvershoot(Type.Advanced.BowHeightFraction)) * Type.BladeHeightCm.Y);
		}
	}
	Config.MaxBladeHeightCm = MaxBladeHeightCm;
	Config.MaxClumpExtentCm = MaxClumpExtentCm;
	// Wider blades need more image height when the capture camera is tilted, with up to a quarter of that height also needed to spread clumps apart.
	const float CaptureHeightPaddingCm = CaptureWidthPaddingCm * FMath::Abs(FMath::Sin(FMath::DegreesToRadians(Tuning.Impostor.CapturePitchDegrees))) * (4.0f / 3.0f);
	Config.CaptureHalfSizeCm = FVector2f(MaxClumpExtentCm + 3.0f + CaptureWidthPaddingCm, MaxBladeHeightCm + 8.0f + CaptureHeightPaddingCm) + CaptureBowReachCm;
	Config.MaxBladeRadiusCm = MaxBladeHeightCm + MaxClumpExtentCm;
	// One aggregate covers FootprintScale^2 clumps, so emit that many fewer.
	{
		float TypeFootprint = 1.0f;
		for (uint32 TypeIndex = 0; TypeIndex < Config.NumTypes; ++TypeIndex)
		{
			TypeFootprint = FMath::Max(TypeFootprint, Config.Types[TypeIndex].Advanced.MergedFootprintScale);
		}
		for (uint32 RingIndex = 0; RingIndex < (uint32)GridSampleGrassMaxRings; ++RingIndex)
		{
			float Footprint = 1.0f;
			if (RingIndex < Config.NumRings && Config.RingContents[RingIndex] == EGridSampleGrassRingContent::MergedClump)
			{
				// The ring's own value wins; 0 means inherit the grass type's.
				Footprint = FMath::Max(Config.RingMergedFootprintOverrides[RingIndex] > 0.0f ? Config.RingMergedFootprintOverrides[RingIndex] : TypeFootprint, 1.0f);
			}
			Config.RingFootprintScales[RingIndex] = Footprint;
			Config.RingPassRateScales[RingIndex] = RingIndex < Config.NumRings ? SafeRings.Rings[RingIndex].ResolveDensityScale(Tuning.DensityScale) / (Footprint * Footprint) : 0.0f;
		}
	}
	// A merged aggregate is wider than a clump, so the cull margin has to grow with it or aggregates pop in at the screen edges.
	{
		// Widest footprint any ring actually uses, so the margin follows the biggest aggregate present.
		float WidestFootprint = 1.0f;
		for (uint32 RingIndex = 0; RingIndex < (uint32)GridSampleGrassMaxRings; ++RingIndex)
		{
			WidestFootprint = FMath::Max(WidestFootprint, Config.RingFootprintScales[RingIndex]);
		}
		if (WidestFootprint > 1.0f)
		{
			float MergedExtentCm = MaxClumpExtentCm;
			for (uint32 TypeIndex = 0; TypeIndex < Config.NumTypes; ++TypeIndex)
			{
				const FGridSampleGrassTypeDesc& Type = Config.Types[TypeIndex];
				MergedExtentCm = FMath::Max(MergedExtentCm, Type.ClumpRadiusCm * WidestFootprint + Type.BladeLeanFraction * Type.BladeHeightCm.Y);
			}
			Config.MaxBladeRadiusCm = MaxBladeHeightCm + MergedExtentCm;
		}
	}

	Config.MaxBladeRadiusCm += CaptureWidthPaddingCm + CaptureHeightPaddingCm;
	const float MaxCardWidthScale = FMath::Max(FMath::Max(Config.RingCardWidthScales.X, Config.RingCardWidthScales.Y), FMath::Max(Config.RingCardWidthScales.Z, Config.RingCardWidthScales.W));
	if (Config.bAnyCardRing)
	{
		// Round the bound up to the packed scale step so enlarged tips survive screen-edge culling.
		const float CardScale = GridSampleGrassRoundUpCardScale(Config.Tuning.Impostor.DistanceScale, GridSampleGrassMaxCardDistanceScale);
		const float MaxScale = FMath::Max(FMath::Abs(Tuning.Lod.InstanceScaleRange.X), FMath::Abs(Tuning.Lod.InstanceScaleRange.Y));
		const float MaxHeightScale = FMath::Max(FMath::Abs(Tuning.Lod.InstanceHeightScaleRange.X), FMath::Abs(Tuning.Lod.InstanceHeightScaleRange.Y));
		const float WidthScale = GridSampleGrassRoundUpCardScale(MaxCardWidthScale, GridSampleGrassMaxCardWidthScale);
		// The card frame reaches half a width above the capture height, and a steep view shows it at full height whatever the height scale.
		const float CardRadiusCm = (Config.CaptureHalfSizeCm.X * WidthScale + (Config.CaptureHalfSizeCm.Y + Config.CaptureHalfSizeCm.X) * FMath::Max(MaxHeightScale, 1.0f)) * MaxScale * CardScale;
		Config.MaxBladeRadiusCm = FMath::Max(Config.MaxBladeRadiusCm, CardRadiusCm + 1.0f);
	}
	for (uint32 RingIndex = 0; RingIndex < Config.NumRings; ++RingIndex)
	{
		const EGridSampleGrassRingContent Content = Config.RingContents[RingIndex];
		const int32 Triangles = Config.RingTrianglesPerBlade[RingIndex];
		const int32 Blades = Config.RingBladesPerClump[RingIndex];
		const float Footprint = Config.RingFootprintScales[RingIndex];
		// Cards use slot 0's hull. Matching full-detail clumps share its capture mesh only when blade widths are unchanged.
		if (Content == EGridSampleGrassRingContent::ImpostorCards || (Content == EGridSampleGrassRingContent::Clump && Triangles == Config.CaptureTrianglesPerBlade && Blades == GridSampleGrassBladesPerClumpLod0 && Config.CaptureBladesPerClump == GridSampleGrassBladesPerClumpLod0 && Config.Tuning.Impostor.CaptureBladeWidthScale == 1.0f))
		{
			RingMeshSlots[RingIndex] = GridSampleGrassMeshSlotCapture;
			continue;
		}
		int32 Slot = GridSampleGrassMeshSlotFirstRing + (int32)RingIndex;
		for (uint32 EarlierRing = 0; EarlierRing < RingIndex; ++EarlierRing)
		{
			if (Config.RingContents[EarlierRing] == Content && Config.RingTrianglesPerBlade[EarlierRing] == Triangles && Config.RingBladesPerClump[EarlierRing] == Blades && Config.RingFootprintScales[EarlierRing] == Footprint)
			{
				Slot = RingMeshSlots[EarlierRing];
				break;
			}
		}
		RingMeshSlots[RingIndex] = Slot;
	}

	UMaterialInterface* BladeMaterial = ValidateGrassMaterial(Component->GetBladeMaterial(), TEXT("Blade"));
	if (bUseHeight)
	{
		Config.MaxBladeRadiusCm = FMath::Max(Config.MaxBladeRadiusCm, Component->GetHeightPlacementRadiusCm());
	}
	UMaterialInterface* ImpostorMaterial = ValidateGrassMaterial(Component->GetImpostorMaterial(), TEXT("Impostor"), /*bRequireMasked=*/ true, /*bRequireGrassAtlasSampler=*/ true);
	BladeMaterialProxy = (BladeMaterial ? BladeMaterial : UMaterial::GetDefaultMaterial(MD_Surface))->GetRenderProxy();
	ImpostorMaterialProxy = (ImpostorMaterial ? ImpostorMaterial : UMaterial::GetDefaultMaterial(MD_Surface))->GetRenderProxy();
	AtlasOpacityMaskClipValue = ImpostorMaterial ? ImpostorMaterial->GetOpacityMaskClipValue() : 1.0f / 3.0f;
	UGridSampleGrassImpostorAtlas* AtlasObject = nullptr;
	if (UGridSampleGrassImpostorAtlas* AtlasRT = Cast<UGridSampleGrassImpostorAtlas>(Component->GetImpostorAtlas()))
	{
		AtlasObject = AtlasRT;
		AtlasTileSizePx = AtlasRT->CaptureSize;
	}
	UTexture2D* SplineMaskObject = nullptr;
	if (UTexture2D* SplineMask = Component->GetSplineCoverageMask())
	{
		SplineMaskObject = SplineMask;
		SplineMaskCenterCm = Component->GetSplineMaskCenterCm();
		SplineMaskHalfExtentCm = Component->GetSplineMaskHalfExtentCm();
		// Clamp fades to the distances stored in the mask, then keep only the shader scales.
		const float FeatherRangeCm = FMath::Max(Component->GetSplineMaskFeatherRangeCm(), 1.0f);
		const float FalloffRangeCm = FMath::Max(Component->GetSplineMaskFalloffRangeCm(), 1.0f);
		SplineEdgeParams = MakeEdgeFadeParams(Tuning, FeatherRangeCm, FalloffRangeCm);
	}
	else if (bChunkField)
	{
		// Wider fades would mean more edge tests per coverage cell.
		constexpr float MaxOutlineFadeCm = 400.0f;
		OutlineFadeRangeCm = FMath::Max(GridSampleGrassExclusion::CoverageRangeCells * Config.CellSizeCm, FMath::Min(FMath::Max(Tuning.CoverageSplineFeatherCm, Tuning.CoverageEdgeFalloffCm), MaxOutlineFadeCm));
		SplineEdgeParams = MakeEdgeFadeParams(Tuning, OutlineFadeRangeCm, OutlineFadeRangeCm);
	}
	// Rings are sorted, so the first card ring starts the card band.
	{
		Config.LastGeoRingEndCm = 0.0f;
		Config.CardBandStartCm = Config.RingEndsCm[Config.NumRings - 1];
		Config.CardBandFarStartCm = Config.RingEndsCm[Config.NumRings - 1];
		Config.FirstCardRing = Config.NumRings;
		bool bSeenFirstCard = false;
		for (uint32 RingIndex = 0; RingIndex < Config.NumRings; ++RingIndex)
		{
			const bool bIsCard = Config.RingContents[RingIndex] == EGridSampleGrassRingContent::ImpostorCards;
			const float RingStart = (RingIndex == 0) ? 0.0f : Config.RingEndsCm[RingIndex - 1];
			if (!bIsCard)
			{
				Config.LastGeoRingEndCm = Config.RingEndsCm[RingIndex];
			}
			else if (!bSeenFirstCard)
			{
				bSeenFirstCard = true;
				Config.FirstCardRing = RingIndex;
				Config.CardBandStartCm = RingStart;
				// Second card ring onwards drives the far ramp; with only one it never engages.
				Config.CardBandFarStartCm = Config.RingEndsCm[RingIndex];
			}
		}
	}
	// Union of both materials: the masked card needs its own relevance or it gets no mesh pass.
	MaterialRelevance = (BladeMaterial ? BladeMaterial : UMaterial::GetDefaultMaterial(MD_Surface))->GetRelevance_Concurrent(GetScene().GetShaderPlatform());
	if (ImpostorMaterial)
	{
		MaterialRelevance |= ImpostorMaterial->GetRelevance_Concurrent(GetScene().GetShaderPlatform());
	}

	// Derived from the post-quality ring ends, so tier scaling needs no capacity heuristic.
	uint32 RingBinCapacities[GridSampleGrassMaxRings] = {};
	{
		GridSampleGrassBinSizing::FRingDemandArgs DemandArgs;
		const float SlotsPerCm = (float)Config.SlotsPerCellAxis / Config.CellSizeCm;
		DemandArgs.SlotsPerCmSqr = SlotsPerCm * SlotsPerCm;
		DemandArgs.MaxCandidateInstances = FMath::Square((uint32)Config.GridResolution * Config.SlotsPerCellAxis);
		DemandArgs.MaxDrawDistanceCm = Config.QualityMaxDistanceCm;
		DemandArgs.ImpostorDensityScale = Config.ImpostorDensityScale;
		DemandArgs.NearBoost = Tuning.Impostor.NearBoost;
		DemandArgs.AzimuthDitherFraction = Tuning.Impostor.AzimuthDitherFraction;
		DemandArgs.NumAzimuths = Config.NumAzimuths;
		// r.GridSampleGrass.ForceRing funnels every slot into ONE ring's bins: the forced index, or its clamp to the last pre-capture ring. Only those need whole-disc demand.
		const int32 ForceRing = GridSampleGrassCVars::GetForceRing();
		const uint32 ForcedPostCapture = (ForceRing >= 0) ? (uint32)FMath::Min(ForceRing, (int32)Config.NumRings - 1) : 0xffffffffu;
		const uint32 ForcedPreCapture = (ForceRing >= 0 && Config.bAnyCardRing) ? (uint32)FMath::Min(ForceRing, FMath::Max((int32)Config.FirstCardRing - 1, 0)) : ForcedPostCapture;
		for (uint32 RingIndex = 0; RingIndex < Config.NumRings; ++RingIndex)
		{
			const bool bSizeForWholeDisc = RingIndex == ForcedPostCapture || RingIndex == ForcedPreCapture;
			DemandArgs.RingStartCm = (bSizeForWholeDisc || RingIndex == 0) ? 0.0f : Config.RingEndsCm[RingIndex - 1];
			DemandArgs.RingEndCm = bSizeForWholeDisc ? ForcedRingReachCm : Config.RingEndsCm[RingIndex];
			DemandArgs.StartJitterCm = (bSizeForWholeDisc || RingIndex == 0) ? 0.0f : Config.RingBoundaryJitterCm[RingIndex - 1];
			DemandArgs.EndJitterCm = bSizeForWholeDisc ? 0.0f : Config.RingBoundaryJitterCm[RingIndex];
			const bool bIsCard = Config.RingContents[RingIndex] == EGridSampleGrassRingContent::ImpostorCards;
			RingBinCapacities[RingIndex] = bIsCard ? GridSampleGrassBinSizing::CardBinCapacity(DemandArgs) : GridSampleGrassBinSizing::GeoBinCapacity(DemandArgs);
			if (bUseHeight && DemandArgs.HasVisibleRange())
			{
				// Grass close to the camera in XY can still end up in a farther ring because of its height.
				// Count every slot inside the outer edge, with an extra cell diagonal for cells that overlap the edge.
				const double Radius = DemandArgs.GetOuterRadiusCm();
				const double CellDiagonal = UE_SQRT_2 * Config.CellSizeCm;
				const double Wedge = bIsCard ? FMath::Clamp((1.0 + DemandArgs.AzimuthDitherFraction) / Config.NumAzimuths, 0.0, 1.0) : 1.0;
				const double Perimeter = 2.0 * UE_PI * Radius * Wedge + (bIsCard ? 2.0 * Radius : 0.0);
				const double Area = UE_PI * Radius * Radius * Wedge + Perimeter * CellDiagonal + UE_PI * CellDiagonal * CellDiagonal;
				double Demand = Area * DemandArgs.SlotsPerCmSqr;
				if (bIsCard)
				{
					// Use the highest card spawn rate, then leave extra room for random variation in the card count.
					constexpr double OverflowSigmas = 4.0;
					const double MeanCards = Demand * GridSampleGrassBinSizing::CardPassRateMax(DemandArgs);
					Demand = MeanCards + OverflowSigmas * FMath::Sqrt(MeanCards) + 1.0;
				}
				const uint32 GridSlots = Config.GridResolution * Config.GridResolution * Config.SlotsPerCellAxis * Config.SlotsPerCellAxis;
				RingBinCapacities[RingIndex] = FMath::Max(RingBinCapacities[RingIndex], (uint32)FMath::Min<int64>(FMath::CeilToInt64(Demand), GridSlots));
			}
		}
	}

	// Ring-major so near rings draw first, roughly front-to-back for Early-Z. Each ring records where its contiguous bin run starts, so the shader needs no per-ring arithmetic.
	uint32 BaseInstance = 0;
	for (uint32 Ring = 0; Ring < Config.NumRings; ++Ring)
	{
		Config.RingBinBases[Ring] = (uint32)BinTable.Num();
		const bool bIsCard = Config.RingContents[Ring] == EGridSampleGrassRingContent::ImpostorCards;
		const uint32 NumAzimuthBins = bIsCard ? Config.NumAzimuths : 1u;
		for (uint32 TypeIndex = 0; TypeIndex < Config.NumTypes; ++TypeIndex)
		{
			for (uint32 Azimuth = 0; Azimuth < NumAzimuthBins; ++Azimuth)
			{
				FGridSampleGrassBinInfo& Bin = BinTable.AddDefaulted_GetRef();
				Bin.BaseInstance = BaseInstance;
				Bin.RingIndex = Ring;
				Bin.TypeIndex = TypeIndex;
				Bin.bIsCard = bIsCard ? 1u : 0u;
				// Every type bin gets the full ring demand: the per-cell type roll gives no hard per-type bound.
				Bin.Capacity = RingBinCapacities[Ring];
				// FVertexInputStream::Offset is 27 bits; a bin starting past 128 MB of records would silently wrap at draw time and fetch other bins' data.
				constexpr uint32 MaxBaseInstance = (1u << 27u) / GridSampleGrassInstanceRecordBytes;
				if (BaseInstance + Bin.Capacity > MaxBaseInstance)
				{
					Bin.Capacity = (BaseInstance < MaxBaseInstance) ? MaxBaseInstance - BaseInstance : 0u;
					UE_LOGF(LogGridSampleGrass, Warning, "Bin %d capacity clamped to %u: instance records past the 27-bit vertex stream offset limit (128 MB) would draw garbage. Reduce reach, ring count or types.", BinTable.Num() - 1, Bin.Capacity);
				}
				if (bIsCard)
				{
					Bin.IndexCount = (uint32)(GridSampleGrassImpostor::NumCardTriangles(Config.Tuning.Impostor.bUseQuadCards) * 3);
					Bin.StartIndex = 0;
					Bin.BaseVertex = (TypeIndex * Config.NumAzimuths + Azimuth) * (uint32)GridSampleGrassImpostor::NumHullVertices;
				}
				else
				{
					Bin.IndexCount = (uint32)(Config.RingBladesPerClump[Ring] * GridSampleGrassBladeTopology::IndicesPerBlade(Config.RingTrianglesPerBlade[Ring]));
				}
				BaseInstance += Bin.Capacity;
			}
		}
	}
	TotalInstanceCapacity = BaseInstance;

#if !UE_BUILD_SHIPPING
	// A clamped or zero-width ring is otherwise silent: it just looks like the grass stops early.
	{
		static const TCHAR* ContentNames[] = { TEXT("Clump"), TEXT("MergedClump"), TEXT("ImpostorCards") };
		// Per BIN, and bins are rings x types x azimuths, so this grows faster than any one knob suggests.
		const double InstanceBufferMB = (double)TotalInstanceCapacity * (double)GridSampleGrassInstanceRecordBytes / (1024.0 * 1024.0);
		UE_LOGF(LogGridSampleGrass, Verbose, "Rings: %u, clipmap reach %.0f cm (GridResolution %d x CellSizeCm %.0f), %d bins, total instance capacity %u (%.1f MB)",
			Config.NumRings, ClipHalfExtentCm, Config.GridResolution, Config.CellSizeCm, BinTable.Num(), TotalInstanceCapacity, InstanceBufferMB);
		for (uint32 RingIndex = 0; RingIndex < Config.NumRings; ++RingIndex)
		{
			const float Start = (RingIndex == 0) ? 0.0f : Config.RingEndsCm[RingIndex - 1];
			const float Width = Config.RingEndsCm[RingIndex] - Start;
			const int32 Triangles = Config.RingTrianglesPerBlade[RingIndex];
			UE_LOGF(LogGridSampleGrass, Verbose, "  ring %u: %.0f-%.0f cm (width %.0f), %ls lod %d, %d blades x %d tris (%d verts), mesh slot %d, bins from %u, capacity %u per bin",
				RingIndex, Start, Config.RingEndsCm[RingIndex], Width,
				ContentNames[FMath::Clamp((int32)Config.RingContents[RingIndex], 0, 2)], RingClumpLods[RingIndex], Config.RingBladesPerClump[RingIndex], Triangles, GridSampleGrassBladeTopology::VertsPerBlade(Triangles), RingMeshSlots[RingIndex], Config.RingBinBases[RingIndex], RingBinCapacities[RingIndex]);
			if (Width <= 1.0f)
			{
				UE_LOGF(LogGridSampleGrass, Warning, "  ring %u has zero width and will draw nothing: its distance was clamped to the clipmap reach of %.0f cm. Raise GridResolution or CellSizeCm.",
					RingIndex, ClipHalfExtentCm);
			}
		}
	}
#endif

	FGridSampleGrassSceneRegistry& Registry = FGridSampleGrassSceneRegistry::Get();
	FGridSampleGrassSceneProxy* Proxy = this;
	ENQUEUE_RENDER_COMMAND(RegisterGridSampleGrassProxy)([&Registry, Proxy,
		AtlasKeepAlive = TStrongObjectPtr<UGridSampleGrassImpostorAtlas>(AtlasObject),
		SplineMaskKeepAlive = TStrongObjectPtr<UTexture2D>(SplineMaskObject)](FRHICommandListImmediate&)
	{
		// Copy RHI handles after queued texture reference init because an earlier game-thread snapshot can cache null.
		Proxy->AtlasTextureReference = AtlasKeepAlive.IsValid() ? AtlasKeepAlive->TextureReference.TextureReferenceRHI : nullptr;
		Proxy->SplineMaskTextureReference = SplineMaskKeepAlive.IsValid() ? SplineMaskKeepAlive->TextureReference.TextureReferenceRHI : nullptr;
		Registry.Register_RenderThread(Proxy);
	});
}

void FGridSampleGrassSceneProxy::SetHeightWindow_Concurrent(const FGridSampleGrassHeightWindow& Window, uint32 Revision)
{
	UTexture* Texture = Window.Texture;
	const FVector4f Transform = Texture ? FVector4f(Window.CenterCm.X, Window.CenterCm.Y, 0.5 / Window.HalfExtentCm.X, 0.5 / Window.HalfExtentCm.Y) : FVector4f::Zero();
	const FVector3f Decode = Texture ? FVector3f(Window.MinWorldZCm, Window.MaxWorldZCm - Window.MinWorldZCm, 1.0f) : FVector3f::ZeroVector;
	UTexture* LodPackedTexture = (Texture && Window.LandscapeLod.IsValid()) ? Window.LandscapeLodPackedTexture : nullptr;
	const FGridSampleGrassLandscapeLodPackedLayout LodLayout = LodPackedTexture ? Window.LandscapeLod : FGridSampleGrassLandscapeLodPackedLayout();
	FTextureResource* HeightResource = Texture ? Texture->GetResource() : nullptr;
	FTextureResource* LodPackedResource = LodPackedTexture ? LodPackedTexture->GetResource() : nullptr;
	ENQUEUE_RENDER_COMMAND(UpdateGridSampleGrassHeight)([this, KeepAlive = TStrongObjectPtr<UTexture>(Texture), KeepLodAlive = TStrongObjectPtr<UTexture>(LodPackedTexture), HeightResource, LodPackedResource, LodLayout, Transform, Decode, Revision](FRHICommandListImmediate&)
	{
		HeightTextureReference = KeepAlive.IsValid() ? KeepAlive->TextureReference.TextureReferenceRHI : nullptr;
		HeightTextureRHI = HeightResource ? HeightResource->TextureRHI : nullptr;
		LandscapeLodPackedTextureRHI = LodPackedResource ? LodPackedResource->TextureRHI : nullptr;
		HeightTransform = Transform;
		HeightDecode = Decode;
		HeightRevision = Revision;
		LandscapeLodPackedTextureReference = KeepLodAlive.IsValid() ? KeepLodAlive->TextureReference.TextureReferenceRHI : nullptr;
		// A new window can put other components under the same tiles, so match tiles to sections again.
		LandscapeLodLayout = LodLayout;
		LandscapeLodSearchedSignature.Reset();
	});
}

void FGridSampleGrassSceneProxy::SetExclusions_GameThread(const GridSampleGrassExclusion::FPackedShapes& Shapes)
{
	ENQUEUE_RENDER_COMMAND(UpdateGridSampleGrassExclusions)([this, NewShapes = Shapes](FRHICommandListImmediate&) mutable
	{
		Exclusions = MoveTemp(NewShapes);
	});
}

void FGridSampleGrassSceneProxy::SetChunkShapes_GameThread(const FGridSampleGrassChunkShapes& Shapes)
{
	// Grass turning away from level sends its first outline while its mask proxy still waits to be replaced.
	if (!bChunkField)
	{
		return;
	}
	ENQUEUE_RENDER_COMMAND(UpdateGridSampleGrassChunks)([this, NewShapes = Shapes](FRHICommandListImmediate&) mutable
	{
		ChunkShapes = MoveTemp(NewShapes);
		SetChunkPlaneRect(ChunkShapes.BoundsCm, Config);
		++ChunkRevision;
	});
}

FGridSampleGrassSceneProxy::~FGridSampleGrassSceneProxy()
{
	FGridSampleGrassSceneRegistry::Get().Unregister_RenderThread(this);
}

SIZE_T FGridSampleGrassSceneProxy::GetTypeHash() const
{
	static size_t UniquePointer;
	return reinterpret_cast<size_t>(&UniquePointer);
}

uint32 FGridSampleGrassSceneProxy::GetMemoryFootprint() const
{
	return sizeof(*this) + GetAllocatedSize();
}

TRefCountPtr<IPooledRenderTarget> FGridSampleGrassSceneProxy::GetDebugTexture(EGridSampleGrassDebugTexture DebugTexture, const FSceneView& View, FVector2f& OutUVOffset) const
{
	OutUVOffset = FVector2f::ZeroVector;
	static const FGridSampleGrassGridmapState NoGridmap;
	const FGridSampleGrassView* GrassView = GrassViews.FindForDraw(View);
	const FGridSampleGrassGridmapState& GridmapState = GrassView ? GrassView->GridmapState : NoGridmap;
	switch (DebugTexture)
	{
	case EGridSampleGrassDebugTexture::Seed:
		if (GridmapState.SeedRT.IsValid())
		{
			// Unwrap the seed window so it lines up with coverage and deformation.
			const FIntPoint Extent = GridmapState.SeedRT->GetDesc().Extent;
			OutUVOffset = FVector2f((float)FMath::WrapExclusive(GridmapState.OriginCell.X, 0, Extent.X) / Extent.X, (float)FMath::WrapExclusive(GridmapState.OriginCell.Y, 0, Extent.Y) / Extent.Y);
		}
		return GridmapState.SeedRT;
	case EGridSampleGrassDebugTexture::Deformation:
		return GridmapState.DeformationRT[GridmapState.DeformationWriteIndex];
	case EGridSampleGrassDebugTexture::ImpostorAtlas:
		return ImpostorState.AtlasRT;
	case EGridSampleGrassDebugTexture::Coverage:
		return GridmapState.bCoverageValid ? GridmapState.CoverageRT[GridmapState.CoverageWriteIndex] : nullptr;
	case EGridSampleGrassDebugTexture::Height:
	{
		FRHITexture* Texture = bUseHeight && HeightTextureReference.IsValid() ? HeightTextureReference->GetReferencedTexture() : nullptr;
		return Texture && Texture != FRHITextureReference::GetDefaultTexture() && HeightTextureRT && HeightTextureRT->GetRHI() == Texture ? HeightTextureRT : nullptr;
	}
	default:
		return nullptr;
	}
}

FPrimitiveViewRelevance FGridSampleGrassSceneProxy::GetViewRelevance(const FSceneView* View) const
{
	FPrimitiveViewRelevance Result;
	Result.bDrawRelevance = IsShown(View) && GridSampleGrassCVars::IsEnabled();
	Result.bDynamicRelevance = true;
	Result.bRenderInMainPass = ShouldRenderInMainPass();
	Result.bShadowRelevance = false;
	MaterialRelevance.SetPrimitiveViewRelevance(Result);
	Result.bVelocityRelevance = Config.bDrawInMotionPass && DrawsVelocity() && Result.bOpaque && Result.bRenderInMainPass;
	return Result;
}

void FGridSampleGrassSceneProxy::CreateRenderThreadResources(FRHICommandListBase& RHICmdList)
{
	const bool bManualVertexFetch = FGridSampleGrassVertexFactory::UsesManualVertexFetch(GetScene().GetShaderPlatform());

	ClumpBuffers.SetNum((int32)Config.NumTypes * GridSampleGrassMeshSlotsPerType);
	for (uint32 TypeIndex = 0; TypeIndex < Config.NumTypes; ++TypeIndex)
	{
		const int32 TypeBase = (int32)TypeIndex * GridSampleGrassMeshSlotsPerType;
		// Always built: the impostor capture reads this clump.
		FGridSampleGrassClumpGeometry Geometry;
		FGridSampleGrassTypeDesc CaptureType = Config.Types[TypeIndex];
		CaptureType.BladeWidthCm *= Config.Tuning.Impostor.CaptureBladeWidthScale;
		// Match the random layout used by live clumps with the same blade count.
		const int32 CaptureLod = Config.CaptureBladesPerClump == GridSampleGrassBladesPerClumpLod0 ? 0 : 1;
		GridSampleGrassClumpMesh::Build(CaptureType, CaptureLod, 1.0f, Config.PlacementSeed, Config.CaptureTrianglesPerBlade, Config.CaptureBladesPerClump, Geometry);
		ClumpBuffers[TypeBase + GridSampleGrassMeshSlotCapture].Create(RHICmdList, TEXT("GridSampleGrass.ClumpCapture"), Geometry, bManualVertexFetch);
		for (uint32 RingIndex = 0; RingIndex < Config.NumRings; ++RingIndex)
		{
			// Only the ring that owns its own slot builds; the others resolved to a slot already filled.
			const int32 Slot = GridSampleGrassMeshSlotFirstRing + (int32)RingIndex;
			if (RingMeshSlots[RingIndex] != Slot)
			{
				continue;
			}
			const bool bMerged = Config.RingContents[RingIndex] == EGridSampleGrassRingContent::MergedClump;
			const int32 Lod = bMerged ? 2 : ((Config.RingBladesPerClump[RingIndex] == GridSampleGrassBladesPerClumpLod0) ? 0 : 1);
			GridSampleGrassClumpMesh::Build(Config.Types[TypeIndex], Lod, Config.RingFootprintScales[RingIndex], Config.PlacementSeed, Config.RingTrianglesPerBlade[RingIndex], Config.RingBladesPerClump[RingIndex], Geometry);
			ClumpBuffers[TypeBase + Slot].Create(RHICmdList, bMerged ? TEXT("GridSampleGrass.MergedClump") : TEXT("GridSampleGrass.Clump"), Geometry, bManualVertexFetch);
		}
	}

	if (Config.bAnyCardRing)
	{
		const int32 NumHullVerts = (int32)(Config.NumTypes * Config.NumAzimuths) * GridSampleGrassImpostor::NumHullVertices;
		TArray<FPackedNormal> Normals;
		Normals.Init(FPackedNormal(FVector3f(0.0f, 0.0f, 1.0f)), NumHullVerts);
		TArray<FColor> Colors;
		Colors.Init(FColor::White, NumHullVerts);
		TArray<uint16> FanIndices;
		const uint16 NumTriangles = (uint16)GridSampleGrassImpostor::NumCardTriangles(Config.Tuning.Impostor.bUseQuadCards);
		for (uint16 Triangle = 0; Triangle < NumTriangles; ++Triangle)
		{
			FanIndices.Add(0);
			FanIndices.Add(Triangle + 2);
			FanIndices.Add(Triangle + 1);
		}
		FanIndices.AddZeroed(3);
		ImpostorNormalBuffer.InitResource(RHICmdList);
		ImpostorColorBuffer.InitResource(RHICmdList);
		ImpostorIndexBuffer.InitResource(RHICmdList);
		HullPositionsWrapper.InitResource(RHICmdList);
		HullUVsWrapper.InitResource(RHICmdList);
		ImpostorNormalBuffer.VertexBufferRHI = UE::RHIResourceUtils::CreateVertexBufferFromArray<FPackedNormal>(RHICmdList, TEXT("GridSampleGrass.ImpostorNormals"), MakeConstArrayView(Normals));
		ImpostorColorBuffer.VertexBufferRHI = UE::RHIResourceUtils::CreateVertexBufferFromArray<FColor>(RHICmdList, TEXT("GridSampleGrass.ImpostorColors"), MakeConstArrayView(Colors));
		ImpostorIndexBuffer.IndexBufferRHI = UE::RHIResourceUtils::CreateIndexBufferFromArray<uint16>(RHICmdList, TEXT("GridSampleGrass.ImpostorFan"), MakeConstArrayView(FanIndices));
	}
}

void FGridSampleGrassSceneProxy::InitGrassView(FRHICommandListBase& RHICmdList, FGridSampleGrassView& GrassView)
{
	GrassView.InstanceBufferWrapper.InitResource(RHICmdList);
	// Base instance must be zero, GLES reserves it, so offsets live in stream offsets.
	for (int32 BinIndex = 0; BinIndex < BinTable.Num(); ++BinIndex)
	{
		const FGridSampleGrassBinInfo& Bin = BinTable[BinIndex];
		// From the bin, never a bin-index threshold: rings can mix contents in any order.
		const bool bImpostorBin = Bin.bIsCard != 0u;

		FGridSampleGrassVertexFactory* VertexFactory = bImpostorBin ? new FGridSampleGrassImpostorVertexFactory(GetScene().GetFeatureLevel()) : new FGridSampleGrassVertexFactory(GetScene().GetFeatureLevel());
		FGridSampleGrassVertexFactory::FDataType Data;
		if (bImpostorBin)
		{
			const uint32 HullVertexOffset = Bin.BaseVertex;
			Data.PositionComponent = FVertexStreamComponent(&HullPositionsWrapper, HullVertexOffset * sizeof(FVector3f), 0, sizeof(FVector3f), VET_Float3);
			Data.NormalComponent = FVertexStreamComponent(&ImpostorNormalBuffer, HullVertexOffset * sizeof(FPackedNormal), 0, sizeof(FPackedNormal), VET_PackedNormal);
			Data.ColorComponent = FVertexStreamComponent(&ImpostorColorBuffer, HullVertexOffset * sizeof(FColor), 0, sizeof(FColor), VET_Color);
			Data.TexCoordComponent = FVertexStreamComponent(&HullUVsWrapper, HullVertexOffset * sizeof(uint32), 0, sizeof(uint32), VET_Half2);
		}
		else
		{
			const FGridSampleGrassClumpBuffers& Buffers = ClumpBuffers[(int32)Bin.TypeIndex * GridSampleGrassMeshSlotsPerType + GetBinMeshSlot(Bin)];
			check(Bin.StartIndex + Bin.IndexCount == Buffers.NumIndices);
			Data.PositionComponent = FVertexStreamComponent(&Buffers.PositionBuffer, 0, sizeof(FVector3f), VET_Float3);
			Data.NormalComponent = FVertexStreamComponent(&Buffers.NormalBuffer, 0, sizeof(FPackedNormal), VET_PackedNormal);
			Data.ColorComponent = FVertexStreamComponent(&Buffers.ColorBuffer, 0, sizeof(FColor), VET_Color);
			Data.TexCoordComponent = FVertexStreamComponent(&Buffers.UVBuffer, 0, sizeof(FVector2DHalf), VET_Half2);
		}
		Data.InstanceBuffer = &GrassView.InstanceBufferWrapper;
		Data.InstanceStreamOffset = Bin.BaseInstance * GridSampleGrassInstanceRecordBytes;
		VertexFactory->SetData(RHICmdList, Data);
		VertexFactory->InitResource(RHICmdList);
		GrassView.VertexFactories.Add(VertexFactory);
	}
}

void FGridSampleGrassSceneProxy::DestroyRenderThreadResources()
{
	GrassViews.Release();
	for (FGridSampleGrassClumpBuffers& Buffers : ClumpBuffers)
	{
		Buffers.Release();
	}
	ClumpBuffers.Empty();
	HullPositionsWrapper.ReleaseResource();
	HullUVsWrapper.ReleaseResource();
	ImpostorNormalBuffer.ReleaseResource();
	ImpostorColorBuffer.ReleaseResource();
	ImpostorIndexBuffer.ReleaseResource();
	ImpostorState.Release();
}

void FGridSampleGrassSceneProxy::GetDynamicMeshElements(const TArray<const FSceneView*>& Views, const FSceneViewFamily& ViewFamily, uint32 VisibilityMap, FMeshElementCollector& Collector) const
{
#if WITH_EDITOR
	if ((IsSelected() || IsHovered()) && ViewFamily.EngineShowFlags.As<FEditorShowFlags>().Selection)
	{
		// The placement rect is world axis-aligned, so component rotation deliberately does not turn it. An unbounded axis has no rect to draw.
		const bool bDrawRect = Config.PlaneHalfExtentCm.GetMax() < TNumericLimits<float>::Max();
		const FVector Center = GetLocalToWorld().GetOrigin();
		const FVector Corners[4] = {
			FVector(Center.X - Config.PlaneHalfExtentCm.X, Center.Y - Config.PlaneHalfExtentCm.Y, Center.Z),
			FVector(Center.X + Config.PlaneHalfExtentCm.X, Center.Y - Config.PlaneHalfExtentCm.Y, Center.Z),
			FVector(Center.X + Config.PlaneHalfExtentCm.X, Center.Y + Config.PlaneHalfExtentCm.Y, Center.Z),
			FVector(Center.X - Config.PlaneHalfExtentCm.X, Center.Y + Config.PlaneHalfExtentCm.Y, Center.Z) };
		const FLinearColor Color = GetSelectionColor(FLinearColor::White, IsSelected(), IsHovered());
		for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
		{
			if ((VisibilityMap & (1 << ViewIndex)) == 0)
			{
				continue;
			}
			FPrimitiveDrawInterface* PDI = Collector.GetPDI(ViewIndex);
			for (int32 Corner = 0; bDrawRect && Corner < 4; ++Corner)
			{
				PDI->DrawLine(Corners[Corner], Corners[(Corner + 1) % 4], Color, SDPG_Foreground);
			}
			// Rings select by 3D distance, so the boundary circle on the plane shrinks as the camera rises.
			const FVector ViewOrigin = Views[ViewIndex]->ViewMatrices.GetViewOrigin();
			const float ViewHeightCm = FMath::Abs((float)ViewOrigin.Z - Config.PlaneZCm);
			const FVector CircleCenter(ViewOrigin.X, ViewOrigin.Y, (double)Config.PlaneZCm);
			// Same palette as the LodTint debug mode: red clump, yellow merged, blue cards.
			static const FLinearColor ContentColors[3] = { FLinearColor(1.0f, 0.08f, 0.08f), FLinearColor(0.9f, 1.0f, 0.05f), FLinearColor(0.2f, 0.5f, 1.0f) };
			for (uint32 RingIndex = 0; RingIndex < Config.NumRings; ++RingIndex)
			{
				const float EndCm = Config.RingEndsCm[RingIndex];
				const float RadiusCm = FMath::Sqrt(FMath::Max(EndCm * EndCm - ViewHeightCm * ViewHeightCm, 0.0f));
				if (RadiusCm <= 1.0f)
				{
					continue;
				}
				const FLinearColor RingColor = ContentColors[FMath::Clamp((int32)Config.RingContents[RingIndex], 0, 2)];
				DrawCircle(PDI, CircleCenter, FVector::XAxisVector, FVector::YAxisVector, RingColor, (double)RadiusCm, 64, SDPG_Foreground);
			}
		}
	}
#endif

	if (!GridSampleGrassCVars::IsEnabled())
	{
		return;
	}
	const FMaterialRenderProxy* FallbackProxy = UMaterial::GetDefaultMaterial(MD_Surface)->GetRenderProxy();
	const FMaterialRenderProxy* GeoMaterialProxy = BladeMaterialProxy ? BladeMaterialProxy : FallbackProxy;
	const FMaterialRenderProxy* ImpMaterialProxy = ImpostorMaterialProxy ? ImpostorMaterialProxy : FallbackProxy;
	const bool bHullBuffersReady = HullPositionsWrapper.VertexBufferRHI.IsValid() && HullUVsWrapper.VertexBufferRHI.IsValid();
	const bool bAtlasCurrent = ImpostorState.AtlasRT.IsValid() && AtlasTextureReference.IsValid() && ImpostorState.AtlasRT->GetRHI() == AtlasTextureReference->GetReferencedTexture();
	const bool bImpostorsReady = ImpostorState.bValid && bHullBuffersReady && bAtlasCurrent;
	const bool bAllowDebugViewmodes = AllowDebugViewmodes();
	const FMaterialRenderProxy* WireframeMaterialProxy = nullptr;

	for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
	{
		if ((VisibilityMap & (1 << ViewIndex)) == 0)
		{
			continue;
		}
		// Null when the field is out of this view's reach, so nothing is drawn.
		const FGridSampleGrassView* GrassView = GrassViews.FindForDraw(*Views[ViewIndex]);
		if (!GrassView || !GrassView->InstancePooled.IsValid())
		{
			continue;
		}
		// Captures draw the main view's grass, so one under the field needs its own test. Planar reflections keep the grass, their mirrored camera sits under the field it reflects.
		const FSceneView& DrawView = *Views[ViewIndex];
		if ((DrawView.bIsSceneCapture || DrawView.bIsReflectionCapture) && !DrawView.bIsPlanarReflection && IsBelowField(DrawView.ViewMatrices.GetViewOrigin()))
		{
			continue;
		}
		// Per view, not the family: one call can span families with different show flags.
		const bool bWireframe = bAllowDebugViewmodes && Views[ViewIndex]->Family->EngineShowFlags.As<FPrimitiveShowFlags>().Wireframe;
		if (bWireframe && !WireframeMaterialProxy && GEngine->WireframeMaterial)
		{
			FColoredMaterialRenderProxy* ColoredProxy = new FColoredMaterialRenderProxy(GEngine->WireframeMaterial->GetRenderProxy(), GetSelectionColor(GetWireframeColor(), IsSelected(), IsHovered(), false));
			Collector.RegisterOneFrameMaterialProxy(ColoredProxy);
			WireframeMaterialProxy = ColoredProxy;
		}
		const bool bSubstituteWireframe = bWireframe && WireframeMaterialProxy != nullptr;
		const FMaterialRenderProxy* ViewGeoMaterialProxy = bSubstituteWireframe ? WireframeMaterialProxy : GeoMaterialProxy;
		const FMaterialRenderProxy* ViewImpMaterialProxy = bSubstituteWireframe ? WireframeMaterialProxy : ImpMaterialProxy;
		for (int32 BinIndex = 0; BinIndex < BinTable.Num(); ++BinIndex)
		{
			const FGridSampleGrassBinInfo& Bin = BinTable[BinIndex];
			const bool bImpostorBin = Bin.bIsCard != 0u;
			if (Bin.Capacity == 0u || (bImpostorBin && !bImpostorsReady))
			{
				continue;
			}
			const FGridSampleGrassClumpBuffers& Buffers = ClumpBuffers[(int32)Bin.TypeIndex * GridSampleGrassMeshSlotsPerType + GetBinMeshSlot(Bin)];

			FMeshBatch& Mesh = Collector.AllocateMesh();
			Mesh.VertexFactory = &GrassView->VertexFactories[BinIndex];
			Mesh.MaterialRenderProxy = bImpostorBin ? ViewImpMaterialProxy : ViewGeoMaterialProxy;
			Mesh.Type = PT_TriangleList;
			Mesh.DepthPriorityGroup = SDPG_World;
			Mesh.bWireframe = bWireframe;
			Mesh.bCanApplyViewModeOverrides = false;
			Mesh.CastShadow = false;
			Mesh.bUseForDepthPass = true;
			// Thin cards: render both faces.
			Mesh.bDisableBackfaceCulling = true;

			FMeshBatchElement& BatchElement = Mesh.Elements[0];
			BatchElement.IndexBuffer = bImpostorBin ? &ImpostorIndexBuffer : &Buffers.IndexBuffer;
			BatchElement.PrimitiveUniformBuffer = GetUniformBuffer();
			BatchElement.FirstIndex = 0;
			BatchElement.NumPrimitives = 0; // Must be 0 to enable IndirectArgsBuffer.
			BatchElement.IndirectArgsBuffer = GrassView->ArgsPooled->GetRHI();
			BatchElement.IndirectArgsOffset = (uint32)BinIndex * GridSampleGrassIndirectArgsDwords * sizeof(uint32);
			BatchElement.MinVertexIndex = 0;
			// Stream offsets are already bin-relative, so the vertex range is too.
			BatchElement.MaxVertexIndex = bImpostorBin ? (uint32)(GridSampleGrassImpostor::NumHullVertices - 1) : (Buffers.NumVertices > 0 ? Buffers.NumVertices - 1 : 0);

			Collector.AddMesh(ViewIndex, Mesh);
		}
	}
}

bool FGridSampleGrassSceneProxy::IsInReach(const FVector& ViewOrigin) const
{
	const FVector2D ViewXY(ViewOrigin);
	const double ReachSqr = FMath::Square((double)ReachCm);
	// Expansion keeps cells up to half a cell outside the rectangle, so pad by that.
	const FVector2D PaddingCm(0.5 * Config.CellSizeCm);
	const auto IsBoxInReach = [&ViewXY, &PaddingCm, ReachSqr](const FVector2D& MinCm, const FVector2D& MaxCm)
	{
		return FBox2D(MinCm, MaxCm).ExpandBy(PaddingCm).ComputeSquaredDistanceToPoint(ViewXY) <= ReachSqr;
	};
	if (!bChunkField)
	{
		const FVector2D CenterCm(Config.PlaneCenterCm);
		return IsBoxInReach(CenterCm - FVector2D(Config.PlaneHalfExtentCm), CenterCm + FVector2D(Config.PlaneHalfExtentCm));
	}
	return ChunkShapes.Outlines.Shapes.ContainsByPredicate([&IsBoxInReach](const GridSampleGrassExclusion::FPackedShape& Shape) { return IsBoxInReach(FVector2D(Shape.BoundsMinCm), FVector2D(Shape.BoundsMaxCm)); });
}

bool FGridSampleGrassSceneProxy::IsBelowField(const FVector& ViewOrigin) const
{
	if (!Config.bHideBelowField)
	{
		return false;
	}
	// The render origin, the same camera position a material sees, which orthographic views move along their view direction.
	const float ViewZCm = (float)ViewOrigin.Z - Config.HideBelowFieldOffsetCm;
	if (!bChunkField)
	{
		return ViewZCm < Config.PlaneZCm;
	}
	// The patch nearest the camera decides, measured at the closest point of its outline so a slope never extends past its own edge.
	const FVector2f ViewXYCm((float)ViewOrigin.X, (float)ViewOrigin.Y);
	const int32 NumPatches = FMath::Min(ChunkShapes.Planes.Num(), ChunkShapes.Outlines.Shapes.Num());
	float NearestDistanceSqr = TNumericLimits<float>::Max();
	float SurfaceZCm = TNumericLimits<float>::Max();
	for (int32 Index = 0; Index < NumPatches; ++Index)
	{
		const GridSampleGrassExclusion::FPackedShape& Shape = ChunkShapes.Outlines.Shapes[Index];
		// An outline is never nearer than its bounds, so a patch whose bounds are already farther is skipped without walking its edges.
		if (FVector2f::DistSquared(FBox2f(Shape.BoundsMinCm, Shape.BoundsMaxCm).GetClosestPointTo(ViewXYCm), ViewXYCm) > NearestDistanceSqr)
		{
			continue;
		}
		const FVector2f ClosestCm = ChunkShapes.Outlines.GetClosestPointCm(Index, ViewXYCm);
		const float DistanceSqr = FVector2f::DistSquared(ClosestCm, ViewXYCm);
		const float HeightCm = ChunkShapes.Planes[Index].GetHeightCm(ClosestCm);
		// Patches equally near, such as one the camera is over, keep the lowest so the camera must be under all of them.
		if (DistanceSqr < NearestDistanceSqr || (DistanceSqr == NearestDistanceSqr && HeightCm < SurfaceZCm))
		{
			NearestDistanceSqr = DistanceSqr;
			SurfaceZCm = HeightCm;
		}
	}
	return NumPatches > 0 && ViewZCm < SurfaceZCm;
}

float FGridSampleGrassSceneProxy::UpdateDynamicDensityScale(FGridSampleGrassView& GrassView, const FSceneView& View)
{
	const FGridSampleGrassDynamicDensityTuning& Tuning = Config.Tuning.DynamicDensity;
	if (!Tuning.bEnabled)
	{
		GrassView.SmoothedDynamicDensityScale = 1.0f;
		GrassView.SmoothedViewSpeedCmPerSec = 0.0f;
		GrassView.LastDynamicDensityTimeSeconds = -1.0;
		return GrassView.SmoothedDynamicDensityScale;
	}

	const FVector ViewOrigin = View.ViewMatrices.GetViewOrigin();
	// Use the view's clock so render-thread scheduling and world time dilation do not change the measured speed.
	const double NowSeconds = View.Family->Time.GetRealTimeSeconds();
	const double DeltaSeconds = NowSeconds - GrassView.LastDynamicDensityTimeSeconds;
	const bool bHasPreviousSample = GrassView.LastDynamicDensityTimeSeconds >= 0.0;
	const FVector PreviousViewOrigin = GrassView.LastDynamicDensityViewOrigin;
	GrassView.LastDynamicDensityViewOrigin = ViewOrigin;
	GrassView.LastDynamicDensityTimeSeconds = NowSeconds;
	const double InstantSpeedCmPerSec = bHasPreviousSample && DeltaSeconds > 0.0 ? FVector::Dist(ViewOrigin, PreviousViewOrigin) / DeltaSeconds : 0.0;
	if (!bHasPreviousSample || View.bCameraCut || DeltaSeconds < 0.0 || InstantSpeedCmPerSec > (double)Tuning.FullSpeed * 4.0)
	{
		// A new shot must not inherit thinning or speed from the previous camera position.
		GrassView.SmoothedDynamicDensityScale = 1.0f;
		GrassView.SmoothedViewSpeedCmPerSec = 0.0f;
		return GrassView.SmoothedDynamicDensityScale;
	}
	if (DeltaSeconds <= 0.0)
	{
		return GrassView.SmoothedDynamicDensityScale;
	}
	// Keep acceleration smooth, but do not carry the old speed through braking.
	const float PreviousSpeedCmPerSec = GrassView.SmoothedViewSpeedCmPerSec;
	const float SmoothingAlpha = 1.0f - FMath::Exp(-(float)DeltaSeconds / Tuning.SpeedSmoothingSeconds);
	GrassView.SmoothedViewSpeedCmPerSec = FMath::Min((float)InstantSpeedCmPerSec, FMath::Lerp(PreviousSpeedCmPerSec, (float)InstantSpeedCmPerSec, SmoothingAlpha));
	// Start restoring grass ahead of the slowdown, while camera motion still hides the change.
	const double DecelerationCmPerSecSquared = FMath::Max(PreviousSpeedCmPerSec - GrassView.SmoothedViewSpeedCmPerSec, 0.0f) / DeltaSeconds;
	const double RecoverySpeedCmPerSec = FMath::Max(GrassView.SmoothedViewSpeedCmPerSec - DecelerationCmPerSecSquared * Tuning.RampUpSeconds, 0.0);
	const auto DensityForSpeed = [&Tuning](double SpeedCmPerSec)
	{
		const float SpeedRange = Tuning.FullSpeed - Tuning.StartSpeed;
		const float SpeedAlpha = SpeedRange > 0.0f ? (float)FMath::Clamp((SpeedCmPerSec - Tuning.StartSpeed) / SpeedRange, 0.0, 1.0) : (SpeedCmPerSec > Tuning.StartSpeed ? 1.0f : 0.0f);
		return FMath::Lerp(1.0f, Tuning.MinDensityScale, SpeedAlpha);
	};
	const float TargetDensityScale = DensityForSpeed(RecoverySpeedCmPerSec);
	float RecoverySeconds = Tuning.RampUpSeconds;
	if (DecelerationCmPerSecSquared > 0.0)
	{
		// Leave some moving frames for temporal AA to settle after grass returns.
		const float SecondsToStartSpeed = (float)(FMath::Max(InstantSpeedCmPerSec - Tuning.StartSpeed, 0.0) / DecelerationCmPerSecSquared);
		RecoverySeconds = FMath::Min(RecoverySeconds, 0.5f * SecondsToStartSpeed);
	}
	const float RampSeconds = TargetDensityScale < GrassView.SmoothedDynamicDensityScale ? Tuning.RampDownSeconds : RecoverySeconds;
	GrassView.SmoothedDynamicDensityScale = RampSeconds > 0.0f
		? FMath::FInterpConstantTo(GrassView.SmoothedDynamicDensityScale, TargetDensityScale, (float)DeltaSeconds, (1.0f - Tuning.MinDensityScale) / RampSeconds)
		: TargetDensityScale;
	// Finish recovery by Start Speed, while camera motion still hides the change.
	GrassView.SmoothedDynamicDensityScale = FMath::Max(GrassView.SmoothedDynamicDensityScale, DensityForSpeed(InstantSpeedCmPerSec));
	return FMath::Clamp(GrassView.SmoothedDynamicDensityScale, Tuning.MinDensityScale, 1.0f);
}

namespace
{
	/** Frees a far-away view's instance buffers and gridmaps. The atlas stays, recapturing it costs more. */
	void ReleaseOutOfReachResources(FGridSampleGrassView& GrassView)
	{
		GrassView.InstancePooled.SafeRelease();
		GrassView.ArgsPooled.SafeRelease();
		GrassView.InstanceBufferWrapper.VertexBufferRHI.SafeRelease();
		// These also hold on to the instance buffer.
		GrassView.FetchInstanceSRV.SafeRelease();
		for (FGridSampleGrassVertexFactory& VertexFactory : GrassView.VertexFactories)
		{
			VertexFactory.SetFetchUniformBuffer(TUniformBufferRef<FGridSampleGrassManualFetchVFUniformParameters>());
		}
		GrassView.GridmapState.Release();
		GrassView.HeightCache = FGridSampleGrassHeightCache();
	}

	// Landscape sections change LOD as the camera moves. A hundredth of a LOD barely moves the grass, so drift that small keeps the old heights.
	constexpr float LandscapeLodReuseTolerance = 0.01f;

	// Shapes whose coverage reach touches a grid window, hashed in any order, so changes elsewhere in a large field leave it unchanged.
	uint32 HashExclusionsNearWindow(const GridSampleGrassExclusion::FPackedShapes& Exclusions, const FIntPoint& OriginCell, float CellSizeCm, int32 GridResolution, float MinCoverageRangeCm)
	{
		// Same reach as the shape selection, which preset fields widen for their fades.
		const float ReachCm = FMath::Max(GridSampleGrassExclusion::CoverageRangeCells * CellSizeCm, MinCoverageRangeCm);
		const FVector2f WindowMinCm(OriginCell.X * CellSizeCm, OriginCell.Y * CellSizeCm);
		const FBox2f Window(WindowMinCm, WindowMinCm + FVector2f(GridResolution * CellSizeCm));
		uint32 Hash = 0;
		for (const GridSampleGrassExclusion::FPackedShape& Shape : Exclusions.Shapes)
		{
			const FVector2f ShapeReachCm(Shape.EdgeOffsetCm + ReachCm);
			if (FBox2f(Shape.BoundsMinCm - ShapeReachCm, Shape.BoundsMaxCm + ShapeReachCm).Intersect(Window))
			{
				Hash += FCrc::MemCrc32(Exclusions.VerticesCm.GetData() + Shape.VertexOffset, Shape.VertexCount * sizeof(FVector2f), GetTypeHash(Shape.EdgeOffsetCm));
			}
		}
		return Hash;
	}

	bool IsLandscapeLodTableNear(TConstArrayView<float> Table, TConstArrayView<float> Previous)
	{
		if (Table.Num() != Previous.Num())
		{
			return false;
		}
		for (int32 Index = 0; Index < Table.Num(); ++Index)
		{
			if (!FMath::IsNearlyEqual(Table[Index], Previous[Index], LandscapeLodReuseTolerance))
			{
				return false;
			}
		}
		return true;
	}
}

void FGridSampleGrassSceneProxy::UpdateLandscapeLodTable(const FSceneView& View, const FIntPoint& WindowTexels)
{
	const FGridSampleGrassLandscapeLodPackedLayout& Layout = LandscapeLodLayout;
	// An empty table keeps the full-detail heights, so a failed match costs nothing per expansion.
	LandscapeLodTable.Reset();
	const TMap<uint32, FLandscapeRenderSystem*>& RenderSystems = FLandscapeSceneViewExtension::GetLandscapeRenderSystems();
	// Each Landscape's key goes into the signature, so one streaming out while another of the same size streams in still triggers a search.
	uint32 SectionsSignature = 0;
	for (const TPair<uint32, FLandscapeRenderSystem*>& Pair : RenderSystems)
	{
		if (Pair.Value && Pair.Value->Scene == &GetScene())
		{
			SectionsSignature += HashCombine(Pair.Key, (uint32)Pair.Value->RegisteredCount);
		}
	}
	if (!LandscapeLodSearchedSignature.IsSet() || *LandscapeLodSearchedSignature != SectionsSignature)
	{
		LandscapeLodSearchedSignature = SectionsSignature;
		LandscapeLodSystems.Reset();
		// LOD groups renumber sections, so match one section per render system to its tile by position. That system numbers the rest in order.
		const double SpacingCm = 1.0 / (WindowTexels.X * (double)HeightTransform.Z);
		const double TileCm = Layout.ComponentSizeQuads * SpacingCm;
		const FVector2D OriginCm = FVector2D(HeightTransform.X, HeightTransform.Y) + (FVector2D(Layout.WindowTexelOrigin) - FVector2D(WindowTexels - FIntPoint(1, 1)) * 0.5) * SpacingCm;
		// A section's centre has to land on a tile centre, not just near one.
		constexpr double CenterToleranceTiles = 0.01;
		for (const TPair<uint32, FLandscapeRenderSystem*>& Pair : RenderSystems)
		{
			if (!Pair.Value || Pair.Value->Scene != &GetScene())
			{
				continue;
			}
			for (const FLandscapeSectionInfo* Section : Pair.Value->SectionInfos)
			{
				if (!Section)
				{
					continue;
				}
				FVector Center;
				FVector XVector;
				FVector YVector;
				Section->GetSectionCenterAndVectors(Center, XVector, YVector);
				const FVector2D TileF = (FVector2D(Center) - OriginCm) / TileCm - FVector2D(0.5, 0.5);
				const FIntPoint Tile(FMath::RoundToInt32(TileF.X), FMath::RoundToInt32(TileF.Y));
				if (Tile.X >= 0 && Tile.Y >= 0 && Tile.X < Layout.NumTiles.X && Tile.Y < Layout.NumTiles.Y && FVector2D::Distance(TileF, FVector2D(Tile)) <= CenterToleranceTiles)
				{
					LandscapeLodSystems.Emplace(Pair.Key, Section->RenderCoord - Tile);
					break;
				}
			}
		}
	}
	TArray<TPair<FLandscapeRenderSystem*, FIntPoint>, TInlineAllocator<2>> Systems;
	for (const TPair<uint32, FIntPoint>& System : LandscapeLodSystems)
	{
		if (FLandscapeRenderSystem* const* RenderSystem = RenderSystems.Find(System.Key))
		{
			Systems.Emplace(*RenderSystem, System.Value);
		}
	}
	if (Systems.IsEmpty())
	{
		return;
	}
	// Missing sections read as LOD 0, like the Landscape's own per-view LOD data.
	LandscapeLodTable.SetNumZeroed(Layout.NumTiles.X * Layout.NumTiles.Y);
	for (int32 Y = 0; Y < Layout.NumTiles.Y; ++Y)
	{
		for (int32 X = 0; X < Layout.NumTiles.X; ++X)
		{
			for (const TPair<FLandscapeRenderSystem*, FIntPoint>& System : Systems)
			{
				if (const FLandscapeSectionInfo* Section = System.Key->GetSectionInfo(System.Value + FIntPoint(X, Y)))
				{
					// The section's own LOD functions, so this matches the Landscape for every setting, cvar and override. A heightmap with its finest mips streamed out draws coarser.
					LandscapeLodTable[Y * Layout.NumTiles.X + X] = FMath::Max(Section->ComputeLODBias(), Section->ComputeLODForView(View));
					break;
				}
			}
		}
	}
}

void FGridSampleGrassSceneProxy::AddComputePasses_RenderThread(FRDGBuilder& GraphBuilder, const FSceneView& View, TConstArrayView<FGridSampleGrassInteractor> Interactors, float DeltaSeconds)
{
	RDG_RHI_EVENT_SCOPE_STAT(GraphBuilder, GridSampleGrassCompute, GridSampleGrassCompute);
	// Zero-range setups have no instance storage to expand into.
	if (TotalInstanceCapacity == 0)
	{
		return;
	}
	// The proxy registers before its render resources exist, and a view's vertex factories need the clump meshes.
	if (ClumpBuffers.IsEmpty())
	{
		return;
	}
	const uint64 FrameNumber = (uint64)View.Family->FrameNumber;
	FGridSampleGrassView& GrassView = GrassViews.FindOrAdd(View, FrameNumber);
	if (!GrassView.InstanceBufferWrapper.IsInitialized())
	{
		InitGrassView(GraphBuilder.RHICmdList, GrassView);
	}
	// Once per frame for each view, the decay must not double-tick.
	if (GrassView.LastUpdateFrame == FrameNumber)
	{
		return;
	}
	GrassView.LastUpdateFrame = FrameNumber;

	const FVector ViewOrigin = View.ViewMatrices.GetViewOrigin();
	const double NowSeconds = FPlatformTime::Seconds();
	// Out of reach or under the field, skip all compute and draws, and free the memory if the camera stays away. Captures borrow this view's grass, so they draw none meanwhile.
	if ((bChunkField && ChunkShapes.IsEmpty()) || (GridSampleGrassCVars::IsSkipOutOfReachEnabled() && !IsInReach(ViewOrigin)) || IsBelowField(ViewOrigin))
	{
		constexpr double OutOfReachReleaseSeconds = 2.0;
		if (!GrassView.bOutOfReach)
		{
			GrassView.bOutOfReach = true;
			GrassView.OutOfReachSinceSeconds = NowSeconds;
			// Bent grass doesn't recover while away, so expand again when the camera comes back.
			GrassView.LastExpandViewOrigin = FVector(TNumericLimits<double>::Max());
		}
		else if (NowSeconds - GrassView.OutOfReachSinceSeconds >= OutOfReachReleaseSeconds && (GrassView.InstancePooled.IsValid() || GrassView.GridmapState.bResourcesValid))
		{
			ReleaseOutOfReachResources(GrassView);
		}
		return;
	}
	GrassView.bOutOfReach = false;

	// Resolve through stable texture references so initialization lag never captures into the fallback texture.
	auto ResolveTexture = [](const FTextureReferenceRHIRef& Reference, FRHITexture* Fallback) -> FTextureRHIRef
	{
		FRHITexture* Texture = Reference.IsValid() ? Reference->GetReferencedTexture() : nullptr;
		return (Texture && Texture != FRHITextureReference::GetDefaultTexture()) ? Texture : Fallback;
	};
	const bool bLandscapeHeight = bUseHeight && !bChunkPlanes;
	const FTextureRHIRef AtlasTexture = ResolveTexture(AtlasTextureReference, nullptr);
	const FTextureRHIRef HeightTexture = bLandscapeHeight ? ResolveTexture(HeightTextureReference, HeightTextureRHI) : nullptr;
	FRHITexture* ResolvedHeightTexture = HeightTexture ? HeightTexture.GetReference() : GBlackTexture->TextureRHI.GetReference();
	const bool bHeightTextureChanged = !HeightTextureRT || HeightTextureRT->GetRHI() != ResolvedHeightTexture;
	const bool bHeightChanged = bLandscapeHeight && (HeightRevision != GrassView.LastExpandHeightRevision || GrassView.LastExpandHeightTexture.GetReference() != ResolvedHeightTexture);
	const FTextureRHIRef LodPackedTexture = (HeightTexture && LandscapeLodLayout.IsValid()) ? ResolveTexture(LandscapeLodPackedTextureReference, LandscapeLodPackedTextureRHI) : nullptr;
	if (LodPackedTexture)
	{
		UpdateLandscapeLodTable(View, HeightTexture->GetSizeXY());
	}
	else
	{
		LandscapeLodTable.Reset();
	}
	const bool bLandscapeLodChanged = !IsLandscapeLodTableNear(LandscapeLodTable, GrassView.LastExpandLandscapeLodTable);
	bool bAtlasChanged = false;
#if WITH_EDITOR
	// Preview switches can replace FTextureResources after recreating the scene.
	bAtlasChanged = ImpostorState.AtlasRT.IsValid() && ImpostorState.AtlasRT->GetRHI() != AtlasTexture.GetReference();
	if (bAtlasChanged)
	{
		ImpostorState.Release();
		HullPositionsWrapper.VertexBufferRHI.SafeRelease();
		HullUVsWrapper.VertexBufferRHI.SafeRelease();
	}
#endif
	const bool bNeedsAtlasCapture = Config.bAnyCardRing && AtlasTexture.IsValid() && !ImpostorState.bValid;

	const EGridSampleGrassDebugMode DebugMode = GridSampleGrassCVars::GetDebugMode();
	GrassView.DeformationDeltaAccum += DeltaSeconds;

	bool bInteractorsQuiet = Interactors.Num() == LastInteractorPositions.Num();
	for (int32 Index = 0; bInteractorsQuiet && Index < Interactors.Num(); ++Index)
	{
		bInteractorsQuiet = FVector2f::Distance(Interactors[Index].PositionCm, LastInteractorPositions[Index]) < 5.0f;
	}
	if (!bInteractorsQuiet)
	{
		LastInteractorPositions.Reset(Interactors.Num());
		for (const FGridSampleGrassInteractor& Interactor : Interactors)
		{
			LastInteractorPositions.Add(Interactor.PositionCm);
		}
		LastDeformationActivitySeconds = NowSeconds;
	}
	// Feeds the settle check too, or a long recovery stops ticking part way up.
	const float RecoveryOverride = GridSampleGrassCVars::GetDeformationRecoverySecondsOverride();
	const float EffectiveRecoverySeconds = (RecoveryOverride > 0.0f) ? RecoveryOverride : Config.RecoverySeconds;
	const bool bDeformationSettled = (NowSeconds - LastDeformationActivitySeconds) > (double)EffectiveRecoverySeconds + 1.0;

	// A card ring cannot emit before its atlas exists, read again after the capture.
	auto ResolveNumTotalRings = [this]()
	{
		return (!Config.bAnyCardRing || ImpostorState.bValid) ? Config.NumRings : FMath::Min(Config.NumRings, Config.FirstCardRing);
	};

	// Both inputs quiet means the compute is skipped; the ring count must match what was expanded.
	const int32 ForceRing = GridSampleGrassCVars::GetForceRing();
	const int32 ForceType = GridSampleGrassCVars::GetForceType();
	const float GlobalDensityScale = GridSampleGrassCVars::GetDensityScale();
	const float DynamicDensityScale = UpdateDynamicDensityScale(GrassView, View);
	const float DensityScale = FMath::Clamp(GlobalDensityScale * DynamicDensityScale, 0.0f, 1.0f);
	// Ignore sub-percent ramp changes, but always finish restoring density or turning it off.
	const bool bDensityStateUnchanged = (DynamicDensityScale == 1.0f || DensityScale == 0.0f)
		? DensityScale == GrassView.LastExpandDensityScale
		: FMath::IsNearlyEqual(DensityScale, GrassView.LastExpandDensityScale, 0.01f);
	const bool bForceGridmapUpdate = GridSampleGrassCVars::IsGridmapUpdateForced();
	const bool bCVarStateUnchanged = ForceRing == GrassView.LastExpandForceRing && ForceType == GrassView.LastExpandForceType && bDensityStateUnchanged;
	// Only shapes near the last window matter, so a prop moving elsewhere in a large field keeps the seed, coverage and instances.
	const bool bExclusionsChanged = HashExclusionsNearWindow(Exclusions, GrassView.LastExpandOriginCell, Config.CellSizeCm, Config.GridResolution, OutlineFadeRangeCm) != GrassView.LastExpandExclusionHash;
	const bool bChunksChanged = ChunkRevision != GrassView.LastExpandChunkRevision;
	const bool bReuseAllowed = !DebugModeForcesExpansion(DebugMode) && !bForceGridmapUpdate && !bAtlasChanged && !bNeedsAtlasCapture && !bHeightChanged && !bLandscapeLodChanged && !bExclusionsChanged && !bChunksChanged && bCVarStateUnchanged;
	const uint32 NumCullPlanes = (DebugMode == EGridSampleGrassDebugMode::DisableCull) ? 0 : (uint32)FMath::Min(View.ViewFrustum.Planes.Num(), (int32)UE_ARRAY_COUNT(GrassView.LastExpandCullPlanes));
	// Instances are only kept inside the frustum they were expanded for, so any cull plane change at a still camera, even an orthographic zoom, has to expand again.
	bool bFrustumStatic = NumCullPlanes == GrassView.LastExpandNumCullPlanes;
	for (uint32 PlaneIndex = 0; bFrustumStatic && PlaneIndex < NumCullPlanes; ++PlaneIndex)
	{
		const FPlane& Plane = View.ViewFrustum.Planes[PlaneIndex];
		const FPlane& LastPlane = GrassView.LastExpandCullPlanes[PlaneIndex];
		bFrustumStatic = FVector::DotProduct(Plane, LastPlane) > 0.99966 && FMath::Abs(Plane.W - LastPlane.W) < 10.0;
	}
	const bool bCameraStatic = bFrustumStatic && FVector::Dist(ViewOrigin, GrassView.LastExpandViewOrigin) < 10.0;
	const EShaderPlatform ShaderPlatform = View.GetShaderPlatform();
	const bool bManualVertexFetch = FGridSampleGrassVertexFactory::UsesManualVertexFetch(ShaderPlatform);
	if (bCameraStatic && bDeformationSettled && bReuseAllowed && GrassView.LastExpandRings == ResolveNumTotalRings() && GrassView.InstancePooled.IsValid() && GrassView.GridmapState.bResourcesValid)
	{
		BindGrassView(GraphBuilder, GrassView, DebugMode, bManualVertexFetch);
		return;
	}

	GridSampleGrassGridmap::FUpdateArgs GridArgs;
	GridArgs.ShaderPlatform = ShaderPlatform;
	GridArgs.NewOriginCell = FIntPoint(FMath::FloorToInt32(ViewOrigin.X / Config.CellSizeCm) - Config.GridResolution / 2, FMath::FloorToInt32(ViewOrigin.Y / Config.CellSizeCm) - Config.GridResolution / 2);
	GridArgs.CellSizeCm = Config.CellSizeCm;
	GridArgs.GridResolution = Config.GridResolution;
	GridArgs.PlacementSeed = Config.PlacementSeed;
	GridArgs.RecoverySeconds = EffectiveRecoverySeconds;
	GridArgs.BaseStrength = Config.Tuning.Deformation.BaseStrength;
	GridArgs.SpeedStrengthScale = Config.Tuning.Deformation.SpeedStrengthScale;
	GridArgs.TypeWeights = Config.TypeWeights;
	GridArgs.Interactors = Interactors;
	const bool bDeformationEnabled = GridSampleGrassCVars::IsDeformationEnabled();
	GridArgs.bTickDeformation = bDeformationEnabled && (bForceGridmapUpdate || (!bDeformationSettled && (View.Family->FrameNumber & 1) == 0));
	GridArgs.bForceSeedRegen = bForceGridmapUpdate || bExclusionsChanged || bChunksChanged;
	GridArgs.Exclusions = &Exclusions;
	GridArgs.Chunks = bChunkField ? &ChunkShapes : nullptr;
	GridArgs.MinCoverageRangeCm = OutlineFadeRangeCm;
	GridArgs.bDeformationNeutral = !bDeformationEnabled || (Interactors.Num() == 0 && bDeformationSettled);
	// Hold the decay clock until the step clears the 16F write-back quantum, or a long recovery rounds away each tick and the dent never heals. Stamps keep their normal cadence.
	constexpr float MinDecayStep = 1.0f / 1024.0f;
	const bool bDecayStepUsable = GrassView.DeformationDeltaAccum >= MinDecayStep * EffectiveRecoverySeconds;
	GridArgs.DeltaSeconds = bDecayStepUsable ? GrassView.DeformationDeltaAccum : 0.0f;
	const GridSampleGrassGridmap::FUpdateOutputs GridOutputs = GridSampleGrassGridmap::AddUpdatePasses(GraphBuilder, GrassView.GridmapState, GridArgs);
	if (GridOutputs.bConsumedDeltaSeconds && bDecayStepUsable)
	{
		GrassView.DeformationDeltaAccum = 0.0f;
	}

	// No card ring means no atlas, no dilate and no hull fit: the whole capture chain is skipped.
	if (bNeedsAtlasCapture && ClumpBuffers.Num() > 0)
	{
		if (!ImpostorState.AtlasRT.IsValid())
		{
			ImpostorState.AtlasRT = CreateRenderTarget(AtlasTexture, TEXT("GridSampleGrass.ImpostorAtlas"));
		}
		FRDGTextureRef Atlas = GraphBuilder.RegisterExternalTexture(ImpostorState.AtlasRT);

		TArray<const FGridSampleGrassClumpBuffers*, TInlineAllocator<8>> TypeMeshes;
		for (uint32 TypeIndex = 0; TypeIndex < Config.NumTypes; ++TypeIndex)
		{
			TypeMeshes.Add(&ClumpBuffers[(int32)TypeIndex * GridSampleGrassMeshSlotsPerType + GridSampleGrassMeshSlotCapture]);
		}
		GridSampleGrassImpostor::FCaptureArgs CaptureArgs;
		CaptureArgs.ShaderPlatform = ShaderPlatform;
		CaptureArgs.TypeMeshes = TypeMeshes;
		CaptureArgs.NumAzimuths = (int32)Config.NumAzimuths;
		CaptureArgs.CapturePitchDegrees = Config.Tuning.Impostor.CapturePitchDegrees;
		CaptureArgs.LocalHalfSizeCm = Config.CaptureHalfSizeCm;
		CaptureArgs.NumCaptureClumps = Config.Tuning.Impostor.CaptureClumpsPerTile;
		CaptureArgs.bUseQuadCards = Config.Tuning.Impostor.bUseQuadCards;
		CaptureArgs.ClumpSpreadCm = Config.Tuning.Impostor.CaptureClumpSpread * Config.MaxClumpExtentCm;
		CaptureArgs.TileSizePx = AtlasTileSizePx;
		CaptureArgs.OpacityMaskClipValue = AtlasOpacityMaskClipValue;
		GridSampleGrassImpostor::AddCapturePasses(GraphBuilder, ImpostorState, CaptureArgs, Atlas);
	}

	GridSampleGrassExpansion::FConfig ExpandConfig;
	ExpandConfig.ShaderPlatform = ShaderPlatform;
	ExpandConfig.GridOriginCell = GridArgs.NewOriginCell;
	ExpandConfig.GridResolution = Config.GridResolution;
	ExpandConfig.CellSizeCm = Config.CellSizeCm;
	ExpandConfig.SlotsPerCellAxis = Config.SlotsPerCellAxis;
	ExpandConfig.SplineMask = SplineMaskTextureReference.GetReference();
	ExpandConfig.SplineMaskCenterCm = SplineMaskCenterCm;
	ExpandConfig.SplineMaskHalfExtentCm = SplineMaskHalfExtentCm;
	ExpandConfig.SplineEdgeParams = SplineEdgeParams;
	ExpandConfig.bOutlineFade = bChunkField && (SplineEdgeParams.X > 0.0f || SplineEdgeParams.Y > 0.0f);
	ExpandConfig.RingBoundaryJitterCm = Config.RingBoundaryJitterCm;
	ExpandConfig.GeoHandoffStartFraction = Config.Tuning.Lod.GeoHandoffStartFraction;
	ExpandConfig.GeoShrinkFadeCm = Config.QualityShrinkFadeCm;
	ExpandConfig.CellDensityToScale = Config.Tuning.Lod.CellDensityToScale;
	ExpandConfig.CoarseRejectMarginCm = Config.Tuning.Lod.CoarseRejectMarginCm;
	ExpandConfig.ImpostorNearBoost = Config.Tuning.Impostor.NearBoost;
	ExpandConfig.ImpostorNearRampCm = Config.Tuning.Impostor.NearRampCm;
	ExpandConfig.ImpostorFarFactor = Config.Tuning.Impostor.FarFactor;
	ExpandConfig.ImpostorFarRampCm = Config.Tuning.Impostor.FarRampCm;
	ExpandConfig.CardNearRampStartCm = Config.Tuning.Impostor.NearRampStartCm;
	ExpandConfig.CardDistanceScale = Config.Tuning.Impostor.DistanceScale;
	ExpandConfig.CardDistanceScaleStartCm = Config.Tuning.Impostor.DistanceScaleStartCm;
	ExpandConfig.CardDistanceScaleEndCm = Config.Tuning.Impostor.DistanceScaleEndCm;
	ExpandConfig.ImpostorNearScaleBoost = Config.Tuning.Impostor.NearScaleBoost;
	ExpandConfig.ImpostorFarScaleBoost = Config.Tuning.Impostor.FarScaleBoost;
	ExpandConfig.ImpostorOuterFadeCm = Config.Tuning.Impostor.OuterFadeCm;
	ExpandConfig.ImpostorShrinkFadeCm = Config.Tuning.Impostor.ShrinkFadeCm;
	ExpandConfig.AzimuthDitherFraction = Config.Tuning.Impostor.AzimuthDitherFraction;
	ExpandConfig.CardYawJitter = Config.Tuning.Impostor.CardYawJitter;
	ExpandConfig.PlacementSeed = Config.PlacementSeed;
	ExpandConfig.NumTypes = Config.NumTypes;
	ExpandConfig.RingContents = FUintVector4((uint32)Config.RingContents[0], (uint32)Config.RingContents[1], (uint32)Config.RingContents[2], (uint32)Config.RingContents[3]);
	ExpandConfig.RingBinBases = FUintVector4(Config.RingBinBases[0], Config.RingBinBases[1], Config.RingBinBases[2], Config.RingBinBases[3]);
	ExpandConfig.LastGeoRingEndCm = Config.LastGeoRingEndCm;
	ExpandConfig.CardBandStartCm = Config.CardBandStartCm;
	ExpandConfig.CardBandFarStartCm = Config.CardBandFarStartCm;
	// After the capture, so a card ring starts emitting on the same frame its atlas appears.
	ExpandConfig.NumTotalRings = ResolveNumTotalRings();
	// Keep geometry dense when the distance cap removes cards or their atlas is not ready.
	ExpandConfig.GeoHandoffMinPassRate = Config.bAnyCardRing && ExpandConfig.NumTotalRings > Config.FirstCardRing ? Config.Tuning.Lod.GeoHandoffMinPassRate : 1.0f;
	ExpandConfig.RingCardWidthScales = Config.RingCardWidthScales;
	ExpandConfig.RingPassRateScales = FVector4f(Config.RingPassRateScales[0], Config.RingPassRateScales[1], Config.RingPassRateScales[2], Config.RingPassRateScales[3]);
	ExpandConfig.NumAzimuths = Config.NumAzimuths;
	ExpandConfig.ForceRing = ForceRing;
	ExpandConfig.ForceType = ForceType;
	ExpandConfig.ImpostorDensityScale = Config.ImpostorDensityScale;
	ExpandConfig.RingEndsCm = Config.RingEndsCm;
	ExpandConfig.ViewPositionCm = FVector2f((float)ViewOrigin.X, (float)ViewOrigin.Y);
	ExpandConfig.ViewHeightCm = bUseHeight ? (float)ViewOrigin.Z : (float)ViewOrigin.Z - Config.PlaneZCm;
	ExpandConfig.bOrthographicView = !View.IsPerspectiveProjection();
	const FVector3f ToView = -FVector3f(View.GetViewDirection());
	// Looking straight down leaves no ground direction, any fixed one keeps the cards consistent.
	ExpandConfig.OrthographicToView = FVector3f(FMath::Abs(ToView.X) + FMath::Abs(ToView.Y) > UE_KINDA_SMALL_NUMBER ? ToView.X : 1.0f, ToView.Y, ToView.Z);
	ExpandConfig.PlaneCenterCm = Config.PlaneCenterCm;
	ExpandConfig.PlaneHalfExtentCm = Config.PlaneHalfExtentCm;
	ExpandConfig.PlaneZCm = Config.PlaneZCm;
	ExpandConfig.bUseHeight = bUseHeight;
	if (bChunkPlanes)
	{
		ExpandConfig.ChunkPlanes = ChunkShapes.Planes;
		// The cell cull needs the full height range of all grass actors.
		ExpandConfig.HeightDecode = FVector3f((float)ChunkShapes.BoundsCm.Min.Z, (float)(ChunkShapes.BoundsCm.Max.Z - ChunkShapes.BoundsCm.Min.Z), 1.0f);
	}
	else if (bUseHeight)
	{
		if (bHeightTextureChanged)
		{
			HeightTextureRT = CreateRenderTarget(ResolvedHeightTexture, TEXT("GridSampleGrass.Height"));
		}
		ExpandConfig.HeightTexture = HeightTextureRT;
		ExpandConfig.HeightTransform = HeightTransform;
		ExpandConfig.HeightRevision = HeightRevision;
		ExpandConfig.HeightCache = &GrassView.HeightCache;
		ExpandConfig.HeightDecode = HeightDecode;
		ExpandConfig.HeightDecode.Z *= HeightTexture.IsValid() ? 1.0f : 0.0f;
		if (LodPackedTexture && !LandscapeLodTable.IsEmpty())
		{
			if (!LandscapeLodPackedRT || LandscapeLodPackedRT->GetRHI() != LodPackedTexture.GetReference())
			{
				LandscapeLodPackedRT = CreateRenderTarget(LodPackedTexture.GetReference(), TEXT("GridSampleGrass.LandscapeLodPacked"));
			}
			ExpandConfig.LandscapeLodPacked = LandscapeLodPackedRT;
			ExpandConfig.LandscapeLodTable = LandscapeLodTable;
			ExpandConfig.LandscapeLodLayout = LandscapeLodLayout;
		}
	}
	ExpandConfig.DensityScale = DensityScale;
	ExpandConfig.MaxDrawDistanceCm = Config.QualityMaxDistanceCm;
	ExpandConfig.MaxBladeRadiusCm = Config.MaxBladeRadiusCm;
	ExpandConfig.BinTable = BinTable;

	// The view's own culling frustum. Scene captures borrow the first view's grass, so they only see what survived its cull.
	for (uint32 PlaneIndex = 0; PlaneIndex < NumCullPlanes; ++PlaneIndex)
	{
		const FPlane& Plane = View.ViewFrustum.Planes[PlaneIndex];
		ExpandConfig.FrustumPlanes[PlaneIndex] = FVector4f((float)Plane.X, (float)Plane.Y, (float)Plane.Z, (float)Plane.W);
		GrassView.LastExpandCullPlanes[PlaneIndex] = Plane;
	}
	ExpandConfig.NumFrustumPlanes = NumCullPlanes;

	ExpandConfig.bUseDeformationMap = GridOutputs.bDeformationValid;
	const GridSampleGrassExpansion::FOutputs Outputs = GridSampleGrassExpansion::AddExpansionPasses(GraphBuilder, GridOutputs.SeedTexture, GridOutputs.DeformationTexture, GridOutputs.CoverageTexture, ExpandConfig, TotalInstanceCapacity);

	GrassView.LastExpandViewOrigin = ViewOrigin;
	GrassView.LastExpandNumCullPlanes = NumCullPlanes;
	GrassView.LastExpandOriginCell = GridArgs.NewOriginCell;
	GrassView.LastExpandRings = ExpandConfig.NumTotalRings;
	GrassView.LastExpandForceRing = ForceRing;
	GrassView.LastExpandForceType = ForceType;
	GrassView.LastExpandDensityScale = DensityScale;
	GrassView.LastExpandHeightRevision = HeightRevision;
	GrassView.LastExpandHeightTexture = ResolvedHeightTexture;
	GrassView.LastExpandLandscapeLodTable = LandscapeLodTable;
	GrassView.LastExpandExclusionHash = HashExclusionsNearWindow(Exclusions, GridArgs.NewOriginCell, Config.CellSizeCm, Config.GridResolution, OutlineFadeRangeCm);
	GrassView.LastExpandChunkRevision = ChunkRevision;

	GrassView.InstancePooled = GraphBuilder.ConvertToExternalBuffer(Outputs.InstanceBuffer);
	GrassView.ArgsPooled = GraphBuilder.ConvertToExternalBuffer(Outputs.IndirectArgsBuffer);
	const ERHIAccess InstanceAccess = bManualVertexFetch ? ERHIAccess::SRVGraphicsNonPixel : ERHIAccess::VertexOrIndexBuffer;
	GraphBuilder.UseExternalAccessMode(Outputs.InstanceBuffer, InstanceAccess);
	GraphBuilder.UseExternalAccessMode(Outputs.IndirectArgsBuffer, ERHIAccess::IndirectArgs);

	BindGrassView(GraphBuilder, GrassView, DebugMode, bManualVertexFetch);
}

void FGridSampleGrassSceneProxy::BindGrassView(FRDGBuilder& GraphBuilder, FGridSampleGrassView& GrassView, EGridSampleGrassDebugMode DebugMode, bool bManualVertexFetch)
{
	// Reused instances still need this, another view may have recaptured the shared hulls since.
	GrassView.InstanceBufferWrapper.VertexBufferRHI = GrassView.InstancePooled->GetRHI();
	if (ImpostorState.bValid)
	{
		HullPositionsWrapper.VertexBufferRHI = ImpostorState.HullPositionsPooled->GetRHI();
		HullUVsWrapper.VertexBufferRHI = ImpostorState.HullUVsPooled->GetRHI();
	}
	UpdateFrameUniformBuffers(GrassView, GrassView.LastExpandOriginCell, DebugMode);
	if (bManualVertexFetch)
	{
		UpdateManualFetchBuffers(GraphBuilder, GrassView);
	}
}

void FGridSampleGrassSceneProxy::UpdateFrameUniformBuffers(FGridSampleGrassView& GrassView, FIntPoint OriginCell, EGridSampleGrassDebugMode DebugMode)
{
	FGridSampleGrassVFUniformParameters UniformParameters;
	// Terrain instances store world Z and plane instances store 0. The vertex factory adds the plane Z set here.
	UniformParameters.ClipmapOriginExtent = FVector4f(OriginCell.X * Config.CellSizeCm, OriginCell.Y * Config.CellSizeCm, Config.GridResolution * Config.CellSizeCm, bUseHeight ? 0.0f : Config.PlaneZCm);
	const FGridSampleGrassDeformationTuning& Deformation = Config.Tuning.Deformation;
	const float DeformationScale = FMath::Max(GridSampleGrassCVars::GetDeformationScale(), 0.0f);
	UniformParameters.BladeParams = FVector4f(Config.MaxBladeHeightCm, Deformation.BendReach * DeformationScale, Deformation.HeightLoss * DeformationScale, Config.Tuning.ClumpTintVariation);
	UniformParameters.ScaleParams = FVector4f(Config.Tuning.Lod.InstanceScaleRange.X, Config.Tuning.Lod.InstanceScaleRange.Y, Config.Tuning.Lod.InstanceHeightScaleRange.X, Config.Tuning.Lod.InstanceHeightScaleRange.Y);
	UniformParameters.DebugParams = FVector4f(0.0f, 0.0f, 0.0f, 0.0f);
	GrassView.FrameUniformBuffer = TUniformBufferRef<FGridSampleGrassVFUniformParameters>::CreateUniformBufferImmediate(UniformParameters, UniformBuffer_MultiFrame);

	// Only the LOD tint needs per-bin buffers, since its color comes from the bin's ring content.
	const bool bLodTint = DebugMode == EGridSampleGrassDebugMode::LodTint;
	for (int32 BinIndex = 0; BinIndex < GrassView.VertexFactories.Num(); ++BinIndex)
	{
		if (!bLodTint)
		{
			GrassView.VertexFactories[BinIndex].SetUniformBuffer(GrassView.FrameUniformBuffer);
			continue;
		}

		const uint32 RingIndex = BinTable.IsValidIndex(BinIndex) ? BinTable[BinIndex].RingIndex : 0u;
		// By content, not ring index. Blue is overdriven: the card material has a blue-free atlas.
		const FVector3f ContentTints[3] = {
			FVector3f(1.0f, 0.08f, 0.08f),		// Clump: red
			FVector3f(0.9f, 1.00f, 0.05f),		// MergedClump: yellow
			FVector3f(0.4f, 0.80f, 16.0f) };	// ImpostorCards: blue
		const int32 ContentIndex = (int32)Config.RingContents[FMath::Min(RingIndex, (uint32)GridSampleGrassMaxRings - 1u)];
		// Dim with distance so two rings sharing a content still read apart.
		const FVector3f Tint = ContentTints[FMath::Clamp(ContentIndex, 0, 2)] * (1.0f - 0.2f * (float)FMath::Min(RingIndex, (uint32)GridSampleGrassMaxRings - 1u));
		UniformParameters.DebugParams = FVector4f(1.0f, Tint.X, Tint.Y, Tint.Z);
		GrassView.VertexFactories[BinIndex].SetUniformBuffer(TUniformBufferRef<FGridSampleGrassVFUniformParameters>::CreateUniformBufferImmediate(UniformParameters, UniformBuffer_MultiFrame));
	}
}

void FGridSampleGrassSceneProxy::UpdateManualFetchBuffers(FRDGBuilder& GraphBuilder, FGridSampleGrassView& GrassView)
{
	const bool bInstanceUnchanged = GrassView.FetchInstanceSRV && GrassView.FetchInstanceSRV->GetBuffer() == GrassView.InstancePooled->GetRHI();
	const FBufferRHIRef HullPositions = ImpostorState.bValid ? ImpostorState.HullPositionsPooled->GetRHI() : nullptr;
	const FBufferRHIRef HullUVs = ImpostorState.bValid ? ImpostorState.HullUVsPooled->GetRHI() : nullptr;
	if (bInstanceUnchanged && GrassView.FetchHullPositionBuffer == HullPositions && GrassView.FetchHullUVBuffer == HullUVs)
	{
		return;
	}
	if (!bInstanceUnchanged)
	{
		// The pooled view cache forces raw views; manual fetch uses a typed uint4 view.
		GrassView.FetchInstanceSRV = GraphBuilder.RHICmdList.CreateShaderResourceView(GrassView.InstancePooled->GetRHI(), FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(PF_R32G32B32A32_UINT));
	}
	GrassView.FetchHullPositionBuffer = HullPositions;
	GrassView.FetchHullUVBuffer = HullUVs;
	FGridSampleGrassManualFetchVFUniformParameters Parameters;
	Parameters.Instances = GrassView.FetchInstanceSRV;
	for (int32 BinIndex = 0; BinIndex < GrassView.VertexFactories.Num(); ++BinIndex)
	{
		const FGridSampleGrassBinInfo& Bin = BinTable[BinIndex];
		if (Bin.Capacity == 0u || (Bin.bIsCard && !ImpostorState.bValid))
		{
			continue;
		}
		const FGridSampleGrassClumpBuffers& Buffers = ClumpBuffers[(int32)Bin.TypeIndex * GridSampleGrassMeshSlotsPerType + GetBinMeshSlot(Bin)];
		Parameters.InstanceOffset = Bin.BaseInstance;
		Parameters.VertexOffset = Bin.BaseVertex;
		Parameters.Positions = Bin.bIsCard ? ImpostorState.HullPositionsPooled->GetOrCreateSRV(GraphBuilder.RHICmdList, FRHIBufferSRVCreateInfo(PF_R32_FLOAT)) : Buffers.PositionBuffer.ShaderResourceViewRHI.GetReference();
		Parameters.UVs = Bin.bIsCard ? ImpostorState.HullUVsPooled->GetOrCreateSRV(GraphBuilder.RHICmdList, FRHIBufferSRVCreateInfo(PF_R32_UINT)) : Buffers.UVBuffer.ShaderResourceViewRHI.GetReference();
		Parameters.Normals = Bin.bIsCard ? GNullColorVertexBuffer.VertexBufferSRV : Buffers.NormalBuffer.ShaderResourceViewRHI;
		Parameters.Colors = Bin.bIsCard ? GNullColorVertexBuffer.VertexBufferSRV : Buffers.ColorBuffer.ShaderResourceViewRHI;
		GrassView.VertexFactories[BinIndex].SetFetchUniformBuffer(TUniformBufferRef<FGridSampleGrassManualFetchVFUniformParameters>::CreateUniformBufferImmediate(Parameters, UniformBuffer_MultiFrame));
	}
}

namespace GridSampleGrassGridmap
{

// Cap the shapes per window. One tile's list can hold all of them, so this also bounds the work per cell on mobile.
using GridSampleGrassExclusion::MaxCoverageShapes;
using GridSampleGrassExclusion::MaxCoverageVertices;

FUpdateOutputs AddUpdatePasses(FRDGBuilder& GraphBuilder, FGridSampleGrassGridmapState& State, const FUpdateArgs& Args)
{
	const FIntPoint Extent(Args.GridResolution, Args.GridResolution);
	const bool bCreate = !State.bResourcesValid || !State.SeedRT.IsValid() || State.SeedRT->GetDesc().Extent != Extent;

	const FRDGTextureDesc TextureDesc = FRDGTextureDesc::Create2D(Extent, PF_R8G8B8A8, FClearValueBinding::Black, TexCreate_ShaderResource | TexCreate_UAV);
	// 16F, not unorm8: a long RecoverySeconds makes the per-tick decay smaller than 1/255, which rounds away on write-back and the dent never recovers.
	const FRDGTextureDesc DeformationDesc = FRDGTextureDesc::Create2D(Extent, PF_FloatRGBA, FClearValueBinding::Black, TexCreate_ShaderResource | TexCreate_UAV);

	FRDGTextureRef SeedTexture = nullptr;
	FRDGTextureRef DeformationPrev = nullptr;
	FRDGTextureRef DeformationNext = nullptr;
	FIntPoint OriginDelta = FIntPoint::ZeroValue;

	// Allocated lazily then kept, so a field with no interactors never pays and one with them settles.
	const bool bDeformationAllocated = State.DeformationRT[0].IsValid() && State.DeformationRT[0]->GetDesc().Extent == Extent && State.DeformationRT[0]->GetDesc().Format == DeformationDesc.Format;
	const bool bCreateDeformation = !Args.bDeformationNeutral && !bDeformationAllocated;

	if (bCreate)
	{
		SeedTexture = GraphBuilder.CreateTexture(TextureDesc, TEXT("GridSampleGrass.Seed"));
		State.SeedRT = GraphBuilder.ConvertToExternalTexture(SeedTexture);
		State.bResourcesValid = true;
	}
	else
	{
		SeedTexture = GraphBuilder.RegisterExternalTexture(State.SeedRT, TEXT("GridSampleGrass.Seed"));
		OriginDelta = Args.NewOriginCell - State.OriginCell;
	}

	if (bCreateDeformation)
	{
		DeformationPrev = GraphBuilder.CreateTexture(DeformationDesc, TEXT("GridSampleGrass.Deformation0"));
		DeformationNext = GraphBuilder.CreateTexture(DeformationDesc, TEXT("GridSampleGrass.Deformation1"));
		// 0.5 biased XY = "no bend", zero strength.
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(DeformationPrev), FVector4f(0.5f, 0.5f, 0.0f, 0.0f));
		State.DeformationRT[0] = GraphBuilder.ConvertToExternalTexture(DeformationPrev);
		State.DeformationRT[1] = GraphBuilder.ConvertToExternalTexture(DeformationNext);
		State.DeformationWriteIndex = 0;
	}
	// Neutral covers both a decayed map and the CVar being off, and neither has to be scrolled or sampled.
	else if (bDeformationAllocated && !Args.bDeformationNeutral)
	{
		DeformationPrev = GraphBuilder.RegisterExternalTexture(State.DeformationRT[State.DeformationWriteIndex], TEXT("GridSampleGrass.DeformationPrev"));
		DeformationNext = GraphBuilder.RegisterExternalTexture(State.DeformationRT[1 - State.DeformationWriteIndex], TEXT("GridSampleGrass.DeformationNext"));
	}

	const bool bSeedDirty = bCreate || (State.OriginCell != Args.NewOriginCell) || Args.bForceSeedRegen;
	FRDGTextureRef CoverageTexture = nullptr;
	if (bSeedDirty)
	{
		// Pick the shapes close enough to affect cells in this window.
		const float CoverageRangeCm = FMath::Max(GridSampleGrassExclusion::CoverageRangeCells * Args.CellSizeCm, Args.MinCoverageRangeCm);
		const FVector2f WindowMinCm(Args.NewOriginCell.X * Args.CellSizeCm, Args.NewOriginCell.Y * Args.CellSizeCm);
		const FBox2f Window(WindowMinCm, WindowMinCm + FVector2f(Args.GridResolution * Args.CellSizeCm));
		bool bOverBudget = false;
		int32 BudgetShapes = MaxCoverageShapes;
		int32 BudgetVertices = MaxCoverageVertices;
		const auto SelectShapes = [&](const GridSampleGrassExclusion::FPackedShapes& Source, bool bChunks, TArray<int32>& OutIndices)
		{
			TArray<TPair<float, int32>> Overlapping;
			int32 OverlappingVertices = 0;
			for (int32 ShapeIndex = 0; ShapeIndex < Source.Shapes.Num(); ++ShapeIndex)
			{
				const GridSampleGrassExclusion::FPackedShape& Shape = Source.Shapes[ShapeIndex];
				const FVector2f ReachCm(Shape.EdgeOffsetCm + CoverageRangeCm);
				const FBox2f Reach(Shape.BoundsMinCm - ReachCm, Shape.BoundsMaxCm + ReachCm);
				if (Reach.Intersect(Window))
				{
					Overlapping.Emplace(Reach.ComputeSquaredDistanceToPoint(Window.GetCenter()), ShapeIndex);
					OverlappingVertices += (int32)Shape.VertexCount;
				}
			}
			// If the shapes exceed the budget, keep those with bounds closest to the window centre first.
			if (Overlapping.Num() > BudgetShapes || OverlappingVertices > BudgetVertices)
			{
				bOverBudget = true;
				Overlapping.Sort([](const TPair<float, int32>& A, const TPair<float, int32>& B) { return A.Key < B.Key; });
				UE_CLOGF(!State.bCoverageBudgetWarned, LogGridSampleGrass, Warning, "Grass coverage window holds %d %s shapes with %d vertices, only %d shapes or %d vertices are applied, prioritizing bounds nearest the window centre. %s", Overlapping.Num(), bChunks ? "grass actor" : "exclusion", OverlappingVertices, BudgetShapes, BudgetVertices, bChunks ? "Merge small grass actors into larger ones." : "Remove exclusion components or split large instanced props.");
				State.bCoverageBudgetWarned = true;
			}
			for (const TPair<float, int32>& Entry : Overlapping)
			{
				if (OutIndices.Num() >= BudgetShapes)
				{
					break;
				}
				const int32 VertexCount = (int32)Source.Shapes[Entry.Value].VertexCount;
				if (VertexCount > BudgetVertices)
				{
					continue;
				}
				BudgetVertices -= VertexCount;
				OutIndices.Add(Entry.Value);
			}
			BudgetShapes -= OutIndices.Num();
		};
		// Grass actors pick first. A dropped actor leaves a bare hole, a dropped exclusion only leaves grass under a prop.
		TArray<int32> InclusionIndices;
		if (Args.Chunks)
		{
			// Keep a quarter of the budget for exclusions, so props still clear grass in crowded areas.
			const bool bReserveForExclusions = Args.Exclusions && !Args.Exclusions->Shapes.IsEmpty();
			const int32 ReservedShapes = bReserveForExclusions ? GridSampleGrassExclusion::ReservedExclusionShapes : 0;
			const int32 ReservedVertices = bReserveForExclusions ? GridSampleGrassExclusion::ReservedExclusionVertices : 0;
			BudgetShapes -= ReservedShapes;
			BudgetVertices -= ReservedVertices;
			SelectShapes(Args.Chunks->Outlines, true, InclusionIndices);
			BudgetShapes += ReservedShapes;
			BudgetVertices += ReservedVertices;
		}
		TArray<int32> ShapeIndices;
		if (Args.Exclusions)
		{
			SelectShapes(*Args.Exclusions, false, ShapeIndices);
		}
		// Preset fields always write coverage, so cells with no grass actor get cleared.
		const bool bExclusionCoverage = !ShapeIndices.IsEmpty();
		const bool bCoverage = bExclusionCoverage || Args.Chunks != nullptr;

		FGridSampleGrassSeedCS::FParameters* Parameters = GraphBuilder.AllocParameters<FGridSampleGrassSeedCS::FParameters>();
		Parameters->SeedTexture = GraphBuilder.CreateUAV(SeedTexture);
		Parameters->SeedOriginOffset = FIntPoint(FMath::WrapExclusive(Args.NewOriginCell.X, 0, Args.GridResolution), FMath::WrapExclusive(Args.NewOriginCell.Y, 0, Args.GridResolution));
		Parameters->GridOriginCell = Args.NewOriginCell;
		Parameters->GridResolution = Args.GridResolution;
		Parameters->PlacementSeed = Args.PlacementSeed;

		const int32 NumTypes = FMath::Clamp(Args.TypeWeights.Num(), 1, 8);
		Parameters->NumGrassTypes = (uint32)NumTypes;
		float TotalWeight = 0.0f;
		for (int32 Index = 0; Index < NumTypes; ++Index)
		{
			TotalWeight += FMath::Max(Args.TypeWeights.IsValidIndex(Index) ? Args.TypeWeights[Index] : 1.0f, 0.0f);
		}
		TotalWeight = FMath::Max(TotalWeight, UE_KINDA_SMALL_NUMBER);
		float Cumulative = 0.0f;
		float CumWeights[8] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
		for (int32 Index = 0; Index < NumTypes; ++Index)
		{
			Cumulative += FMath::Max(Args.TypeWeights.IsValidIndex(Index) ? Args.TypeWeights[Index] : 1.0f, 0.0f) / TotalWeight;
			CumWeights[Index] = Cumulative;
		}
		Parameters->TypeCumWeights0 = FVector4f(CumWeights[0], CumWeights[1], CumWeights[2], CumWeights[3]);
		Parameters->TypeCumWeights1 = FVector4f(CumWeights[4], CumWeights[5], CumWeights[6], CumWeights[7]);

		if (bCoverage)
		{
			const int32 ReadIndex = State.CoverageWriteIndex;
			const int32 WriteIndex = 1 - ReadIndex;
			// Cells still in the window keep their coverage. A forced regeneration means shapes near the last window changed, and the budget may swap shapes.
			const bool bReusePrevious = State.bCoverageValid && !bCreate && !Args.bForceSeedRegen && !bOverBudget && !State.bCoverageOverBudget && State.CoverageRT[ReadIndex].IsValid() && State.CoverageRT[ReadIndex]->GetDesc().Extent == Extent;
			// Use RGBA8 because GLES 3.1 cannot write to an R8 texture from this shader.
			if (!State.CoverageRT[WriteIndex].IsValid() || State.CoverageRT[WriteIndex]->GetDesc().Extent != Extent)
			{
				CoverageTexture = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(Extent, PF_R8G8B8A8, FClearValueBinding::White, TexCreate_ShaderResource | TexCreate_UAV), TEXT("GridSampleGrass.Coverage"));
				State.CoverageRT[WriteIndex] = GraphBuilder.ConvertToExternalTexture(CoverageTexture);
			}
			else
			{
				CoverageTexture = GraphBuilder.RegisterExternalTexture(State.CoverageRT[WriteIndex], TEXT("GridSampleGrass.Coverage"));
			}
			State.CoverageWriteIndex = WriteIndex;
			Parameters->CoverageTexture = GraphBuilder.CreateUAV(CoverageTexture);
			Parameters->PrevCoverageTexture = GraphBuilder.RegisterExternalTexture(bReusePrevious ? State.CoverageRT[ReadIndex] : CreateRenderTarget(GBlackTexture->TextureRHI, TEXT("GridSampleGrass.NoPrevCoverage")));
			Parameters->CoverageOriginDelta = OriginDelta;
			Parameters->bReusePrevCoverage = bReusePrevious ? 1u : 0u;

			// One list per thread group tile of the shapes that can reach it, so each cell only tests nearby shapes.
			const int32 TileSize = (int32)FGridSampleGrassSeedCS::ThreadGroupSize;
			const int32 TilesPerRow = FMath::DivideAndRoundUp(Args.GridResolution, TileSize);
			const auto UploadShapes = [&](const GridSampleGrassExclusion::FPackedShapes& Source, TConstArrayView<int32> Indices, bool bChunks, FRDGBufferSRVRef& OutShapes, FRDGBufferSRVRef& OutVertices, FRDGBufferSRVRef& OutEdgeBounds, FRDGBufferSRVRef& OutTiles)
			{
				GridSampleGrassExclusion::FPackedShapes Culled;
				TArray<FVector4f> EdgeBounds;
				for (const int32 ShapeIndex : Indices)
				{
					const GridSampleGrassExclusion::FPackedShape& Shape = Source.Shapes[ShapeIndex];
					const auto Polygon = MakeArrayView(Source.VerticesCm).Slice(Shape.VertexOffset, Shape.VertexCount);
					// No hidden margin, an offset of zero cuts at the shape. A shape thinner than a cell needs a positive offset to be picked up.
					const FVector2f ReachCm(Shape.EdgeOffsetCm + CoverageRangeCm);
					Culled.Add(Polygon, FBox2f(Shape.BoundsMinCm - ReachCm, Shape.BoundsMaxCm + ReachCm), Shape.EdgeOffsetCm);
					Culled.Shapes.Last().EdgeBlockOffset = EdgeBounds.Num();
					for (int32 First = 0; First < Polygon.Num(); First += FGridSampleGrassSeedCS::ExclusionEdgesPerBlock)
					{
						FBox2f Bounds(ForceInit);
						Bounds += Polygon[First > 0 ? First - 1 : Polygon.Num() - 1];
						const int32 End = FMath::Min(First + (int32)FGridSampleGrassSeedCS::ExclusionEdgesPerBlock, Polygon.Num());
						for (int32 Vertex = First; Vertex < End; ++Vertex)
						{
							Bounds += Polygon[Vertex];
						}
						EdgeBounds.Emplace(Bounds.Min.X, Bounds.Min.Y, Bounds.Max.X, Bounds.Max.Y);
					}
				}
				const auto GetShapeTiles = [&](int32 Slot, FIntPoint& OutMin, FIntPoint& OutMax)
				{
					const FVector2f MinCell = (Culled.Shapes[Slot].BoundsMinCm - WindowMinCm) / Args.CellSizeCm;
					const FVector2f MaxCell = (Culled.Shapes[Slot].BoundsMaxCm - WindowMinCm) / Args.CellSizeCm;
					OutMin = FIntPoint(FMath::Clamp(FMath::FloorToInt32(MinCell.X), 0, Args.GridResolution - 1), FMath::Clamp(FMath::FloorToInt32(MinCell.Y), 0, Args.GridResolution - 1)) / TileSize;
					OutMax = FIntPoint(FMath::Clamp(FMath::FloorToInt32(MaxCell.X), 0, Args.GridResolution - 1), FMath::Clamp(FMath::FloorToInt32(MaxCell.Y), 0, Args.GridResolution - 1)) / TileSize;
				};
				// Each tile stores its first list entry and count, and the lists follow.
				const int32 NumTiles = TilesPerRow * TilesPerRow;
				TArray<uint32> TileData;
				TileData.SetNumZeroed(2 * NumTiles);
				FIntPoint TileMin;
				FIntPoint TileMax;
				for (int32 Slot = 0; Slot < Indices.Num(); ++Slot)
				{
					GetShapeTiles(Slot, TileMin, TileMax);
					for (int32 Y = TileMin.Y; Y <= TileMax.Y; ++Y)
					{
						for (int32 X = TileMin.X; X <= TileMax.X; ++X)
						{
							++TileData[2 * (Y * TilesPerRow + X) + 1];
						}
					}
				}
				uint32 NextEntry = (uint32)TileData.Num();
				for (int32 Tile = 0; Tile < NumTiles; ++Tile)
				{
					TileData[2 * Tile] = NextEntry;
					NextEntry += TileData[2 * Tile + 1];
				}
				TArray<uint32> TileFill;
				TileFill.SetNumZeroed(NumTiles);
				TileData.SetNumZeroed((int32)NextEntry);
				for (int32 Slot = 0; Slot < Indices.Num(); ++Slot)
				{
					GetShapeTiles(Slot, TileMin, TileMax);
					for (int32 Y = TileMin.Y; Y <= TileMax.Y; ++Y)
					{
						for (int32 X = TileMin.X; X <= TileMax.X; ++X)
						{
							const int32 Tile = Y * TilesPerRow + X;
							TileData[TileData[2 * Tile] + TileFill[Tile]++] = (uint32)Slot;
						}
					}
				}
				OutShapes = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, bChunks ? TEXT("GridSampleGrass.InclusionShapes") : TEXT("GridSampleGrass.ExclusionShapes"), Culled.Shapes));
				OutVertices = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, bChunks ? TEXT("GridSampleGrass.InclusionVertices") : TEXT("GridSampleGrass.ExclusionVertices"), Culled.VerticesCm));
				OutEdgeBounds = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, bChunks ? TEXT("GridSampleGrass.InclusionEdgeBounds") : TEXT("GridSampleGrass.ExclusionEdgeBounds"), EdgeBounds));
				const FRDGBufferRef TileBuffer = CreateVertexBuffer(GraphBuilder, bChunks ? TEXT("GridSampleGrass.InclusionTiles") : TEXT("GridSampleGrass.CoverageTiles"), FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), TileData.Num()), TileData.GetData(), TileData.Num() * sizeof(uint32));
				OutTiles = GraphBuilder.CreateSRV(TileBuffer, PF_R32_UINT);
			};
			if (bExclusionCoverage && Args.Exclusions)
			{
				UploadShapes(*Args.Exclusions, ShapeIndices, false, Parameters->ExclusionShapes, Parameters->ExclusionVertices, Parameters->ExclusionEdgeBounds, Parameters->CoverageTiles);
			}
			if (Args.Chunks)
			{
				UploadShapes(Args.Chunks->Outlines, InclusionIndices, true, Parameters->InclusionShapes, Parameters->InclusionVertices, Parameters->InclusionEdgeBounds, Parameters->InclusionTiles);
				TArray<FGridSampleGrassChunkPlane> Planes;
				for (const int32 ShapeIndex : InclusionIndices)
				{
					// Cells store the actor's index in the whole field, which Expand looks up.
					Planes.Add_GetRef(Args.Chunks->Planes[ShapeIndex]).ChunkIndex = (uint32)ShapeIndex;
				}
				Parameters->InclusionPlanes = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("GridSampleGrass.InclusionPlanes"), Planes));
			}
			Parameters->CoverageTilesPerRow = (uint32)TilesPerRow;
			Parameters->CoverageCellSizeCm = Args.CellSizeCm;
			Parameters->CoverageInvRangeCm = 1.0f / CoverageRangeCm;
		}
		State.bCoverageValid = bCoverage;
		State.bCoverageOverBudget = bOverBudget;
		FGridSampleGrassSeedCS::FPermutationDomain Permutation;
		Permutation.Set<FGridSampleGrassSeedCS::FCoverage>(bExclusionCoverage);
		Permutation.Set<FGridSampleGrassSeedCS::FInclusion>(Args.Chunks != nullptr);

		TShaderMapRef<FGridSampleGrassSeedCS> Shader(GetGlobalShaderMap(Args.ShaderPlatform), Permutation);
		const auto AddSeedRect = [&GraphBuilder, Shader, Parameters](const FIntVector4& Rect)
		{
			if (Rect.Z <= 0 || Rect.W <= 0)
			{
				return;
			}
			FGridSampleGrassSeedCS::FParameters* RectParameters = GraphBuilder.AllocParameters<FGridSampleGrassSeedCS::FParameters>();
			*RectParameters = *Parameters;
			RectParameters->SeedUpdateRect = Rect;
			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("GridSampleGrass.Seed %dx%d", Rect.Z, Rect.W), ERDGPassFlags::Compute, Shader, RectParameters, FComputeShaderUtils::GetGroupCount(FIntPoint(Rect.Z, Rect.W), (int32)FGridSampleGrassSeedCS::ThreadGroupSize));
		};
		const int32 DeltaX = FMath::Abs(OriginDelta.X);
		const int32 DeltaY = FMath::Abs(OriginDelta.Y);
		if (bCreate || Args.bForceSeedRegen || bCoverage || DeltaX >= Extent.X || DeltaY >= Extent.Y)
		{
			AddSeedRect(FIntVector4(0, 0, Extent.X, Extent.Y));
		}
		else
		{
			// Seeds stay at their wrapped world-cell address, so only newly exposed cells need writes.
			AddSeedRect(FIntVector4(OriginDelta.X > 0 ? Extent.X - DeltaX : 0, 0, DeltaX, Extent.Y));
			AddSeedRect(FIntVector4(OriginDelta.X < 0 ? DeltaX : 0, OriginDelta.Y > 0 ? Extent.Y - DeltaY : 0, Extent.X - DeltaX, DeltaY));
		}
	}
	else if (State.bCoverageValid && State.CoverageRT[State.CoverageWriteIndex].IsValid())
	{
		CoverageTexture = GraphBuilder.RegisterExternalTexture(State.CoverageRT[State.CoverageWriteIndex], TEXT("GridSampleGrass.Coverage"));
	}

	// Scrolling a uniformly neutral map is a no-op, and that is the common case.
	const bool bTickDeformation = DeformationPrev && (Args.bTickDeformation || bCreateDeformation || OriginDelta != FIntPoint::ZeroValue);
	if (bTickDeformation)
	{
		FGridSampleGrassDeformationCS::FParameters* Parameters = GraphBuilder.AllocParameters<FGridSampleGrassDeformationCS::FParameters>();
		Parameters->PrevDeformationTexture = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::Create(DeformationPrev));
		Parameters->DeformationTexture = GraphBuilder.CreateUAV(DeformationNext);
		Parameters->OriginDeltaTexels = OriginDelta;
		Parameters->GridOriginWorldCm = FVector2f(Args.NewOriginCell.X * Args.CellSizeCm, Args.NewOriginCell.Y * Args.CellSizeCm);
		Parameters->CellSizeCm = Args.CellSizeCm;
		Parameters->GridResolution = Args.GridResolution;
		Parameters->DecayAmount = (Args.RecoverySeconds > UE_KINDA_SMALL_NUMBER) ? (Args.DeltaSeconds / Args.RecoverySeconds) : 1.0f;

		const uint32 NumInteractors = (uint32)FMath::Min(Args.Interactors.Num(), FGridSampleGrassDeformationCS::MaxInteractors);
		Parameters->NumInteractors = NumInteractors;
		for (uint32 Index = 0; Index < NumInteractors; ++Index)
		{
			const FGridSampleGrassInteractor& Interactor = Args.Interactors[Index];
			// Bend strength grows with speed; slow walkers still leave a visible dent.
			const float Strength = FMath::Clamp(Args.BaseStrength + Interactor.VelocityCmPerSec.Size() * Args.SpeedStrengthScale, 0.0f, 1.0f);
			Parameters->Interactors[Index] = FVector4f(Interactor.PositionCm.X, Interactor.PositionCm.Y, Interactor.RadiusCm, Strength);
		}

		TShaderMapRef<FGridSampleGrassDeformationCS> Shader(GetGlobalShaderMap(Args.ShaderPlatform));
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("GridSampleGrass.Deformation"), ERDGPassFlags::Compute, Shader, Parameters, FComputeShaderUtils::GetGroupCount(Extent, (int32)FGridSampleGrassDeformationCS::ThreadGroupSize));
		State.DeformationWriteIndex = bCreateDeformation ? 1 : (1 - State.DeformationWriteIndex);
	}

	State.OriginCell = Args.NewOriginCell;

	FUpdateOutputs Outputs;
	Outputs.SeedTexture = SeedTexture;
	Outputs.CoverageTexture = CoverageTexture;
	Outputs.bConsumedDeltaSeconds = bTickDeformation;
	Outputs.bDeformationValid = DeformationPrev != nullptr;
	// No pair means no interactors, so this is only a placeholder binding: bUseDeformationMap is 0.
	Outputs.DeformationTexture = Outputs.bDeformationValid ? (bTickDeformation ? DeformationNext : DeformationPrev) : SeedTexture;
	return Outputs;
}

} // namespace GridSampleGrassGridmap
namespace GridSampleGrassExpansion
{

FOutputs AddExpansionPasses(FRDGBuilder& GraphBuilder, FRDGTextureRef SeedTexture, FRDGTextureRef DeformationTexture, FRDGTextureRef CoverageTexture, const FConfig& Config, uint32 TotalInstanceCapacity)
{
	const uint32 NumBins = (uint32)Config.BinTable.Num();
	check(NumBins > 0 && TotalInstanceCapacity > 0);

	FRDGBufferRef BinTableBuffer = CreateStructuredBuffer(GraphBuilder, TEXT("GridSampleGrass.BinTable"), sizeof(FGridSampleGrassBinInfo), NumBins, Config.BinTable.GetData(), NumBins * sizeof(FGridSampleGrassBinInfo));

	FRDGBufferDesc InstanceDesc = FRDGBufferDesc::CreateByteAddressDesc(TotalInstanceCapacity * GridSampleGrassInstanceRecordBytes);
	if (FGridSampleGrassVertexFactory::UsesManualVertexFetch(Config.ShaderPlatform))
	{
		InstanceDesc.Usage &= ~EBufferUsageFlags::StructuredBuffer;
	}
	InstanceDesc.Usage |= EBufferUsageFlags::VertexBuffer;
	FRDGBufferRef InstanceBuffer = GraphBuilder.CreateBuffer(InstanceDesc, TEXT("GridSampleGrass.Instances"));

	FRDGBufferRef BinCountsBuffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), NumBins), TEXT("GridSampleGrass.BinCounts"));
	FRDGBufferRef IndirectArgsBuffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateIndirectDesc(NumBins * GridSampleGrassIndirectArgsDwords), TEXT("GridSampleGrass.IndirectArgs"));

	FRDGBufferUAVRef BinCountsUAV = GraphBuilder.CreateUAV(FRDGBufferUAVDesc(BinCountsBuffer, PF_R32_UINT));
	{
		FGridSampleGrassInitCS::FParameters* Parameters = GraphBuilder.AllocParameters<FGridSampleGrassInitCS::FParameters>();
		Parameters->BinTable = GraphBuilder.CreateSRV(BinTableBuffer);
		Parameters->InstanceData = GraphBuilder.CreateUAV(InstanceBuffer);
		Parameters->BinCounts = BinCountsUAV;
		Parameters->IndirectArgs = GraphBuilder.CreateUAV(FRDGBufferUAVDesc(IndirectArgsBuffer, PF_R32_UINT));
		Parameters->NumBins = NumBins;
		TShaderMapRef<FGridSampleGrassInitCS> Shader(GetGlobalShaderMap(Config.ShaderPlatform));
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("GridSampleGrass.Init %u bins", NumBins), ERDGPassFlags::Compute, Shader, Parameters, FComputeShaderUtils::GetGroupCount((int32)NumBins, (int32)FGridSampleGrassInitCS::ThreadGroupSize));
	}

	// Without coverage there is no way to know which actor's plane to stand on.
	const bool bChunkPlanes = !Config.ChunkPlanes.IsEmpty();
	if (Config.NumTotalRings > 0 && (!bChunkPlanes || CoverageTexture))
	{
		FGridSampleGrassExpandCS::FParameters* Parameters = GraphBuilder.AllocParameters<FGridSampleGrassExpandCS::FParameters>();
		Parameters->SeedTexture = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::Create(SeedTexture));
		Parameters->DeformationTexture = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::Create(DeformationTexture));
		if (bChunkPlanes)
		{
			// The proxy only swaps the planes between frames, so the upload can skip the copy.
			Parameters->ChunkPlanes = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("GridSampleGrass.ChunkPlanes"), Config.ChunkPlanes, ERDGInitialDataFlags::NoCopy));
			Parameters->HeightDecode = Config.HeightDecode;
		}
		else if (Config.bUseHeight)
		{
			check(Config.HeightCache);
			FGridSampleGrassHeightCache& Cache = *Config.HeightCache;
			// Register the texture with RDG so it can track writes before the expansion pass reads it.
			const FRDGTextureRef WindowTexture = GraphBuilder.RegisterExternalTexture(Config.HeightTexture);
			const FIntPoint HeightExtent = WindowTexture->Desc.Extent;
			const FVector2f HeightTexels(FMath::Max(HeightExtent.X, 1), FMath::Max(HeightExtent.Y, 1));
			// Same-size refills keep the texture, so the revision tells new heights apart.
			const bool bWindowChanged = Cache.SourceWindow != Config.HeightTexture->GetRHI() || Cache.SourceRevision != Config.HeightRevision;
			Cache.SourceWindow = Config.HeightTexture->GetRHI();
			Cache.SourceRevision = Config.HeightRevision;
			FRDGTextureRef HeightTexture = WindowTexture;
			const bool bDrawn = Config.LandscapeLodPacked.IsValid() && !Config.LandscapeLodTable.IsEmpty();
			if (bDrawn)
			{
				// Expansion reads the heights the Landscape draws instead of full detail, so far grass stays on coarse LODs.
				const bool bAllocated = Cache.DrawnHeightsRT.IsValid() && Cache.DrawnHeightsRT->GetDesc().Extent == HeightExtent;
				if (!bAllocated)
				{
					HeightTexture = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(HeightExtent, PF_R32_FLOAT, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV), TEXT("GridSampleGrass.DrawnHeights"));
					Cache.DrawnHeightsRT = GraphBuilder.ConvertToExternalTexture(HeightTexture);
				}
				else
				{
					HeightTexture = GraphBuilder.RegisterExternalTexture(Cache.DrawnHeightsRT);
				}
				// Turning the camera keeps the section LODs, so the last drawn heights still match.
				if (bWindowChanged || !bAllocated || !IsLandscapeLodTableNear(Config.LandscapeLodTable, Cache.DrawnLandscapeLodTable))
				{
					const FGridSampleGrassLandscapeLodPackedLayout& Layout = Config.LandscapeLodLayout;
					const FRDGBufferRef LodTable = CreateVertexBuffer(GraphBuilder, TEXT("GridSampleGrass.LandscapeLodTable"), FRDGBufferDesc::CreateBufferDesc(sizeof(float), Config.LandscapeLodTable.Num()), Config.LandscapeLodTable.GetData(), Config.LandscapeLodTable.Num() * sizeof(float));
					FGridSampleGrassDrawnHeightCS::FParameters* DrawnParameters = GraphBuilder.AllocParameters<FGridSampleGrassDrawnHeightCS::FParameters>();
					DrawnParameters->FullDetailHeights = WindowTexture;
					DrawnParameters->LandscapeLodPacked = GraphBuilder.RegisterExternalTexture(Config.LandscapeLodPacked);
					DrawnParameters->LandscapeLodTable = GraphBuilder.CreateSRV(LodTable, PF_R32_FLOAT);
					DrawnParameters->RWDrawnHeights = GraphBuilder.CreateUAV(HeightTexture);
					DrawnParameters->DrawnHeightsSize = HeightExtent;
					DrawnParameters->LandscapeLodGrid = FIntVector4(Layout.NumTiles.X, Layout.NumTiles.Y, Layout.WindowTexelOrigin.X, Layout.WindowTexelOrigin.Y);
					DrawnParameters->LandscapeLodShape = FIntVector4(Layout.ComponentSizeQuads, Layout.SubsectionSizeQuads, Layout.NumSubsections, Layout.NumLods);
					TShaderMapRef<FGridSampleGrassDrawnHeightCS> DrawnShader(GetGlobalShaderMap(Config.ShaderPlatform));
					FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("GridSampleGrass.DrawnHeights %dx%d", HeightExtent.X, HeightExtent.Y), DrawnShader, DrawnParameters, FComputeShaderUtils::GetGroupCount(HeightExtent, FGridSampleGrassDrawnHeightCS::ThreadGroupSize));
					Cache.DrawnLandscapeLodTable = Config.LandscapeLodTable;
				}
			}
			else if (Cache.DrawnHeightsRT.IsValid())
			{
				Cache.DrawnHeightsRT.SafeRelease();
				Cache.DrawnLandscapeLodTable.Reset();
			}
			Parameters->HeightTexture = HeightTexture;
			Parameters->HeightSampler = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
			Parameters->HeightTransform = Config.HeightTransform;
			Parameters->HeightDecode = Config.HeightDecode;
			Parameters->HeightTextureSize = FVector4f(HeightTexels.X, HeightTexels.Y, 1.0f / HeightTexels.X, 1.0f / HeightTexels.Y);
		}
		if (CoverageTexture)
		{
			Parameters->CoverageTexture = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::Create(CoverageTexture));
			Parameters->CoverageSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		}
		Parameters->BinTable = GraphBuilder.CreateSRV(BinTableBuffer);
		Parameters->InstanceData = GraphBuilder.CreateUAV(InstanceBuffer);
		Parameters->BinCounts = BinCountsUAV;
		Parameters->GridOriginCell = Config.GridOriginCell;
		Parameters->SeedOriginOffset = FIntPoint(FMath::WrapExclusive(Config.GridOriginCell.X, 0, Config.GridResolution), FMath::WrapExclusive(Config.GridOriginCell.Y, 0, Config.GridResolution));
		// Clamped to the rings that exist, so forcing a card ring pre-capture is not a black screen.
		const uint32 ForcedRing = (Config.ForceRing >= 0) ? (uint32)FMath::Min(Config.ForceRing, (int32)Config.NumTotalRings - 1) : 0xffffu;
		const uint32 ForcedType = (Config.ForceType >= 0) ? (uint32)FMath::Min(Config.ForceType, (int32)Config.NumTypes - 1) : 0xffffu;
		uint32 Flags = 0u;
		Flags |= Config.SplineMask ? GridSampleGrassExpansion::Flag_SplineMask : 0u;
		Flags |= Config.bUseDeformationMap ? GridSampleGrassExpansion::Flag_Deformation : 0u;
		Flags |= Config.CardDistanceScale > 1.0f ? GridSampleGrassExpansion::Flag_CardDistanceScale : 0u;
		Flags |= Config.bOrthographicView ? GridSampleGrassExpansion::Flag_OrthographicView : 0u;
		const uint32 SlotsPerCellAxis = FMath::Max(Config.SlotsPerCellAxis, 1u);
		Parameters->GridParams = FUintVector4((uint32)Config.GridResolution, SlotsPerCellAxis, Config.PlacementSeed, Config.NumTypes);
		Parameters->BinParams = FUintVector4(Config.NumTotalRings, Config.NumAzimuths, ForcedRing | (ForcedType << 16u), Flags);
		Parameters->ViewParams = FVector4f(Config.ViewPositionCm.X, Config.ViewPositionCm.Y, Config.ViewHeightCm, Config.PlaneZCm);
		Parameters->PlaneRect = FVector4f(Config.PlaneCenterCm.X, Config.PlaneCenterCm.Y, Config.PlaneHalfExtentCm.X, Config.PlaneHalfExtentCm.Y);
		Parameters->RingContents = Config.RingContents;
		Parameters->RingBinBases = Config.RingBinBases;
		Parameters->RingEndsCm = Config.RingEndsCm;
		Parameters->SplineMask = Config.SplineMask ? Config.SplineMask : GWhiteTexture->TextureRHI.GetReference();
		Parameters->SplineMaskSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		// Half extent inverted here so the shader's mask UV is a multiply-add.
		Parameters->SplineMaskTransform = FVector4f(Config.SplineMaskCenterCm.X, Config.SplineMaskCenterCm.Y,
			0.5f / FMath::Max(Config.SplineMaskHalfExtentCm.X, UE_SMALL_NUMBER), 0.5f / FMath::Max(Config.SplineMaskHalfExtentCm.Y, UE_SMALL_NUMBER));
		Parameters->SplineEdgeParams = Config.SplineEdgeParams;

		// Folded to what the shader consumes: reciprocals, not divides, and ring-relative fractions.
		const float LastEndCm = (Config.NumTotalRings >= 4u) ? Config.RingEndsCm.W : ((Config.NumTotalRings == 3u) ? Config.RingEndsCm.Z : ((Config.NumTotalRings == 2u) ? Config.RingEndsCm.Y : Config.RingEndsCm.X));
		const float HandoffStartCm = Config.LastGeoRingEndCm * Config.GeoHandoffStartFraction;
		auto SafeInverse = [](float Value) { return 1.0f / FMath::Max(Value, 1.0f); };

		Parameters->RingJitterSpansCm = Config.RingBoundaryJitterCm * 2.0f;
		Parameters->RingParams = FVector4f(Parameters->RingJitterSpansCm[Config.NumTotalRings - 1], LastEndCm, GetCoarseRejectCm(Config.RingEndsCm, Config.RingBoundaryJitterCm, Config.NumTotalRings, Config.CoarseRejectMarginCm, Config.CellSizeCm, Config.MaxDrawDistanceCm), Config.CellDensityToScale);
		Parameters->GeoParams = FVector4f(HandoffStartCm, SafeInverse(Config.LastGeoRingEndCm - HandoffStartCm), Config.GeoHandoffMinPassRate, SafeInverse(Config.GeoShrinkFadeCm));
		// DensityScale rides these and the per-ring scales, so the shader rolls against the pass rate alone.
		const float CardDensity = Config.ImpostorDensityScale * Config.DensityScale;
		Parameters->CardDensityParams = FVector4f(CardDensity * Config.ImpostorNearBoost, CardDensity, Config.ImpostorFarFactor, SafeInverse(Config.ImpostorOuterFadeCm));
		Parameters->CardRampParams = FVector4f(SafeInverse(Config.ImpostorNearRampCm), SafeInverse(Config.ImpostorFarRampCm), Config.ImpostorNearScaleBoost, Config.ImpostorFarScaleBoost);
		Parameters->RingCardWidthScales = Config.RingCardWidthScales;
		Parameters->RingPassRateScales = Config.RingPassRateScales;
		for (uint32 RingIndex = 0; RingIndex < Config.NumTotalRings; ++RingIndex)
		{
			// Cards already include global and dynamic density in CardDensityParams.
			if (Config.RingContents[RingIndex] != (uint32)EGridSampleGrassRingContent::ImpostorCards)
			{
				Parameters->RingPassRateScales[RingIndex] *= Config.DensityScale;
			}
		}
		Parameters->CardShapeParams = FVector3f(SafeInverse(Config.ImpostorShrinkFadeCm), Config.AzimuthDitherFraction / (float)FMath::Max(Config.NumAzimuths, 1u), Config.CardYawJitter);
		Parameters->OrthographicToView = Config.OrthographicToView;
		const float NearRampStartCm = Config.CardNearRampStartCm >= 0.0f ? Config.CardNearRampStartCm : Config.CardBandStartCm;
		Parameters->CardSizeParams = FVector4f(Config.CardDistanceScaleStartCm, SafeInverse(Config.CardDistanceScaleEndCm - Config.CardDistanceScaleStartCm), (Config.CardDistanceScale - 1.0f) * 0.5f, NearRampStartCm);
		Parameters->DistanceParams = FVector4f(Config.CellSizeCm, Config.MaxBladeRadiusCm, Config.CardBandStartCm, Config.CardBandFarStartCm);
		Parameters->MaxDrawDistanceCm = Config.MaxDrawDistanceCm;
		// An unused plane gets a huge W so it can never reject, keeping the shader's loop a fixed four.
		for (int32 PlaneIndex = 0; PlaneIndex < 4; ++PlaneIndex)
		{
			Parameters->FrustumPlanes[PlaneIndex] = ((uint32)PlaneIndex < Config.NumFrustumPlanes)
				? Config.FrustumPlanes[PlaneIndex]
				: FVector4f(0.0f, 0.0f, 0.0f, UE_LARGE_WORLD_MAX);
		}

		// Only dispatch texels that can pass the rectangle and distance tests. One spare texel per side covers rounding.
		const auto TexelSpan = [&Config](double LowCm, double HighCm, int32 OriginCell, int32& OutFirst, int32& OutCount)
		{
			const double FirstTexel = FMath::Clamp(FMath::CeilToDouble(LowCm / Config.CellSizeCm - OriginCell - 0.5) - 1.0, 0.0, (double)Config.GridResolution);
			const double LastTexel = FMath::Clamp(FMath::FloorToDouble(HighCm / Config.CellSizeCm - OriginCell - 0.5) + 1.0, -1.0, (double)Config.GridResolution - 1.0);
			OutFirst = (int32)FirstTexel;
			OutCount = FMath::Max((int32)LastTexel - OutFirst + 1, 0);
		};
		const double CellHalfCm = 0.5 * Config.CellSizeCm;
		const double ReachCm = Parameters->RingParams.Z;
		const FVector2D RectMinCm = FVector2D(Config.PlaneCenterCm) - FVector2D(Config.PlaneHalfExtentCm) - CellHalfCm;
		const FVector2D RectMaxCm = FVector2D(Config.PlaneCenterCm) + FVector2D(Config.PlaneHalfExtentCm) + CellHalfCm;
		FBox2D DispatchBounds(
			FVector2D(FMath::Max(RectMinCm.X, Config.ViewPositionCm.X - ReachCm), FMath::Max(RectMinCm.Y, Config.ViewPositionCm.Y - ReachCm)),
			FVector2D(FMath::Min(RectMaxCm.X, Config.ViewPositionCm.X + ReachCm), FMath::Min(RectMaxCm.Y, Config.ViewPositionCm.Y + ReachCm)));
		if (!Config.bUseHeight && !bChunkPlanes && Config.NumFrustumPlanes > 0 && DispatchBounds.Min.X <= DispatchBounds.Max.X && DispatchBounds.Min.Y <= DispatchBounds.Max.Y)
		{
			// Avoid launching cells the shader would reject, including blade reach and the cell's full footprint.
			TArray<FVector2D, TInlineAllocator<8>> Polygon;
			Polygon.Append({DispatchBounds.Min, FVector2D(DispatchBounds.Max.X, DispatchBounds.Min.Y), DispatchBounds.Max, FVector2D(DispatchBounds.Min.X, DispatchBounds.Max.Y)});
			const double MaxX = FMath::Max(FMath::Abs(DispatchBounds.Min.X), FMath::Abs(DispatchBounds.Max.X));
			const double MaxY = FMath::Max(FMath::Abs(DispatchBounds.Min.Y), FMath::Abs(DispatchBounds.Max.Y));
			for (uint32 PlaneIndex = 0; PlaneIndex < FMath::Min(Config.NumFrustumPlanes, 4u) && !Polygon.IsEmpty(); ++PlaneIndex)
			{
				const FVector4f Plane = Parameters->FrustumPlanes[PlaneIndex];
				const double SupportCm = CellHalfCm * (FMath::Abs((double)Plane.X) + FMath::Abs((double)Plane.Y));
				// Allow for float rounding so the CPU does not skip cells the shader could keep.
				const double RoundoffCm = 1.e-6 * (FMath::Abs(Plane.X) * MaxX + FMath::Abs(Plane.Y) * MaxY + FMath::Abs((double)Plane.Z * Config.PlaneZCm) + FMath::Abs(Plane.W) + Config.MaxBladeRadiusCm + SupportCm + 1.0);
				const double LimitCm = Plane.W - (double)Plane.Z * Config.PlaneZCm + Config.MaxBladeRadiusCm + SupportCm + RoundoffCm;
				const auto Distance = [&Plane, LimitCm](const FVector2D& Point) { return Plane.X * Point.X + Plane.Y * Point.Y - LimitCm; };
				TArray<FVector2D, TInlineAllocator<8>> Clipped;
				FVector2D Previous = Polygon.Last();
				double PreviousDistance = Distance(Previous);
				for (const FVector2D& Point : Polygon)
				{
					const double PointDistance = Distance(Point);
					if ((PointDistance <= 0.0) != (PreviousDistance <= 0.0))
					{
						Clipped.Add(FMath::Lerp(Previous, Point, PreviousDistance / (PreviousDistance - PointDistance)));
					}
					if (PointDistance <= 0.0)
					{
						Clipped.Add(Point);
					}
					Previous = Point;
					PreviousDistance = PointDistance;
				}
				Polygon = MoveTemp(Clipped);
			}
			DispatchBounds = FBox2D(Polygon.GetData(), Polygon.Num());
		}
		FIntVector4 DispatchRect(0, 0, 0, 0);
		if (DispatchBounds.bIsValid)
		{
			TexelSpan(DispatchBounds.Min.X, DispatchBounds.Max.X, Config.GridOriginCell.X, DispatchRect.X, DispatchRect.Z);
			TexelSpan(DispatchBounds.Min.Y, DispatchBounds.Max.Y, Config.GridOriginCell.Y, DispatchRect.Y, DispatchRect.W);
		}
		Parameters->DispatchRect = DispatchRect;

		// 2D, or GridResolution 512 alone passes GRHIMaxDispatchThreadGroupsPerDimension on one axis.
		const uint32 SlotsPerCell = SlotsPerCellAxis * SlotsPerCellAxis;
		const uint32 TotalSlots = (uint32)(DispatchRect.Z * DispatchRect.W) * SlotsPerCell;
		const int32 RowThreads = DispatchRect.Z * (int32)SlotsPerCell;
		const FIntVector GroupCount(FMath::DivideAndRoundUp(RowThreads, (int32)FGridSampleGrassExpandCS::ThreadGroupSize), DispatchRect.W, 1);
		FGridSampleGrassExpandCS::FPermutationDomain Permutation;
		Permutation.Set<FGridSampleGrassExpandCS::FHeightSource>(bChunkPlanes ? 2 : (Config.bUseHeight ? 1 : 0));
		Permutation.Set<FGridSampleGrassExpandCS::FCoverage>(CoverageTexture != nullptr);
		Permutation.Set<FGridSampleGrassExpandCS::FOutlineFade>(Config.bOutlineFade && CoverageTexture != nullptr);
		TShaderMapRef<FGridSampleGrassExpandCS> Shader(GetGlobalShaderMap(Config.ShaderPlatform), Permutation);
		if (TotalSlots > 0)
		{
			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("GridSampleGrass.Expand %u slots", TotalSlots), ERDGPassFlags::Compute, Shader, Parameters, GroupCount);
		}
	}

	{
		FGridSampleGrassArgsCS::FParameters* Parameters = GraphBuilder.AllocParameters<FGridSampleGrassArgsCS::FParameters>();
		Parameters->BinTable = GraphBuilder.CreateSRV(BinTableBuffer);
		Parameters->ArgsBinCounts = GraphBuilder.CreateSRV(FRDGBufferSRVDesc(BinCountsBuffer, PF_R32_UINT));
		Parameters->IndirectArgs = GraphBuilder.CreateUAV(FRDGBufferUAVDesc(IndirectArgsBuffer, PF_R32_UINT));
		Parameters->NumBins = NumBins;

		TShaderMapRef<FGridSampleGrassArgsCS> Shader(GetGlobalShaderMap(Config.ShaderPlatform));
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("GridSampleGrass.Args %u bins", NumBins), ERDGPassFlags::Compute, Shader, Parameters, FComputeShaderUtils::GetGroupCount((int32)NumBins, (int32)FGridSampleGrassArgsCS::ThreadGroupSize));
	}

	FOutputs Outputs;
	Outputs.InstanceBuffer = InstanceBuffer;
	Outputs.IndirectArgsBuffer = IndirectArgsBuffer;
	return Outputs;
}

} // namespace GridSampleGrassExpansion
namespace GridSampleGrassImpostor
{

BEGIN_SHADER_PARAMETER_STRUCT(FCapturePassParameters, )
	SHADER_PARAMETER_STRUCT_INCLUDE(FGridSampleGrassCaptureVS::FParameters, VS)
	RENDER_TARGET_BINDING_SLOTS()
END_SHADER_PARAMETER_STRUCT()

/** AngleRad is the view azimuth, a copy varies its silhouette by offsetting it, which is the same as yawing the clump. RecedeCm pushes the copy away along the view forward axis. */
static FMatrix44f MakeCaptureMatrix(float AngleRad, float PitchDegrees, const FVector2f& LocalHalfSizeCm, float RecedeCm, float DepthExtentCm)
{
	// Right vector across the capture view, up is +Z.
	const FVector2f Right(-FMath::Sin(AngleRad), FMath::Cos(AngleRad));
	// The downward pitch matches the grazing angle cards are seen at, showing tips rather than roots.
	const float PitchRad = FMath::DegreesToRadians(PitchDegrees);
	const FVector2f Forward(FMath::Cos(AngleRad), FMath::Sin(AngleRad));
	const float RisePerCm = FMath::Sin(PitchRad) * 2.0f / LocalHalfSizeCm.Y;

	FMatrix44f Matrix = FMatrix44f(EForceInit::ForceInitToZero);
	Matrix.M[0][0] = Right.X / LocalHalfSizeCm.X;
	Matrix.M[1][0] = Right.Y / LocalHalfSizeCm.X;
	Matrix.M[0][1] = Forward.X * RisePerCm;
	Matrix.M[1][1] = Forward.Y * RisePerCm;
	Matrix.M[2][1] = FMath::Cos(PitchRad) * 2.0f / LocalHalfSizeCm.Y;
	Matrix.M[3][1] = -1.0f + RecedeCm * RisePerCm;
	// Real depth, so the nearest blade surface wins where curved blades overlap.
	const float DepthScale = 0.5f / DepthExtentCm;
	Matrix.M[0][2] = -Forward.X * FMath::Cos(PitchRad) * DepthScale;
	Matrix.M[1][2] = -Forward.Y * FMath::Cos(PitchRad) * DepthScale;
	Matrix.M[2][2] = FMath::Sin(PitchRad) * DepthScale;
	Matrix.M[3][2] = 0.5f - RecedeCm * FMath::Cos(PitchRad) * DepthScale;
	Matrix.M[3][3] = 1.0f;
	return Matrix;
}

void AddCapturePasses(FRDGBuilder& GraphBuilder, FGridSampleGrassImpostorState& State, const FCaptureArgs& Args, FRDGTextureRef Atlas)
{
	const int32 NumTypes = Args.TypeMeshes.Num();
	const int32 NumAzimuths = Args.NumAzimuths;
	check(NumTypes > 0 && Atlas != nullptr);
	const int32 NumHulls = NumTypes * NumAzimuths;
	FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(Args.ShaderPlatform);

	const FIntPoint AtlasSize = Atlas->Desc.Extent;
	const FGridSampleGrassAtlasLayout AtlasLayout(Args.TileSizePx);
	check(Atlas->Desc.NumMips == AtlasLayout.NumMips);

	// Use single-mip intermediates: OpenGL cannot expose atlas mip zero and coverage cannot sample what it writes.
	const FRDGTextureDesc CaptureDesc = FRDGTextureDesc::Create2D(AtlasSize, Atlas->Desc.Format, FClearValueBinding::Transparent, TexCreate_ShaderResource | TexCreate_RenderTargetable);
	FRDGTextureRef CaptureAtlas = GraphBuilder.CreateTexture(CaptureDesc, TEXT("GridSampleGrass.AtlasCapture"));
	const FRDGTextureDesc DepthDesc = FRDGTextureDesc::Create2D(AtlasSize, PF_DepthStencil, FClearValueBinding::DepthFar, TexCreate_DepthStencilTargetable);
	FRDGTextureRef CaptureDepth = GraphBuilder.CreateTexture(DepthDesc, TEXT("GridSampleGrass.AtlasCaptureDepth"));
	AddClearRenderTargetPass(GraphBuilder, CaptureAtlas, FLinearColor(0.0f, 0.0f, 0.0f, 0.0f));

	{
		FCapturePassParameters* PassParameters = GraphBuilder.AllocParameters<FCapturePassParameters>();
		PassParameters->RenderTargets[0] = FRenderTargetBinding(CaptureAtlas, ERenderTargetLoadAction::ELoad);
		PassParameters->RenderTargets.DepthStencil = FDepthStencilBinding(CaptureDepth, ERenderTargetLoadAction::EClear, ERenderTargetLoadAction::ENoAction, FExclusiveDepthStencil::DepthWrite_StencilNop);

		struct FCaptureDraw
		{
			FRHIBuffer* PositionBuffer;
			FRHIBuffer* NormalBuffer;
			FRHIBuffer* IndexBuffer;
			uint32 NumVertices;
			uint32 NumIndices;
		};

		TArrayView<FCaptureDraw> Draws = GraphBuilder.AllocPODArrayView<FCaptureDraw>(NumTypes);
		for (int32 TypeIndex = 0; TypeIndex < NumTypes; ++TypeIndex)
		{
			const FGridSampleGrassClumpBuffers* Mesh = Args.TypeMeshes[TypeIndex];
			FCaptureDraw& Draw = Draws[TypeIndex];
			Draw.PositionBuffer = Mesh->PositionBuffer.VertexBufferRHI;
			Draw.NormalBuffer = Mesh->NormalBuffer.VertexBufferRHI;
			Draw.IndexBuffer = Mesh->IndexBuffer.IndexBufferRHI;
			Draw.NumVertices = Mesh->NumVertices;
			Draw.NumIndices = Mesh->NumIndices;
		}

		TShaderMapRef<FGridSampleGrassCaptureVS> VertexShader(ShaderMap);
		TShaderMapRef<FGridSampleGrassCapturePS> PixelShader(ShaderMap);

		// Capture the same curved surface normals used by the geometry.
		FVertexDeclarationElementList Elements;
		Elements.Add(FVertexElement(0, 0, VET_Float3, 0, sizeof(FVector3f)));
		Elements.Add(FVertexElement(1, 0, VET_PackedNormal, 1, sizeof(FPackedNormal)));
		FRHIVertexDeclaration* VertexDeclaration = PipelineStateCache::GetOrCreateVertexDeclaration(Elements);

		const FVector2f LocalHalfSizeCm = Args.LocalHalfSizeCm;
		const int32 TilePx = Args.TileSizePx;
		const int32 TileStride = AtlasLayout.Stride;
		const int32 TilePadding = AtlasLayout.Padding;
		const int32 NumAz = NumAzimuths;
		const float CapturePitch = Args.CapturePitchDegrees;
		const int32 NumCopies = FMath::Clamp(Args.NumCaptureClumps, 1, 8);
		// Capped at a quarter tile, or the spread clips and cards outgrow the clumps they replace.
		const float RisePerCm = FMath::Sin(FMath::DegreesToRadians(CapturePitch)) * 2.0f / LocalHalfSizeCm.Y;
		const float SpreadCm = (RisePerCm > UE_SMALL_NUMBER) ? FMath::Min(Args.ClumpSpreadCm, 0.5f / RisePerCm) : 0.0f;

		GraphBuilder.AddPass(RDG_EVENT_NAME("GridSampleGrass.ImpostorCapture %d tiles x %d clumps", NumTypes * NumAzimuths, NumCopies), PassParameters, ERDGPassFlags::Raster,
			[Draws, VertexShader, PixelShader, VertexDeclaration, LocalHalfSizeCm, TilePx, TileStride, TilePadding, NumAz, CapturePitch, NumCopies, SpreadCm](FRDGAsyncTask, FRHICommandList& RHICmdList)
		{
			FGraphicsPipelineStateInitializer GraphicsPSOInit;
			RHICmdList.ApplyCachedRenderTargets(GraphicsPSOInit);
			GraphicsPSOInit.BlendState = TStaticBlendState<>::GetRHI();
			GraphicsPSOInit.RasterizerState = TStaticRasterizerState<FM_Solid, CM_None>::GetRHI();
			GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<true, CF_DepthNearOrEqual>::GetRHI();
			GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = VertexDeclaration;
			GraphicsPSOInit.BoundShaderState.VertexShaderRHI = VertexShader.GetVertexShader();
			GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
			GraphicsPSOInit.PrimitiveType = PT_TriangleList;
			SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, 0);

			for (int32 TypeIndex = 0; TypeIndex < Draws.Num(); ++TypeIndex)
			{
				const FCaptureDraw& Draw = Draws[TypeIndex];
				RHICmdList.SetStreamSource(0, Draw.PositionBuffer, 0);
				RHICmdList.SetStreamSource(1, Draw.NormalBuffer, 0);

				for (int32 AzimuthIndex = 0; AzimuthIndex < NumAz; ++AzimuthIndex)
				{
					const int32 TileX = AzimuthIndex * TileStride + TilePadding;
					const int32 TileY = TypeIndex * TileStride + TilePadding;
					RHICmdList.SetViewport((float)TileX, (float)TileY, 0.0f, (float)(TileX + TilePx), (float)(TileY + TilePx), 1.0f);

					const float BaseAngle = (float)AzimuthIndex * 2.0f * UE_PI / (float)NumAz;

					// Every copy in a tile shares one depth range, so the depth test sorts them.
					for (int32 CopyIndex = NumCopies - 1; CopyIndex >= 0; --CopyIndex)
					{
						const float CopyFraction = (NumCopies > 1) ? (float)CopyIndex / (float)(NumCopies - 1) : 0.0f;
						// Golden angle keeps the yaws from clustering for any copy count.
						const float YawRad = (float)CopyIndex * 2.39996323f;

						FGridSampleGrassCaptureVS::FParameters VSParameters;
						VSParameters.CaptureLocalToClip = MakeCaptureMatrix(BaseAngle + YawRad, CapturePitch, LocalHalfSizeCm, CopyFraction * SpreadCm, LocalHalfSizeCm.X + LocalHalfSizeCm.Y + SpreadCm);
						SetShaderParameters(RHICmdList, VertexShader, VertexShader.GetVertexShader(), VSParameters);

						RHICmdList.DrawIndexedPrimitive(Draw.IndexBuffer, 0, 0, Draw.NumVertices, 0, Draw.NumIndices / 3, 1);
					}
				}
			}
		});
	}

	const FRDGTextureDesc DilateDesc = FRDGTextureDesc::Create2D(AtlasSize, Atlas->Desc.Format, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV);
	FRDGTextureRef Dilated = GraphBuilder.CreateTexture(DilateDesc, TEXT("GridSampleGrass.AtlasDilated"));
	{
		FGridSampleGrassDilateCS::FParameters* Parameters = GraphBuilder.AllocParameters<FGridSampleGrassDilateCS::FParameters>();
		Parameters->DilateSource = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::Create(CaptureAtlas));
		Parameters->DilateTarget = GraphBuilder.CreateUAV(Dilated);
		Parameters->DilateSize = AtlasSize;
		Parameters->DilateTile = FIntVector(AtlasLayout.Stride, AtlasLayout.Padding, AtlasLayout.CaptureSize);
		TShaderMapRef<FGridSampleGrassDilateCS> Shader(ShaderMap);
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("GridSampleGrass.AtlasDilate"), ERDGPassFlags::Compute, Shader, Parameters, FComputeShaderUtils::GetGroupCount(AtlasSize, (int32)FGridSampleGrassDilateCS::ThreadGroupSize));
		AddCopyTexturePass(GraphBuilder, Dilated, Atlas);
	}

	const float CoverageClipValue = FMath::Clamp(Args.OpacityMaskClipValue, 0.0f, 1.0f);
	FRDGBufferRef BaseCoverageCounts = nullptr;
	if (AtlasLayout.NumMips > 1)
	{
		BaseCoverageCounts = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), NumHulls), TEXT("GridSampleGrass.AtlasBaseCoverageCounts"));
		auto* Parameters = GraphBuilder.AllocParameters<FGridSampleGrassBaseCoverageCS::FParameters>();
		Parameters->CoverageBase = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::Create(Dilated));
		Parameters->CoverageBaseCountTarget = GraphBuilder.CreateUAV(FRDGBufferUAVDesc(BaseCoverageCounts, PF_R32_UINT));
		Parameters->CoverageBaseTile = FIntVector(AtlasLayout.Stride, AtlasLayout.Padding, AtlasLayout.CaptureSize);
		Parameters->CoverageTileCount = FIntPoint(NumAzimuths, NumTypes);
		Parameters->CoverageClipValue = CoverageClipValue;
		TShaderMapRef<FGridSampleGrassBaseCoverageCS> Shader(ShaderMap);
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("GridSampleGrass.AtlasBaseCoverage"), Shader, Parameters, FIntVector(NumAzimuths, NumTypes, 1));
	}

	// Filter unscaled alpha between levels and keep coverage correction out of later mip inputs.
	FRDGTextureRef PreviousRawMip = Dilated;
	for (int32 Mip = 1; Mip < AtlasLayout.NumMips; ++Mip)
	{
		const FIntPoint MipExtent(AtlasSize.X >> Mip, AtlasSize.Y >> Mip);
		const int32 MipStride = AtlasLayout.Stride >> Mip;
		const int32 MipPadding = AtlasLayout.Padding >> Mip;
		const int32 MipInterior = AtlasLayout.CaptureSize >> Mip;
		const FRDGTextureDesc RawDesc = FRDGTextureDesc::Create2D(MipExtent, PF_FloatRGBA, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV);
		FRDGTextureRef RawMip = GraphBuilder.CreateTexture(RawDesc, TEXT("GridSampleGrass.AtlasRawMip"));
		{
			auto* Parameters = GraphBuilder.AllocParameters<FGridSampleGrassMipCS::FParameters>();
			Parameters->MipSource = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::Create(PreviousRawMip));
			Parameters->MipTarget = GraphBuilder.CreateUAV(RawMip);
			Parameters->MipExtent = MipExtent;
			Parameters->MipTile = FIntVector(MipStride, MipPadding, MipInterior);
			TShaderMapRef<FGridSampleGrassMipCS> Shader(ShaderMap);
			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("GridSampleGrass.AtlasMip %d", Mip), Shader, Parameters, FComputeShaderUtils::GetGroupCount(MipExtent, (int32)FGridSampleGrassMipCS::ThreadGroupSize));
		}
		FRDGTextureRef DilatedMip = GraphBuilder.CreateTexture(RawDesc, TEXT("GridSampleGrass.AtlasDilatedMip"));
		{
			auto* Parameters = GraphBuilder.AllocParameters<FGridSampleGrassDilateCS::FParameters>();
			Parameters->DilateSource = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::Create(RawMip));
			Parameters->DilateTarget = GraphBuilder.CreateUAV(DilatedMip);
			Parameters->DilateSize = MipExtent;
			Parameters->DilateTile = FIntVector(MipStride, MipPadding, MipInterior);
			TShaderMapRef<FGridSampleGrassDilateCS> Shader(ShaderMap);
			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("GridSampleGrass.AtlasDilateMip %d", Mip), ERDGPassFlags::Compute, Shader, Parameters, FComputeShaderUtils::GetGroupCount(MipExtent, (int32)FGridSampleGrassDilateCS::ThreadGroupSize));
		}
		{
			auto* Parameters = GraphBuilder.AllocParameters<FGridSampleGrassMipCoverageCS::FParameters>();
			Parameters->CoverageSource = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::Create(DilatedMip));
			Parameters->CoverageBaseCounts = GraphBuilder.CreateSRV(FRDGBufferSRVDesc(BaseCoverageCounts, PF_R32_UINT));
			Parameters->CoverageTarget = GraphBuilder.CreateUAV(FRDGTextureUAVDesc(Atlas, Mip));
			Parameters->CoverageBaseTile = FIntVector(AtlasLayout.Stride, AtlasLayout.Padding, AtlasLayout.CaptureSize);
			Parameters->CoverageMipTile = FIntVector(MipStride, MipPadding, MipInterior);
			Parameters->CoverageTileCount = FIntPoint(NumAzimuths, NumTypes);
			Parameters->CoverageClipValue = CoverageClipValue;
			TShaderMapRef<FGridSampleGrassMipCoverageCS> Shader(ShaderMap);
			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("GridSampleGrass.AtlasCoverage %d", Mip), Shader, Parameters, FIntVector(NumAzimuths, NumTypes, 1));
		}
		PreviousRawMip = DilatedMip;
	}

	FRDGBufferDesc PositionsDesc = FRDGBufferDesc::CreateBufferDesc(sizeof(float), NumHulls * NumHullVertices * 3);
	PositionsDesc.Usage |= EBufferUsageFlags::VertexBuffer;
	FRDGBufferRef HullPositions = GraphBuilder.CreateBuffer(PositionsDesc, TEXT("GridSampleGrass.HullPositions"));
	// One packed half2 per vertex, not two floats: the card bins then share the clump UV vertex layout.
	FRDGBufferDesc UVsDesc = FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), NumHulls * NumHullVertices);
	UVsDesc.Usage |= EBufferUsageFlags::VertexBuffer;
	FRDGBufferRef HullUVs = GraphBuilder.CreateBuffer(UVsDesc, TEXT("GridSampleGrass.HullUVs"));

	{
		TShaderMapRef<FGridSampleGrassHullFitCS> Shader(ShaderMap);
		for (int32 TypeIndex = 0; TypeIndex < NumTypes; ++TypeIndex)
		{
			for (int32 AzimuthIndex = 0; AzimuthIndex < NumAzimuths; ++AzimuthIndex)
			{
				FGridSampleGrassHullFitCS::FParameters* Parameters = GraphBuilder.AllocParameters<FGridSampleGrassHullFitCS::FParameters>();
				Parameters->HullAtlas = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::Create(Dilated));
				Parameters->HullPositions = GraphBuilder.CreateUAV(FRDGBufferUAVDesc(HullPositions, PF_R32_FLOAT));
				Parameters->HullUVs = GraphBuilder.CreateUAV(FRDGBufferUAVDesc(HullUVs, PF_R32_UINT));
				Parameters->HullTileOrigin = FIntPoint(AzimuthIndex * AtlasLayout.Stride + AtlasLayout.Padding, TypeIndex * AtlasLayout.Stride + AtlasLayout.Padding);
				Parameters->HullTileSize = FIntPoint(Args.TileSizePx, Args.TileSizePx);
				Parameters->HullLocalHalfSizeCm = Args.LocalHalfSizeCm;
				Parameters->HullVertexBase = (uint32)((TypeIndex * NumAzimuths + AzimuthIndex) * NumHullVertices);
				Parameters->HullUseQuad = Args.bUseQuadCards ? 1u : 0u;
				FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("GridSampleGrass.HullFit t%d a%d", TypeIndex, AzimuthIndex), ERDGPassFlags::Compute, Shader, Parameters, FIntVector(1, 1, 1));
			}
		}
	}

	State.HullPositionsPooled = GraphBuilder.ConvertToExternalBuffer(HullPositions);
	State.HullUVsPooled = GraphBuilder.ConvertToExternalBuffer(HullUVs);
	GraphBuilder.UseExternalAccessMode(Atlas, ERHIAccess::SRVMask);
	const ERHIAccess HullAccess = FGridSampleGrassVertexFactory::UsesManualVertexFetch(Args.ShaderPlatform) ? ERHIAccess::SRVGraphicsNonPixel : ERHIAccess::VertexOrIndexBuffer;
	GraphBuilder.UseExternalAccessMode(HullPositions, HullAccess);
	GraphBuilder.UseExternalAccessMode(HullUVs, HullAccess);
	State.bValid = true;
}

} // namespace GridSampleGrassImpostor
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassSeedCS, "/Plugin/GridSampleGrass/Private/GridSampleGrassGridmap.usf", "SeedMainCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassDeformationCS, "/Plugin/GridSampleGrass/Private/GridSampleGrassGridmap.usf", "DeformationMainCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassInitCS, "/Plugin/GridSampleGrass/Private/GridSampleGrassExpand.usf", "InitMainCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassExpandCS, "/Plugin/GridSampleGrass/Private/GridSampleGrassExpand.usf", "ExpandMainCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassArgsCS, "/Plugin/GridSampleGrass/Private/GridSampleGrassExpand.usf", "ArgsMainCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassHeightCopyCS, "/Plugin/GridSampleGrass/Private/GridSampleGrassExpand.usf", "HeightCopyMainCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassLodPackCS, "/Plugin/GridSampleGrass/Private/GridSampleGrassExpand.usf", "LodPackMainCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassDrawnHeightCS, "/Plugin/GridSampleGrass/Private/GridSampleGrassExpand.usf", "DrawnHeightMainCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassDebugBlitVS, "/Plugin/GridSampleGrass/Private/GridSampleGrassDebug.usf", "DebugBlitMainVS", SF_Vertex);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassDebugBlitPS, "/Plugin/GridSampleGrass/Private/GridSampleGrassDebug.usf", "DebugBlitMainPS", SF_Pixel);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassCaptureVS, "/Plugin/GridSampleGrass/Private/GridSampleGrassImpostor.usf", "CaptureMainVS", SF_Vertex);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassCapturePS, "/Plugin/GridSampleGrass/Private/GridSampleGrassImpostor.usf", "CaptureMainPS", SF_Pixel);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassDilateCS, "/Plugin/GridSampleGrass/Private/GridSampleGrassImpostor.usf", "DilateMainCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassMipCS, "/Plugin/GridSampleGrass/Private/GridSampleGrassImpostor.usf", "MipMainCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassBaseCoverageCS, "/Plugin/GridSampleGrass/Private/GridSampleGrassImpostor.usf", "BaseCoverageMainCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassMipCoverageCS, "/Plugin/GridSampleGrass/Private/GridSampleGrassImpostor.usf", "MipCoverageMainCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FGridSampleGrassHullFitCS, "/Plugin/GridSampleGrass/Private/GridSampleGrassImpostor.usf", "HullFitMainCS", SF_Compute);
