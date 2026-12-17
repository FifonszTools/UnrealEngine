// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Constants shared between C++ and shaders, so the two sides cannot drift.

// Anchor LOD count per ladder.
#define WATER_MAX_ANCHOR_LODS 16

// Packed identity: grid-local X/Y (7 bits each), LOD (4), zone (4), snapshot-local writer index (8).
#define WATER_PAGE_KEY_MAX_GRID_RES 128u
#define WATER_PAGE_KEY_MAX_VIEWS 256u

#if WATER_MAX_ANCHOR_LODS > 16
#error Water page keys reserve four bits for LOD.
#endif

// Shape ladder pages per ring side.
#define WATER_SHAPE_PAGES_PER_RING_SIDE 16
#if WATER_SHAPE_PAGES_PER_RING_SIDE > WATER_PAGE_KEY_MAX_GRID_RES
#error Shape grid exceeds the packed page coordinate range.
#endif

// Atlas texture width in pages; atlases grow by whole rows.
#define WATER_ATLAS_WIDTH_PAGES 64u

#define WATER_ATLAS_BLOCK_SIZE 8
#define WATER_ATLAS_THREADS_PER_GROUP (WATER_ATLAS_BLOCK_SIZE * WATER_ATLAS_BLOCK_SIZE)

// Usable texels per page are the page resolution minus these gutters.
// Shape gutter: forward-difference normals with transition to match the next LOD (x2 tap offsets).
#define WATER_SHAPE_PAGE_GUTTER 3
// Normals gutter: read with a single bilinear tap, so half a texel of border reach suffices.
#define WATER_NORMALS_PAGE_GUTTER 1

// Normals atlas page resolution (texels per side, including the gutter), independent of the geometry-tied shape resolution.
// Must be a multiple of WATER_ATLAS_BLOCK_SIZE. 40 chosen by A/B testing: smaller pages cull tighter and regen cheaper, at ~5% gutter overhead.
#define WATER_NORMALS_PAGE_RES_TOTAL 40

// One positive derivative sample beyond every output texel, including the bilinear gutter.
#define WATER_NORMALS_DISPLACEMENT_PAGE_RES (WATER_NORMALS_PAGE_RES_TOTAL + 1)

// Page kinds. Shape pages match the water geometry grid and are sampled by the VS for positions and vertex normals (and by queries/foam). Normals pages are finer rings near the camera,
// sampled by the PS for shading normals. Kind identifies the owning atlas (each has its own hash table, so it is not part of the hash key); it is stamped into the payload for debug self-description.
#define WATER_PAGE_KIND_SHAPE   0u
#define WATER_PAGE_KIND_NORMALS 1u
#define WATER_PAGE_KIND_COUNT   2u

// Number of quantized wave-direction brackets.
#define WATER_NUM_BRACKETS 20

// Upper bound on water info slices (one per local player view).
#define WATER_INFO_MAX_SLICES 4

// Water zones. Every water input affects exactly one zone; pages are keyed per zone, so zones that overlap in XY
// (e.g. a lake under the landscape beneath an ocean) get their own displacement, normals and water info.
// Zone indices come from FWaterBodyManager (lowest free index), so they stay compact. Indices at or above
// WATER_MAX_ZONES are not generated. The per-zone page counters and lists are sized by this.
#define WATER_MAX_ZONES 16
#if WATER_MAX_ZONES > 16
#error Water page keys reserve four bits for the water zone.
#endif
// Hash payload .z layout: bits [0, 8) ring LOD, bits [8, 16) zone index, bit 31 page kind.
#define WATER_PAYLOAD_LOD_MASK 0xFFu
#define WATER_PAYLOAD_ZONE_SHIFT 8u
#define WATER_PAYLOAD_ZONE_MASK 0xFFu

// Per-view block layout in Scene.Water.PerViewData, in float4 slots.
// Block 0 is reserved always-disabled; views are assigned from 1, so an unbound view's INDEX_NONE (clamped to 0) reads disabled data, never another view's.

#define WATER_VIEW_SLOT_PARAMS_DISPLACEMENTS 0   // x = anchor page extent, y = atlas cols, z = atlas rows, w = hash table size
#define WATER_VIEW_SLOT_PARAMS_NORMALS 1         // x = anchor page extent, y = clipmap res (0 = normals disabled), z = normals atlas rows, w = unused
#define WATER_VIEW_SLOT_MISC 2                   // x = normals hash table size, y = height LOD alpha, z = default zone index (view's zone, -1 = none), w = foam slice
#define WATER_VIEW_SLOT_FOAM 3                   // xy = sim center (translated world), z = world extent, w = simulated zone index (-1 = none)
#define WATER_VIEW_SLOT_OBSERVER 4               // xy = observer (translated world), z/w = shape/normals active LOD counts
#define WATER_VIEW_SLOT_SHAPE_GRID_ANCHORS 5     // One slot per anchor LOD: [L].xy = LOD L grid center (translated world), [L].zw = asfloat(int2 observer tile)
#define WATER_VIEW_SLOT_NORMALS_GRID_ANCHORS (WATER_VIEW_SLOT_SHAPE_GRID_ANCHORS + WATER_MAX_ANCHOR_LODS)

// Previous-frame shape block: last frame's sampling anchors rebased into this frame's translated space.
#define WATER_VIEW_SLOT_PREV_PARAMS_DISPLACEMENTS (WATER_VIEW_SLOT_NORMALS_GRID_ANCHORS + WATER_MAX_ANCHOR_LODS) // x = prev anchor page extent, y = prev hash table size, z = unused, w = valid (0/1)
#define WATER_VIEW_SLOT_PREV_OBSERVER (WATER_VIEW_SLOT_PREV_PARAMS_DISPLACEMENTS + 1)                            // xy = prev observer (translated world), zw = unused
#define WATER_VIEW_SLOT_PREV_SHAPE_GRID_ANCHORS (WATER_VIEW_SLOT_PREV_OBSERVER + 1)                              // Same layout as WATER_VIEW_SLOT_SHAPE_GRID_ANCHORS

#define WATER_VIEW_SLOT_PAGE_OWNERS (WATER_VIEW_SLOT_PREV_SHAPE_GRID_ANCHORS + WATER_MAX_ANCHOR_LODS) // xy = asfloat(current/previous writer view index)
#define WATER_VIEW_SLOT_STRIDE (WATER_VIEW_SLOT_PAGE_OWNERS + 1)
