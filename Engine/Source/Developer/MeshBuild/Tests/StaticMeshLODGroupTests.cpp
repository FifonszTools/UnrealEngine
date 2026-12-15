// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Math/UnrealMathUtility.h"
#include "StaticMeshLODGroup.h"

#include "TestHarness.h"

namespace UE::MeshBuild::Tests
{

/**
 * A [StaticMeshLODSettings] section with one group that sets most of the keys ReadEntry parses. TerminationCriterion is
 * left out: parsing it looks up a reflected enum whose package needs Engine.
 */
static TArray<TPair<FName, FString>> MakeLODGroupSection()
{
	TArray<TPair<FName, FString>> Entries;
	Entries.Emplace(FName(TEXT("TestGroup")),
		TEXT("(NumLODs=3,MaxNumStreamedLODs=2,MaxNumOptionalLODs=1,bSupportLODStreaming=1,LightMapResolution=33,")
		TEXT("BasePercentTriangles=50,LODPercentTriangles=25,BasePercentVertices=80,LODPercentVertices=50,")
		TEXT("PixelError=12,SilhouetteImportance=4,BasePercentTrianglesMult=50,LODPercentTrianglesMult=80,PixelErrorBias=2,")
		TEXT("Name=LOCTEXT(\"TestGroupLOD\",\"Test Group\"))"));
	// A second group sorts before the first, so group indices follow name order, not config order.
	Entries.Emplace(FName(TEXT("AnotherGroup")), TEXT("(NumLODs=2,Name=LOCTEXT(\"AnotherGroupLOD\",\"Another Group\"))"));
	return Entries;
}

} // namespace UE::MeshBuild::Tests

// Catches: a change to how FStaticMeshLODSettings reads [StaticMeshLODSettings] entries: the per-group defaults and
// their clamping and rounding, the per-LOD reduction settings derived from the base and per-LOD percentages, the group
// order and display names, the fallback to the default group, and the multipliers and biases GetSettings applies.
// Editor.Meshes.StaticMesh.LODGroupSettings covers reading the entries from a target platform's config, and TerminationCriterion.
TEST_CASE("MeshBuild::StaticMeshLODGroup::LOD group settings are read from config entries", "[MeshBuild][LODGroup]")
{
	FStaticMeshLODSettings LODSettings;
	LODSettings.Initialize(UE::MeshBuild::Tests::MakeLODGroupSection());

	SECTION("Groups are sorted by name, the default group as None")
	{
		TArray<FName> Names;
		LODSettings.GetLODGroupNames(Names);
		REQUIRE(Names.Num() == 3);
		CHECK(Names[0] == FName(TEXT("AnotherGroup")));
		CHECK(Names[1] == NAME_None);
		CHECK(Names[2] == FName(TEXT("TestGroup")));
		CHECK(LODSettings.GetLODGroupIdx(FName(TEXT("TestGroup"))) == 2);
		CHECK(LODSettings.GetLODGroupIdx(FName(TEXT("UnknownGroup"))) == INDEX_NONE);

		TArray<FText> DisplayNames;
		LODSettings.GetLODGroupDisplayNames(DisplayNames);
		REQUIRE(DisplayNames.Num() == 3);
		CHECK(DisplayNames[2].ToString() == TEXT("Test Group"));
	}

	SECTION("Unknown groups fall back to the default group")
	{
		CHECK(&LODSettings.GetLODGroup(FName(TEXT("UnknownGroup"))) == &LODSettings.GetLODGroup(NAME_None));
		CHECK(LODSettings.GetLODGroup(NAME_None).GetDefaultNumLODs() == 1);
	}

	SECTION("Per-group defaults")
	{
		const FStaticMeshLODGroup& Group = LODSettings.GetLODGroup(FName(TEXT("TestGroup")));
		CHECK(Group.GetDefaultNumLODs() == 3);
		CHECK(Group.GetDefaultMaxNumStreamedLODs() == 2);
		CHECK(Group.GetDefaultMaxNumOptionalLODs() == 1);
		CHECK(Group.IsLODStreamingSupported());
		CHECK(Group.GetDefaultLightMapResolution() == 36); // Rounded up to a multiple of 4.
	}

	SECTION("Each LOD reduces the previous one by the per-LOD percentages")
	{
		const FStaticMeshLODGroup& Group = LODSettings.GetLODGroup(FName(TEXT("TestGroup")));
		CHECK(FMath::IsNearlyEqual(Group.GetDefaultSettings(0).PercentTriangles, 0.5f, UE_KINDA_SMALL_NUMBER));
		CHECK(FMath::IsNearlyEqual(Group.GetDefaultSettings(1).PercentTriangles, 0.125f, UE_KINDA_SMALL_NUMBER));
		CHECK(FMath::IsNearlyEqual(Group.GetDefaultSettings(2).PercentTriangles, 0.03125f, UE_KINDA_SMALL_NUMBER));
		CHECK(FMath::IsNearlyEqual(Group.GetDefaultSettings(0).PercentVertices, 0.8f, UE_KINDA_SMALL_NUMBER));
		CHECK(FMath::IsNearlyEqual(Group.GetDefaultSettings(1).PercentVertices, 0.4f, UE_KINDA_SMALL_NUMBER));
		CHECK(FMath::IsNearlyEqual(Group.GetDefaultSettings(2).PercentVertices, 0.2f, UE_KINDA_SMALL_NUMBER));
		for (int32 LODIndex = 0; LODIndex < 3; ++LODIndex)
		{
			CHECK(FMath::IsNearlyEqual(Group.GetDefaultSettings(LODIndex).PixelError, 12.0f, UE_KINDA_SMALL_NUMBER));
			CHECK(Group.GetDefaultSettings(LODIndex).SilhouetteImportance == EMeshFeatureImportance::High);
		}
	}

	SECTION("GetSettings applies the base and per-LOD multipliers and the biases")
	{
		const FStaticMeshLODGroup& Group = LODSettings.GetLODGroup(FName(TEXT("TestGroup")));
		const FMeshReductionSettings LOD0 = Group.GetSettings(Group.GetDefaultSettings(0), 0);
		const FMeshReductionSettings LOD1 = Group.GetSettings(Group.GetDefaultSettings(1), 1);
		CHECK(FMath::IsNearlyEqual(LOD0.PercentTriangles, 0.25f, UE_KINDA_SMALL_NUMBER));
		CHECK(FMath::IsNearlyEqual(LOD1.PercentTriangles, 0.1f, UE_KINDA_SMALL_NUMBER));
		CHECK(FMath::IsNearlyEqual(LOD1.PixelError, 14.0f, UE_KINDA_SMALL_NUMBER));
	}
}

#endif // WITH_LOW_LEVEL_TESTS
