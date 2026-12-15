// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Nanite/NaniteMeshDataStats.h"

#include "TestHarness.h"

#include <cstddef>
#include <type_traits>

namespace UE::MeshBuild::Tests
{

// FStaticMeshNaniteBuildData::ReadBuildInfo copies "MeshDataStats" out of the cache's build info as raw bytes, and
// the displaced mesh's DDC trailer does the same. Both only check the size, which a reordered or retyped member does not
// change (NaniteMeshDataStatsTrailer.h). This pins the layout: a change here must come with a bump of both the Nanite
// build version (for the build info) and NaniteMeshDataStatsTrailerVersion (for the trailer).
TEST_CASE("MeshBuild::NaniteMeshDataStats::Layout", "[MeshBuild][Nanite]")
{
	using Nanite::FNaniteMeshDataStatsPageClass;
	using Nanite::FNaniteMeshDataStats;

	SECTION("The page class is 17 uint64 counters then 2 uint32 counters")
	{
		CHECK(sizeof(FNaniteMeshDataStatsPageClass) == 144);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, ClusterHeaders) == 0);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, MaterialTable) == 8);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, BoneInfluence) == 16);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, BrickData) == 24);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, ExtendedData) == 32);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, DecodeInfo) == 40);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, Index) == 48);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, Position) == 56);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, Attribute) == 64);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, UVs) == 72);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, Colors) == 80);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, Normals) == 88);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, Tangents) == 96);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, CurveRadius) == 104);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, AttributePadding) == 112);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, PageHeaders) == 120);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, DiskBytes) == 128);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, NumPages) == 136);
		CHECK(offsetof(FNaniteMeshDataStatsPageClass, NumClusters) == 140);
	}

	SECTION("The mesh stats are the root and streaming classes then the whole-mesh counters")
	{
		CHECK(sizeof(FNaniteMeshDataStats) == 328);
		CHECK(offsetof(FNaniteMeshDataStats, Root) == 0);
		CHECK(offsetof(FNaniteMeshDataStats, Streaming) == 144);
		CHECK(offsetof(FNaniteMeshDataStats, HierarchyBytes) == 288);
		CHECK(offsetof(FNaniteMeshDataStats, RootDataBytes) == 296);
		CHECK(offsetof(FNaniteMeshDataStats, NumInputTriangles) == 304);
		CHECK(offsetof(FNaniteMeshDataStats, NumInputVertices) == 308);
		CHECK(offsetof(FNaniteMeshDataStats, SerializedDiskBytes) == 312);
		CHECK(offsetof(FNaniteMeshDataStats, OodleCompressedBytes) == 320);
	}

	SECTION("The members keep their types, which offsets alone do not catch (uint64 to double)")
	{
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::ClusterHeaders), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::MaterialTable), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::BoneInfluence), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::BrickData), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::ExtendedData), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::DecodeInfo), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::Index), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::Position), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::Attribute), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::UVs), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::Colors), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::Normals), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::Tangents), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::CurveRadius), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::AttributePadding), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::PageHeaders), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::DiskBytes), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::NumPages), uint32>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStatsPageClass::NumClusters), uint32>));

		CHECK((std::is_same_v<decltype(FNaniteMeshDataStats::Root), FNaniteMeshDataStatsPageClass>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStats::Streaming), FNaniteMeshDataStatsPageClass>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStats::HierarchyBytes), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStats::RootDataBytes), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStats::NumInputTriangles), uint32>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStats::NumInputVertices), uint32>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStats::SerializedDiskBytes), uint64>));
		CHECK((std::is_same_v<decltype(FNaniteMeshDataStats::OodleCompressedBytes), uint64>));
	}

	SECTION("Adding page classes sums every counter, and empty means no clusters")
	{
		FNaniteMeshDataStats Stats;
		CHECK(Stats.IsEmpty());

		FNaniteMeshDataStatsPageClass Page;
		Page.ClusterHeaders = 1;
		Page.DiskBytes = 2;
		Page.NumPages = 3;
		Page.NumClusters = 4;
		Stats.Streaming += Page;
		Stats.Streaming += Page;
		CHECK(Stats.Streaming.ClusterHeaders == 2);
		CHECK(Stats.Streaming.DiskBytes == 4);
		CHECK(Stats.Streaming.NumPages == 6);
		CHECK(Stats.Streaming.NumClusters == 8);
		CHECK_FALSE(Stats.IsEmpty());
	}
}

} // namespace UE::MeshBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS
