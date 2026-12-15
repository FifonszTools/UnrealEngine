// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once
#include "CoreMinimal.h"

#include "DynamicData/WaterRenderData.h"
#include "Stats/Stats.h"
#include "WaterSubsystem.h"

class FRDGBuilder;

// Atlas stats, set per frame by the owning atlas instance (DEFINE_STATs in WaterDataAtlasStorage.cpp).
DECLARE_FLOAT_COUNTER_STAT_EXTERN(TEXT("Displacement Atlas Memory (MB)"), STAT_WaterDisplacementAtlasMemoryMB, STATGROUP_Water, );
DECLARE_DWORD_COUNTER_STAT_EXTERN(TEXT("Displacement Atlas Resolution X"), STAT_WaterDisplacementAtlasResX, STATGROUP_Water, );
DECLARE_DWORD_COUNTER_STAT_EXTERN(TEXT("Displacement Atlas Resolution Y"), STAT_WaterDisplacementAtlasResY, STATGROUP_Water, );
DECLARE_DWORD_COUNTER_STAT_EXTERN(TEXT("Displacement Atlas Page Res"), STAT_WaterDisplacementAtlasPageRes, STATGROUP_Water, );
DECLARE_FLOAT_COUNTER_STAT_EXTERN(TEXT("Shape: LOD0 Coverage (m)"), STAT_WaterDisplacementAtlasExtentLOD0, STATGROUP_Water, );
DECLARE_FLOAT_COUNTER_STAT_EXTERN(TEXT("Shape: LOD0 Page Extent (m)"), STAT_WaterDisplacementAtlasPageExtentLOD0, STATGROUP_Water, );
DECLARE_FLOAT_COUNTER_STAT_EXTERN(TEXT("Shape: LOD0 Texel Size (cm)"), STAT_WaterDisplacementAtlasTexelSizeLOD0, STATGROUP_Water, );
DECLARE_DWORD_COUNTER_STAT_EXTERN(TEXT("Displacement Atlas Active Pages"), STAT_WaterDisplacementAtlasActivePages, STATGROUP_Water, );
DECLARE_FLOAT_COUNTER_STAT_EXTERN(TEXT("Displacement Atlas Usage (%)"), STAT_WaterDisplacementAtlasUsagePct, STATGROUP_Water, );
// Per-zone page counters, read back with the pool counter: zones holding pages, and pages held by every zone except the one holding the most
// (the page cost of the non-dominant zones; the largest zone is not necessarily the camera's).
DECLARE_DWORD_COUNTER_STAT_EXTERN(TEXT("Displacement Atlas Zones With Pages"), STAT_WaterDisplacementAtlasZonesWithPages, STATGROUP_Water, );
DECLARE_DWORD_COUNTER_STAT_EXTERN(TEXT("Displacement Atlas Pages Outside Largest Zone"), STAT_WaterDisplacementAtlasPagesOutsideLargestZone, STATGROUP_Water, );
// Normals atlas / ladder for the current frame; zeros when the ladder is disabled.
DECLARE_FLOAT_COUNTER_STAT_EXTERN(TEXT("Normals Atlas Memory (MB)"), STAT_WaterNormalsAtlasMemoryMB, STATGROUP_Water, );
DECLARE_DWORD_COUNTER_STAT_EXTERN(TEXT("Normals Atlas Active Pages"), STAT_WaterNormalsAtlasActivePages, STATGROUP_Water, );
DECLARE_FLOAT_COUNTER_STAT_EXTERN(TEXT("Normals Atlas Usage (%)"), STAT_WaterNormalsAtlasUsagePct, STATGROUP_Water, );
DECLARE_DWORD_COUNTER_STAT_EXTERN(TEXT("Normals Atlas Zones With Pages"), STAT_WaterNormalsAtlasZonesWithPages, STATGROUP_Water, );
DECLARE_DWORD_COUNTER_STAT_EXTERN(TEXT("Normals Atlas Pages Outside Largest Zone"), STAT_WaterNormalsAtlasPagesOutsideLargestZone, STATGROUP_Water, );
DECLARE_DWORD_COUNTER_STAT_EXTERN(TEXT("Normals: Pages Per Ring Side"), STAT_WaterDisplacementNormalsPagesPerRingSide, STATGROUP_Water, );
DECLARE_DWORD_COUNTER_STAT_EXTERN(TEXT("Normals: Num Rings"), STAT_WaterDisplacementNormalsNumRings, STATGROUP_Water, );
DECLARE_FLOAT_COUNTER_STAT_EXTERN(TEXT("Normals: Ring0 Page Extent (m)"), STAT_WaterDisplacementNormalsPageExtentRing0, STATGROUP_Water, );
DECLARE_FLOAT_COUNTER_STAT_EXTERN(TEXT("Normals: Ring0 Texel Size (cm)"), STAT_WaterDisplacementNormalsTexelSizeRing0, STATGROUP_Water, );
DECLARE_FLOAT_COUNTER_STAT_EXTERN(TEXT("Normals: Ring0 Coverage (m)"), STAT_WaterDisplacementNormalsCoverageRing0, STATGROUP_Water, );

// Stats set an atlas instance reports into. Stat IDs are static macro symbols, so this stays a hint
// enum rather than being derivable from the rest of the description.
enum class EWaterDataAtlasStats : uint8
{
	Displacement,
	Normals,
};

// Page texture format and gutter of one atlas allocation.
struct FWaterDataAtlasPageFormat
{
	// Requested format; the caller must verify the required RHI capabilities before allocating.
	EPixelFormat Format = PF_FloatRGBA;
	uint32 GutterTexels = 0;
};

// Static description of one data atlas instance: naming, page format policy and ladder policy.
// The caller supplies the page format and ladder policy and owns the meaning of the stored data.
struct FWaterDataAtlasDesc
{
	// Short name for logs, RDG event names and derived GPU resource names ("Displacement" -> "Water.Atlas.Displacement" etc). Must be a static literal.
	const TCHAR* Label = nullptr;

	EWaterDataAtlasStats Stats = EWaterDataAtlasStats::Displacement;

	EWaterPageKind PageKind = EWaterPageKind::Shape;

	FWaterDataAtlasPageFormat PageFormat;

	// Per-view ladder derivation (unclamped; the storage clamps to the allocation reservation).
	WaterAtlasLayout::FLadderConfig (*ComputeLadder)(const WaterAtlasLayout::FLadderContext&) = nullptr;

	// Page resolution (texels per page side including gutter, multiple of 8). 0 = derive from the water geometry density.
	int32 FixedPageResTotal = 0;

	// Whether per-view ladders clamp their anchor to the allocation reservation. True for demand-driven
	// anchors (normals: the reservation is a refinement floor; finer would need more pages than were
	// allocated). False for exact anchors (shape: the anchor must track the geometry LOD ladder at any
	// altitude, and only its ring count clamps to the allocation).
	bool bClampAnchorToReservation = false;

	// Whether this atlas may retain the previous frame's data.
	bool bKeepPrevFrame = false;
};

// XY/Z bounds of one water zone's inputs, driving that zone's page culls. Zones absent from a cull get no pages from it.
struct FWaterZoneCullBounds
{
	int32 ZoneIndex = INDEX_NONE;
	FBox Bounds = FBox(ForceInit);
};

// Per-observer inputs needed to estimate atlas page demand. One entry per persistent observer (residency driver).
struct FWaterAtlasViewParams
{
	double ObserverZ = 0.0;         // View origin Z.
	double WaterLevelZAtView = 0.0; // Water surface height under the view.
	float ScreenWidth = 0.0f;       // Unscaled viewport width in pixels.
	float TanHalfFovH = 1.0f;       // Horizontal half-FOV tangent (1 / ProjectionMatrix.M[0][0]).
	int32 ZoneIndex = INDEX_NONE;   // Zone assigned to this view on the game thread.
};

// Persistent (non-RDG) SRVs for sampling an atlas from passes outside the water render flow (e.g. the
// Niagara data interface), where the per-frame RDG resource handles are not reachable.
// Members may be null when the atlas has no fallback resources, so consumers must substitute their own dummies.
struct FWaterDataAtlasSRVs
{
	FShaderResourceViewRHIRef AtlasSRV;
	FShaderResourceViewRHIRef HashTableSRV;
	FShaderResourceViewRHIRef SlotToAtlasPageSRV;
};

// Graph-local sampling views. Register these with the consuming graph, including for reader-only view families.
struct FWaterDataAtlasRDGSRVs
{
	FRDGTextureSRVRef AtlasSRV = nullptr;
	FRDGBufferSRVRef HashTableSRV = nullptr;
	FRDGBufferSRVRef SlotToAtlasPageSRV = nullptr;
};

// Implemented by any render-thread system that needs displacement atlas pages pre-populated for specific
// world-space positions before the generation pass runs. Register with the displacement FWaterDataAtlas
// via AddPageRequestor_RT / RemovePageRequestor_RT.
class IWaterDataAtlasPageRequestor
{
public:
	struct FPageRequestData
	{
		FRDGBufferRef Buffer = nullptr;  // Buffer<float4>: xy = position in the atlas snapshot's translated world space, z = water zone index (as float; < 0 skips), w unused
		uint32 NumPositions = 0;

		// CPU copy of the positions (absolute world), used by the CPU input cull to keep overlapping inputs alive.
		// A requestor that cannot enumerate its positions leaves bCullPositionsValid false, which
		// disables input culling for the frame (any input might be needed).
		TArray<FVector2D> CullPositionsXY;
		// Zone of each cull position (parallel to CullPositionsXY); empty means any zone.
		TArray<int32> CullPositionZones;
		bool bCullPositionsValid = false;
	};

	virtual ~IWaterDataAtlasPageRequestor() = default;

	// Returns the positions buffer and count for this frame, or an unset TOptional if there are no requests.
	virtual TOptional<FPageRequestData> GetPageRequestData_RT(FRDGBuilder& GraphBuilder, const FWaterDataAtlasData& InAtlasData) = 0;
};
