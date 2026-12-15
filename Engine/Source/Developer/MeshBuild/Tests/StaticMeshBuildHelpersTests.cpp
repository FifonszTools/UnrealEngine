// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Engine/MeshNaniteSettings.h"
#include "HAL/IConsoleManager.h"
#include "MaterialSlotNames.h"
#include "StaticMeshBuildGlobals.h"

#include "TestHarness.h"

namespace UE::MeshBuild::Tests
{

// Stands in for a material: the fixup reads only its name.
struct FTestMaterial
{
	FName Name;
	FName GetFName() const { return Name; }
};

// Has the members of a mesh material slot that the fixup reads and writes.
struct FTestMaterialSlot
{
	FName ImportedMaterialSlotName;
	FName MaterialSlotName;
	const FTestMaterial* MaterialInterface = nullptr;
};

} // namespace UE::MeshBuild::Tests

// Catches: a change to how static mesh post-load and the mesh utilities name material slots, which renames the slots of
// loaded meshes. Not covered here: which meshes get the fixup, which their callers decide.
TEST_CASE("MeshBuild::MaterialSlotNames::Fixup gives every slot a unique imported name and a slot name", "[MeshBuild]")
{
	using namespace UE::MeshBuild;
	using Tests::FTestMaterial;
	using Tests::FTestMaterialSlot;

	const FTestMaterial Material{FName(TEXT("M_Rock"))};

	TArray<FTestMaterialSlot> Slots;
	Slots.Add({FName(TEXT("Imported")), FName(TEXT("Slot")), nullptr});	// both names kept
	Slots.Add({NAME_None, FName(TEXT("FromSlot")), &Material});			// imported name from the slot name
	Slots.Add({NAME_None, NAME_None, &Material});						// both names from the material
	Slots.Add({NAME_None, NAME_None, nullptr});							// both names "MaterialSlot"
	Slots.Add({FName(TEXT("Imported")), NAME_None, nullptr});			// a repeated imported name gets a suffix
	Slots.Add({FName(TEXT("Imported")), NAME_None, nullptr});			// and the next suffix

	FMaterialSlotNames::Fixup(Slots);

	CHECK(Slots[0].ImportedMaterialSlotName == FName(TEXT("Imported")));
	CHECK(Slots[0].MaterialSlotName == FName(TEXT("Slot")));
	CHECK(Slots[1].ImportedMaterialSlotName == FName(TEXT("FromSlot")));
	CHECK(Slots[1].MaterialSlotName == FName(TEXT("FromSlot")));
	CHECK(Slots[2].ImportedMaterialSlotName == FName(TEXT("M_Rock")));
	CHECK(Slots[2].MaterialSlotName == FName(TEXT("M_Rock")));
	CHECK(Slots[3].ImportedMaterialSlotName == FName(TEXT("MaterialSlot")));
	CHECK(Slots[3].MaterialSlotName == FName(TEXT("MaterialSlot")));
	CHECK(Slots[4].ImportedMaterialSlotName == FName(TEXT("Imported_1")));
	CHECK(Slots[4].MaterialSlotName == FName(TEXT("Imported_1")));
	CHECK(Slots[5].ImportedMaterialSlotName == FName(TEXT("Imported_2")));
	CHECK(Slots[5].MaterialSlotName == FName(TEXT("Imported_2")));
}

// Catches: a change to which Nanite meshes take their UV densities from the source mesh, which the static and skeletal
// mesh derived data keys record. r.Nanite.Voxels.UseSourceMeshUVDensity is read-only, so the test can't change it: an
// enabled mesh that voxelizes is checked against its configured value.
TEST_CASE("MeshBuild::NaniteBuildSettings::Only enabled Nanite meshes that voxelize use the source mesh for UV density", "[MeshBuild]")
{
	using UE::MeshBuild::FNaniteBuildSettings;

	const IConsoleVariable* UseSourceMeshCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Nanite.Voxels.UseSourceMeshUVDensity"));
	REQUIRE(UseSourceMeshCVar != nullptr);

	FMeshNaniteSettings Settings;
	Settings.bEnabled = true;
	Settings.ShapePreservation = ENaniteShapePreservation::Voxelize;
	CHECK(FNaniteBuildSettings::ShouldUseSourceMeshForUVDensity(Settings) == UseSourceMeshCVar->GetBool());

	Settings.ShapePreservation = ENaniteShapePreservation::PreserveArea;
	CHECK_FALSE(FNaniteBuildSettings::ShouldUseSourceMeshForUVDensity(Settings));

	Settings.ShapePreservation = ENaniteShapePreservation::None;
	CHECK_FALSE(FNaniteBuildSettings::ShouldUseSourceMeshForUVDensity(Settings));

	Settings.bEnabled = false;
	Settings.ShapePreservation = ENaniteShapePreservation::Voxelize;
	CHECK_FALSE(FNaniteBuildSettings::ShouldUseSourceMeshForUVDensity(Settings));
}

#endif // WITH_LOW_LEVEL_TESTS
