// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Tests/EntityMetaDataTestContentFolder.h"
#include "UObject/OverriddenPropertySet.h"

class FAutomationTestBase;
class UClass;
class UEntityClassMetaData;
class UEntityPrefab;
class UMaterial;

namespace UE::EntityMetaData
{
	class FEntityMetaDataStore;
}

/**
 * The content of the entity metadata tests, built by code at test start in the test's own folder (FScopedTestContentFolder), so that no
 * map or prefab of the tests is submitted and a change of the format never leaves stale test content behind:
 * - the truck content: a prefab whose root holds a transform, a rotate_self component, a truck mesh whose Tan slot holds a wrapper of the
 *   test material, and a child with a cube that holds a child with a flag component; and a map holding two instances of that prefab;
 * - the gym: one prefab per kind of inheritance the format represents (a derived prefab, a nested one, a chain of three, a family of three
 *   levels for the combination matrix, a material family over the truck mesh and the test material, a prefab that gains a child after the
 *   map is saved) and a map holding one instance per combination worth telling apart.
 * The content is built on the tests' own small assets and Verse components (Assets), submitted in the VerseContent plugin, and on the
 * engine's shapes (VerseEngineAssets): where one of these plugins is not enabled, or VerseContent holds no test content
 * (Utils::IsTestPluginEnabled), a test built on them has nothing to check and says so; where they are and an asset is missing, the test
 * fails.
 */
namespace UE::EntityMetaData::Tests::Content
{

/**
 * The tests' own assets, in the folder /VerseContent/EntityMetaDataTests of the VerseContent plugin, which has Verse asset reflection: a
 * Verse build gives each asset a Verse class (an asset's class is /VerseContent/_Verse/Assets.EntityMetaDataTests-<asset name>, a component
 * of the folder's .verse file is /VerseContent/_Verse.EntityMetaDataTests-<class name>). Small on purpose; none holds entity metadata.
 */
namespace Assets
{
	/**
	 * The test material M_TestTan: a color parameter MyColorParam (default (0, 0, 0, 0): alpha 0), a scalar parameter MyScalarParam (default
	 * 0.5) and a texture parameter MyTextureParam (default the engine's DefaultTexture).
	 */
	inline constexpr const TCHAR* TestMaterialPath = TEXT("/VerseContent/EntityMetaDataTests/M_TestTan.M_TestTan");

	/** The second test material M_TestSecond, what a slot's material is replaced with: a scalar parameter Roughness and a color parameter Color. */
	inline constexpr const TCHAR* SecondMaterialPath = TEXT("/VerseContent/EntityMetaDataTests/M_TestSecond.M_TestSecond");

	/** The Verse wrapper class of M_TestSecond. */
	inline constexpr const TCHAR* SecondMaterialClassPath = TEXT("/VerseContent/_Verse/Assets.EntityMetaDataTests-M_TestSecond");

	/**
	 * The mesh component class of the test truck mesh SM_TestTruck: a cube with the material slots Base, Generic Black, Tan and Metal; Generic
	 * Black holds M_TestSlotBlack, the others M_TestSlotDefault. A slot name with a space gets no Verse field: the class has the fields Base,
	 * Tan and Metal.
	 */
	inline constexpr const TCHAR* TruckMeshClassPath = TEXT("/VerseContent/_Verse/Assets.EntityMetaDataTests-SM_TestTruck");

	/** The mesh component class of SM_TestTruckAlt, another mesh of the folder: a cone with one material slot, Body. */
	inline constexpr const TCHAR* TruckAltMeshClassPath = TEXT("/VerseContent/_Verse/Assets.EntityMetaDataTests-SM_TestTruckAlt");

	/** The component entity_metadata_flag_component of the folder's .verse file: one logic field, BoolParam (default false). */
	inline constexpr const TCHAR* FlagComponentClassPath = TEXT("/VerseContent/_Verse.EntityMetaDataTests-entity_metadata_flag_component");

	/** The component entity_metadata_rotate_self_component: one editable float, RotationSpeedDegreesPerSecond (default 0). */
	inline constexpr const TCHAR* RotateSelfClassPath = TEXT("/VerseContent/_Verse.EntityMetaDataTests-entity_metadata_rotate_self_component");

	/** The component entity_metadata_simple_test_component: one editable int, MyCustomInt (default 10). */
	inline constexpr const TCHAR* SimpleTestComponentClassPath = TEXT("/VerseContent/_Verse.EntityMetaDataTests-entity_metadata_simple_test_component");
}

/**
 * The test material M_TestTan (Assets::TestMaterialPath) and its Verse wrapper class (the class a mesh slot's wrapper is an instance of,
 * with one field per parameter). Null members, with an error added to InTest, when either is not found.
 */
struct FTestMaterial
{
	UMaterial* Material = nullptr;
	UClass* WrapperClass = nullptr;
};
FTestMaterial GetTestMaterial(FAutomationTestBase& InTest);

/**
 * Whether the plugins the truck content uses are enabled in this project (VerseContent, holding the tests' content, and
 * VerseEngineAssets). When they are not, an info is added to InTest and the test has nothing to check.
 */
bool HasTruckContentPlugins(FAutomationTestBase& InTest);

/** The truck mesh component class (Assets::TruckMeshClassPath); null with an error added to InTest when it is not found. */
UClass* FindTruckMeshClass(FAutomationTestBase& InTest);

/**
 * The truck prefab, made and saved in InFolder under the name InName: its root's transform (translation up 20, scale 0.4375), rotate_self
 * component (speed 5) and truck mesh, whose Tan slot holds a new wrapper of the test material (MyScalarParam 0.6); its child (translation
 * up 91.43) with a cube mesh, which holds a child (translation left and up 68.57) with a flag component (BoolParam on). Null, with errors
 * added to InTest, when it cannot be made.
 */
UEntityPrefab* MakeTruckPrefab(FAutomationTestBase& InTest, const FString& InFolder, const TCHAR* InName = TEXT("Truck_Prefab"));

/** The truck map content: its prefab and the map's package. */
struct FTruckMapContent
{
	UEntityPrefab* Prefab = nullptr;
	FString MapPackage;
	FString MapFilename;
};

/**
 * The truck map of a test (made and saved in InFolder with its prefab) when the plugins it uses are enabled (HasTruckContentPlugins). False when they
 * are not (an info: the test has nothing to check) or the map could not be made (errors: the test fails).
 */
bool PrepareTruckMap(FAutomationTestBase& InTest, const FString& InFolder, FTruckMapContent& Out);

/**
 * The truck prefab of a test (MakeTruckPrefab in InFolder) when the plugins it uses are enabled (HasTruckContentPlugins). Null when they are
 * not (an info) or the prefab could not be made (errors).
 */
UEntityPrefab* PrepareTruckPrefab(FAutomationTestBase& InTest, const FString& InFolder, const TCHAR* InName = TEXT("Truck_Prefab"));

/**
 * The names of the gym's prefabs, base levels before derived ones, which is the order they are made and saved in. The material family's
 * (IsGymMaterialPrefab) exist only where MakeGym builds the material cases (HasGymMaterialCasePlugins).
 */
extern const TCHAR* const GymPrefabNames[14];

/** Whether the gym prefab InName (one of GymPrefabNames) belongs to the material family, which MakeGym builds only with its plugins. */
bool IsGymMaterialPrefab(const TCHAR* InName);

/** The long package name of the gym asset InName (a prefab of GymPrefabNames, or GymMapName) in InFolder. */
FString GymPackage(const FString& InFolder, const TCHAR* InName);

/** The object path of the gym prefab asset InName in InFolder. */
FString GymPrefabPath(const FString& InFolder, const TCHAR* InName);

/** The name of the gym's main map: every case, saved with one file per entity. */
extern const TCHAR* const GymMapName;

/**
 * The name of the gym's inline map: the few cases only an entity saved inside the map package has (a placed instance whose child is moved,
 * added or removed inline, a nested instance, an entity authored in the map with an inline child).
 */
extern const TCHAR* const GymInlineMapName;

// MakeGym and PrepareGym, which the metadata viewer's tests use too, are declared in Tests/EntityMetaDataTestContentFolder.h

} // namespace UE::EntityMetaData::Tests::Content

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
