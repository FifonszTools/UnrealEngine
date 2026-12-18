// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DynamicData/WaterRenderData.h"

#include "CoreMinimal.h"
#include "GlobalRenderResources.h"
#include "HAL/IConsoleManager.h"
#include "PixelFormat.h"
#include "RHIGlobals.h"
#include "RHIResources.h"
#include "UObject/UObjectIterator.h"
#include "WaterMeshComponent.h"
#include "WaterModule.h"
#include "WaterQuadTree.h"

IMPLEMENT_GLOBAL_SHADER_PARAMETER_STRUCT(FWaterInputUniformParameters, "WaterInput");

namespace WaterAtlasLayout
{
	// Formula: PageResUsable = ScreenWidth / (PixelsPerTexel * ClipmapRes * tan(FovH/2))
	// Example (1080p, 90deg FOV, ClipmapRes=16): PPT=4 -> PageResTotal=40, PPT=8 -> 24, PPT=16 -> 16 (old default).
	static float GNormalsPixelsPerTexel = 4.0f;
	static FAutoConsoleVariableRef CVarNormalsPixelsPerTexel(
		TEXT("r.Water.Atlas.Normal.PixelsPerTexel"),
		GNormalsPixelsPerTexel,
		TEXT("Target screen-space diameter (pixels) of one normals texel. Smaller = finer normals levels below the shape (geometry-matched) resolution."),
		ECVF_RenderThreadSafe);

	static float GOverrideMinTexelSize = 0.0f;
	static FAutoConsoleVariableRef CVarOverrideMinTexelSize(
		TEXT("r.Water.Atlas.Displacement.OverrideMinTexelSize"),
		GOverrideMinTexelSize,
		TEXT("When > 0, overrides the minimum displacement texel size (world units). When 0, the texel size is tied to the LOD0 water geometry quad edge length."),
		ECVF_RenderThreadSafe);

	// Hard floor (world units, 1mm) on any derived texel size: the bootstrap shape texel before the first water mesh reports its geometry density,
	// and the finest normals target when the camera hugs the surface.
	static constexpr float MinTexelSizeFloorWorld = 0.1f;

	static float GFarDistance = 400000.0f;
	static FAutoConsoleVariableRef CVarFarDistance(
		TEXT("r.Water.Atlas.FarDistance"),
		GFarDistance,
		TEXT("Far viewing distance (world units) used to determine the number of active atlas LODs."),
		ECVF_RenderThreadSafe);

	static bool GEnableNormalsPages = true;
	static FAutoConsoleVariableRef CVarEnableNormalsPages(
		TEXT("r.Water.Atlas.Normal.Enable"),
		GEnableNormalsPages,
		TEXT("Normals pages (pixel-rate shading normals, RGB10A2 world normals atlas). When off, the whole normals ladder is disabled - no allocation, page culling, generation, or sampling (vertex normals everywhere) - bounding the entire normals-page cost for profiling. Changing this reallocates the atlas."),
		ECVF_RenderThreadSafe);

	// Recreates the water mesh proxies so their construction-time velocity opt-in re-evaluates.
	static void RefreshWaterMeshRenderState(IConsoleVariable*)
	{
		// Ini-time cvar application can run before UObject init or off the game thread; proxies created later pick the value up anyway.
		if (!UObjectInitialized() || !IsInGameThread())
		{
			return;
		}

		for (TObjectIterator<UWaterMeshComponent> It; It; ++It)
		{
			if (IsValid(*It) && It->IsRegistered())
			{
				It->MarkRenderStateDirty();
			}
		}
	}

	static TAutoConsoleVariable<bool> CVarAtlasEnable(
		TEXT("r.Water.Atlas.Enable"),
		false,
		TEXT("Enable the water displacement atlas. Mobile is not currently supported."),
		FConsoleVariableDelegate::CreateStatic(&RefreshWaterMeshRenderState),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<bool> CVarMotionVectors(
		TEXT("r.Water.Atlas.MotionVectors"),
		true,
		TEXT("Water surface motion vectors: retains the previous frame's shape atlas and finite-differences it in the velocity pass, so inputs need not author velocity. Doubles the shape atlas allocation."),
		FConsoleVariableDelegate::CreateStatic(&RefreshWaterMeshRenderState),
		ECVF_RenderThreadSafe);

	static float GZoneOverlapHeadroom = 0.5f;
	static FAutoConsoleVariableRef CVarZoneOverlapHeadroom(
		TEXT("r.Water.Atlas.ZoneOverlapHeadroom"),
		GZoneOverlapHeadroom,
		TEXT("Extra atlas page capacity, as a fraction of the summed per-view capacity, reserved per water zone stacked in XY beyond the first\n")
		TEXT("(measured on the registered water zones' bounds: 2 stacked zones -> 1 + h, 3 -> 1 + 2h; zones side by side -> no headroom).\n")
		TEXT("Stacked zones (e.g. a lake under the landscape beneath an ocean) each hold their own pages for the same tile. Changing this reallocates the atlases."),
		ECVF_RenderThreadSafe);

	static_assert(WATER_NORMALS_PAGE_RES_TOTAL % 8 == 0, "Generation remaps 64-thread groups onto 8x8 texel blocks");

	bool IsAtlasFormatSupported(EPixelFormat InFormat)
	{
		const EPixelFormatCapabilities RequiredCaps = InFormat == NormalsAtlasFormat ? EPixelFormatCapabilities::TypedUAVStore : EPixelFormatCapabilities::TypedUAVLoad | EPixelFormatCapabilities::TypedUAVStore;
		return UE::PixelFormat::HasCapabilities(InFormat, RequiredCaps);
	}

	bool IsAtlasEnabled()
	{
		if (!CVarAtlasEnable.GetValueOnAnyThread() || !GRHIGlobals.IsRHIInitialized)
		{
			return false;
		}

		// RHI capabilities are fixed for the process. Do not cache before RHI initialization.
		static const bool bDisplacementSupported = []()
		{
			const bool bSupported = IsAtlasFormatSupported(DisplacementAtlasFormat);
			if (!bSupported)
			{
				UE_LOGF(LogWater, Warning, "Water atlases disabled: PF_FloatRGBA typed UAV load/store support is unavailable.");
			}

			return bSupported;
		}();

		if (!bDisplacementSupported || !AreNormalsPagesEnabled())
		{
			return bDisplacementSupported;
		}

		static const bool bNormalsFormatsSupported = []()
		{
			const bool bNormalsSupported = IsAtlasFormatSupported(NormalsAtlasFormat);
			const bool bNormalsDisplacementSupported = IsAtlasFormatSupported(NormalsDisplacementFormat);
			if (!bNormalsSupported || !bNormalsDisplacementSupported)
			{
				UE_LOGF(LogWater, Warning, "Water atlases disabled while normals pages are enabled: required typed UAV capabilities are unavailable (PF_A2B10G10R10 store: %d, PF_R32G32_UINT load/store: %d).",
					bNormalsSupported, bNormalsDisplacementSupported);
			}
			
			return bNormalsSupported && bNormalsDisplacementSupported;
		}();

		return bNormalsFormatsSupported;
	}

	bool AreNormalsPagesEnabled()
	{
		return GEnableNormalsPages;
	}

	bool AreMotionVectorsEnabled()
	{
		return CVarMotionVectors.GetValueOnAnyThread();
	}

	float GetMinShapeTexelSize(float GeometryQuadEdgeLength)
	{
		const float Override = GOverrideMinTexelSize;
		if (Override > 0.0f)
		{
			return Override;
		}

		// Bootstrap fallback until the first water mesh has reported its geometry density.
		return GeometryQuadEdgeLength > 0.0f ? GeometryQuadEdgeLength : MinTexelSizeFloorWorld;
	}

	int32 GetDisplacementPageResTotal(float MinShapeTexelSize, float LOD0Distance)
	{
		// Texels match the LOD0 geometry quad edge, so size pages such that the LOD0 shape ring
		// (radius = WATER_SHAPE_PAGES_PER_RING_SIDE/2 pages) reaches the distance out to which LOD0 geometry is used.
		// Fall back to a typical usable res when no water mesh has reported yet.
		const int32 UsableTexels = (LOD0Distance > 0.0f && MinShapeTexelSize > 0.0f)
			? FMath::Max(1, FMath::CeilToInt(LOD0Distance / ((WATER_SHAPE_PAGES_PER_RING_SIDE / 2.0f) * MinShapeTexelSize)))
			: 32;
		const int32 PageResRaw = UsableTexels + WATER_SHAPE_PAGE_GUTTER;
		// Displacement generation thread group size is 8x8 so keep multiple of that.
		const int32 PageResUnclamped = FMath::DivideAndRoundUp(PageResRaw, 8) * 8;

		// Clamp to sane limits. Note this res includes a 3 texel gutter for forward-difference normal sampling.
		return FMath::Clamp(PageResUnclamped, 8, 128);
	}

	float GetShapePageExtentLOD0(double ObserverZ, double WaterZ, uint32 PageResTotal, float MinShapeTexelSize, float LOD0Distance, int32 GeometryMaxLOD)
	{
		const float MinPageExtent = GetMinShapePageExtent(PageResTotal, MinShapeTexelSize);

		// Mirror the water mesh's own vertical LOD selection so the atlas coarsens exactly when
		// the mesh finishes morphing to the next LOD, keeping texel size = quad edge * 2^LowestLOD at any altitude.
		const double Height = FMath::Abs(ObserverZ - WaterZ);
		// Fall back to the LOD0 shape ring radius (page res was sized from LOD0Distance, so this is close).
		const float EffectiveLOD0Distance = LOD0Distance > 0.0f ? LOD0Distance : (WATER_SHAPE_PAGES_PER_RING_SIDE / 2.0f) * MinPageExtent;
		// GetLOD0Distance() = GetLODDistance(0, LODScale) = 2 * LODScale, so recover the geometry LOD scale from it.
		const float GeometryLODScale = EffectiveLOD0Distance * 0.5f;

		// The mesh clamps its own LOD selection to its quadtree depth, so the extent ladder stops exactly where the geometry stops coarsening.
		const int32 MaxSteps = GeometryMaxLOD >= 0 ? GeometryMaxLOD : (int32)MaxLODCount;
		const int32 Steps = GeometryLODScale > 0.0f
			? FMath::Clamp(FMath::FloorToInt(FWaterQuadTree::GetFloatLODForHeight((float)Height, GeometryLODScale)), 0, MaxSteps)
			: 0;

		return MinPageExtent * FMath::Pow(2.0f, (float)Steps);
	}

	float GetShapeHeightLODAlpha(double ObserverZ, double WaterZ, uint32 PageResTotal, float MinShapeTexelSize, float LOD0Distance, int32 GeometryMaxLOD)
	{
		const float MinPageExtent = GetMinShapePageExtent(PageResTotal, MinShapeTexelSize);
		const double Height = FMath::Abs(ObserverZ - WaterZ);
		const float EffectiveLOD0Distance = LOD0Distance > 0.0f ? LOD0Distance : (WATER_SHAPE_PAGES_PER_RING_SIDE / 2.0f) * MinPageExtent;
		const float GeometryLODScale = EffectiveLOD0Distance * 0.5f;
		if (GeometryLODScale <= 0.0f)
		{
			return 0.0f;
		}

		const float FloatLOD = FWaterQuadTree::GetFloatLODForHeight((float)Height, GeometryLODScale);
		// No blend once the ladder is clamped at the geometry's coarsest LOD - there is no next step to blend towards.
		const int32 MaxSteps = GeometryMaxLOD >= 0 ? GeometryMaxLOD : (int32)MaxLODCount;
		if (FloatLOD >= (float)MaxSteps)
		{
			return 0.0f;
		}

		return FMath::Frac(FMath::Max(FloatLOD, 0.0f));
	}

	// Continuous screen-density target at a given height: one texel spans PixelsPerTexel screen pixels on water at the viewer's distance (rung quantization happens separately, purely for stability).
	static float GetNormalsTargetTexelSizeForHeight(float Height, float ScreenWidth, float TanHalfFovH, float PixelsPerTexel)
	{
		if (PixelsPerTexel <= 0.0f || ScreenWidth <= 0.0f || TanHalfFovH <= 0.0f)
		{
			return 0.0f;
		}

		const float Target = Height * 2.0f * TanHalfFovH * PixelsPerTexel / ScreenWidth;
		return FMath::Max(Target, MinTexelSizeFloorWorld);
	}

	float GetNormalsTargetTexelSize(double ObserverZ, double WaterZ, float ScreenWidth, float TanHalfFovH, float InNormalsPixelsPerTexel)
	{
		return GetNormalsTargetTexelSizeForHeight((float)FMath::Abs(ObserverZ - WaterZ), ScreenWidth, TanHalfFovH, InNormalsPixelsPerTexel);
	}

	FWaterAtlasSettings ReadWaterAtlasSettings()
	{
		FWaterAtlasSettings Settings;
		Settings.NormalsPixelsPerTexel = GNormalsPixelsPerTexel;
		Settings.FarDistance = GFarDistance;
		Settings.bNormalsPagesEnabled = AreNormalsPagesEnabled();
		return Settings;
	}

	// Rungs per octave of the normals anchor's quantization ladder (absolute, base 1 cm). Quantization
	// exists purely for stability - each frame regenerates normals pages against its own ladder. More rungs track the PixelsPerTexel target
	// tighter (less overshoot) but re-anchor more often as the viewer's height changes.
	static constexpr float NormalsAnchorStepsPerOctave = 2.0f;

	float GetMinShapePageExtent(uint32 PageResTotal, float MinShapeTexelSize)
	{
		// No pow2 rounding so LOD0 texels exactly match the water geometry grid edge length.
		return MinShapeTexelSize * (float)(PageResTotal - WATER_SHAPE_PAGE_GUTTER);
	}

	float GetFarDistance()
	{
		return GFarDistance;
	}

	uint32 ComputeNumActiveShapeLODs(float PageExtentLOD0, float FarDistance, uint32 MaxNumLODs)
	{
		// Even snapping can offset the observer from the grid center by almost two pages.
		const float BaseRadius = (WATER_SHAPE_PAGES_PER_RING_SIDE / 2.0f - 2.0f) * PageExtentLOD0;
		if (BaseRadius <= 0.0f || FarDistance <= BaseRadius)
		{
			return 1u;
		}
		const uint32 N = static_cast<uint32>(FMath::CeilToInt(FMath::Log2(FarDistance / BaseRadius))) + 1u;
		return FMath::Clamp(N, 1u, MaxNumLODs);
	}

	FLadderConfig GetShapeLadderConfig(const FLadderContext& Context)
	{
		FLadderConfig Config;
		Config.AnchorPageExtent = GetShapePageExtentLOD0(Context.ObserverZ, Context.WaterLevelZ, Context.PageResTotal, Context.MinShapeTexelSize, Context.LOD0Distance, Context.GeometryMaxLOD);
		Config.ClipmapRes = WATER_SHAPE_PAGES_PER_RING_SIDE;
		Config.NumRings = ComputeNumActiveShapeLODs(Config.AnchorPageExtent, Context.Settings.FarDistance, MaxLODCount);
		return Config;
	}

	FLadderConfig GetNormalsLadderConfig(const FLadderContext& Context)
	{
		FLadderConfig Config;

		// The toggle turns the whole normals ladder off: no reservation, page culling, generation, or sampling.
		if (!Context.Settings.bNormalsPagesEnabled || Context.MinShapeTexelSize <= 0.0f)
		{
			return Config;
		}

		const float ScreenWidth = Context.ScreenWidth;
		const float TanHalfFovH = Context.TanHalfFovH;
		const float PixelsPerTexel = Context.Settings.NormalsPixelsPerTexel;
		if (PixelsPerTexel <= 0.0f || ScreenWidth <= 0.0f || TanHalfFovH <= 0.0f)
		{
			return Config;
		}

		const float NormalsUsableTexels = (float)(Context.PageResTotal - WATER_NORMALS_PAGE_GUTTER);

		// Density: pages per ring side such that one normals texel spans PixelsPerTexel screen pixels at every ring handoff. Texel size and pixel footprint both grow linearly with distance, so their ratio
		// is constant across the whole frustum - this is THE global quality control, and it responds continuously (quantized to a multiple of 4 for the cull's ring-walk parity math).
		// Screen px per texel at a ring's outer edge = ScreenWidth / (ClipmapRes * Usable * TanHalfFovH).
		const float IdealClipmapRes = ScreenWidth / (PixelsPerTexel * NormalsUsableTexels * FMath::Max(0.01f, TanHalfFovH));
		// Ceil like the original scheme, so the delivered density is never below the request.
		Config.ClipmapRes = (uint32)FMath::Clamp(FMath::DivideAndRoundUp(FMath::CeilToInt(IdealClipmapRes), 4) * 4, 8, (int32)WATER_PAGE_KEY_MAX_GRID_RES);

		// Anchor: the refinement floor near the viewer - the PPT target at the closest visible water (distance ~= height; finer would be subpixel), floored by MinTexelSizeFloorWorld (folded into the target).
		// Quantized DOWN (never coarser than the budget) onto a fixed rung ladder for stability; each frame's table uses that frame's anchor.
		// Deliberately NO relation to the shape ladder and NO disable heuristics: normals pages carry full-band world normals (including content vertex normals cannot represent, e.g. breaking-wave curls),
		// so they exist wherever water is visible; only EnableNormalsPages turns them off.
		const float Height = FMath::Max((float)FMath::Abs(Context.ObserverZ - Context.WaterLevelZ), 1.0f);
		const float TargetTexelSize = GetNormalsTargetTexelSizeForHeight(Height, ScreenWidth, TanHalfFovH, PixelsPerTexel);
		if (TargetTexelSize <= 0.0f)
		{
			return Config;
		}
		const float QuantizedTexel = FMath::Exp2(FMath::Floor(FMath::Log2(TargetTexelSize) * NormalsAnchorStepsPerOctave) / NormalsAnchorStepsPerOctave);
		Config.AnchorPageExtent = QuantizedTexel * NormalsUsableTexels;

		// Allow for the same two-page observer offset as the shape ring count.
		const float BaseRadius = (Config.ClipmapRes / 2.0f - 2.0f) * Config.AnchorPageExtent;
		const float FarDistance = Context.Settings.FarDistance;
		Config.NumRings = (BaseRadius > 0.0f && FarDistance > BaseRadius)
			? FMath::Clamp((uint32)FMath::CeilToInt(FMath::Log2(FarDistance / BaseRadius)) + 1u, 1u, MaxLODCount)
			: 1u;

		return Config;
	}

	FWaterLadderGridAnchors ComputeWaterLadderGridAnchors(const FVector2d& ObserverXY, const FVector3d& PreViewTranslation, const FLadderConfig& Ladder)
	{
		FWaterLadderGridAnchors GridAnchors;
		if (!Ladder.IsEnabled())
		{
			return GridAnchors;
		}

		GridAnchors.NumLODs = Ladder.NumRings;
		GridAnchors.ObserverTranslatedSpace = FVector2f((float)(ObserverXY.X + PreViewTranslation.X), (float)(ObserverXY.Y + PreViewTranslation.Y));

		for (uint32 LodIndex = 0; LodIndex < WATER_MAX_ANCHOR_LODS; ++LodIndex)
		{
			const double PageExtent = (double)Ladder.AnchorPageExtent * (double)(1ull << LodIndex);
			const int64 ObserverTileX = FMath::FloorToInt64(ObserverXY.X / PageExtent);
			const int64 ObserverTileY = FMath::FloorToInt64(ObserverXY.Y / PageExtent);
			checkSlow(FMath::Abs(ObserverTileX) < (1ll << 30) && FMath::Abs(ObserverTileY) < (1ll << 30));

			// Grid center = observer tile snapped down to even.
			GridAnchors.GridCenterWorld[LodIndex] = FVector2d((double)(ObserverTileX & ~1ll) * PageExtent, (double)(ObserverTileY & ~1ll) * PageExtent);
			const double GridCenterX = GridAnchors.GridCenterWorld[LodIndex].X + PreViewTranslation.X;
			const double GridCenterY = GridAnchors.GridCenterWorld[LodIndex].Y + PreViewTranslation.Y;
			GridAnchors.PerLOD[LodIndex] = FVector4f((float)GridCenterX, (float)GridCenterY,
				FMath::AsFloat((uint32)(int32)ObserverTileX), FMath::AsFloat((uint32)(int32)ObserverTileY));
		}

		return GridAnchors;
	}

	uint32 ComputeActivePageCapacity(const FLadderConfig& Ladder, float TanHalfFovH)
	{
		if (!Ladder.IsEnabled())
		{
			return 0u;
		}
		// Ring 0 pages surround the camera and are visible from any direction: horizontal near-surface
		// views still require most of them. Scale only the outer rings by TanHalfFovH - those are
		// distant, their visible fraction narrows proportionally with the frustum.
		const float FovScale = FMath::Max(TanHalfFovH, 0.01f);
		const uint32 PagesRing0 = Ladder.ClipmapRes * Ladder.ClipmapRes;
		const float Pages = PagesRing0 + FovScale * (float)((Ladder.NumRings - 1u) * 3u * PagesRing0 / 4u);
		const uint32 Raw = static_cast<uint32>(AllocateProportion * Pages);
		// Always allocate at least one full row so the atlas is never zero-sized.
		return FMath::Max(WATER_ATLAS_WIDTH_PAGES, (Raw + WATER_ATLAS_WIDTH_PAGES - 1u) / WATER_ATLAS_WIDTH_PAGES * WATER_ATLAS_WIDTH_PAGES);
	}

	uint32 RoundUpToAtlasRows(uint32 PageCount)
	{
		return FMath::Max(WATER_ATLAS_WIDTH_PAGES, (PageCount + WATER_ATLAS_WIDTH_PAGES - 1u) / WATER_ATLAS_WIDTH_PAGES * WATER_ATLAS_WIDTH_PAGES);
	}

	float GetZoneOverlapCapacityScale(int32 MaxStackedZones)
	{
		return 1.0f + FMath::Max(GZoneOverlapHeadroom, 0.0f) * (float)FMath::Max(MaxStackedZones - 1, 0);
	}

	uint32 ComputeActiveHashTableSize(uint32 ActiveAtlasPageCapacity)
	{
		// 2x for a healthy hash table size to minimize collisions.
		return ActiveAtlasPageCapacity * 2u;
	}

	FWaterDataAtlasParams ComputeCurrentAtlasParams(float MaxScreenWidth, float MaxTanHalfFovH, int32 NumViews, float MinShapeTexelSize, float LOD0Distance, int32 GeometryMaxLOD, float ZoneOverlapScale)
	{
		FWaterDataAtlasParams Params;
		// PixelsPerTexel drives the per-frame normals ladder (GetNormalsLadderConfig), not the shape page
		// resolution, so it deliberately does not force a reallocation here.
		Params.MinShapeTexelSize = MinShapeTexelSize;
		Params.LOD0Distance = LOD0Distance;
		Params.GeometryMaxLOD = GeometryMaxLOD;
		Params.FarDistance = GFarDistance;
		Params.MaxScreenWidth = MaxScreenWidth;
		Params.MaxTanHalfFovH = MaxTanHalfFovH;
		Params.NumViews = NumViews;
		// The normals toggle is an allocation property (whether the normals atlas exists), so toggling it must reallocate.
		Params.bNormalsPagesEnabled = AreNormalsPagesEnabled();
		Params.bMotionVectorsEnabled = AreMotionVectorsEnabled();
		Params.ZoneOverlapScale = ZoneOverlapScale;
		return Params;
	}
}

uint32 FWaterAtlasViewIndices::Add(uint32 ViewKey)
{
	const int32 ExistingIndex = ViewKeys.Find(ViewKey);
	if (ExistingIndex != INDEX_NONE)
	{
		return static_cast<uint32>(ExistingIndex);
	}

	if (ViewKeys.Num() >= WATER_PAGE_KEY_MAX_VIEWS)
	{
		return UINT32_MAX;
	}

	return static_cast<uint32>(ViewKeys.Add(ViewKey));
}

uint32 FWaterAtlasViewIndices::Find(uint32 ViewKey) const
{
	return static_cast<uint32>(ViewKeys.Find(ViewKey));
}

void SetWaterLadderGridAnchorParameters(FWaterLadderGridAnchorParameters& OutParameters, const WaterAtlasLayout::FWaterLadderGridAnchors& InGridAnchors)
{
	for (uint32 LodIndex = 0; LodIndex < WATER_MAX_ANCHOR_LODS; ++LodIndex)
	{
		OutParameters.InLadderGridAnchors[LodIndex] = InGridAnchors.PerLOD[LodIndex];
	}

	OutParameters.InLadderObserverTranslated = FVector4f(InGridAnchors.ObserverTranslatedSpace.X, InGridAnchors.ObserverTranslatedSpace.Y, (float)InGridAnchors.NumLODs, 0.0f);
}

FWaterWaveInfoParameters FWaterZoneStaticInfo::MakeWaterInfoParameters(const FVector3d& PreViewTranslation) const
{
	FWaterWaveInfoParameters Parameters;
	FRHITexture* InfoTexture = TextureArray;
	Parameters.InWaterInfoTexture = InfoTexture ? InfoTexture : GBlackArrayTexture->TextureRHI.GetReference();
	Parameters.InWaterInfoTextureSize = FVector2f(InfoTexture ? InfoTexture->GetDesc().Extent : FIntPoint(1, 1));
	Parameters.InWaterInfoNumSlices = InfoTexture ? static_cast<uint32>(NumSlices) : 0u;
	Parameters.InWaterInfoHeightExtent = HeightExtents;
	Parameters.InWaterInfoGroundZMin = GroundZMin;

	// Translate in double precision to match the atlas positions used for the depth lookup.
	for (int32 SliceIndex = 0; SliceIndex < WATER_INFO_MAX_SLICES; ++SliceIndex)
	{
		const FVector4d& SliceAABB = SliceAABBs[SliceIndex];
		Parameters.InWaterInfoAABBsViewRelative[SliceIndex] = FVector4f(
			static_cast<float>(SliceAABB.X + PreViewTranslation.X),
			static_cast<float>(SliceAABB.Y + PreViewTranslation.Y),
			static_cast<float>(SliceAABB.Z + PreViewTranslation.X),
			static_cast<float>(SliceAABB.W + PreViewTranslation.Y));
	}

	return Parameters;
}

void FWaterStaticInfoData::UpdateZones(const FWaterZoneStaticInfoUpdate& Update)
{
	TArray<FWaterZoneStaticInfo, TInlineAllocator<4>> NewZones;
	for (const FWaterZoneStaticInfoUpdate::FEntry& Entry : Update.Entries)
	{
		if (!WaterAtlasLayout::IsAtlasZoneIndex(Entry.ZoneIndex))
		{
			continue;
		}

		if (NewZones.Num() <= Entry.ZoneIndex)
		{
			NewZones.SetNum(Entry.ZoneIndex + 1);
		}

		// A pending texture update can reuse the previous texture only while the same actor owns this index.
		const FWaterZoneStaticInfo& Previous = GetZone(Entry.ZoneIndex);
		FWaterZoneStaticInfo& Zone = NewZones[Entry.ZoneIndex];
		Zone = Entry.Info;
		if (Entry.TextureReference)
		{
			FRHITexture* Texture = Entry.TextureReference->GetReferencedTexture();
			Zone.TextureArray = Texture ? Texture->GetTexture2DArray() : nullptr;
		}

		if (!Zone.IsReady() && Previous.ZoneObjectKey == Zone.ZoneObjectKey)
		{
			Zone = Previous;
			Zone.OverlapPriority = Entry.Info.OverlapPriority;
			Zone.SurfaceBounds = Entry.Info.SurfaceBounds;
		}
	}

	Zones = MoveTemp(NewZones);
}

const FWaterZoneStaticInfo& FWaterStaticInfoData::GetZone(int32 InZoneIndex) const
{
	static const FWaterZoneStaticInfo NotReady;
	return Zones.IsValidIndex(InZoneIndex) ? Zones[InZoneIndex] : NotReady;
}

FFloatInterval FWaterStaticInfoData::GetZoneSurfaceZRange(int32 InZoneIndex) const
{
	const FWaterZoneStaticInfo& Zone = GetZone(InZoneIndex);
	if (Zone.IsReady())
	{
		return FFloatInterval(Zone.HeightExtents.X, Zone.HeightExtents.Y);
	}

	return Zone.SurfaceBounds.IsValid ? FFloatInterval(float(Zone.SurfaceBounds.Min.Z), float(Zone.SurfaceBounds.Max.Z)) : FFloatInterval();
}
