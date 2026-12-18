// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/StaticArray.h"
#include "ConvexVolume.h"
#include "CoreMinimal.h"
#include "Math/Box.h"
#include "Math/Box2D.h"
#include "Math/Interval.h"
#include "PixelFormat.h"
#include "RenderGraphFwd.h"
#include "RHI.h"
#include "ShaderParameterMacros.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectKey.h"
#include "WaterViewDataDefinitions.h"


enum class EWaterPageKind : uint32
{
	Shape = WATER_PAGE_KIND_SHAPE,
	Normals = WATER_PAGE_KIND_NORMALS,
};

// Atlas layout constants; the shared C++/shader ones live in WaterViewDataDefinitions.h.
namespace WaterAtlasLayout
{
	inline bool IsAtlasZoneIndex(int32 ZoneIndex) { return ZoneIndex >= 0 && ZoneIndex < WATER_MAX_ZONES; }

	static constexpr EPixelFormat DisplacementAtlasFormat = PF_FloatRGBA;
	static constexpr EPixelFormat NormalsAtlasFormat = PF_A2B10G10R10;
	static constexpr EPixelFormat NormalsDisplacementFormat = PF_R32G32_UINT;

	// Requires an initialized RHI. Displacement compositing needs typed UAV loads/stores; resolved normals only need stores.
	bool IsAtlasFormatSupported(EPixelFormat InFormat);

	// MaxLODCount must cover the shape rings for FarDistance plus the normals ladder offset below them.
	static constexpr uint32 MaxLODCount = 15;
	static constexpr uint32 NumPagesLOD0 = WATER_SHAPE_PAGES_PER_RING_SIDE * WATER_SHAPE_PAGES_PER_RING_SIDE;
	static constexpr uint32 NumPagesLOD1 = 3u * NumPagesLOD0 / 4u;
	// Provisional capacity heuristic; revisit during atlas sizing validation.
	static constexpr float  AllocateProportion = 0.8f;

	// Displacement atlas page resolution including gutter, sized so the LOD0 shape ring reaches LOD0Distance.
	// Game thread only - render-thread code must use the value snapshotted at Initialize().
	int32 GetDisplacementPageResTotal(float MinShapeTexelSize, float LOD0Distance);

	// Minimum shape displacement texel size (world units): OverrideMinTexelSize cvar if > 0, else the geometry quad edge length passed in, else a hardcoded 1mm floor.
	float GetMinShapeTexelSize(float GeometryQuadEdgeLength);

	// Minimum LOD0 page extent: MinShapeTexelSize * usable texels.
	float GetMinShapePageExtent(uint32 PageResTotal, float MinShapeTexelSize);

	// Height-derived LOD0 page extent. Steps in powers of two on the geometry LOD ladder: texel size = quad edge * 2^k while height is within LOD0Distance * 2^k,
	// capped at the geometry's coarsest LOD (GeometryMaxLOD; -1 = not yet reported).
	float GetShapePageExtentLOD0(double ObserverZ, double WaterZ, uint32 PageResTotal, float MinShapeTexelSize, float LOD0Distance, int32 GeometryMaxLOD);

	// Blend factor (0..1) towards the next GetShapePageExtentLOD0 ladder step for the current viewer height.
	// Mirrors the geometry's HeightLODFactor so shading normals can transition smoothly when the extent doubles.
	float GetShapeHeightLODAlpha(double ObserverZ, double WaterZ, uint32 PageResTotal, float MinShapeTexelSize, float LOD0Distance, int32 GeometryMaxLOD);

	// Screen-density texel-size target at the viewer's height above water.
	float GetNormalsTargetTexelSize(double ObserverZ, double WaterZ, float ScreenWidth, float TanHalfFovH, float InNormalsPixelsPerTexel);

	// Far viewing distance used to determine active LOD count (r.Water.Atlas.FarDistance).
	float GetFarDistance();

	// Number of active shape LODs needed to cover FarDistance with the given PageExtentLOD0, clamped to MaxLODs.
	uint32 ComputeNumActiveShapeLODs(float PageExtentLOD0, float FarDistance, uint32 MaxNumLODs);

	// Ring ladder configuration of one data atlas for one view: ring-0 page extent, pages per ring side, and ring count. Zeroed when the atlas's pages are off.
	struct FLadderConfig
	{
		float  AnchorPageExtent = 0.0f;  // ring-0 page extent (cm); rings double outward from it
		uint32 ClipmapRes = 0;  // pages per ring side
		uint32 NumRings   = 0;  // rings to cover FarDistance from the anchor

		bool IsEnabled() const { return AnchorPageExtent > 0.0f && ClipmapRes > 0 && NumRings > 0; }
		uint32 GetTheoreticalPageCount() const { return IsEnabled() ? ClipmapRes * ClipmapRes + (NumRings - 1u) * 3u * ClipmapRes * ClipmapRes / 4u : 0u; }
		bool operator==(const FLadderConfig& Other) const { return AnchorPageExtent == Other.AnchorPageExtent && ClipmapRes == Other.ClipmapRes && NumRings == Other.NumRings; }
		bool operator!=(const FLadderConfig& Other) const { return !(*this == Other); }
	};

	// Capture of current settings that impact the atlas to ensure consistency between GT and RT.
	struct FWaterAtlasSettings
	{
		float NormalsPixelsPerTexel = 0.0f;
		float FarDistance = 0.0f;
		bool  bNormalsPagesEnabled = false;
	};
	FWaterAtlasSettings ReadWaterAtlasSettings();

	// Inputs to a per-view ladder derivation: the view, the atlas allocation snapshots, and the frame's settings latch.
	struct FLadderContext
	{
		double ObserverZ = 0.0;
		double WaterLevelZ = 0.0;         // water surface height under the view
		float  ScreenWidth = 0.0f;
		float  TanHalfFovH = 1.0f;
		uint32 PageResTotal = 0;          // allocated page resolution including gutter
		float  MinShapeTexelSize = 0.0f;  // allocation-time snapshot
		float  LOD0Distance = 0.0f;
		int32  GeometryMaxLOD = -1;       // water quadtree's coarsest LOD; -1 until a mesh reports
		FWaterAtlasSettings Settings;
	};

	// Shape ladder derivation for one view: height-driven anchor, fixed ClipmapRes, rings to cover FarDistance.
	FLadderConfig GetShapeLadderConfig(const FLadderContext& Context);

	// Normals ladder derivation for one view. The anchor is driven purely by the PixelsPerTexel target, quantized to a fixed rung ladder for stability:
	// each frame rebuilds its table against its own ladder, including when the anchor changes.
	FLadderConfig GetNormalsLadderConfig(const FLadderContext& Context);

	// Per-LOD observer grid anchors computed in double/int64. PerLOD[L].xy = grid center in translated world space,
	// PerLOD[L].zw = asfloat(int2 ObserverTile) where ObserverTile = floor(ObserverXY / (AnchorPageExtent * 2^L)).
	struct FWaterLadderGridAnchors
	{
		TStaticArray<FVector4f, WATER_MAX_ANCHOR_LODS> PerLOD = MakeUniformStaticArray<FVector4f, WATER_MAX_ANCHOR_LODS>(FVector4f(0.0f, 0.0f, 0.0f, 0.0f));
		// Per-LOD grid center in world space, exact in double: (ObserverTile & ~1) * PageExtent. Changes only when the observer crosses a 2x-extent boundary.
		TStaticArray<FVector2d, WATER_MAX_ANCHOR_LODS> GridCenterWorld = MakeUniformStaticArray<FVector2d, WATER_MAX_ANCHOR_LODS>(FVector2d(0.0, 0.0));
		FVector2f ObserverTranslatedSpace = FVector2f::ZeroVector;
		uint32 NumLODs = 0;  // active rings; 0 = ladder disabled
	};
	static_assert(MaxLODCount + 1 <= WATER_MAX_ANCHOR_LODS);

	FWaterLadderGridAnchors ComputeWaterLadderGridAnchors(const FVector2d& ObserverXY, const FVector3d& PreViewTranslation, const FLadderConfig& Ladder);
}

// Loose-uniform mirror of one ladder's grid anchors for compute passes ("InLadderGridAnchors" / "InLadderObserverTranslated" in HLSL).
BEGIN_SHADER_PARAMETER_STRUCT(FWaterLadderGridAnchorParameters, )
	SHADER_PARAMETER_ARRAY(FVector4f, InLadderGridAnchors, [WATER_MAX_ANCHOR_LODS])
	SHADER_PARAMETER(FVector4f, InLadderObserverTranslated)  // xy = observer (translated world), z = active LOD count
END_SHADER_PARAMETER_STRUCT()

void SetWaterLadderGridAnchorParameters(FWaterLadderGridAnchorParameters& OutParameters, const WaterAtlasLayout::FWaterLadderGridAnchors& InGridAnchors);

namespace WaterAtlasLayout
{
	// Page capacity for one atlas's ladder, rounded up to full columns; 0 when the ladder is disabled.
	// Ring 0 pages are visible from any direction so they are unscaled; outer rings scale by TanHalfFovH (full capacity at 90 degrees, linear below).
	uint32 ComputeActivePageCapacity(const FLadderConfig& Ladder, float TanHalfFovH = 1.f);

	// Hash table size for a given atlas page capacity (~2x for ~50% load factor).
	uint32 ComputeActiveHashTableSize(uint32 ActiveAtlasPageCapacity);

	// Rounds a page count up to whole atlas rows (at least one row).
	uint32 RoundUpToAtlasRows(uint32 PageCount);

	// Page capacity multiplier covering zones stacked in XY (each holds its own pages for a shared tile):
	// 1 + r.Water.Atlas.ZoneOverlapHeadroom * (MaxStackedZones - 1), so 1 for a single zone or zones side by side.
	float GetZoneOverlapCapacityScale(int32 MaxStackedZones);

	// All quantities that determine the atlas allocation. If any change, the atlas must be re-initialized.
	struct FWaterDataAtlasParams
	{
		// Effective min shape texel size (override cvar or geometry-derived)
		float MinShapeTexelSize = 0.f;
		// Water geometry LOD0 range - anchors the texel-size ladder thresholds
		float LOD0Distance = 0.f;
		// Water quadtree's coarsest LOD - caps the shape extent ladder
		int32 GeometryMaxLOD = -1;
		float FarDistance = 0.f;
		// Worst case over the persistent observers, so the values are stable across the frame's view families.
		float MaxScreenWidth = 0.f;
		float MaxTanHalfFovH = 0.f;
		int32 NumViews = 0;
		// Gates the whole normals ladder.
		bool bNormalsPagesEnabled = true;
		// Gates shape double-buffering, an allocation property.
		bool bMotionVectorsEnabled = false;
		// Capacity headroom for overlapping zones.
		float ZoneOverlapScale = 1.0f;

		bool operator==(const FWaterDataAtlasParams& Other) const
		{
			return MinShapeTexelSize == Other.MinShapeTexelSize && LOD0Distance == Other.LOD0Distance && ZoneOverlapScale == Other.ZoneOverlapScale
				&& GeometryMaxLOD == Other.GeometryMaxLOD && FarDistance == Other.FarDistance
				&& MaxScreenWidth == Other.MaxScreenWidth && MaxTanHalfFovH == Other.MaxTanHalfFovH && NumViews == Other.NumViews
				&& bNormalsPagesEnabled == Other.bNormalsPagesEnabled && bMotionVectorsEnabled == Other.bMotionVectorsEnabled;
		}
		bool operator!=(const FWaterDataAtlasParams& Other) const { return !(*this == Other); }
	};

	// Compute current allocation params from CVars + observer-set worst cases.
	FWaterDataAtlasParams ComputeCurrentAtlasParams(float MaxScreenWidth, float MaxTanHalfFovH, int32 NumViews, float MinShapeTexelSize, float LOD0Distance, int32 GeometryMaxLOD, float ZoneOverlapScale);

	// Requires displacement-format support; normals formats are required only while normals pages are enabled.
	bool IsAtlasEnabled();

	// Normals-page toggle, enables/disables the whole normals ladder.
	bool AreNormalsPagesEnabled();

	// Motion-vector toggle, gates shape atlas double-buffering.
	bool AreMotionVectorsEnabled();
}

// Render-thread registry shared by one atlas frame's view snapshots. Indices never move or get reused within that frame.
class FWaterAtlasViewIndices
{
public:
	// Returns the existing/new compact index, or UINT32_MAX when the packed key's writer capacity is exhausted. Render thread only.
	uint32 Add(uint32 ViewKey);

	// Returns UINT32_MAX for an unregistered writer; readers must not create new writers. Render thread only.
	uint32 Find(uint32 ViewKey) const;

private:
	TArray<uint32, TInlineAllocator<4>> ViewKeys;
};

// Per-frame atlas resources and layout. Per-view copies retain the shared resources and writer registry.
struct FWaterDataAtlasData
{
	// Persistent writer identity; query consumers use the primary writer snapshot.
	uint32 OwnerViewKey = 0;

	// Shared by this frame's view snapshots. New frames get fresh registries; retained snapshots keep their original mapping.
	TSharedRef<FWaterAtlasViewIndices> ViewIndices = MakeShared<FWaterAtlasViewIndices>();

	// Bind with this snapshot's anchors/buffers for page lookups. Preserve the index with previous-frame sampling constants.
	uint32 GetOwnerViewIndex() const { return ViewIndices->Find(OwnerViewKey); }

	/** Args for dispatch that populates the atlas. First value is the page-pool counter. */
	FRDGBufferRef ArgsBuffer = nullptr;

	// World-space origin of the primary view this frame's data was built from.
	FVector3d ObserverPositionWorldSpace;

	FVector3d PreViewTranslation = FVector3d::ZeroVector;

	// Grid anchors for Ladder around ObserverPositionWorldSpace, in PreViewTranslation's translated space.
	WaterAtlasLayout::FWaterLadderGridAnchors LadderGridAnchors;

	// This atlas's active page pool. Sizes the hash table and the AtlasPageToSlot buffer.
	uint32 AtlasPageCapacity = 0;

	// Includes gutter. Use this for shader dispatch - matches atlas allocation.
	uint32 PageResTotal = 0;

	// Usable texels per page: PageResTotal minus this atlas's gutter.
	uint32 UsableRes = 0;

	// Ring ladder for this frame (zeroed when this atlas's pages are disabled). Payload LODs are ring indices off AnchorPageExtent: extent = anchor * 2^LOD.
	WaterAtlasLayout::FLadderConfig Ladder;

	uint32 GetMaxTheoreticalPageCount() const { return Ladder.GetTheoreticalPageCount(); }
	uint32 GetHashTableSize() const { return WaterAtlasLayout::ComputeActiveHashTableSize(AtlasPageCapacity); }

	// Finest texel size (world units) for this view at ring 0. Detail finer than this can't be represented.
	float GetTexelSizeLOD0() const { return UsableRes > 0 ? Ladder.AnchorPageExtent / (float)UsableRes : 0.0f; }

	uint32 AtlasNumCols = 16;
	uint32 AtlasNumRows = 16;

	// Storage allocation epoch this data was built against; a mismatch means the GPU resources were replaced since.
	uint32 AllocationEpoch = 0;

	FRDGTextureRef AtlasRDGTexture = nullptr;
	FRDGTextureUAVRef AtlasRDGTextureUAV = nullptr;

	// Graph-local handles to persistent pooled buffers. The current frame's contents are rebuilt; double-buffered keys and slot mappings retain history.
	FRDGBufferRef HashTableBuffer = nullptr;           // Buffer<uint>  [GetHashTableSize()]
	FRDGBufferUAVRef HashTableUAV = nullptr;
	FRDGBufferRef HashTablePayloadBuffer = nullptr;    // StructuredBuffer<uint4> [GetHashTableSize()] - tile identity per slot
	FRDGBufferUAVRef HashTablePayloadUAV = nullptr;
	FRDGBufferRef AtlasPageToSlotBuffer = nullptr;     // Buffer<uint>            [AtlasPageCapacity] - atlas page index -> slot
	FRDGBufferUAVRef AtlasPageToSlotUAV = nullptr;
	FRDGBufferRef SlotToAtlasPageBuffer = nullptr;     // Buffer<uint>            [GetHashTableSize()] - slot -> atlas page index
	FRDGBufferUAVRef SlotToAtlasPageUAV = nullptr;
	FRDGBufferSRVRef SlotToAtlasPageSRV = nullptr;

	// Per-zone page bookkeeping, appended by every insertion that receives an atlas page (view culls, deferred cull, page requests).
	// Pages of all zones share one pool; these lists let per-zone consumers walk only their own zone's pages. Transient RDG, cleared per frame.
	FRDGBufferRef ZonePageCountBuffer = nullptr;       // Buffer<uint>            [WATER_MAX_ZONES] - raw atomic counter per zone index
	FRDGBufferUAVRef ZonePageCountUAV = nullptr;
	FRDGBufferRef ZonePageListBuffer = nullptr;        // Buffer<uint>            [WATER_MAX_ZONES * GetZonePageListStride()] - atlas page indices
	FRDGBufferUAVRef ZonePageListUAV = nullptr;

	// One zone can at most hold every page of the pool.
	uint32 GetZonePageListStride() const { return AtlasPageCapacity; }
};

// Layout constants of the previous frame's shape atlas.
struct FWaterDataAtlasPrevFrameData
{
	// Primary writer of the retained atlas; used by view-independent consumers such as queries.
	uint32 OwnerViewKey = 0;

	// Retains the packed writer indices used by the previous frame's hash table.
	TSharedRef<FWaterAtlasViewIndices> ViewIndices = MakeShared<FWaterAtlasViewIndices>();

	// Writers whose pages exist in the retained atlas. A view can use history only if its key is present.
	TArray<uint32, TInlineAllocator<4>> WriterViewKeys;

	WaterAtlasLayout::FLadderConfig Ladder;
	uint32 AtlasPageCapacity = 0;

	// Anchor view's grid anchors and translation origin of the retained frame.
	WaterAtlasLayout::FWaterLadderGridAnchors LadderGridAnchors;
	FVector3d PreViewTranslation = FVector3d::ZeroVector;

	// World-time step (s) from the retained frame to the current one.
	float DeltaSeconds = 0.0f;

	// Storage allocation epoch of the retained frame; a mismatch means its GPU resources were replaced since.
	uint32 AllocationEpoch = 0;

	uint32 GetHashTableSize() const { return WaterAtlasLayout::ComputeActiveHashTableSize(AtlasPageCapacity); }
};

/** Water and terrain heights for one zone. Wave generation and queries must sample the same slice in the same coordinate space. */
BEGIN_SHADER_PARAMETER_STRUCT(FWaterWaveInfoParameters, )
	/** Each slice covers a view's XY window. Blue stores normalized water height and alpha stores normalized ground height. */
	SHADER_PARAMETER_TEXTURE(Texture2DArray<float4>, InWaterInfoTexture)
	/** Width and height of one slice in texels. */
	SHADER_PARAMETER(FVector2f, InWaterInfoTextureSize)
	/** XY bounds of each slice, translated by the atlas view's PreViewTranslation before conversion to float. */
	SHADER_PARAMETER_ARRAY(FVector4f, InWaterInfoAABBsViewRelative, [WATER_INFO_MAX_SLICES])
	/** Number of valid windows. Zero when the water info texture is unavailable. */
	SHADER_PARAMETER(uint32, InWaterInfoNumSlices)
	/** Absolute minimum and maximum water Z in cm used to decode the blue channel. */
	SHADER_PARAMETER(FVector2f, InWaterInfoHeightExtent)
	/** Minimum ground Z in cm. The ground and water encodings share the same maximum Z. */
	SHADER_PARAMETER(float, InWaterInfoGroundZMin)
END_SHADER_PARAMETER_STRUCT()

/**
 * Selects the nearest zone in XY for a view or a height query. The game thread supplies actor bounds and the render thread supplies cached bounds.
 * Callers visit valid zones in index order so the lowest index wins an exact tie.
 */
class FWaterZoneSelection
{
public:
	/** Start a fresh search at an absolute world XY position. */
	explicit FWaterZoneSelection(const FVector2D& InPosition) : Position(InPosition) {}

	/** Return true when this candidate replaces the current choice. Containing zones all have zero distance, so priority decides overlaps. */
	bool TryUpdate(const FBox2D& Bounds, int32 OverlapPriority)
	{
		const double DistanceSquared = Bounds.ComputeSquaredDistanceToPoint(Position);
		if (BestDistanceSquared < 0.0 || DistanceSquared < BestDistanceSquared || (DistanceSquared == BestDistanceSquared && OverlapPriority > BestPriority))
		{
			BestDistanceSquared = DistanceSquared;
			BestPriority = OverlapPriority;
			return true;
		}

		return false;
	}

private:
	/** Fixed throughout this search, even when the point lies outside every zone. */
	FVector2D Position;

	/** Squared distance to the closest footprint so far. A negative value accepts the first valid candidate. */
	double BestDistanceSquared = -1.0;

	/** Higher priority wins when two candidates are equally close. */
	int32 BestPriority = 0;
};

// Static water info of one zone. Slices are per-view windows within this zone.
struct FWaterZoneStaticInfo
{
	// Actor identity distinguishes a replacement zone reusing the same index for temporal simulations.
	FObjectKey ZoneObjectKey;
	/** Snapshot of the actor's priority for render-thread queries without an explicit zone. */
	int32 OverlapPriority = 0;
	// Zone footprint at the water bodies' surface heights, available before the water info texture is ready.
	FBox SurfaceBounds = FBox(ForceInit);
	FTextureRHIRef TextureArray = nullptr;
	// Per-slice XY coverage window (MinX, MinY, MaxX, MaxY) in world space; with local-only tessellation each slice is a sliding window around its view.
	FVector4d SliceAABBs[WATER_INFO_MAX_SLICES] = { FVector4d(0, 0, 0, 0), FVector4d(0, 0, 0, 0), FVector4d(0, 0, 0, 0), FVector4d(0, 0, 0, 0) };
	int32 NumSlices = 0;
	FVector2f HeightExtents = FVector2f::ZeroVector;
	// World-space Z (cm) at normalized ground height 0 in the water info texture; height 1 maps to HeightExtents.Y.
	float GroundZMin = 0;

	// False while the zone's info texture is not ready (streaming in, async compile). Inputs of such a zone still generate,
	// without depth attenuation; the zone gets no normals pages until its info is ready.
	bool IsReady() const { return TextureArray.IsValid(); }

	/** Translate slice bounds into the atlas view's space. An unavailable texture binds a black array with zero valid slices. */
	FWaterWaveInfoParameters MakeWaterInfoParameters(const FVector3d& PreViewTranslation) const;
};

// Frame-global static info, independent of zones.
struct FWaterGlobalStaticInfo
{
	float Time = 0.0f;
	float MaxWaveHeight = 0.0f;
};

// Game-thread snapshot of the registered zones, including zones with a pending texture update.
struct FWaterZoneStaticInfoUpdate
{
	struct FEntry
	{
		int32 ZoneIndex = INDEX_NONE;
		FWaterZoneStaticInfo Info;

		/** Resolved on the render thread after the render target's queued initialization. */
		FTextureReferenceRHIRef TextureReference;
	};

	TArray<FEntry> Entries;
};

struct FWaterStaticInfoData
{
	FWaterGlobalStaticInfo Global;
	TArray<FWaterZoneStaticInfo, TInlineAllocator<4>> Zones;

	void UpdateZones(const FWaterZoneStaticInfoUpdate& Update);

	// Returns a shared empty entry for unknown indices.
	WATER_API const FWaterZoneStaticInfo& GetZone(int32 InZoneIndex) const;

	// Returns an invalid interval if neither the water info texture nor the water bodies provide surface heights.
	FFloatInterval GetZoneSurfaceZRange(int32 InZoneIndex) const;
};

/** Per-frame CPU data for culling water inputs before generation. */
struct FWaterInputsCullData
{
	struct FView
	{
		/** World-space view frustum, mirroring the GPU page cull's BoxCullFrustum test. */
		FConvexVolume Frustum;

		FVector2D ObserverXY = FVector2D::ZeroVector;

		/** Full 3D view origin, for the max-distance input fade (the page cull itself is planar). */
		FVector ObserverPosition = FVector::ZeroVector;

		/** Half-extent of the clipmap's coarsest ring around the observer (plus grid-snap slack).
		 *  No page can exist beyond this regardless of the frustum. */
		double CoverageHalfExtent = 0.0;
	};

	TArray<FView, TInlineAllocator<4>> Views;

	/** World XY positions that force-populate pages. Inputs near these stay alive even when offscreen. */
	TArray<FVector2D> RequestPositionsXY;

	/** Water zone of each request position (parallel to RequestPositionsXY); INDEX_NONE keeps inputs of any zone alive. */
	TArray<int32> RequestZoneIndices;

	/** Conservative extent of the page containing a request position (coarsest LOD page extent). */
	double RequestPageExtent = 0.0;

	/** False when a page requestor could not enumerate its positions on the CPU - culling must then be
	 *  skipped for the frame, since pages could be requested anywhere. */
	bool bEnabled = true;

	/** Clears per-frame contents, keeping array allocations for reuse. */
	void Reset()
	{
		Views.Reset();
		RequestPositionsXY.Reset();
		RequestZoneIndices.Reset();
		RequestPageExtent = 0.0;
		bEnabled = true;
	}
};

// Displacement-only band routing uniform buffer ("WaterInput" in HLSL). Created by
// FWaterInputProxy::CreateWaterInputUniformBuffer.
BEGIN_GLOBAL_SHADER_PARAMETER_STRUCT(FWaterInputUniformParameters, WATER_API)
	// 1 when the current dispatch writes normals pages.
	SHADER_PARAMETER(uint32, IsNormalsBand)
	SHADER_PARAMETER(float, ShapeRing0TexelSize)
	// Usable texels per page for the current dispatch's page kind (total minus gutter).
	SHADER_PARAMETER(uint32, PageResUsable)
	// Grid anchors of the dispatched kind's ladder.
	SHADER_PARAMETER_ARRAY(FVector4f, LadderGridAnchors, [WATER_MAX_ANCHOR_LODS])
END_GLOBAL_SHADER_PARAMETER_STRUCT()

// Displacement dispatch view built by FWaterStageDisplacement and passed to inputs by const reference.
// Atlas resources, page lists and phase selection belong to that generation invocation; inputs must not retain this view.
// TODO: Support hardware (raster) and software (compute) blending behind a shared compositing abstraction.
// Inputs should produce contributions and explicit blend operations rather than access atlas UAVs directly.
// Hardware normal blending may require a different representation and a resolve pass.
struct FWaterInputGenerateData
{
	FWaterDataAtlasData ShapeAtlasData;

	// Set when the normals atlas is active this frame.
	TOptional<FWaterDataAtlasData> NormalsAtlasData;

	FRDGBufferRef GenerateArgsBuffer = nullptr;

	FRDGBufferRef PageIndicesPerInput = nullptr;
	FRDGBufferSRVRef PageIndicesPerInputSRV = nullptr;

	// Stride of one (input, kind) page list in PageIndicesPerInput: the larger of the two atlases' page capacities, so either kind's list fits at any slot.
	uint32 PageListStride = 0;

	// Page list / indirect args slot for the current dispatch: InputIndex * 2 + page kind.
	uint32 PageListIndex = (uint32)-1;

	// Per-frame weight for the current dispatch's input; applied on top of the input's own authored Weight.
	float InputWeight = 1.0f;

	// Page kind being dispatched.
	EWaterPageKind PageKind = EWaterPageKind::Shape;

	bool IsNormalsPhase() const { return PageKind == EWaterPageKind::Normals; }

	// Atlas the current phase's page lists and writes target; the normals phase only runs when NormalsAtlasData is set.
	const FWaterDataAtlasData& GetAtlasData() const { return IsNormalsPhase() ? NormalsAtlasData.GetValue() : ShapeAtlasData; }

	// Selects the page list / indirect-args slot for InInputIndex in the current page kind's phase.
	void SetPageListForInput(uint32 InInputIndex) { PageListIndex = InInputIndex * WATER_PAGE_KIND_COUNT + (uint32)PageKind; }

	// Usable (non-gutter) page resolution of the atlas the current phase writes.
	uint32 GetPageResUsable() const { return GetAtlasData().UsableRes; }

	// Shader flag: whether this dispatch writes the normals band.
	uint32 GetIsNormalsBand() const { return IsNormalsPhase() ? 1u : 0u; }

	// Pages per ring side of the ladder the current phase writes.
	float GetPageLadderClipmapRes() const { return (float)GetAtlasData().Ladder.ClipmapRes; }

	uint32 MaxTotalPageIndices = 0;

	// Output texture pair for the current dispatch; a transient dummy stands in for whichever the phase does not write.
	// Shape phase writes the shape atlas; normals phase writes the composed-displacement scratch.
	FRDGTextureUAVRef OutDisplacementsUAV = nullptr;

	// Always-tracked (never skip-barrier) variant of OutDisplacementsUAV, for inputs whose successive dispatches must barrier against each other.
	FRDGTextureUAVRef OutDisplacementsTrackedUAV = nullptr;
};
