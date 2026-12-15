// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

namespace Nanite
{

// Build-time diagnostic breakdown of a built Nanite mesh's GPU (transcoded) byte footprint, by data
// category and root-vs-streaming page class. Populated opt-in by the NaniteBuilder encoder (see
// IBuilderModule::Build's OutStats) and carried through the editor-only DDC build-info so tooling can
// read it off a built mesh without re-encoding. These are encoded GPU/page sizes: post-quantization
// but pre-Oodle-pak compression. The attribute sub-split is derived from per-vertex bit widths, with
// AttributePadding as the per-cluster rounding residual.
//
// The static mesh's DDC build info and the displaced mesh's DDC trailer store this struct as raw bytes. Any layout change
// must update the layout test (MeshBuild/Tests/NaniteMeshDataStatsTests.cpp) and bump both the Nanite build version
// (for the build info) and NaniteMeshDataStatsTrailerVersion (for the trailer).
struct FNaniteMeshDataStatsPageClass
{
	uint64 ClusterHeaders		= 0;	// FPageSections::Cluster (sizeof(FPackedCluster) per cluster)
	uint64 MaterialTable		= 0;	// material table + vert-reuse batch info
	uint64 BoneInfluence		= 0;	// cluster + voxel + per-vertex bone influence
	uint64 BrickData			= 0;
	uint64 ExtendedData			= 0;
	uint64 DecodeInfo			= 0;	// per-UV/bone decode headers
	uint64 Index				= 0;
	uint64 Position				= 0;
	uint64 Attribute			= 0;	// aggregate attribute bitstream (normals+tangents+curve+colors+UVs)
	uint64 UVs					= 0;	// derived from Attribute
	uint64 Colors				= 0;	// derived from Attribute
	uint64 Normals				= 0;	// derived from Attribute
	uint64 Tangents				= 0;	// derived from Attribute
	uint64 CurveRadius			= 0;	// derived from Attribute
	uint64 AttributePadding		= 0;	// Attribute - sum(derived sub-split), per-cluster rounding residual
	uint64 PageHeaders			= 0;	// NANITE_GPU_PAGE_HEADER_SIZE per page in this class
	uint64 DiskBytes			= 0;	// streamed page payload bytes (pre-Oodle-pak compression)
	uint32 NumPages				= 0;
	uint32 NumClusters			= 0;

	void operator+=(const FNaniteMeshDataStatsPageClass& O)
	{
		ClusterHeaders += O.ClusterHeaders;
		MaterialTable += O.MaterialTable;
		BoneInfluence += O.BoneInfluence;
		BrickData += O.BrickData;
		ExtendedData += O.ExtendedData;
		DecodeInfo += O.DecodeInfo;
		Index += O.Index;
		Position += O.Position;
		Attribute += O.Attribute;
		UVs += O.UVs;
		Colors += O.Colors;
		Normals += O.Normals;
		Tangents += O.Tangents;
		CurveRadius += O.CurveRadius;
		AttributePadding += O.AttributePadding;
		PageHeaders += O.PageHeaders;
		DiskBytes += O.DiskBytes;
		NumPages += O.NumPages;
		NumClusters += O.NumClusters;
	}
};

struct FNaniteMeshDataStats
{
	FNaniteMeshDataStatsPageClass Root;
	FNaniteMeshDataStatsPageClass Streaming;
	uint64 HierarchyBytes		= 0;	// HierarchyNodes + HierarchyRootOffsets
	uint64 RootDataBytes		= 0;	// Resources.RootData.Num() (root page disk blob)
	uint32 NumInputTriangles	= 0;
	uint32 NumInputVertices		= 0;

	// Whole-mesh serialized on-disk sizes. SerializedDiskBytes is the full uncompressed FResources blob;
	// OodleCompressedBytes is that blob under Oodle Mermaid/Optimal2 (the engine's Nanite disk-size
	// estimator) — an estimate of the shipped/patch size, since the category breakdown above is pre-Oodle.
	uint64 SerializedDiskBytes	= 0;
	uint64 OodleCompressedBytes	= 0;

	bool IsEmpty() const { return Root.NumClusters == 0 && Streaming.NumClusters == 0; }
};

} // namespace Nanite
