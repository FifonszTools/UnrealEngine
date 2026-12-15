// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "StaticMeshBuildDDCKey.h"
#include "Engine/MeshNaniteSettings.h"
#include "MeshReductionSettings.h"
#include "Serialization/MemoryWriter.h"

#include "TestHarness.h"

namespace UE::MeshBuild::Tests
{

static TArray<uint8> SerializeForKey(FMeshReductionSettings Settings)
{
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes, /*bIsPersistent=*/ true); // as in Engine's key code
	SerializeReductionSettingsForDDC(Writer, Settings);
	return Bytes;
}

static TArray<uint8> SerializeForKey(FMeshRayTracingProxySettings Settings)
{
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes, /*bIsPersistent=*/ true); // as in Engine's key code
	SerializeRayTracingProxySettingsForDDC(Writer, Settings);
	return Bytes;
}

} // namespace UE::MeshBuild::Tests

// Catches: any change to the bytes the ray tracing proxy settings put in the static mesh derived data key, which would
// change the key of every mesh that builds a ray tracing proxy. Not covered here: whether the key includes them, which
// Engine's key code decides (StaticMeshDerivedDataKey.cpp).
TEST_CASE("MeshBuild::StaticMeshDDCKey::The ray tracing proxy settings key bytes are stable", "[MeshBuild][DDCKey]")
{
	using UE::MeshBuild::Tests::SerializeForKey;

	SECTION("Default settings")
	{
		const TArray<uint8> Expected = {
			0x00, 0x00, 0x00, 0x00, // bEnabled: false, as a 32-bit bool
			0x00,                   // FallbackTarget: Auto
			0x00, 0x00, 0x80, 0x3F, // FallbackPercentTriangles: 1.0
			0x00, 0x00, 0x00, 0x40, // FallbackRelativeError: 2.0
			0x00, 0x00, 0x00, 0x00, // FoliageOverOcclusionBias: 0.0
		};
		CHECK(SerializeForKey(FMeshRayTracingProxySettings()) == Expected);
	}

	SECTION("Every field set")
	{
		FMeshRayTracingProxySettings Settings;
		Settings.bEnabled = true;
		Settings.FallbackTarget = ENaniteFallbackTarget::RelativeError;
		Settings.FallbackPercentTriangles = 0.5f;
		Settings.FallbackRelativeError = 4.0f;
		Settings.FoliageOverOcclusionBias = 0.25f;

		const TArray<uint8> Expected = {
			0x01, 0x00, 0x00, 0x00,
			0x02,
			0x00, 0x00, 0x00, 0x3F,
			0x00, 0x00, 0x80, 0x40,
			0x00, 0x00, 0x80, 0x3E,
		};
		CHECK(SerializeForKey(Settings) == Expected);
	}
}

// Catches: any change to the bytes the reduction settings put in the static mesh derived data key (field order, field
// types, a field added or dropped), which would change every static mesh key. The default settings section also fails
// when FMeshReductionSettings' defaults change, which changes the keys of meshes on default settings. The bytes are
// little endian, as on every platform that builds derived data. Not covered here: the call in Engine's key code
// (StaticMeshDerivedDataKey.cpp); Editor.Meshes.StaticMesh.DerivedDataKeyIsStable pins the whole key.
TEST_CASE("MeshBuild::StaticMeshDDCKey::The reduction settings key bytes are stable", "[MeshBuild][DDCKey]")
{
	using UE::MeshBuild::Tests::SerializeForKey;

	SECTION("Default settings")
	{
		const TArray<uint8> Expected = {
			0x00,                   // TerminationCriterion: Triangles
			0x00, 0x00, 0x80, 0x3F, // PercentTriangles: 1.0
			0xFF, 0xFF, 0xFF, 0xFF, // MaxNumOfTriangles: MAX_uint32
			0x00, 0x00, 0x80, 0x3F, // PercentVertices: 1.0
			0xFF, 0xFF, 0xFF, 0xFF, // MaxNumOfVerts: MAX_uint32
			0x00, 0x00, 0x00, 0x00, // MaxDeviation: 0.0
			0x00, 0x00, 0x00, 0x41, // PixelError: 8.0
			0x00, 0x00, 0x00, 0x00, // WeldingThreshold: 0.0
			0x00, 0x00, 0xA0, 0x42, // HardAngleThreshold: 80.0
			0x03,                   // SilhouetteImportance: Normal
			0x03,                   // TextureImportance: Normal
			0x03,                   // ShadingImportance: Normal
			0x00, 0x00, 0x00, 0x00, // BaseLODModel: 0
			0x00, 0x00, 0x00, 0x00, // bRecalculateNormals: false, as a 32-bit bool
		};
		CHECK(SerializeForKey(FMeshReductionSettings()) == Expected);
	}

	SECTION("Every keyed field set, and the fields the key leaves out")
	{
		FMeshReductionSettings Settings;
		Settings.TerminationCriterion = EStaticMeshReductionTerimationCriterion::Any;
		Settings.PercentTriangles = 0.5f;
		Settings.MaxNumOfTriangles = 100;
		Settings.PercentVertices = 0.25f;
		Settings.MaxNumOfVerts = 200;
		Settings.MaxDeviation = 2.0f;
		Settings.PixelError = 4.0f;
		Settings.WeldingThreshold = 0.125f;
		Settings.HardAngleThreshold = 60.0f;
		Settings.SilhouetteImportance = EMeshFeatureImportance::Highest;
		Settings.TextureImportance = EMeshFeatureImportance::Low;
		Settings.ShadingImportance = EMeshFeatureImportance::Off;
		// Not 1, which would serialize the same as bRecalculateNormals and hide a swap of the two
		Settings.BaseLODModel = 2;
		Settings.bRecalculateNormals = true;

		const TArray<uint8> Expected = {
			0x02,
			0x00, 0x00, 0x00, 0x3F,
			0x64, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x80, 0x3E,
			0xC8, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x00, 0x40,
			0x00, 0x00, 0x80, 0x40,
			0x00, 0x00, 0x00, 0x3E,
			0x00, 0x00, 0x70, 0x42,
			0x05,
			0x02,
			0x00,
			0x02, 0x00, 0x00, 0x00,
			0x01, 0x00, 0x00, 0x00,
		};
		CHECK(SerializeForKey(Settings) == Expected);

		// Not in the key today
		Settings.bGenerateUniqueLightmapUVs = true;
		Settings.bKeepSymmetry = true;
		Settings.bVisibilityAided = true;
		Settings.bCullOccluded = true;
		Settings.VisibilityAggressiveness = EMeshFeatureImportance::Highest;
		Settings.VertexColorImportance = EMeshFeatureImportance::Highest;
		CHECK(SerializeForKey(Settings) == Expected);
	}
}

#endif // WITH_LOW_LEVEL_TESTS
