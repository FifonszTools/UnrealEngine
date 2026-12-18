// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Editor.h"
#include "Engine/World.h"
#include "EntityClassMetaData.h"
#include "EntityMetaDataPackageScan.h"
#include "Read/EntityMetaDataResolve.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "Read/EntityMetaDataResolvedEntityTreePrivate.h"
#include "EntityMetaDataStore.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "Tests/Read/EntityMetaDataToolReaders.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "Materials/MaterialInterface.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataInternal.h"
#include "MetaData/MeshMaterialSlots.h"
#include "Compose/EntityMetaDataCompose.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "SceneGraphUtil.h"
#include "HAL/IConsoleManager.h"
#include "UObject/Package.h"
#include "UObject/PropertyBagRepository.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/PackageReader.h"
#include "Entity.h"
#include "EntityMetaDataTestHooksPrivate.h"
#include "Tests/Compose/EntityMetaDataComposeTestHooks.h"
#include "Misc/AssetRegistryInterface.h"
#include "Misc/ScopeExit.h"
#include "OverriddenObjectsExternalPackageHelpers.h"
#include "UObject/UObjectIterator.h"
#include "EngineUtils.h"
#include "Engine/Level.h"
#include "EntityMetaDataPackageWatcher.h"
#include "EntityWorldMetaData.h"
#include "LevelInstance/LevelInstanceActor.h"
#include "LevelInstance/LevelInstanceSubsystem.h"
#include "MeshEntityComponent.h"
#include "TransformEntityComponent.h"

namespace UE::EntityMetaData::Tests::MissingPrefab
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;

/** The name of the truck prefab the probe prefab derives from (MakeTruckPrefab), made in the run's content folder. */
static const TCHAR* const BasePrefabName = TEXT("MPP_Truck");
/** The run's content folder (UE::EntityMetaData::Tests::FScopedTestContentFolder), set by the test for its duration. */
static FString GProbeFolder;

static FString ProbeFolder()
{
	return GProbeFolder;
}

static const TCHAR* const ProbePrefabName = TEXT("MPP_Prefab");
static const TCHAR* const ProbeMapName = TEXT("MPP_Map");
static const TCHAR* const InstanceName = TEXT("MPP_Instance");
static const TCHAR* const ControlName = TEXT("MPP_Control");
static const TCHAR* const DerivedPrefabName = TEXT("MPP_Derived");
static const TCHAR* const DerivedInstanceName = TEXT("MPP_DerivedInstance");
static const TCHAR* const DerivedChildName = TEXT("DerivedChild");
static const TCHAR* const OwnChildName = TEXT("OwnChild");
/** A child of the instance that the map adds, an instance of the truck prefab (which stays on disk), with its mesh sort priority set. */
static const TCHAR* const LampChildName = TEXT("LampChild");
static constexpr int64 LampSort = 9;

/** Values set at the prefab's level (the instance inherits them) and at the instance's level. */
static constexpr int64 PrefabSort = 3;
static constexpr double InstanceTanR = 0.7;
static const FVector InstanceTranslation(100.0, 0.0, 0.0);

static FString ProbePrefabPackage()
{
	return ProbeFolder() / ProbePrefabName;
}

static FString DerivedPrefabPackage()
{
	return ProbeFolder() / DerivedPrefabName;
}

/** The map holding the instance of the derived prefab alone. */
static FString ProbeMapDerivedPackage()
{
	return ProbeFolder() / TEXT("MPP_MapDerived");
}

static FString ProbeMapPackage()
{
	return ProbeFolder() / ProbeMapName;
}

/** The level entity's child of that base name, or null. */
static verse::entity* FindLevelChild(UWorld& InWorld, const TCHAR* InBaseName)
{
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	ALevelEntity* LevelActor = ALevelEntity::GetOrCreateLevelEntityActor(InWorld.PersistentLevel);
	if (LevelActor == nullptr)
	{
		return nullptr;
	}
	verse::entity* LevelRoot = LevelActor->GetLevelEntity();
	for (TNonNullPtr<verse::entity> Child : LevelRoot->GetEntities())
	{
		if (BaseNameOf(Child->GetFName()) == FName(InBaseName))
		{
			return Child;
		}
	}
	return nullptr;
}

/**
 * What an entity holds, as text, observed the same way from a live entity and from metadata: its components (class and name), the
 * mesh's sort priority and the Tan slot's color R when there is a mesh, its local translation, and its children's base names. A mesh whose
 * visualization metadata does not read prints its sort as unavailable, so that it never equals a loaded mesh at the default sort.
 */
struct FProbeObserved
{
	TArray<FString> Components;
	bool bMesh = false;
	TOptional<int64> Sort = 0;
	bool bTanR = false;
	double TanR = 0.0;
	FVector Translation = FVector::ZeroVector;
	TArray<FString> Children;

	FString ToString() const
	{
		TArray<FString> SortedComponents = Components;
		SortedComponents.Sort();
		TArray<FString> SortedChildren = Children;
		SortedChildren.Sort();
		FString Text = FString::Printf(TEXT("components [%s]"), *FString::Join(SortedComponents, TEXT(", ")));
		if (bMesh)
		{
			Text += Sort.IsSet() ? FString::Printf(TEXT(", mesh sort %lld"), Sort.GetValue()) : FString(TEXT(", mesh sort unavailable"));
			Text += bTanR ? FString::Printf(TEXT(" Tan R %.3f"), TanR) : FString(TEXT(" Tan R -"));
		}
		return Text + FString::Printf(TEXT(", translation (%.1f %.1f %.1f), children [%s]"), Translation.X, Translation.Y, Translation.Z, *FString::Join(SortedChildren, TEXT(", ")));
	}
};

static FProbeObserved ObserveLive(const verse::entity& InEntity)
{
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	FProbeObserved Out;
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		Out.Components.Add(FString::Printf(TEXT("%s %s"), *Component->GetClass()->GetName(), *BaseNameOf(Component->GetFName()).ToString()));
	}
	if (const verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(InEntity))
	{
		Out.bMesh = true;
		FEntityMetaDataMeshComponentValues Visualization;
		UE::EntityMetaData::Read::ReadLiveMeshComponentValues(*Mesh, Visualization);
		Out.Sort = Visualization.TranslucencySortPriority;
		const UObject* Tan = SlotWrapper(*Mesh, "Tan");
		if (Tan != nullptr && FindByVerseName(Tan->GetClass(), "MyColorParam") != nullptr)
		{
			Out.bTanR = true;
			Out.TanR = GetStructMemberValue(*Tan, "MyColorParam", "R");
		}
	}
	if (const verse::transform_component* Transform = FindComponent<verse::transform_component>(InEntity))
	{
		Out.Translation = Transform->GetLocalFTransform().GetTranslation();
	}
	for (TNonNullPtr<verse::entity> Child : InEntity.GetEntities())
	{
		Out.Children.Add(BaseNameOf(Child->GetFName()).ToString());
	}
	return Out;
}

/** The same observation from metadata alone; the Tan color is read from the material the slot would draw. */
static FProbeObserved ObserveMetaData(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InEntity)
{
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	FProbeObserved Out;
	TArray<TPair<FName, FTopLevelAssetPath>> Components;
	if (UE::EntityMetaData::Read::GetComponentClasses(InTree, InEntity, Components).HasOutput())
	{
		for (const TPair<FName, FTopLevelAssetPath>& Component : Components)
		{
			Out.Components.Add(FString::Printf(TEXT("%s %s"), *Component.Value.GetAssetName().ToString(), *BaseNameOf(Component.Key).ToString()));
		}
	}
	FTopLevelAssetPath MeshClass;
	if (UE::EntityMetaData::Read::GetMeshComponentClass(InTree, InEntity, MeshClass).HasOutput())
	{
		Out.bMesh = true;
		FEntityMetaDataMeshComponentValues Visualization;
		Out.Sort = UE::EntityMetaData::Read::ReadComponentValues(InTree, InEntity, Visualization).HasOutput() ? TOptional<int64>(Visualization.TranslucencySortPriority) : TOptional<int64>();
		FSoftObjectPath MeshPath;
		UE::EntityMetaData::Read::GetMeshAssetPath(InTree, InEntity, MeshPath);
		const UObject* MeshAsset = MeshPath.TryLoad();
		TArray<TObjectPtr<UMaterialInterface>> Materials;
		const int32 SlotIndex = MeshAsset != nullptr ? UE::SceneGraph::MeshMaterialSlots::GetSlotIndex(*MeshAsset, FName(TEXT("Tan"))) : INDEX_NONE;
		if (SlotIndex != INDEX_NONE && UE::EntityMetaData::Tests::BuildMeshMaterialsForTools(InTree, InEntity, nullptr, Materials).HasOutput() && Materials.IsValidIndex(SlotIndex) && Materials[SlotIndex] != nullptr)
		{
			FMaterialParameterInfo Info(TEXT("MyColorParam"));
			FLinearColor Color;
			if (Materials[SlotIndex]->GetVectorParameterValue(Info, Color))
			{
				Out.bTanR = true;
				Out.TanR = Color.R;
			}
		}
	}
	FEntityMetaDataTransformComponentValues Local;
	if (UE::EntityMetaData::Read::ReadComponentValues(InTree, InEntity, Local).HasOutput())
	{
		Out.Translation = Local.LocalTransform.GetTranslation();
	}
	TArray<Read::FResolvedEntityId> Children;
	if (UE::EntityMetaData::Read::ReadResolvedChildren(InTree, InEntity, Children).HasOutput())
	{
		for (const Read::FResolvedEntityId Child : Children)
		{
			Out.Children.Add(BaseNameOf(InTree.GetName(Child)).ToString());
		}
	}
	return Out;
}

/**
 * The component classes and the mesh visualization of the record InId of InTree's store, read through its node; for a record loading does not
 * create (no node), the answer its issues decide, as every reader starts with them (NotPresent for ClassMissing).
 */
static void ReadRecordComponents(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::FEntityMetaDataId InId, UE::EntityMetaData::Read::FReadResult& OutClassesRead, int32& OutNumComponents, UE::EntityMetaData::Read::FReadResult& OutVisualizationRead)
{
	using namespace UE::EntityMetaData;
	const Read::FResolvedEntityId Node = InTree.FindByStoreEntity(InId);
	if (!Node.IsSet())
	{
		OutClassesRead = Read::FReadResult();
		OutClassesRead.Issues = InTree.GetStore().GetEntityIssues(InId);
		Read::Private::PrepareRecordToRead(nullptr, OutClassesRead);
		OutNumComponents = 0;
		OutVisualizationRead = OutClassesRead;
		return;
	}
	TArray<TPair<FName, FTopLevelAssetPath>> Components;
	OutClassesRead = Read::GetComponentClasses(InTree, Node, Components);
	OutNumComponents = Components.Num();
	FEntityMetaDataMeshComponentValues Visualization;
	OutVisualizationRead = Read::ReadComponentValues(InTree, Node, Visualization);
}

static verse::component* FindComponentOfClassNamed(const verse::entity& InEntity, const TCHAR* InClassNamePart)
{
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		if (Component->GetClass()->GetName().Contains(InClassNamePart))
		{
			return Component;
		}
	}
	return nullptr;
}

} // namespace UE::EntityMetaData::Tests::MissingPrefab

/** The steps of Parity.MissingPrefab. */
class FEntityMetaDataMissingPrefabTestBase : public FAutomationTestBase
{
public:
	FEntityMetaDataMissingPrefabTestBase(const FString& InName, const bool bInComplexTask)
		: FAutomationTestBase(InName, bInComplexTask)
	{
	}

protected:
	/** Makes the probe's prefabs and maps (Author, see Parity.MissingPrefab). */
	bool Author();

	/** Reads the maps' metadata without loading them, loads them, and compares both observations of the instances (Check). */
	bool CheckAgainstLoading(const FString& InMode);

	/** Reads the maps' metadata without loading them and checks it against what loading was measured to do (the pinned check). */
	bool CheckMetaDataPinned(const FString& InMode);

	/**
	 * Author, then for each mode (present, deleted, deleted-ido, deleted-ido-nofeature, unreadable, unreadable-ido) the prefab's file deleted
	 * or overwritten with bytes that are not a package, instance data object placeholders on for the modes naming -ido (with their feature
	 * that replaces missing type imports off for -nofeature), and in each mode CheckMetaDataPinned then CheckAgainstLoading run; the session
	 * is reset between two of these as a new editor process would start (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep), and the
	 * prefab's file put back after each mode.
	 */
	bool RunAuthorAndModes();
};

/**
 * Metadata matches loading for an instance whose prefab is gone: the prefab's package deleted, or left on disk unreadable.
 * Loading has to be observed with the prefab never in memory, since a loaded prefab's generated class outlives its file: the steps
 * run in one session, the session reset between two of them as a new editor process would start
 * (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep: no probe package or class left in memory).
 *
 * Author makes:
 * - MPP_Truck, the test's truck prefab (MakeTruckPrefab);
 * - MPP_Prefab, a prefab derived from MPP_Truck that sets the mesh's sort priority to 3 and adds the key component
 *   entity_metadata_test_key_component_b at the prefab's level;
 * - MPP_Map, a map holding MPP_Instance, an instance of MPP_Prefab that sets the Tan slot's color R to 0.7, removes the inherited
 *   rotate_self, adds an entity_metadata_test_other_key_component (a key type of its own: the other key components share one), adds a
 *   child entity OwnChild and a child LampChild (an instance of MPP_Truck whose mesh sort priority it sets to 9), and moves to x 100; plus
 *   MPP_Control, a control instance of MPP_Truck itself;
 * - MPP_Derived, a prefab derived from MPP_Prefab with a child entity DerivedChild of its own, and MPP_MapDerived, a map holding
 *   MPP_DerivedInstance, an instance of MPP_Derived.
 *
 * Between Author and Check, the test deletes MPP_Prefab's file or overwrites that file with bytes that are not a package. The modes say
 * which way the prefab went missing: present, deleted and unreadable, with an -ido suffix when run with instance data object placeholders
 * on (IDO.Enable, IDO.Placeholder.Enable). deleted-ido-nofeature: placeholders on, but their feature that replaces missing type imports
 * off (IDO.Placeholder.Feature.ReplaceMissingTypeImportsOnLoad 0): loading creates no placeholder class, as with placeholders off.
 *
 * Check (after the reset) reads the maps' metadata without loading them, then loads the maps' packages -- loaded, not opened as the
 * editor world, so no component runs its scene callbacks (a component may create others when added to the scene, which is not loading)
 * -- and compares both observations of the instances, logged with a [MissingPrefab] prefix. MPP_MapDerived is not loaded with
 * placeholders on and MPP_Prefab gone (loading MPP_MapDerived then crashes the editor, see CheckAgainstLoading). In every mode the metadata
 * agrees with loading, including for an instance that loading does not create: the metadata does not list that instance either. The
 * deleted-ido and unreadable-ido modes are left out for now: loading MPP_Map crashes the editor in these modes too (an engine regression,
 * see CheckAgainstLoading).
 *
 * Why MPP_Derived: when MPP_Prefab goes missing, MPP_Derived's own file is still readable, yet loading fails MPP_Derived's class with its
 * parent's ("both will fail to load"). MPP_DerivedInstance is not created, or created with a placeholder class holding only what its own
 * level added (none of MPP_Derived's template children). The metadata decides the same from the parent chain
 * (HierarchyLoadingRules::DecideClassLoadResult), and lists no template child under the placeholder.
 *
 * In each mode, before the check against loading, the maps' metadata is read without loading them and checked against what loading was
 * measured to do (CheckMetaDataPinned, its events in the context PinnedMissingPrefab):
 * - prefab MPP_Prefab on disk: both instances (MPP_Instance and MPP_DerivedInstance) are usable;
 * - MPP_Prefab gone, placeholders off: both instances read ClassMissing and are not listed (loading creates neither);
 * - MPP_Prefab gone, placeholders on: both instances read PlaceholderClass and hold only what their own level added; the instance's lamp
 *   child, an instance of MPP_Truck the map added, reads MPP_Truck's mesh with the map's sort.
 * That check loads nothing, so it also covers the modes where loading crashes the editor, and it still reports when loading fails.
 *
 * Content lives in a folder of its own per run (FScopedTestContentFolder), deleted at the end. Not checked where the plugins the truck
 * content uses are not enabled (HasTruckContentPlugins).
 */
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FEntityMetaDataMissingPrefabTest, FEntityMetaDataMissingPrefabTestBase, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.MissingPrefab", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataMissingPrefabTest::RunTest(const FString& Parameters)
{
	bool bPluginEnabled = false;
	const UClass* KeyClassB = UE::EntityMetaData::Tests::Utils::RequireComponentTestSuiteClass(*this, TEXT("entity_metadata_test_key_component_b"), bPluginEnabled);
	if (!bPluginEnabled)
	{
		return true;
	}
	const UClass* OtherKeyClass = UE::EntityMetaData::Tests::Utils::RequireComponentTestSuiteClass(*this, TEXT("entity_metadata_test_other_key_component"), bPluginEnabled);
	UTEST_TRUE("The ComponentTestSuite key component classes", KeyClassB != nullptr && OtherKeyClass != nullptr);
	if (!UE::EntityMetaData::Tests::Content::HasTruckContentPlugins(*this))
	{
		return true;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ true, /*bVerseMaterialsWithoutRendering*/ false);
	return RunAuthorAndModes();
}

bool FEntityMetaDataMissingPrefabTestBase::Author()
{
	using namespace UE::EntityMetaData::Tests::MissingPrefab;
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const FString MapFilename = FPackageName::LongPackageNameToFilename(ProbeMapPackage(), FPackageName::GetMapPackageExtension());

	const UEntityPrefab* BasePrefab = UE::EntityMetaData::Tests::Content::MakeTruckPrefab(*this, ProbeFolder(), BasePrefabName);
	UTEST_NOT_NULL("Base prefab (the truck prefab)", BasePrefab);

	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(BasePrefab->GeneratedClass), ProbePrefabName, ProbePrefabPackage());
	UTEST_NOT_NULL("Probe prefab created", Prefab);
	verse::entity* PrefabRoot = Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject());
	UTEST_NOT_NULL("Probe prefab root", PrefabRoot);
	verse::mesh_component* PrefabMesh = FindComponent<verse::mesh_component>(*PrefabRoot);
	UTEST_NOT_NULL("Probe prefab mesh", PrefabMesh);
	SetInt64("TranslucencySortPriority", PrefabSort, *PrefabMesh);
	UTEST_NOT_NULL("Key component b added at the prefab's level", UE::SceneGraphAPI::CreateComponent(PrefabRoot, TSubclassOf<verse::component>(UE::EntityMetaData::Tests::Utils::FindComponentTestSuiteClass(TEXT("entity_metadata_test_key_component_b")))));
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	UTEST_TRUE("Probe prefab saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));
	UEntityPrefab* Derived = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(Prefab->GeneratedClass), DerivedPrefabName, DerivedPrefabPackage());
	UTEST_NOT_NULL("Derived prefab created", Derived);
	UE::SceneGraphAPI::CreateEntity(Cast<verse::entity>(Derived->GeneratedClass->GetDefaultObject()), verse::entity::StaticClass(), FName(DerivedChildName));
	FKismetEditorUtilities::CompileBlueprint(Derived, EBlueprintCompileOptions::SkipSave);
	UTEST_TRUE("Derived prefab saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Derived));

	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, ProbeMapPackage()));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();

	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName(InstanceName));
	UTEST_NOT_NULL("Instance placed", Instance);
	verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(*Instance);
	UTEST_NOT_NULL("Instance mesh", Mesh);
	SetStructMember("MyColorParam", "R", InstanceTanR, *SlotWrapper(*Mesh, "Tan"));
	verse::component* RotateSelf = FindComponentOfClassNamed(*Instance, TEXT("rotate_self"));
	UTEST_NOT_NULL("Instance has the inherited rotate_self", RotateSelf);
	UTEST_TRUE("Inherited rotate_self removed at the instance", UE::SceneGraphAPI::RemoveComponent(Instance, RotateSelf));
	UTEST_NOT_NULL("Other key component added at the instance", UE::SceneGraphAPI::CreateComponent(Instance, TSubclassOf<verse::component>(UE::EntityMetaData::Tests::Utils::FindComponentTestSuiteClass(TEXT("entity_metadata_test_other_key_component")))));
	UE::SceneGraphAPI::CreateEntity(Instance, verse::entity::StaticClass(), FName(OwnChildName));
	verse::entity* Lamp = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(Instance, TSubclassOf<verse::entity>(BasePrefab->GeneratedClass)).SetEntityName(LampChildName));
	UTEST_NOT_NULL("Lamp child, an instance of the truck prefab, added under the instance", Lamp);
	verse::mesh_component* LampMesh = FindComponent<verse::mesh_component>(*Lamp);
	UTEST_NOT_NULL("Lamp child's mesh", LampMesh);
	SetInt64("TranslucencySortPriority", LampSort, *LampMesh);
	SetLocalTranslation(InstanceTranslation, *FindComponent<verse::transform_component>(*Instance));

	verse::entity* Control = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(BasePrefab->GeneratedClass)).SetEntityName(ControlName));
	UTEST_NOT_NULL("Control placed", Control);
	UTEST_TRUE("Map and prefab saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ true));

	UE_LOGF(LogTemp, Display, "[MissingPrefab] author: instance %ls class %ls: %ls", *Instance->GetPathName(), *Instance->GetClass()->GetPathName(), *ObserveLive(*Instance).ToString());
	UE_LOGF(LogTemp, Display, "[MissingPrefab] author: control %ls: %ls", *Control->GetPathName(), *ObserveLive(*Control).ToString());
	FString PrefabFilename;
	FPackageName::DoesPackageExist(ProbePrefabPackage(), &PrefabFilename);
	UE_LOGF(LogTemp, Display, "[MissingPrefab] author: prefab file %ls; map file %ls; instance package %ls", *FPaths::ConvertRelativePathToFull(PrefabFilename), *FPaths::ConvertRelativePathToFull(MapFilename), *Instance->GetPackage()->GetName());

	// The instance of the derived prefab, in a map of its own
	World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Derived map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, ProbeMapDerivedPackage()));
	World = GEditor->GetEditorWorldContext().World();
	LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* DerivedInstance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Derived->GeneratedClass)).SetEntityName(DerivedInstanceName));
	UTEST_NOT_NULL("Derived instance placed", DerivedInstance);
	UTEST_TRUE("Derived map saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ true));
	UE_LOGF(LogTemp, Display, "[MissingPrefab] author: derived instance %ls: %ls", *DerivedInstance->GetPathName(), *ObserveLive(*DerivedInstance).ToString());
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

bool FEntityMetaDataMissingPrefabTestBase::CheckAgainstLoading(const FString& InMode)
{
	using namespace UE::EntityMetaData::Tests::MissingPrefab;
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;

	// @todo_sg_metadata re-enable the deleted-ido and unreadable-ido modes once the engine regression introduced by CL 59688852 is fixed.
	// In these modes (MPP_Prefab's file deleted or unreadable, IDO.Enable 1, IDO.Placeholder.Enable 1) loading MPP_Map crashes the editor:
	// FLinkerLoad::FindOrCreateSuperStruct now uses an existing super type for a placeholder class, so the placeholder class of the missing
	// MPP_Prefab derives from its parent prefab MPP_Truck (in memory: MPP_Map's MPP_Control is an instance of it), and the child entities of
	// the placeholder's default object, outered to MPP_Truck's default object, fail verse::entity::ValidateParent. The present, deleted and
	// unreadable modes are still checked, and CheckMetaDataPinned still checks the metadata of every mode (it loads nothing).
	if (InMode.EndsWith(TEXT("-ido")))
	{
		AddInfo(FString::Printf(TEXT("Mode %s not checked: loading the map crashes the editor since CL 59688852 (engine regression); its metadata is checked by the pinned check (PinnedMissingPrefab)."), *InMode));
		return true;
	}

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const FString MapFilename = FPackageName::LongPackageNameToFilename(ProbeMapPackage(), FPackageName::GetMapPackageExtension());

	// A prefab left on disk unreadable is reported at error level by the asset registry and by the loader: caused on purpose
	AddExpectedMessagePlain(TEXT("Package is unloadable"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	AddExpectedMessagePlain(TEXT("is invalid. Check that the file is of the expected type and not corrupted"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);

	auto CVarText = [](const TCHAR* Name)
	{
		const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
		return Variable != nullptr ? Variable->GetString() : FString(TEXT("(none)"));
	};
	UE_LOGF(LogTemp, Display, "[MissingPrefab] check (%ls, IDO.Enable %ls, IDO.Placeholder.Enable %ls): prefab package exists on disk: %ls; prefab class in memory before anything: %ls", *InMode, *CVarText(TEXT("IDO.Enable")), *CVarText(TEXT("IDO.Placeholder.Enable")), FPackageName::DoesPackageExist(ProbePrefabPackage()) ? TEXT("yes") : TEXT("no"), FindPackage(nullptr, *ProbePrefabPackage()) != nullptr ? TEXT("yes") : TEXT("no"));

	// Metadata first, read without loading the map
	TMap<FName, FString> FromMetaData;
	TMap<FName, EIssue> MetaDataIssues;
	// The read results of the instance's record, listed or not: its component classes, and its mesh visualization
	Read::FReadResult InstanceClassesRead;
	Read::FReadResult InstanceVisualizationRead;
	int32 InstanceNumComponentsRead = 0;
	{
		FScanOptions Options;
		Options.ClassProvider = ClassMetaData;
		FEntityMetaDataStore Store;
		FScanResult ScanResult;
		UTEST_TRUE("The map's metadata was read", ScanPackageMetaData(MapFilename, FName(*ProbeMapPackage()), Options, Store, &ScanResult));
		Compose::ComposeDirtyEntities(ClassMetaData, Store);
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		int32 NumFound = 0;
		Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
		{
			const FName Base = BaseNameOf(Tree->GetName(Entity));
			if (Base == FName(InstanceName) || Base == FName(ControlName))
			{
				++NumFound;
				const FEntityMetaDataId StoreEntityId = Tree->GetStoreEntityId(Entity);
				const FString Issues = StoreEntityId.IsSet() ? LexToString(Store.GetEntityIssues(StoreEntityId)) : FString(TEXT("(no record)"));
				const FString Class = StoreEntityId.IsSet() ? Store.GetClassPath(StoreEntityId).ToString() : FString(TEXT("-"));
				FromMetaData.Add(Base, ObserveMetaData(*Tree, Entity).ToString());
				MetaDataIssues.Add(Base, StoreEntityId.IsSet() ? Store.GetEntityIssues(StoreEntityId) : EIssue::None);
				UE_LOGF(LogTemp, Display, "[MissingPrefab] metadata %ls: class %ls, issues %ls, own prefab class metadata %ls: %ls", *Base.ToString(), *Class, *Issues, !Tree->GetOwnPrefabClass(Entity).IsNull() ? TEXT("found") : TEXT("none"), *FromMetaData[Base]);
			}
		});
		UE_LOGF(LogTemp, Display, "[MissingPrefab] metadata: %d of the 2 instances listed", NumFound);

		// Listed or not, the instance's record holds why
		Store.ForEachEntity([&Store, &Tree, &MetaDataIssues, &InstanceClassesRead, &InstanceVisualizationRead, &InstanceNumComponentsRead](FEntityMetaDataId Id)
		{
			if (BaseNameOf(Store.GetRecord(Id).Name) == FName(InstanceName))
			{
				ReadRecordComponents(*Tree, Id, InstanceClassesRead, InstanceNumComponentsRead, InstanceVisualizationRead);
				UE_LOGF(LogTemp, Display, "[MissingPrefab] metadata record %ls: component classes %ls (%d), visualization %ls", *Store.GetEntityPath(Id).ToString(), LexToString(InstanceClassesRead.Status), InstanceNumComponentsRead, LexToString(InstanceVisualizationRead.Status));
				MetaDataIssues.Add(FName(InstanceName), Store.GetEntityIssues(Id));
				UE_LOGF(LogTemp, Display, "[MissingPrefab] metadata record %ls: issues %ls", *Store.GetEntityPath(Id).ToString(), *LexToString(Store.GetEntityIssues(Id)));
			}
		});
	}
	{
		// The derived prefab's instance, in its own map
		FScanOptions Options;
		Options.ClassProvider = ClassMetaData;
		FEntityMetaDataStore Store;
		UTEST_TRUE("The derived map's metadata was read", ScanPackageMetaData(FPackageName::LongPackageNameToFilename(ProbeMapDerivedPackage(), FPackageName::GetMapPackageExtension()), FName(*ProbeMapDerivedPackage()), Options, Store));
		Compose::ComposeDirtyEntities(ClassMetaData, Store);
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
		{
			if (BaseNameOf(Tree->GetName(Entity)) == FName(DerivedInstanceName))
			{
				FromMetaData.Add(FName(DerivedInstanceName), ObserveMetaData(*Tree, Entity).ToString());
				UE_LOGF(LogTemp, Display, "[MissingPrefab] metadata %ls: %ls", DerivedInstanceName, *FromMetaData[FName(DerivedInstanceName)]);
			}
		});
		Store.ForEachEntity([&Store, &MetaDataIssues](FEntityMetaDataId Id)
		{
			if (BaseNameOf(Store.GetRecord(Id).Name) == FName(DerivedInstanceName))
			{
				MetaDataIssues.Add(FName(DerivedInstanceName), Store.GetEntityIssues(Id));
				UE_LOGF(LogTemp, Display, "[MissingPrefab] metadata record %ls: issues %ls", *Store.GetEntityPath(Id).ToString(), *LexToString(Store.GetEntityIssues(Id)));
			}
		});
	}

	UE_LOGF(LogTemp, Display, "[MissingPrefab] loading begins");
	UPackage* MapPackage = LoadPackage(nullptr, *ProbeMapPackage(), LOAD_None);
	UWorld* World = MapPackage != nullptr ? UWorld::FindWorldInPackage(MapPackage) : nullptr;
	UE_LOGF(LogTemp, Display, "[MissingPrefab] loading ends: world %ls", World != nullptr ? *World->GetPathName() : TEXT("none"));
	UTEST_NOT_NULL("The map loads", World);

	TMap<FName, FString> FromLoading;
	bool bInstanceClassIsPlaceholder = false;
	for (const TCHAR* Name : { InstanceName, ControlName })
	{
		const verse::entity* Loaded = FindLevelChild(*World, Name);
		if (Loaded == nullptr)
		{
			UE_LOGF(LogTemp, Display, "[MissingPrefab] loading %ls: not found among the level entity's children", Name);
			continue;
		}
		const UObject* Archetype = Loaded->GetArchetype();
		const bool bPlaceholder = UE::FPropertyBagRepository::IsPropertyBagPlaceholderType(Loaded->GetClass());
		bInstanceClassIsPlaceholder |= bPlaceholder && FName(Name) == FName(InstanceName);
		FromLoading.Add(FName(Name), ObserveLive(*Loaded).ToString());
		UE_LOGF(LogTemp, Display, "[MissingPrefab] loading %ls: class %ls (placeholder type: %ls), archetype %ls: %ls", Name, *Loaded->GetClass()->GetPathName(), bPlaceholder ? TEXT("yes") : TEXT("no"), *GetPathNameSafe(Archetype), *FromLoading[FName(Name)]);
	}

	// The control instance, of a prefab still on disk, loads in every mode.
	UTEST_TRUE("The control instance loads", FromLoading.Contains(FName(ControlName)));

	// What loading does with the instance (measured 2026-10-05):
	// - prefab on disk: the instance as authored;
	// - prefab gone (deleted, or a file that is not a package), instance data objects off (IDO.Enable 0, the default): its
	//   generated class is the instance's class, so the class import fails, then every object inside it with "Failed to load
	//   Outer": the instance, its components and its inline children do not exist;
	// - prefab gone, instance data objects with placeholders on (IDO.Enable 1, IDO.Placeholder.Enable 1): the instance loads with
	//   a placeholder class that has no template, so only what this level added survives (its added component and child);
	// - prefab gone, placeholders on but their feature that replaces missing type imports off
	//   (IDO.Placeholder.Feature.ReplaceMissingTypeImportsOnLoad 0, mode deleted-ido-nofeature): as with placeholders off.
	const FString* InstanceLoaded = FromLoading.Find(FName(InstanceName));
	const bool bGone = !InMode.StartsWith(TEXT("present"));
	const bool bPlaceholders = InMode.EndsWith(TEXT("-ido"));
	if (!bGone)
	{
		UTEST_NOT_NULL("Loading: with its prefab on disk, the instance loads", InstanceLoaded);
	}
	else if (!bPlaceholders)
	{
		UTEST_NULL("Loading: with its prefab gone, the instance and everything inside it does not exist", InstanceLoaded);
	}
	else
	{
		UTEST_NOT_NULL("Loading with placeholders: with its prefab gone, the instance loads", InstanceLoaded);
		UTEST_TRUE("Loading with placeholders: its class is a placeholder type", bInstanceClassIsPlaceholder);
		UTEST_EQUAL("Loading with placeholders: only what the instance added survives", *InstanceLoaded, FString(TEXT("components [ComponentTestSuite_entity_metadata_test_other_key_component ComponentTestSuite_entity_metadata_test_other_key_component_0], translation (0.0 0.0 0.0), children [LampChild, OwnChild]")));
	}

	// The derived instance, whose prefab's parent is the one that went missing, is not created, or created with a placeholder class holding only
	// what its own level added: nothing of the derived prefab's template. With placeholders on, loading its map crashes the editor (the
	// assertion GetOuter() == InParent in verse::entity::ValidateParent, for a template child under the placeholder): not loaded then, the
	// metadata is checked against the rule alone
	// @todo_sg_metadata raise the crash loading an instance of a prefab whose parent is gone, with placeholders on, with the SceneGraph owners
	const bool bLoadDerived = !(bGone && bPlaceholders);
	if (!bLoadDerived)
	{
		AddInfo(TEXT("The derived map is not loaded: with placeholders on and the parent prefab gone, loading it crashes the editor; its metadata is checked alone."));
	}
	else
	{
		UPackage* DerivedMapPackage = LoadPackage(nullptr, *ProbeMapDerivedPackage(), LOAD_None);
		UWorld* DerivedWorld = DerivedMapPackage != nullptr ? UWorld::FindWorldInPackage(DerivedMapPackage) : nullptr;
		UTEST_NOT_NULL("The derived map loads", DerivedWorld);
		if (const verse::entity* Loaded = FindLevelChild(*DerivedWorld, DerivedInstanceName))
		{
			FromLoading.Add(FName(DerivedInstanceName), ObserveLive(*Loaded).ToString());
			UE_LOGF(LogTemp, Display, "[MissingPrefab] loading %ls: class %ls: %ls", DerivedInstanceName, *Loaded->GetClass()->GetPathName(), *FromLoading[FName(DerivedInstanceName)]);
		}
		else
		{
			UE_LOGF(LogTemp, Display, "[MissingPrefab] loading %ls: not found", DerivedInstanceName);
		}
	}
	const FString* DerivedLoaded = FromLoading.Find(FName(DerivedInstanceName));
	if (!bGone)
	{
		TestNotNull(TEXT("Loading: with its parent prefab on disk, the derived instance loads"), DerivedLoaded);
	}
	else if (!bPlaceholders)
	{
		TestNull(TEXT("Loading: with its parent prefab gone, the derived instance does not exist"), DerivedLoaded);
	}
	else if (bLoadDerived && TestNotNull(TEXT("Loading with placeholders: with its parent prefab gone, the derived instance loads"), DerivedLoaded))
	{
		TestFalse(TEXT("Loading with placeholders: none of the derived prefab's template children is created"), DerivedLoaded->Contains(DerivedChildName));
	}

	// The metadata agrees in every mode: the same observation, or not listed when loading does not create the instance.
	for (const TCHAR* Name : { InstanceName, ControlName, DerivedInstanceName })
	{
		if (!bLoadDerived && FName(Name) == FName(DerivedInstanceName))
		{
			continue;
		}
		const FString* Loaded = FromLoading.Find(FName(Name));
		const FString* Read = FromMetaData.Find(FName(Name));
		if (Loaded == nullptr)
		{
			TestNull(FString::Printf(TEXT("Metadata: '%s' is not listed, as loading does not create it"), Name), Read);
		}
		else if (TestNotNull(FString::Printf(TEXT("Metadata: '%s' is listed, as loading creates it"), Name), Read))
		{
			TestEqual(FString::Printf(TEXT("Metadata: '%s' agrees with loading"), Name), *Read, *Loaded);
		}
	}

	// And says why, on the derived instance's record: its class fails with its parent's
	const EIssue DerivedIssues = MetaDataIssues.FindRef(FName(DerivedInstanceName));
	TestTrue(TEXT("Metadata: the derived instance's record is in the store"), MetaDataIssues.Contains(FName(DerivedInstanceName)));
	if (!bGone)
	{
		TestTrue(*FString::Printf(TEXT("Metadata: with its parent prefab on disk, the derived instance is usable (issues %s)"), *LexToString(DerivedIssues)), DerivedIssues == EIssue::None);
	}
	else if (!bPlaceholders)
	{
		TestTrue(*FString::Printf(TEXT("Metadata: with its parent prefab gone, the derived instance's class is missing (issues %s)"), *LexToString(DerivedIssues)), EnumHasAnyFlags(DerivedIssues, EIssue::ClassMissing));
	}
	else
	{
		TestTrue(*FString::Printf(TEXT("Metadata with placeholders: the derived instance has a placeholder class (issues %s)"), *LexToString(DerivedIssues)), EnumHasAnyFlags(DerivedIssues, EIssue::PlaceholderClass) && !EnumHasAnyFlags(DerivedIssues, EIssue::ClassMissing));
		const FString* DerivedRead = FromMetaData.Find(FName(DerivedInstanceName));
		TestTrue(TEXT("Metadata with placeholders: no template child of the derived prefab is listed under the placeholder"), DerivedRead != nullptr && !DerivedRead->Contains(DerivedChildName));
	}

	// And says why, on the instance's record
	const EIssue InstanceIssues = MetaDataIssues.FindRef(FName(InstanceName));
	UTEST_TRUE("Metadata: the instance's record is in the store", MetaDataIssues.Contains(FName(InstanceName)));
	// And the readers say what to make of it (EReadStatus): Valid with its prefab on disk; NotPresent when loading does
	// not create the instance; Valid with the placeholder class among the issues when loading creates it from what it added alone, whose
	// mesh component is the prefab's, hence NotPresent
	if (!bGone)
	{
		UTEST_TRUE("Metadata: with its prefab on disk, the instance is usable", InstanceIssues == EIssue::None);
		TestTrue(TEXT("Read results: with its prefab on disk, the component classes read Valid"), InstanceClassesRead.Status == Read::EReadStatus::Valid && InstanceNumComponentsRead > 0);
		TestTrue(TEXT("Read results: with its prefab on disk, the visualization reads Valid"), InstanceVisualizationRead.Status == Read::EReadStatus::Valid);
	}
	else if (!bPlaceholders)
	{
		UTEST_TRUE("Metadata: with its prefab gone, the instance's class is missing", EnumHasAnyFlags(InstanceIssues, EIssue::ClassMissing));
		TestTrue(TEXT("Read results: with its prefab gone, the component classes read NotPresent"), InstanceClassesRead.Status == Read::EReadStatus::NotPresent && EnumHasAnyFlags(InstanceClassesRead.Issues, EIssue::ClassMissing));
		TestTrue(TEXT("Read results: with its prefab gone, the visualization reads NotPresent"), InstanceVisualizationRead.Status == Read::EReadStatus::NotPresent);
	}
	else
	{
		UTEST_TRUE("Metadata with placeholders: the instance has a placeholder class", EnumHasAnyFlags(InstanceIssues, EIssue::PlaceholderClass));
		UTEST_FALSE("Metadata with placeholders: the instance is not dropped", EnumHasAnyFlags(InstanceIssues, EIssue::ClassMissing));
		TestTrue(TEXT("Read results with placeholders: the component classes read Valid, the placeholder class among the issues"), InstanceClassesRead.Status == Read::EReadStatus::Valid && EnumHasAnyFlags(InstanceClassesRead.Issues, EIssue::PlaceholderClass) && InstanceNumComponentsRead > 0);
		TestTrue(TEXT("Read results with placeholders: the visualization reads NotPresent (the mesh component was the prefab's)"), InstanceVisualizationRead.Status == Read::EReadStatus::NotPresent);
	}
	return true;
}

bool FEntityMetaDataMissingPrefabTestBase::CheckMetaDataPinned(const FString& InMode)
{
	using namespace UE::EntityMetaData::Tests::MissingPrefab;
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const FString MapFilename = FPackageName::LongPackageNameToFilename(ProbeMapPackage(), FPackageName::GetMapPackageExtension());

	// A prefab left on disk unreadable is reported at error level by the asset registry and by the scan: caused on purpose
	AddExpectedMessagePlain(TEXT("Package is unloadable"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	AddExpectedMessagePlain(TEXT("is invalid. Check that the file is of the expected type and not corrupted"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	const bool bGone = !InMode.StartsWith(TEXT("present"));
	const bool bPlaceholders = InMode.EndsWith(TEXT("-ido"));

	TMap<FName, FString> FromMetaData;
	TMap<FName, EIssue> Issues;
	Read::FReadResult ClassesRead;
	Read::FReadResult VisualizationRead;
	int32 NumComponentsRead = 0;
	{
		FScanOptions Options;
		Options.ClassProvider = ClassMetaData;
		FEntityMetaDataStore Store;
		FScanResult ScanResult;
		UTEST_TRUE("The map's metadata was read", ScanPackageMetaData(MapFilename, FName(*ProbeMapPackage()), Options, Store, &ScanResult));
		Compose::ComposeDirtyEntities(ClassMetaData, Store);
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		int32 NumFound = 0;
		Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
		{
			const FName Base = BaseNameOf(Tree->GetName(Entity));
			if (Base == FName(LampChildName))
			{
				FromMetaData.Add(Base, ObserveMetaData(*Tree, Entity).ToString());
				UE_LOGF(LogTemp, Display, "[PinnedMissingPrefab] metadata %ls: %ls", LampChildName, *FromMetaData[Base]);
			}
			if (Base == FName(InstanceName) || Base == FName(ControlName))
			{
				++NumFound;
				const FEntityMetaDataId StoreEntityId = Tree->GetStoreEntityId(Entity);
				const FString IssueText = StoreEntityId.IsSet() ? LexToString(Store.GetEntityIssues(StoreEntityId)) : FString(TEXT("(no record)"));
				const FString Class = StoreEntityId.IsSet() ? Store.GetClassPath(StoreEntityId).ToString() : FString(TEXT("-"));
				FromMetaData.Add(Base, ObserveMetaData(*Tree, Entity).ToString());
				UE_LOGF(LogTemp, Display, "[PinnedMissingPrefab] metadata %ls: class %ls, issues %ls, own prefab class metadata %ls: %ls", *Base.ToString(), *Class, *IssueText, !Tree->GetOwnPrefabClass(Entity).IsNull() ? TEXT("found") : TEXT("none"), *FromMetaData[Base]);
			}
		});
		UE_LOGF(LogTemp, Display, "[PinnedMissingPrefab] metadata: %d of the 2 instances listed", NumFound);
		Store.ForEachEntity([&](FEntityMetaDataId Id)
		{
			if (BaseNameOf(Store.GetRecord(Id).Name) == FName(InstanceName))
			{
				ReadRecordComponents(*Tree, Id, ClassesRead, NumComponentsRead, VisualizationRead);
				Issues.Add(FName(InstanceName), Store.GetEntityIssues(Id));
				UE_LOGF(LogTemp, Display, "[PinnedMissingPrefab] metadata record %ls: component classes %ls (%d), visualization %ls", *Store.GetEntityPath(Id).ToString(), LexToString(ClassesRead.Status), NumComponentsRead, LexToString(VisualizationRead.Status));
				UE_LOGF(LogTemp, Display, "[PinnedMissingPrefab] metadata record %ls: issues %ls", *Store.GetEntityPath(Id).ToString(), *LexToString(Store.GetEntityIssues(Id)));
			}
		});
	}
	{
		FScanOptions Options;
		Options.ClassProvider = ClassMetaData;
		FEntityMetaDataStore Store;
		UTEST_TRUE("The derived map's metadata was read", ScanPackageMetaData(FPackageName::LongPackageNameToFilename(ProbeMapDerivedPackage(), FPackageName::GetMapPackageExtension()), FName(*ProbeMapDerivedPackage()), Options, Store));
		Compose::ComposeDirtyEntities(ClassMetaData, Store);
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
		{
			if (BaseNameOf(Tree->GetName(Entity)) == FName(DerivedInstanceName))
			{
				FromMetaData.Add(FName(DerivedInstanceName), ObserveMetaData(*Tree, Entity).ToString());
				UE_LOGF(LogTemp, Display, "[PinnedMissingPrefab] metadata %ls: %ls", DerivedInstanceName, *FromMetaData[FName(DerivedInstanceName)]);
			}
		});
		Store.ForEachEntity([&](FEntityMetaDataId Id)
		{
			if (BaseNameOf(Store.GetRecord(Id).Name) == FName(DerivedInstanceName))
			{
				Issues.Add(FName(DerivedInstanceName), Store.GetEntityIssues(Id));
				UE_LOGF(LogTemp, Display, "[PinnedMissingPrefab] metadata record %ls: issues %ls", *Store.GetEntityPath(Id).ToString(), *LexToString(Store.GetEntityIssues(Id)));
			}
		});
	}

	// Loading's answers, as Parity.MissingPrefab measured them
	const EIssue InstanceIssues = Issues.FindRef(FName(InstanceName));
	const EIssue DerivedIssues = Issues.FindRef(FName(DerivedInstanceName));
	UTEST_TRUE("The instance's record is in the store", Issues.Contains(FName(InstanceName)));
	UTEST_TRUE("The derived instance's record is in the store", Issues.Contains(FName(DerivedInstanceName)));
	TestTrue(TEXT("The control instance is listed"), FromMetaData.Contains(FName(ControlName)));
	if (!bGone)
	{
		TestTrue(*FString::Printf(TEXT("Present: the instance is usable (issues %s)"), *LexToString(InstanceIssues)), InstanceIssues == EIssue::None);
		TestTrue(*FString::Printf(TEXT("Present: the derived instance is usable (issues %s)"), *LexToString(DerivedIssues)), DerivedIssues == EIssue::None);
		TestTrue(TEXT("Present: the component classes and the visualization read Valid"), ClassesRead.Status == Read::EReadStatus::Valid && NumComponentsRead > 0 && VisualizationRead.Status == Read::EReadStatus::Valid);
		TestTrue(TEXT("Present: the derived instance lists its template child"), FromMetaData.Contains(FName(DerivedInstanceName)) && FromMetaData[FName(DerivedInstanceName)].Contains(DerivedChildName));
		TestTrue(TEXT("Present: the lamp child reads its prefab's mesh with the map's sort"), FromMetaData.FindRef(FName(LampChildName)).Contains(FString::Printf(TEXT("mesh sort %lld"), LampSort)));
	}
	else if (!bPlaceholders)
	{
		TestTrue(*FString::Printf(TEXT("Gone: the instance's class is missing (issues %s)"), *LexToString(InstanceIssues)), EnumHasAnyFlags(InstanceIssues, EIssue::ClassMissing));
		TestTrue(*FString::Printf(TEXT("Gone: the derived instance's class is missing (issues %s)"), *LexToString(DerivedIssues)), EnumHasAnyFlags(DerivedIssues, EIssue::ClassMissing));
		TestFalse(TEXT("Gone: the instance is not listed, as loading does not create it"), FromMetaData.Contains(FName(InstanceName)));
		TestFalse(TEXT("Gone: the derived instance is not listed, as loading does not create it"), FromMetaData.Contains(FName(DerivedInstanceName)));
		TestTrue(TEXT("Gone: the component classes and the visualization read NotPresent"), ClassesRead.Status == Read::EReadStatus::NotPresent && VisualizationRead.Status == Read::EReadStatus::NotPresent);
		TestFalse(TEXT("Gone: the lamp child is not listed, as loading creates nothing under the instance"), FromMetaData.Contains(FName(LampChildName)));
	}
	else
	{
		TestTrue(*FString::Printf(TEXT("Placeholders: the instance has a placeholder class, not dropped (issues %s)"), *LexToString(InstanceIssues)), EnumHasAnyFlags(InstanceIssues, EIssue::PlaceholderClass) && !EnumHasAnyFlags(InstanceIssues, EIssue::ClassMissing));
		TestTrue(*FString::Printf(TEXT("Placeholders: the derived instance has a placeholder class (issues %s)"), *LexToString(DerivedIssues)), EnumHasAnyFlags(DerivedIssues, EIssue::PlaceholderClass) && !EnumHasAnyFlags(DerivedIssues, EIssue::ClassMissing));
		TestEqual(TEXT("Placeholders: only what the instance added (measured load)"), FromMetaData.FindRef(FName(InstanceName)), FString(TEXT("components [ComponentTestSuite_entity_metadata_test_other_key_component ComponentTestSuite_entity_metadata_test_other_key_component_0], translation (0.0 0.0 0.0), children [LampChild, OwnChild]")));
		TestTrue(TEXT("Placeholders: no template child of the derived prefab"), FromMetaData.Contains(FName(DerivedInstanceName)) && !FromMetaData[FName(DerivedInstanceName)].Contains(DerivedChildName));
		TestTrue(TEXT("Placeholders: the component classes read Valid with the placeholder issue, the visualization NotPresent"), ClassesRead.Status == Read::EReadStatus::Valid && EnumHasAnyFlags(ClassesRead.Issues, EIssue::PlaceholderClass) && VisualizationRead.Status == Read::EReadStatus::NotPresent);
		// The placeholder keeps the children its own level added, each created with its own class from its own template: the lamp child,
		// an instance of MPP_Truck, has MPP_Truck's mesh with the map's sort
		TestTrue(*FString::Printf(TEXT("Placeholders: the lamp child reads its prefab's mesh with the map's sort (%s)"), *FromMetaData.FindRef(FName(LampChildName))), FromMetaData.FindRef(FName(LampChildName)).Contains(FString::Printf(TEXT("mesh sort %lld"), LampSort)));
	}
	return true;
}

bool FEntityMetaDataMissingPrefabTestBase::RunAuthorAndModes()
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::MissingPrefab;
	using UE::EntityMetaData::Tests::Utils::FScopedBoolCVar;
	using UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("MissingPrefab"));
	TGuardValue<FString> ProbeFolderGuard(GProbeFolder, TestContent.GetPackagePath());
	// MPP_Prefab deleted or left unreadable on purpose: loading the maps and MPP_Derived logs that the exports under MPP_Prefab's class could
	// not be created (CreateExport: Failed to load), that MPP_Derived's class does not exist, and, for the unreadable file, that its summary
	// could not be read; reading it for the metadata logs that it could not be opened as a package and that the readers return Unavailable for
	// its instances, which are reported not usable (ClassMissing, or PlaceholderClass with placeholders on). How many of each depends on the
	// mode and on the loads and reads it runs, so any number is accepted
	AddExpectedMessagePlain(TEXT("CreateExport: Failed to load"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	AddExpectedMessagePlain(TEXT("Unable to load Default__MPP_Derived_C"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	AddExpectedMessagePlain(TEXT("Failed to read package file summary"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	AddExpectedMessagePlain(TEXT("as a package"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	AddExpectedMessagePlain(TEXT("could not be read; the readers return Unavailable for the instances of"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	// After each reset no probe package or class is in memory, so the prefab is looked for on disk only, and found deleted or unreadable as
	// the mode says
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { ProbeFolder() },
		.ClassNameTokens = { TEXT("MPP_") },
		.RescanPaths = { ProbeFolder() },
	};
	const bool bAuthored = Author();
	ResetSessionForNextStep(*this, Reset, TEXT("MissingPrefab after Author"));
	UTEST_TRUE("Author succeeded", bAuthored);
	FString PrefabFile;
	UTEST_TRUE("The probe prefab's file exists after Author", FPackageName::DoesPackageExist(ProbePrefabPackage(), &PrefabFile));
	PrefabFile = FPaths::ConvertRelativePathToFull(PrefabFile);
	TArray<uint8> PrefabBytes;
	UTEST_TRUE("The probe prefab's file was read", FFileHelper::LoadFileToArray(PrefabBytes, *PrefabFile));

	// Once loading has failed to read the unreadable prefab file, the file stays open in the session (a garbage collection does not close
	// it), so it cannot be overwritten: opened with file sharing for deletion (file.allowdeleteopenfiles, editor only), it can be moved
	// aside and deleted, and the prefab's bytes written in its place
	const FScopedBoolCVar AllowDeleteOpenFiles(TEXT("file.allowdeleteopenfiles"), true);
	auto PutBackPrefabFile = [&PrefabFile, &PrefabBytes]()
	{
		if (FFileHelper::SaveArrayToFile(PrefabBytes, *PrefabFile))
		{
			return true;
		}
		const FString Aside = PrefabFile + TEXT(".notapackage");
		IFileManager::Get().Move(*Aside, *PrefabFile, /*Replace*/ true, /*EvenIfReadOnly*/ true);
		IFileManager::Get().Delete(*Aside, /*RequireExists*/ false, /*EvenReadOnly*/ true);
		return FFileHelper::SaveArrayToFile(PrefabBytes, *PrefabFile);
	};
	bool bPassed = true;
	for (const TCHAR* Mode : { TEXT("present"), TEXT("deleted"), TEXT("deleted-ido"), TEXT("deleted-ido-nofeature"), TEXT("unreadable"), TEXT("unreadable-ido") })
	{
		const FString ModeText = Mode;
		if (ModeText.StartsWith(TEXT("deleted")))
		{
			IFileManager::Get().Delete(*PrefabFile, /*RequireExists*/ false, /*EvenReadOnly*/ true);
		}
		else if (ModeText.StartsWith(TEXT("unreadable")))
		{
			const TArray<uint8> NotAPackage = { 0, 0, 0, 0, 0, 0, 0, 0 };
			FFileHelper::SaveArrayToFile(NotAPackage, *PrefabFile);
		}
		{
			const FScopedBoolCVar InstanceDataObjects(TEXT("IDO.Enable"), ModeText.Contains(TEXT("-ido")));
			const FScopedBoolCVar Placeholders(TEXT("IDO.Placeholder.Enable"), true);
			const FScopedBoolCVar ReplaceMissingTypes(TEXT("IDO.Placeholder.Feature.ReplaceMissingTypeImportsOnLoad"), !ModeText.EndsWith(TEXT("-nofeature")));
			if (ModeText.EndsWith(TEXT("-nofeature")))
			{
				// The scenario: placeholders on, and only their feature that replaces missing type imports off
				TestTrue(*FString::Printf(TEXT("%s: instance data object placeholders are on"), Mode), UE::FPropertyBagRepository::IsPropertyBagPlaceholderObjectSupportEnabled());
				TestTrue(*FString::Printf(TEXT("%s: their feature that replaces missing type imports is off"), Mode), ReplaceMissingTypes.bApplied && !UE::FPropertyBagRepository::IsPropertyBagPlaceholderObjectFeatureEnabled(UE::FPropertyBagRepository::EPlaceholderObjectFeature::ReplaceMissingTypeImportsOnLoad));
			}
			ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("MissingPrefab before %s"), Mode));
			// The metadata alone first, against fixed expectations: it loads nothing, so it reports even where loading fails
			PushContext(TEXT("PinnedMissingPrefab"));
			bPassed &= CheckMetaDataPinned(ModeText);
			PopContext();
			ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("MissingPrefab before %s against loading"), Mode));
			bPassed &= CheckAgainstLoading(ModeText);
		}
		ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("MissingPrefab after %s"), Mode));
		TestTrue(*FString::Printf(TEXT("The probe prefab's file was put back after %s"), Mode), PutBackPrefabFile());
	}
	ResetSessionForNextStep(*this, Reset, TEXT("MissingPrefab after the prefab file was put back"));
	return bPassed;
}

namespace UE::EntityMetaData::Tests::InheritedNestedRemoval
{

/**
 * One case. The names: a prefab O whose template has a child entity Child; a prefab Top; an optional prefab Mid derived from Top; a prefab
 * Leaf derived from Top (or from Mid). Leaf's root entity holds an entity called the subject: M, an instance of O, or E, a plain entity
 * with a child entity Child of its own. Leaf saves its children in their own packages, removes the subject's child Child with a removal
 * placeholder, and is saved alone without a compile first (a user's save).
 */
struct FCaseSpec
{
	const TCHAR* Key;

	/** Leaf places Subject itself; otherwise Top places it and Leaf inherits it. */
	bool bLeafPlacesSubject = false;

	/** A prefab Mid between Top and Leaf, inheriting Subject without an edit. */
	bool bMid = false;

	/** Subject is the plain entity E with a child of its own; otherwise M, an instance of O. */
	bool bPlainSubject = false;

	/** Leaf is compiled after the removal, before its save (a user's Compile, then Save). */
	bool bCompileBeforeSave = false;

	/** Subject's children loading gives, in Leaf and in its instances: base names joined by ','. */
	const TCHAR* ExpectedLoading = TEXT("");

	const TCHAR* SubjectBase() const
	{
		return bPlainSubject ? TEXT("E") : TEXT("M");
	}
};

/**
 * The cases checked in the session that authored them too (CheckAuthoredCase; FCaseSpec names the prefabs O, Top, Mid and Leaf and the
 * subjects M and E):
 * - AN: Leaf removes Child from M, the instance of O that Leaf inherited from Top: loading keeps Child
 *   (KEB_InheritedTemplateEntityDelaysExternalOverrides).
 * - BN: Leaf placed M itself: loading removes Child.
 * - CN: as AN, through Mid (the placeholder names Mid's M): loading keeps Child.
 * - EN: as AN, for the plain entity E that Top placed: loading keeps Child.
 */
static const FCaseSpec SingleSessionCases[] = {
	{ TEXT("AN"), false, false, false, false, TEXT("Child") },
	{ TEXT("BN"), true, false, false, false, TEXT("") },
	{ TEXT("CN"), false, true, false, false, TEXT("Child") },
	{ TEXT("EN"), false, false, true, false, TEXT("Child") },
};

/**
 * The probe's cases: the single-session ones, and BC. In BC, Leaf placed M itself and is compiled before its save. The compile moves the
 * placeholder from M to Leaf's root (entity::OnObjectsReInstantiated), so loading keeps Child. This is a suspected engine bug, which the
 * metadata mirrors by reading the placeholder where the file has it.
 */
static const FCaseSpec ProbeCases[] = {
	{ TEXT("AN"), false, false, false, false, TEXT("Child") },
	{ TEXT("BN"), true, false, false, false, TEXT("") },
	{ TEXT("CN"), false, true, false, false, TEXT("Child") },
	{ TEXT("EN"), false, false, true, false, TEXT("Child") },
	{ TEXT("BC"), true, false, false, true, TEXT("Child") },
};

static FString PrefabPackage(const FString& InFolder, const FCaseSpec& InSpec, const TCHAR* InRole)
{
	return InFolder / FString::Printf(TEXT("INR_%s_%s"), InSpec.Key, InRole);
}

static FString InstanceName(const FCaseSpec& InSpec)
{
	return FString::Printf(TEXT("INR_Inst_%s"), InSpec.Key);
}

static verse::entity* PrefabRootOf(const UEntityPrefab* InPrefab)
{
	return InPrefab != nullptr ? Cast<verse::entity>(InPrefab->GeneratedClass->GetDefaultObject()) : nullptr;
}

static verse::entity* FindChildByBaseName(const verse::entity& InEntity, const TCHAR* InBase)
{
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	for (TNonNullPtr<verse::entity> Child : InEntity.GetEntities())
	{
		if (BaseNameOf(Child->GetFName()) == FName(InBase))
		{
			return Child.Get();
		}
	}
	return nullptr;
}

/** Base names of a live entity's children, sorted, joined by ','. */
static FString LiveChildren(const verse::entity& InEntity)
{
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	TArray<FString> Names;
	for (TNonNullPtr<verse::entity> Child : InEntity.GetEntities())
	{
		Names.Add(BaseNameOf(Child->GetFName()).ToString());
	}
	Names.Sort();
	return FString::Join(Names, TEXT(","));
}

/** Base names of the children of the node InEntity of InTree (a resolved entity's children), sorted, joined by ','. */
static FString MetaDataChildren(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InEntity)
{
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	TArray<FString> Names;
	InTree.ForEachChild(InEntity, [&InTree, &Names](UE::EntityMetaData::Read::FResolvedEntityId Child)
	{
		Names.Add(BaseNameOf(InTree.GetName(Child)).ToString());
	});
	Names.Sort();
	return FString::Join(Names, TEXT(","));
}

/** The resolved child node of the node InEntity of InTree with this base name; false when there is none. */
static bool FindResolvedChild(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InEntity, const TCHAR* InBase, UE::EntityMetaData::Read::FResolvedEntityId& OutChild)
{
	OutChild = UE::EntityMetaData::Tests::GymLookup::FindResolvedChild(InTree, InEntity, FName(InBase));
	return OutChild.IsSet();
}

using UE::EntityMetaData::Tests::Utils::SavePrefab;

/** What authoring one case leaves for the checks. */
struct FAuthoredCase
{
	UEntityPrefab* Leaf = nullptr;

	/** The removed child's archetype, as it was in memory when it was removed: the path loading would remove it by. */
	FString RemovedArchetype;

	/** The removal placeholder's package. */
	FString PlaceholderPackage;
};

/**
 * Authors one case under InFolder, with the prefabs FCaseSpec names:
 * - O, whose template has a child Child, unless the subject is the plain entity E;
 * - Top, which places the subject (or only an entity Keep when Leaf places the subject itself);
 * - Mid, derived from Top, when the case has one;
 * - Leaf, derived from Top or Mid, which saves its root's and the subject's children in their own packages, removes the subject's Child,
 *   and is saved alone, as a user's save does it (Leaf's own packages first, then the prefab, whose save compiles Leaf:
 *   UEntityPrefab::PreSaveRoot).
 */
static bool AuthorCase(FAutomationTestBase& InTest, const FString& InFolder, const FCaseSpec& InSpec, UEntityClassMetaData& InOutClassMetaData, FAuthoredCase& Out)
{
	const FString Label = InSpec.Key;
	const TSubclassOf<verse::entity> EntityClass(verse::entity::StaticClass());
	UEntityPrefab* O = nullptr;
	if (!InSpec.bPlainSubject)
	{
		O = UE::SceneGraphUtil::CreatePrefabOfType(EntityClass, FPackageName::GetShortName(PrefabPackage(InFolder, InSpec, TEXT("O"))), PrefabPackage(InFolder, InSpec, TEXT("O")));
		if (!InTest.TestNotNull(*(Label + TEXT(": O created")), O))
		{
			return false;
		}
		UE::SceneGraphAPI::CreateEntity(PrefabRootOf(O), EntityClass, FName(TEXT("Child")));
		if (!InTest.TestTrue(*(Label + TEXT(": O saved")), SavePrefab(*O)))
		{
			return false;
		}
	}

	UEntityPrefab* Top = UE::SceneGraphUtil::CreatePrefabOfType(EntityClass, FPackageName::GetShortName(PrefabPackage(InFolder, InSpec, TEXT("Top"))), PrefabPackage(InFolder, InSpec, TEXT("Top")));
	if (!InTest.TestNotNull(*(Label + TEXT(": Top created")), Top))
	{
		return false;
	}
	if (InSpec.bLeafPlacesSubject)
	{
		UE::SceneGraphAPI::CreateEntity(PrefabRootOf(Top), EntityClass, FName(TEXT("Keep")));
	}
	else if (InSpec.bPlainSubject)
	{
		verse::entity* E = UE::SceneGraphAPI::CreateEntity(PrefabRootOf(Top), EntityClass, FName(TEXT("E")));
		UE::SceneGraphAPI::CreateEntity(E, EntityClass, FName(TEXT("Child")));
	}
	else
	{
		UE::SceneGraphAPI::CreateEntity(PrefabRootOf(Top), O->GeneratedClass.Get(), FName(TEXT("M")));
	}
	if (!InTest.TestTrue(*(Label + TEXT(": Top saved")), SavePrefab(*Top)))
	{
		return false;
	}

	UEntityPrefab* LeafParent = Top;
	if (InSpec.bMid)
	{
		LeafParent = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(Top->GeneratedClass), FPackageName::GetShortName(PrefabPackage(InFolder, InSpec, TEXT("Mid"))), PrefabPackage(InFolder, InSpec, TEXT("Mid")));
		if (!InTest.TestNotNull(*(Label + TEXT(": Mid created")), LeafParent) || !InTest.TestTrue(*(Label + TEXT(": Mid saved")), SavePrefab(*LeafParent)))
		{
			return false;
		}
	}

	Out.Leaf = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(LeafParent->GeneratedClass), FPackageName::GetShortName(PrefabPackage(InFolder, InSpec, TEXT("Leaf"))), PrefabPackage(InFolder, InSpec, TEXT("Leaf")));
	if (!InTest.TestNotNull(*(Label + TEXT(": Leaf created")), Out.Leaf))
	{
		return false;
	}
	verse::entity* LeafRoot = PrefabRootOf(Out.Leaf);
	if (InSpec.bLeafPlacesSubject)
	{
		if (!InTest.TestNotNull(*(Label + TEXT(": O created")), O))
		{
			return false;
		}
		UE::SceneGraphAPI::CreateEntity(LeafRoot, O->GeneratedClass.Get(), FName(TEXT("M")));
	}
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(LeafRoot, true);
	verse::entity* Subject = FindChildByBaseName(*LeafRoot, InSpec.SubjectBase());
	if (!InTest.TestNotNull(*(Label + TEXT(": Leaf has its subject")), Subject))
	{
		return false;
	}
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Subject, true);
	verse::entity* Child = FindChildByBaseName(*Subject, TEXT("Child"));
	if (!InTest.TestNotNull(*(Label + TEXT(": the subject has its child")), Child))
	{
		return false;
	}
	Out.RemovedArchetype = FSoftObjectPath(Child->GetArchetype()).ToString();
	Out.PlaceholderPackage = UE::EntityPackage::GetEntityPackageName(Subject) / (Child->GetName() + TEXT("_removed"));
	if (!InTest.TestTrue(*(Label + TEXT(": the subject's child removed")), UE::SceneGraphAPI::RemoveOwnedEntity(Subject, Child)))
	{
		return false;
	}
	if (InSpec.bCompileBeforeSave)
	{
		FKismetEditorUtilities::CompileBlueprint(Out.Leaf, EBlueprintCompileOptions::SkipSave);
	}
	const bool bSaved = UEditorLoadingAndSavingUtils::SavePackages({ Out.Leaf->GetPackage() }, /*bOnlyDirty*/ false);
	InOutClassMetaData.InvalidatePackage(Out.Leaf->GetPackage()->GetFName());
	return InTest.TestTrue(*(Label + TEXT(": Leaf saved alone")), bSaved) && InTest.TestTrue(*FString::Printf(TEXT("%s: the removal placeholder '%s' was saved"), *Label, *Out.PlaceholderPackage), FPackageName::DoesPackageExist(Out.PlaceholderPackage));
}

/** A removal placeholder as its package file has it: its tag (OverrideRemoved, decoded as loading decodes it) and its object path. */
struct FSavedPlaceholder
{
	FString Tag;
	FString ObjectPath;
};

/**
 * The redirector filter of FExternalObjectsOverrideHelper::MakeExternalObjectOverrides, checked on a saved removal placeholder's asset
 * data: the same entry as a redirector is skipped.
 *
 * Why here: the scan only decodes packages holding a removal placeholder, so no redirector reaches the function through it.
 */
static void CheckOverrideDecodingFilters(FAutomationTestBase& InTest, const FString& InLabel, const FAssetData& InPlaceholder)
{
	FAssetData Redirector = InPlaceholder;
	Redirector.AssetClassPath = UE::AssetRegistry::GetClassPathObjectRedirector();
	const FAssetData* Assets[] = { &Redirector };
	TArray<FExternalObjectsOverrideHelper::FExternalAsset> Externals;
	FExternalObjectsOverrideHelper::MakeExternalObjectOverrides(Assets, verse::entity::GetOwnedEntitiesPropertyFName(), /*bInConsiderExternalsWithoutPropertyTagsAsAdded*/ true, Externals);
	InTest.TestEqual(*(InLabel + TEXT(": the placeholder's entry as a redirector is skipped")), Externals.Num(), 0);
}

static bool ReadSavedPlaceholder(FAutomationTestBase& InTest, const FString& InLabel, const FString& InPlaceholderPackage, FSavedPlaceholder& Out)
{
	FString Filename;
	FPackageReader Reader;
	if (!FPackageName::DoesPackageExist(InPlaceholderPackage, &Filename) || !Reader.OpenPackageFile(Filename))
	{
		return false;
	}
	TArray<FAssetData*> AssetDatas;
	// The reader allocates every entry (FPackageReader::ReadAssetRegistryData): freed on every path out
	ON_SCOPE_EXIT
	{
		for (FAssetData* AssetData : AssetDatas)
		{
			delete AssetData;
		}
	};
	bool bIsCookedWithoutAssetData = false;
	Reader.ReadAssetRegistryData(AssetDatas, bIsCookedWithoutAssetData);
	TArray<FExternalObjectsOverrideHelper::FExternalAsset> Externals;
	FExternalObjectsOverrideHelper::MakeExternalObjectOverrides(TConstArrayView<const FAssetData*>(AssetDatas.GetData(), AssetDatas.Num()), verse::entity::GetOwnedEntitiesPropertyFName(), /*bInConsiderExternalsWithoutPropertyTagsAsAdded*/ true, Externals);
	for (const FExternalObjectsOverrideHelper::FExternalAsset& External : Externals)
	{
		if (External.OverrideOperation == EOverriddenPropertyOperation::Remove)
		{
			Out.Tag = External.RemovedObjectDefaultValue.ToString();
			Out.ObjectPath = External.AssetPath.ToString();
			const FAssetData* const* Placeholder = AssetDatas.FindByPredicate([&External](const FAssetData* AssetData) { return AssetData->AssetName == External.AssetName; });
			if (InTest.TestNotNull(*(InLabel + TEXT(": the placeholder's asset data")), Placeholder))
			{
				CheckOverrideDecodingFilters(InTest, InLabel, **Placeholder);
			}
			return true;
		}
	}
	return false;
}

/**
 * InLeaf's subject in InLeaf's class metadata template store, as a node of OutTree, a resolved entity tree of that template store; false when
 * the class has no metadata or no such entity. The caller reads OutSubject through OutTree.
 */
static bool FindSubjectInTemplates(const UEntityPrefab& InLeaf, const FCaseSpec& InSpec, UEntityClassMetaData& InClassMetaData, const UE::EntityMetaData::FEntityMetaDataStore*& OutTemplates, TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree>& OutTree, UE::EntityMetaData::Read::FResolvedEntityId& OutSubject)
{
	using namespace UE::EntityMetaData;
	const FEntityClassMetaData* Class = InClassMetaData.FindOrLoad(FTopLevelAssetPath(InLeaf.GeneratedClass.Get()));
	if (Class == nullptr)
	{
		return false;
	}
	OutTemplates = &Class->Templates;
	OutTree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Class->Templates, &InClassMetaData);
	return FindResolvedChild(*OutTree, OutTree->FindByStoreEntity(UE::EntityMetaData::Tests::Utils::FindFirstRoot(Class->Templates)), InSpec.SubjectBase(), OutSubject);
}

/** Whether InSpec is one of SingleSessionCases, the cases checked in the session that authored them too (CheckAuthoredCase). */
static bool IsSingleSessionCase(const FCaseSpec& InSpec)
{
	for (const FCaseSpec& Case : SingleSessionCases)
	{
		if (FCString::Strcmp(Case.Key, InSpec.Key) == 0)
		{
			return true;
		}
	}
	return false;
}

/**
 * The checks of one case of SingleSessionCases, right after AuthorCase made it, in the same session (see Probe.InheritedNestedRemoval): the
 * removal placeholder's tag, read from its package file, against the removed child's archetype in memory, the path the metadata computes and
 * the store's placeholders of the subject; and the subject's children read from Leaf's class metadata against what loading gives (pinned).
 */
static void CheckAuthoredCase(FAutomationTestBase& InTest, const FCaseSpec& InSpec, const FAuthoredCase& InAuthored, UEntityClassMetaData& InClassMetaData)
{
	using namespace UE::EntityMetaData;
	const FString Label = InSpec.Key;

	FSavedPlaceholder Saved;
	if (!InTest.TestTrue(*(Label + TEXT(": the placeholder's tag read from its file")), ReadSavedPlaceholder(InTest, Label, InAuthored.PlaceholderPackage, Saved)))
	{
		return;
	}
	UE_LOGF(LogTemp, Display, "[InheritedNestedRemoval] %ls: placeholder %ls, tag %ls", *Label, *Saved.ObjectPath, *Saved.Tag);
	InTest.TestEqual(*(Label + TEXT(": the saved tag names the removed child's archetype")), Saved.Tag, InAuthored.RemovedArchetype);

	const FEntityMetaDataStore* Templates = nullptr;
	TUniquePtr<Read::FResolvedEntityTree> TemplatesTree;
	Read::FResolvedEntityId Subject;
	if (!InTest.TestTrue(*(Label + TEXT(": Leaf's class metadata has the subject")), FindSubjectInTemplates(*InAuthored.Leaf, InSpec, InClassMetaData, Templates, TemplatesTree, Subject)))
	{
		return;
	}
	const FEntityMetaDataId SubjectRecord = TemplatesTree->GetStoreEntityId(Subject);
	const TArray<FSoftObjectPath>* Placeholders = SubjectRecord.IsSet() ? Templates->FindRemovalPlaceholderPaths(SubjectRecord) : nullptr;
	InTest.TestTrue(*(Label + TEXT(": the scan puts the placeholder on the subject's record")), Placeholders != nullptr && Placeholders->Contains(FSoftObjectPath(Saved.Tag)));
	InTest.TestEqual(*(Label + TEXT(": the archetype path the metadata computes equals the saved tag")), Tests::Hooks::GetRemovalPlaceholderArchetypePath(*Templates, SubjectRecord, FSoftObjectPath(Saved.Tag), &InClassMetaData).ToString(), Saved.Tag);
	InTest.TestEqual(*(Label + TEXT(": the subject's children in Leaf's metadata equal loading's (pinned)")), MetaDataChildren(*TemplatesTree, Subject), FString(InSpec.ExpectedLoading));
	UE::EntityMetaData::Tests::Utils::CheckRemovalPlaceholderArchetypePaths(InTest, *Templates, &InClassMetaData, Label);
}

} // namespace UE::EntityMetaData::Tests::InheritedNestedRemoval

/**
 * Probe.InheritedNestedRemoval: a derived prefab Leaf removes a child of an entity it inherited, with Leaf's children saved in their own
 * packages, and Leaf is saved alone (the names are those of FCaseSpec: prefabs O, Top, Mid and Leaf, subjects M and E, the removed child
 * Child). The loading canary of KEB_InheritedTemplateEntityDelaysExternalOverrides on the cases of SingleSessionCases plus BC, loaded from
 * disk. Runs its steps Author, Place and Check in one session in VersePrototypes, the session reset between two steps as a new editor process
 * would start (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep):
 * - Author makes each case's prefabs (Leaf saved alone) and runs the checks of each case of SingleSessionCases right after it, in the session
 *   that authored it (CheckAuthoredCase, its events in the context Parity.InheritedNestedRemoval);
 * - Place (after the reset, so the prefabs are loaded from their files) puts an instance of each Leaf on a map and saves it;
 * - Check (after the reset) reads the map's metadata and each Leaf's class metadata without loading them, then loads the map and the
 *   prefabs, and compares the subject's children: loading's are pinned (AN, CN, EN keep Child; BN removes Child; BC keeps Child, BC's
 *   placeholder moved to Leaf's root by the compile before the save), and the metadata must agree. For AN, CN and EN, loading's discovery
 *   still finds the placeholder (op Remove) naming the kept child's archetype: when loading applies that placeholder, the canary fails, and
 *   HierarchyLoadingRules::IsRemovalPlaceholderAppliedByLoading is to be deleted.
 *
 * The checks of the authoring session (CheckAuthoredCase, the cases saved without a compile first): the removal placeholder's tag names
 * Child under the default object of Leaf's immediate parent prefab (/Game/Top.Default__Top_C:M.Child, or Mid's in a three-level chain),
 * and the metadata's archetype path for Child must equal that tag (HierarchyLoadingRules::GetInheritedChildArchetypePath, parent prefab
 * step). Loading the prefab does not apply such a placeholder (HierarchyLoadingRules::IsRemovalPlaceholderAppliedByLoading,
 * KEB_InheritedTemplateEntityDelaysExternalOverrides), so the metadata keeps Child too; a placeholder of an entity Leaf placed itself (BN)
 * applies. Each placeholder's tag is read from its package file (FExternalObjectsOverrideHelper::MakeExternalObjectOverrides) and compared
 * with the removed child's archetype in memory, with the path the metadata computes, and with the store's placeholders of the subject. The
 * subject's children read from Leaf's class metadata equal what loading gives (pinned; the Check step loads them from their files). The path
 * checks of AN and CN guard the archetype path computed for a placeholder through a nested instance and through a middle prefab; the
 * children of AN, CN and EN guard that a placeholder alone does not remove an inherited child.
 *
 * Content lives in a folder of its own per run (FScopedTestContentFolder), deleted at the end. The packages of a saved Leaf are left clean:
 * a later save of the subject's package in the session would hit the engine's RF_HasDynamicImports ensure (the compile on save rebuilds an
 * inherited entity without the flag).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataInheritedNestedRemovalProbe, UE_ENTITY_METADATA_MANUAL_TESTS ".Probe.InheritedNestedRemoval", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataInheritedNestedRemovalProbe::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::InheritedNestedRemoval;
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("InheritedNestedRemovalProbe"));
	const FString ProbeFolder = TestContent.GetPackagePath();

	const auto RunStep = [&](const FString& Step) -> bool
	{
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		UTEST_NOT_NULL("Class metadata", ClassMetaData);
		const FString& Folder = ProbeFolder;
		const FString MapFolder = Folder / TEXT("Map");
		const FString MapPackage = MapFolder / TEXT("INR_Map");
		const FString MapFilename = FPackageName::LongPackageNameToFilename(MapPackage, FPackageName::GetMapPackageExtension());
		// Loading an inherited template entity whose external overrides are delayed raises the engine's own ensure that a template does not
		// take that path, once per session (the behavior this probe pins). That ensure has no message: it is never captured, so its lines are
		// logged and expected, its condition standing for the message. A logged ensure also logs the script stack, empty here, as a warning
		// ("Script Stack (0 frames)")
		auto LoadLeaf = [this, &Folder](const FCaseSpec& Spec)
		{
			const FString Package = PrefabPackage(Folder, Spec, TEXT("Leaf"));
			UE::EntityMetaData::Tests::FExpectedEnsureScope ExpectedEnsure(*this, TEXT("!bDelayOverrides || !Entity->IsTemplate()"), UE::EntityMetaData::Tests::EExpectedEnsureReport::LoggedNotCapturable);
			AddExpectedMessagePlain(TEXT("Script Stack ("), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
			return LoadObject<UEntityPrefab>(nullptr, *(Package + TEXT(".") + FPackageName::GetShortName(Package)));
		};
		// Loading a derived prefab whose children are saved in their own packages reports failed imports for them (the children load all the
		// same, an engine issue the other probes expect too)
		auto ExpectLoadingErrors = [this, &Folder]()
		{
			AddExpectedErrorPlain(FString::Printf(TEXT("Failed import for entity %s/"), *Folder), EAutomationExpectedErrorFlags::Contains, -1);
			AddExpectedErrorPlain(FString::Printf(TEXT("Failed import for OverrideRemovePlaceholder %s/"), *Folder), EAutomationExpectedErrorFlags::Contains, -1);
			AddExpectedErrorPlain(TEXT("Failed import for INR_"), EAutomationExpectedErrorFlags::Contains, -1);
		};

		if (Step == TEXT("Author"))
		{
			for (const FCaseSpec& Spec : ProbeCases)
			{
				FAuthoredCase Authored;
				if (AuthorCase(*this, Folder, Spec, *ClassMetaData, Authored))
				{
					UE_LOGF(LogTemp, Display, "[InheritedNestedRemoval] author %ls: removed child's archetype %ls, placeholder package %ls", Spec.Key, *Authored.RemovedArchetype, *Authored.PlaceholderPackage);
					if (IsSingleSessionCase(Spec))
					{
						// In the session that authored the case, before any reset: the saved tag, the computed path and Leaf's class metadata
						PushContext(TEXT("Parity.InheritedNestedRemoval"));
						CheckAuthoredCase(*this, Spec, Authored, *ClassMetaData);
						PopContext();
					}
				}
			}
			return true;
		}

		if (Step == TEXT("Place"))
		{
			ExpectLoadingErrors();
			UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			UTEST_TRUE("Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, MapPackage));
			World = GEditor->GetEditorWorldContext().World();
			verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
			for (const FCaseSpec& Spec : ProbeCases)
			{
				UEntityPrefab* Leaf = LoadLeaf(Spec);
				if (!TestNotNull(*FString::Printf(TEXT("%s: Leaf loads"), Spec.Key), Leaf))
				{
					continue;
				}
				verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Leaf->GeneratedClass)).SetEntityName(*InstanceName(Spec)));
				TestNotNull(*FString::Printf(TEXT("%s: instance placed"), Spec.Key), Instance);
			}
			UTEST_TRUE("Map saved (instances)", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ MapFolder }, /*bSaveMapPackages*/ true));
			return true;
		}

		if (Step != TEXT("Check"))
		{
			AddError(FString::Printf(TEXT("Unknown step '%s' (Author, Place or Check)."), *Step));
			return false;
		}

		ExpectLoadingErrors();

		// The metadata first, nothing loaded: the map's instances, and each Leaf's template
		TMap<FString, FString> InstanceFromMetaData;
		TMap<FString, FString> TemplateFromMetaData;
		{
			ClassMetaData->Reset();
			FScanOptions Options;
			Options.ClassProvider = ClassMetaData;
			FEntityMetaDataStore Store;
			FScanResult ScanResult;
			UTEST_TRUE("The map's metadata was read", ScanPackageMetaData(MapFilename, FName(*MapPackage), Options, Store, &ScanResult));
			Compose::ComposeDirtyEntities(ClassMetaData, Store);
			for (const FCaseSpec& Spec : ProbeCases)
			{
				// A tree per case: reading a Leaf's class metadata below may read classes the map's instances inherit from
				const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
				Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
				{
					Read::FResolvedEntityId Subject;
					if (BaseNameOf(Tree->GetName(Entity)).ToString() == InstanceName(Spec) && FindResolvedChild(*Tree, Entity, Spec.SubjectBase(), Subject))
					{
						InstanceFromMetaData.Add(Spec.Key, MetaDataChildren(*Tree, Subject));
					}
				});
				const FString LeafPackage = PrefabPackage(Folder, Spec, TEXT("Leaf"));
				const FTopLevelAssetPath LeafClass(FName(*LeafPackage), FName(*(FPackageName::GetShortName(LeafPackage) + TEXT("_C"))));
				if (const FEntityClassMetaData* Class = ClassMetaData->FindOrLoad(LeafClass))
				{
					const TUniquePtr<Read::FResolvedEntityTree> TemplatesTree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Class->Templates, ClassMetaData);
					Read::FResolvedEntityId Subject;
					if (FindResolvedChild(*TemplatesTree, TemplatesTree->FindByStoreEntity(UE::EntityMetaData::Tests::Utils::FindFirstRoot(Class->Templates)), Spec.SubjectBase(), Subject))
					{
						TemplateFromMetaData.Add(Spec.Key, MetaDataChildren(*TemplatesTree, Subject));
					}
				}
			}
		}

		UPackage* MapPackageObject = LoadPackage(nullptr, *MapPackage, LOAD_None);
		UWorld* World = MapPackageObject != nullptr ? UWorld::FindWorldInPackage(MapPackageObject) : nullptr;
		UTEST_NOT_NULL("The map loads", World);
		verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();

		const FString Changed = TEXT("Known engine behavior KEB_InheritedTemplateEntityDelaysExternalOverrides changed: see EntityMetaDataKnownEngineBehaviors.h");
		for (const FCaseSpec& Spec : ProbeCases)
		{
			const FString Label = Spec.Key;
			const UEntityPrefab* Leaf = LoadLeaf(Spec);
			const verse::entity* LeafSubject = Leaf != nullptr ? FindChildByBaseName(*PrefabRootOf(Leaf), Spec.SubjectBase()) : nullptr;
			const verse::entity* Instance = FindChildByBaseName(*LevelRoot, *InstanceName(Spec));
			const verse::entity* InstanceSubject = Instance != nullptr ? FindChildByBaseName(*Instance, Spec.SubjectBase()) : nullptr;
			if (!TestNotNull(*(Label + TEXT(": Leaf's subject loads")), LeafSubject) || !TestNotNull(*(Label + TEXT(": the instance's subject loads")), InstanceSubject))
			{
				continue;
			}
			const FString FromLeaf = LiveChildren(*LeafSubject);
			const FString FromInstance = LiveChildren(*InstanceSubject);
			UE_LOGF(LogTemp, Display, "[InheritedNestedRemoval] %ls: loading Leaf {%ls} instance {%ls}; metadata Leaf {%ls} instance {%ls}", *Label, *FromLeaf, *FromInstance, TemplateFromMetaData.Contains(Label) ? *TemplateFromMetaData[Label] : TEXT("(none)"), InstanceFromMetaData.Contains(Label) ? *InstanceFromMetaData[Label] : TEXT("(none)"));
			const bool bPinsTheRule = !Spec.bLeafPlacesSubject;
			const FString PinLabel = bPinsTheRule ? Changed : Label + TEXT(": Loading: pinned");
			TestEqual(*FString::Printf(TEXT("%s (%s, Leaf)"), *PinLabel, *Label), FromLeaf, FString(Spec.ExpectedLoading));
			TestEqual(*FString::Printf(TEXT("%s (%s, instance)"), *PinLabel, *Label), FromInstance, FString(Spec.ExpectedLoading));
			TestEqual(*(Label + TEXT(": Leaf's metadata agrees with loading")), TemplateFromMetaData.Contains(Label) ? TemplateFromMetaData[Label] : FString(TEXT("(none)")), FromLeaf);
			TestEqual(*(Label + TEXT(": the instance's metadata agrees with loading")), InstanceFromMetaData.Contains(Label) ? InstanceFromMetaData[Label] : FString(TEXT("(none)")), FromInstance);

			// Loading's discovery of the subject's external objects, from the asset registry: the placeholder is there, op Remove
			const UPackage* Package = LeafSubject->GetPackage();
			const FName PackageOnDisk = !Package->GetLoadedPath().IsEmpty() ? Package->GetLoadedPath().GetPackageFName() : Package->GetFName();
			TArray<FExternalObjectsOverrideHelper::FExternalAsset> Externals;
			FExternalObjectsOverrideHelper::GetExternalObjectOverrides(PackageOnDisk, LeafSubject->GetPathName(), verse::entity::GetOwnedEntitiesPropertyFName(), /*bInConsiderExternalsWithoutPropertyTagsAsAdded*/ true, /*bOnlyDiskAssets*/ true, Externals);
			const FExternalObjectsOverrideHelper::FExternalAsset* Removal = Externals.FindByPredicate([](const FExternalObjectsOverrideHelper::FExternalAsset& External) { return External.OverrideOperation == EOverriddenPropertyOperation::Remove; });
			UE_LOGF(LogTemp, Display, "[InheritedNestedRemoval] %ls: discovery under the subject: %d externals, removal %ls", *Label, Externals.Num(), Removal != nullptr ? *Removal->RemovedObjectDefaultValue.ToString() : TEXT("(none)"));
			if (bPinsTheRule)
			{
				// The child loading kept is the one the placeholder names: the placeholder is found and matches, and is still not applied
				const verse::entity* Kept = FindChildByBaseName(*LeafSubject, TEXT("Child"));
				TestTrue(*FString::Printf(TEXT("%s (%s: loading's discovery finds the placeholder, naming the kept child's archetype)"), *Changed, *Label), Removal != nullptr && Kept != nullptr && Kept->GetArchetype() != nullptr && FSoftObjectPath(Kept->GetArchetype()).ToString() == Removal->RemovedObjectDefaultValue.ToString());
			}
			else if (Spec.bCompileBeforeSave)
			{
				// The compile before the save moved the placeholder under Leaf's root: the subject's discovery does not find it
				TestNull(*(Label + TEXT(": Loading: pinned (the placeholder is not under the subject)")), Removal);
			}
		}
		return true;
	};

	// Each step starts as a new editor process would (ResetSessionForNextStep): Place and Check load the prefabs and the map from their files
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { ProbeFolder },
		.ClassNameTokens = { TEXT("INR_") },
		.RescanPaths = { ProbeFolder },
	};
	for (const TCHAR* Step : { TEXT("Author"), TEXT("Place"), TEXT("Check") })
	{
		const bool bStepPassed = RunStep(Step);
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("InheritedNestedRemoval after %s"), Step));
		if (!bStepPassed)
		{
			return false;
		}
	}
	return true;
}


/**
 * A removal placeholder under a nested instance that an enclosing instance's own level added, so that the enclosing prefab has no entity of
 * that name. Content: a prefab P_Truck whose template has a child entity Cab, a prefab P_Garage whose template has a child entity Door
 * only, and a map M placing Garage_1, an instance of P_Garage, under which the map adds Truck_X, an instance of P_Truck. Garage_1 and Truck_X
 * save their owned entities in their own packages, Truck_X's inherited Cab is removed, which writes a removal placeholder, and the map is
 * saved.
 *
 * Outcome: the placeholder's tag is Cab's archetype as it was in memory, Cab under P_Truck's default object. Loading takes the entity of the
 * same name under the outer's archetype, and P_Garage's default object has no Truck_X, so Truck_X's archetype is P_Truck's default object.
 * Read from the map's file, the archetype path the metadata computes for Cab equals that tag
 * (HierarchyLoadingRules::GetInheritedChildArchetypePath), so the placeholder applies: Truck_X has no Cab, as the canary that loads the map
 * finds. Without the skip of an enclosing prefab whose class chain has no entity at the nested instance's names, the path is taken under
 * P_Garage's default object, the placeholder never matches, and Cab reads present.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataInheritedNestedRemovalMapAddedTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.InheritedNestedRemovalUnderMapAddedInstance", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataInheritedNestedRemovalMapAddedTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::InheritedNestedRemoval;
	using namespace UE::EntityMetaData;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("InheritedNestedRemovalMapAdded"));
	const FString Folder = TestContent.GetPackagePath();
	// When the test's folder ends (FScopedTestContentFolder), the assets of its packages in memory are reported deleted to the asset registry
	// (FAssetRegistryModule::AssetDeleted) before the registry has processed the directory watcher's events for the files the test saved: it
	// then reports such a file, here those of the map, Door, Truck_X and Cab's removal placeholder, as modified on disk after its package was
	// marked deleted in the editor. When the watcher delivers the events is not up to the test, so any number is accepted
	AddExpectedMessagePlain(TEXT("package was marked as deleted in editor, but has been modified on disk"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	const TSubclassOf<verse::entity> EntityClass(verse::entity::StaticClass());

	UEntityPrefab* Truck = UE::SceneGraphUtil::CreatePrefabOfType(EntityClass, TEXT("INRM_P_Truck"), Folder / TEXT("INRM_P_Truck"));
	UTEST_NOT_NULL("P_Truck created", Truck);
	UE::SceneGraphAPI::CreateEntity(PrefabRootOf(Truck), EntityClass, FName(TEXT("Cab")));
	UTEST_TRUE("P_Truck saved", SavePrefab(*Truck));
	UEntityPrefab* Garage = UE::SceneGraphUtil::CreatePrefabOfType(EntityClass, TEXT("INRM_P_Garage"), Folder / TEXT("INRM_P_Garage"));
	UTEST_NOT_NULL("P_Garage created", Garage);
	UE::SceneGraphAPI::CreateEntity(PrefabRootOf(Garage), EntityClass, FName(TEXT("Door")));
	UTEST_TRUE("P_Garage saved", SavePrefab(*Garage));

	const FString MapPath = Folder / TEXT("INRM_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Garage1 = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Garage->GeneratedClass)).SetEntityName(TEXT("INRM_Garage_1")));
	UTEST_NOT_NULL("Garage_1 placed", Garage1);
	verse::entity* TruckX = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(Garage1, TSubclassOf<verse::entity>(Truck->GeneratedClass)).SetEntityName(TEXT("INRM_Truck_X")));
	UTEST_NOT_NULL("The map adds Truck_X under Garage_1", TruckX);
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Garage1, true);
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(TruckX, true);
	verse::entity* Cab = FindChildByBaseName(*TruckX, TEXT("Cab"));
	UTEST_NOT_NULL("Truck_X inherits Cab", Cab);
	const FString RemovedArchetype = FSoftObjectPath(Cab->GetArchetype()).ToString();
	const FString PlaceholderPackage = UE::EntityPackage::GetEntityPackageName(TruckX) / (Cab->GetName() + TEXT("_removed"));
	const FSoftObjectPath TruckXPath(TruckX);
	const FName Garage1Name = Garage1->GetFName();
	const FName TruckXName = TruckX->GetFName();
	UTEST_TRUE("Truck_X's Cab removed", UE::SceneGraphAPI::RemoveOwnedEntity(TruckX, Cab));
	UTEST_TRUE("Map saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));
	TestTrue(*FString::Printf(TEXT("Cab's archetype in memory is under P_Truck's default object (%s)"), *RemovedArchetype), RemovedArchetype.Contains(TEXT("Default__INRM_P_Truck_C:Cab")));

	FSavedPlaceholder Saved;
	UTEST_TRUE(*FString::Printf(TEXT("The removal placeholder '%s' is saved and its tag read"), *PlaceholderPackage), ReadSavedPlaceholder(*this, TEXT("MapAdded"), PlaceholderPackage, Saved));
	TestEqual(TEXT("The saved tag names Cab's archetype in memory"), Saved.Tag, RemovedArchetype);

	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	UTEST_NULL("The map is no longer in memory", FindPackage(nullptr, *MapPath));
	{
		FEntityMetaDataStore Store;
		UE::EntityMetaData::Tests::Utils::ScanAndComposeMap(MapPath, ClassMetaData, Store);
		TestEqual(TEXT("One removal placeholder checked: its computed archetype path equals its saved tag"), UE::EntityMetaData::Tests::Utils::CheckRemovalPlaceholderArchetypePaths(*this, Store, ClassMetaData, TEXT("MapAdded")), 1);
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		const Read::FResolvedEntityId ResolvedTruckX = Tree->FindByStoreEntity(Store.FindEntity(TruckXPath));
		UTEST_TRUE("Truck_X is in the resolved tree", ResolvedTruckX.IsSet());
		TestEqual(TEXT("Truck_X's children read from the metadata: no Cab"), MetaDataChildren(*Tree, ResolvedTruckX), FString());
	}

	// The canary: loading the map gives Truck_X no Cab
	UPackage* MapPackage = LoadPackage(nullptr, *MapPath, LOAD_None);
	UWorld* Loaded = MapPackage != nullptr ? UWorld::FindWorldInPackage(MapPackage) : nullptr;
	UTEST_NOT_NULL("Loading: the map loads", Loaded);
	const verse::entity* LoadedRoot = ALevelEntity::GetOrCreateLevelEntityActor(Loaded->PersistentLevel)->GetLevelEntity();
	const verse::entity* LoadedGarage1 = nullptr;
	for (TNonNullPtr<verse::entity> Child : LoadedRoot->GetEntities())
	{
		LoadedGarage1 = Child->GetFName() == Garage1Name ? Child.Get() : LoadedGarage1;
	}
	UTEST_NOT_NULL("Loading: Garage_1 loads", LoadedGarage1);
	const verse::entity* LoadedTruckX = nullptr;
	for (TNonNullPtr<verse::entity> Child : LoadedGarage1->GetEntities())
	{
		LoadedTruckX = Child->GetFName() == TruckXName ? Child.Get() : LoadedTruckX;
	}
	UTEST_NOT_NULL("Loading: Truck_X loads", LoadedTruckX);
	TestEqual(TEXT("Loading: Truck_X's children: no Cab"), LiveChildren(*LoadedTruckX), FString());
	return true;
}

namespace UE::EntityMetaData::Tests::LevelInstance
{

namespace GymLookup = UE::EntityMetaData::Tests::GymLookup;

/** The run's content folder (UE::EntityMetaData::Tests::FScopedTestContentFolder), set by the test for its duration. */
static FString GTestFolder;

static FString PackageOf(const TCHAR* InAssetName)
{
	return GTestFolder / InAssetName;
}

/** The level entity of a level, when the level has one. */
static verse::entity* FindLevelEntity(const ULevel& InLevel)
{
	for (AActor* Actor : InLevel.Actors)
	{
		if (ALevelEntity* LevelEntity = Cast<ALevelEntity>(Actor))
		{
			return LevelEntity->GetLevelEntity();
		}
	}
	return nullptr;
}

/** The base names of an entity's children, sorted. */
static FString DescribeChildren(const verse::entity& InEntity)
{
	TArray<FString> Names;
	for (TNonNullPtr<verse::entity> Child : InEntity.GetEntities())
	{
		Names.Add(GymLookup::BaseNameOf(Child->GetFName()).ToString());
	}
	Names.Sort();
	return FString::Join(Names, TEXT(", "));
}

} // namespace UE::EntityMetaData::Tests::LevelInstance

/**
 * Children of an entity that saves them in their own packages, inside a level instance, metadata against loading.
 *
 * Content:
 * - P: a prefab whose root has a child entity Target with a cube mesh.
 * - LI_Sub: a map holding Holder, an instance of P that saves its children in their own packages
 *   (UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles, Entity.OneFilePerEntityEnabled). Holder removed Target (a removal placeholder
 *   in its own package) and added a child entity OwnChild (in its own package).
 * - LI_Nested: a map with one entity, saved in the folder of LI_Main (LI_Main/LI_Nested).
 * - LI_Main: a map placing LI_Sub twice as level instances, and LI_Nested once as a third level instance.
 *
 * Loading LI_Main builds each copy of Holder from LI_Sub's packages under the instance's package name (/Temp/...LI_Sub_LevelInstance_*).
 * Each copy has OwnChild (saved in its own package, a dynamic import of Holder's package) and not Target, as LI_Sub opened on its own has
 * (pinned here; KEB_LevelInstanceExternalChildrenNotLoaded, removed, in EntityMetaDataKnownEngineBehaviors.h).
 *
 * The metadata of a world is read from the world's own package and the entity packages under it (ScanWorldPackageMetaData):
 * - LI_Sub's entities are not in LI_Main's store at all, in neither copy. The world metadata reports the unread levels
 *   (Tests::Utils::GetUnscannedLevelPackages): the store holds nothing of those levels, not even a flagged record.
 * - LI_Nested is not read by the scan either, so LI_Nested is reported the same way, whatever its package name.
 * - The levels are reported by their identity names (GetPackageIdentityName: the file's package name, not the instanced in-memory name),
 *   so both copies of LI_Sub are one entry.
 * - LI_Sub opened on its own is read and matches loading (OwnChild, no Target), with no level left unscanned.
 *
 * The test guards that the identity names are reported, not the in-memory names.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataLevelInstanceChildrenTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.LevelInstanceChildren", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataLevelInstanceChildrenTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// It saves owned entity packages through the editor while they are still in /Temp
	if (!UE::EntityMetaData::Tests::Utils::RequireUncontrolledChangelists(*this))
	{
		return true;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::LevelInstance;
	using namespace UE::EntityMetaData;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("LevelInstanceChildren"));
	TGuardValue<FString> TestFolderGuard(GTestFolder, TestContent.GetPackagePath());
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_NOT_NULL("A blank map was created", World);
	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseEngineAssets"), TEXT("the level instance children (their target holds a BasicShapes_cube)")))
	{
		return true;
	}
	UClass* CubeClass = LoadClass<verse::mesh_component>(nullptr, TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.BasicShapes_cube"));
	UTEST_NOT_NULL("The cube mesh class is available", CubeClass);

	// P: a root with a child Target
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* PRoot = UE::SceneGraphAPI::CreateEntity(LevelRoot, verse::entity::StaticClass(), FName(TEXT("PRoot")));
	UTEST_NOT_NULL("P's root was created", PRoot);
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(PRoot);
	verse::entity* Target = UE::SceneGraphAPI::CreateEntity(PRoot, verse::entity::StaticClass(), FName(TEXT("Target")));
	UTEST_NOT_NULL("Target was created", Target);
	UE::SceneGraphAPI::CreateComponent(Target, CubeClass);
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreateEmptyPrefab(TEXT("LI_P"), PackageOf(TEXT("LI_P")));
	UTEST_NOT_NULL("P was created", Prefab);
	UTEST_TRUE("P was made", UE::SceneGraphUtil::CreatePrefabFromEntity(PRoot, Prefab) != nullptr);
	UTEST_TRUE("P was saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));

	// LI_Sub, in the same world: the authoring root (replaced by an instance of P) removed, Holder removed Target and added OwnChild
	for (TNonNullPtr<verse::entity> Child : LevelRoot->GetEntities())
	{
		UE::SceneGraphAPI::RemoveOwnedEntity(LevelRoot, Child);
	}
	verse::entity* Holder = UE::SceneGraphAPI::CreateEntity(LevelRoot, Prefab->GeneratedClass.Get(), FName(TEXT("Holder")));
	UTEST_NOT_NULL("Holder was placed", Holder);
	// Holder's children saved in their own packages, then the edits, each saved as the editor saves them
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Holder, true);
	UTEST_TRUE("LI_Sub was saved", UEditorLoadingAndSavingUtils::SaveMap(World, PackageOf(TEXT("LI_Sub"))));
	World = GEditor->GetEditorWorldContext().World();
	LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	Holder = GymLookup::FindChildEntity(LevelRoot, FName(TEXT("Holder")));
	UTEST_NOT_NULL("Holder is in the saved map", Holder);
	verse::entity* HolderTarget = GymLookup::FindChildEntity(Holder, FName(TEXT("Target")));
	UTEST_TRUE("Holder removed Target", HolderTarget != nullptr && UE::SceneGraphAPI::RemoveOwnedEntity(Holder, HolderTarget));
	verse::entity* OwnChild = UE::SceneGraphAPI::CreateEntity(Holder, verse::entity::StaticClass(), FName(TEXT("OwnChild")));
	UTEST_NOT_NULL("Holder added OwnChild", OwnChild);
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(OwnChild);
	UTEST_TRUE("LI_Sub's edits were saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ GTestFolder }, /*bSaveMapPackages*/ true));
	TArray<FString> SubFiles;
	IFileManager::Get().FindFilesRecursive(SubFiles, *FPaths::GetPath(FPackageName::LongPackageNameToFilename(PackageOf(TEXT("LI_Sub")))), TEXT("*.uasset"), /*Files*/ true, /*Directories*/ false);
	AddInfo(FString::Printf(TEXT("LI_Sub as saved: Holder's children %s; %d .uasset files in the test folder: %s"), *DescribeChildren(*Holder), SubFiles.Num(), *FString::JoinBy(SubFiles, TEXT(", "), [](const FString& File) { return FPaths::GetCleanFilename(File); })));
	TestTrue(TEXT("Holder's children are saved in their own packages (OwnChild and the removal placeholder of Target)"), SubFiles.ContainsByPredicate([](const FString& File) { return FPaths::GetCleanFilename(File).StartsWith(TEXT("OwnChild")); }) && SubFiles.ContainsByPredicate([](const FString& File) { return FPaths::GetCleanFilename(File).Contains(TEXT("_removed")); }));

	// LI_Nested: a map with one entity, saved in the folder named after LI_Main
	World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	verse::entity* NestedLevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* NestedThing = UE::SceneGraphAPI::CreateEntity(NestedLevelRoot, verse::entity::StaticClass(), FName(TEXT("NestedThing")));
	UTEST_NOT_NULL("LI_Nested's entity was created", NestedThing);
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(NestedThing);
	UTEST_TRUE("LI_Nested was saved", UEditorLoadingAndSavingUtils::SaveMap(World, PackageOf(TEXT("LI_Main/LI_Nested"))));

	// LI_Main: LI_Sub twice as level instances, and LI_Nested once
	World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	const TSoftObjectPtr<UWorld> SubWorld(FSoftObjectPath(PackageOf(TEXT("LI_Sub")) + TEXT(".LI_Sub")));
	const TSoftObjectPtr<UWorld> NestedWorld(FSoftObjectPath(PackageOf(TEXT("LI_Main/LI_Nested")) + TEXT(".LI_Nested")));
	for (int32 Index = 0; Index < 3; ++Index)
	{
		FActorSpawnParameters SpawnParameters;
		ALevelInstance* LevelInstance = World->SpawnActor<ALevelInstance>(FVector(1000.0 * Index, 0.0, 0.0), FRotator::ZeroRotator, SpawnParameters);
		UTEST_TRUE(*FString::Printf(TEXT("Level instance %d placed"), Index), LevelInstance != nullptr && LevelInstance->SetWorldAsset(Index < 2 ? SubWorld : NestedWorld));
	}
	UTEST_TRUE("LI_Main was saved", UEditorLoadingAndSavingUtils::SaveMap(World, PackageOf(TEXT("LI_Main"))));

	// Loading LI_Main: each copy of Holder as loading builds it
	FString MainFilename;
	UTEST_TRUE("LI_Main is on disk", FPackageName::DoesPackageExist(PackageOf(TEXT("LI_Main")), &MainFilename));
	// A failed load would leave the LI_Main built above as the editor's map, never null
	UTEST_TRUE("LI_Main was loaded from its file", FEditorFileUtils::LoadMap(MainFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false));
	World = GEditor->GetEditorWorldContext().World();
	UTEST_NOT_NULL("LI_Main loaded", World);
	int32 NumCopies = 0;
	TArray<FName> InstanceLevelPackages;
	FName NestedLevelPackage;
	for (TActorIterator<ALevelInstance> It(World); It; ++It)
	{
		ULevelInstanceSubsystem* LevelInstances = World->GetSubsystem<ULevelInstanceSubsystem>();
		if (!It->IsLoaded() && LevelInstances != nullptr)
		{
			LevelInstances->BlockLoadLevelInstance(*It);
		}
		const ULevel* Level = It->GetLoadedLevel();
		if (It->GetWorldAsset().ToSoftObjectPath() == NestedWorld.ToSoftObjectPath())
		{
			TestNotNull(*FString::Printf(TEXT("%s: loading loaded LI_Nested"), *It->GetName()), Level);
			NestedLevelPackage = Level != nullptr ? GetPackageIdentityName(*Level->GetPackage()) : NAME_None;
			continue;
		}
		const verse::entity* LoadedLevelEntity = Level != nullptr ? FindLevelEntity(*Level) : nullptr;
		const verse::entity* Copy = LoadedLevelEntity != nullptr ? GymLookup::FindChildEntity(LoadedLevelEntity, FName(TEXT("Holder"))) : nullptr;
		if (!TestNotNull(*FString::Printf(TEXT("%s: loading built a copy of Holder"), *It->GetName()), Copy) || Level == nullptr)
		{
			continue;
		}
		++NumCopies;
		InstanceLevelPackages.AddUnique(GetPackageIdentityName(*Level->GetPackage()));
		TestNotEqual(*FString::Printf(TEXT("%s: the level instance's package is instanced under another name in memory"), *It->GetName()), Level->GetPackage()->GetFName(), GetPackageIdentityName(*Level->GetPackage()));
		const FString Children = DescribeChildren(*Copy);
		AddInfo(FString::Printf(TEXT("%s: Holder is '%s' in package '%s'; children: %s."), *It->GetName(), *Copy->GetPathName(), *Level->GetPackage()->GetName(), *Children));
		// In a level instance the copy loads the child saved in its own package, and Target stays removed
		TestEqual(*FString::Printf(TEXT("%s: Loading: the copy has OwnChild and not Target"), *It->GetName()), Children, FString(TEXT("OwnChild")));
	}
	TestEqual(TEXT("Loading: both level instances hold a copy of Holder"), NumCopies, 2);

	// The metadata of LI_Main: LI_Sub's entities are not read, and the world reports the level packages it does not read
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("LI_Main has entity metadata", WorldMetaData);
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	WorldMetaData->Refresh();
	int32 NumHolderRecords = 0;
	WorldMetaData->GetStore().ForEachEntity([&WorldMetaData, &NumHolderRecords](FEntityMetaDataId Id)
	{
		NumHolderRecords += WorldMetaData->GetStore().GetEntityPath(Id).ToString().Contains(TEXT("Holder")) ? 1 : 0;
	});
	AddInfo(FString::Printf(TEXT("LI_Main's store: %d entities, %d of them under a Holder."), WorldMetaData->GetStore().Num(), NumHolderRecords));
	TestEqual(TEXT("Metadata: LI_Main's store holds no entity of its level instances"), NumHolderRecords, 0);
	TArray<FName> Unscanned;
	UE::EntityMetaData::Tests::Utils::GetUnscannedLevelPackages(*WorldMetaData, Unscanned);
	AddInfo(FString::Printf(TEXT("Metadata: levels not scanned: %s."), *FString::JoinBy(Unscanned, TEXT(", "), [](FName Name) { return Name.ToString(); })));
	for (const FName Package : InstanceLevelPackages)
	{
		TestTrue(*FString::Printf(TEXT("Metadata: the level instance package '%s' is reported not scanned"), *Package.ToString()), Unscanned.Contains(Package));
	}
	// A level loaded from the folder of the world package is not read by the scan either
	TestTrue(*FString::Printf(TEXT("Metadata: LI_Nested's level package '%s', loaded from the folder of LI_Main, is reported not scanned"), *NestedLevelPackage.ToString()), !NestedLevelPackage.IsNone() && Unscanned.Contains(NestedLevelPackage));
	TestEqual(TEXT("Metadata: every loaded level other than the persistent one is reported not scanned"), Unscanned.Num(), InstanceLevelPackages.Num() + 1);

	// LI_Sub on its own: read and matches loading
	FString SubFilename;
	UTEST_TRUE("LI_Sub is on disk", FPackageName::DoesPackageExist(PackageOf(TEXT("LI_Sub")), &SubFilename));
	FEditorFileUtils::LoadMap(SubFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	World = GEditor->GetEditorWorldContext().World();
	WorldMetaData = World != nullptr ? UEntityWorldMetaData::Get(World) : nullptr;
	UTEST_NOT_NULL("LI_Sub has entity metadata", WorldMetaData);
	WorldMetaData->Refresh();
	const FEntityMetaDataStore& SubStore = WorldMetaData->GetStore();
	// Holder's removal placeholder: the archetype path the metadata matches it with is its saved tag
	TestEqual(TEXT("LI_Sub: removal placeholders checked"), UE::EntityMetaData::Tests::Utils::CheckRemovalPlaceholderArchetypePaths(*this, SubStore, ClassMetaData, TEXT("LI_Sub")), 1);
	TArray<FString> SubPaths;
	SubStore.ForEachEntity([&SubStore, &SubPaths](FEntityMetaDataId Id) { SubPaths.Add(SubStore.GetEntityPath(Id).ToString()); });
	AddInfo(FString::Printf(TEXT("LI_Sub's store: %d entities: %s"), SubStore.Num(), *FString::Join(SubPaths, TEXT(", "))));
	const FName HolderPath[] = { FName(TEXT("Holder")) };
	const FEntityMetaDataId HolderId = GymLookup::FindRecord(SubStore, HolderPath);
	UTEST_TRUE("LI_Sub's store holds Holder", HolderId.IsSet());
	const Read::FResolvedEntityTree* SubTree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("LI_Sub has a resolved entity tree", SubTree);
	TArray<Read::FResolvedEntityId> Children;
	const Read::FReadResult Result = Read::ReadResolvedChildren(*SubTree, SubTree->FindByStoreEntity(HolderId), Children);
	TArray<FString> Names;
	for (const Read::FResolvedEntityId Child : Children)
	{
		Names.Add(GymLookup::BaseNameOf(SubTree->GetName(Child)).ToString());
	}
	Names.Sort();
	const verse::entity* LiveHolder = Cast<verse::entity>(SubStore.GetEntityPath(HolderId).ResolveObject());
	TestEqual(TEXT("LI_Sub alone: the metadata lists Holder's children as loading creates them"), FString::Join(Names, TEXT(", ")), LiveHolder != nullptr ? DescribeChildren(*LiveHolder) : FString(TEXT("<not loaded>")));
	TestEqual(TEXT("LI_Sub alone: the children list is Valid"), FString(LexToString(Result.Status)), FString(TEXT("Valid")));
	TArray<FName> SubUnscanned;
	UE::EntityMetaData::Tests::Utils::GetUnscannedLevelPackages(*WorldMetaData, SubUnscanned);
	TestTrue(TEXT("LI_Sub alone: no level is left unscanned"), SubUnscanned.IsEmpty());
	return true;
}

/*
 * Loading rules the metadata reproduces, for which the canaries of other tests never reach a case where the rule decides the result. Each
 * test here builds the smallest content where the rule decides the result, and compares the metadata, read without loading, with loading.
 */
namespace UE::EntityMetaData::Tests::LoadingRuleCoverage
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;
using namespace UE::EntityMetaData;


static verse::entity* RootOfLevel(UWorld* InWorld)
{
	return ALevelEntity::GetOrCreateLevelEntityActor(InWorld->PersistentLevel)->GetLevelEntity();
}

static verse::entity* FindNamedChild(const verse::entity& InParent, FName InName)
{
	for (TNonNullPtr<verse::entity> Child : InParent.GetEntities())
	{
		if (Child->GetFName() == InName)
		{
			return Child.Get();
		}
	}
	return nullptr;
}

/** The metadata of a saved map, read without loading it, composed. */
static void ReadMap(const FString& InMapPath, FEntityMetaDataStore& OutStore)
{
	FScanOptions Options;
	Options.ClassProvider = UEntityClassMetaData::Get();
	ScanPackageMetaData(FPackageName::LongPackageNameToFilename(InMapPath, FPackageName::GetMapPackageExtension()), FName(*InMapPath), Options, OutStore);
	Compose::ComposeDirtyEntities(UEntityClassMetaData::Get(), OutStore);
}

/**
 * What the mesh readers say of the entity at InPath: its mesh component's class and sort priority, "none" without one, "unavailable" when they cannot
 * say.
 */
static FString ReadMesh(const FEntityMetaDataStore& InStore, const FSoftObjectPath& InPath)
{
	FString Out = TEXT("not found");
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(InStore, UEntityClassMetaData::Get());
	const Read::FResolvedEntityId Entity = Tree->FindByPath(InPath);
	if (Entity.IsSet())
	{
		FTopLevelAssetPath Class;
		const Read::FReadResult ClassResult = UE::EntityMetaData::Read::GetMeshComponentClass(*Tree, Entity, Class);
		FEntityMetaDataMeshComponentValues Visualization;
		const Read::FReadResult VisualizationResult = Read::ReadComponentValues(*Tree, Entity, Visualization);
		if (ClassResult.Status == Read::EReadStatus::NotPresent)
		{
			Out = TEXT("none");
		}
		else if (!ClassResult.HasOutput() || !VisualizationResult.HasOutput())
		{
			Out = FString::Printf(TEXT("unavailable (%s)"), *LexToString(ClassResult.Issues | VisualizationResult.Issues));
		}
		else
		{
			Out = FString::Printf(TEXT("%s sort %lld"), *Class.GetAssetName().ToString(), Visualization.TranslucencySortPriority);
		}
		// And the classes of its components, sorted
		TArray<TPair<FName, FTopLevelAssetPath>> Components;
		const Read::FReadResult ComponentsResult = Read::GetComponentClasses(*Tree, Entity, Components);
		TArray<FString> Classes;
		for (const TPair<FName, FTopLevelAssetPath>& Component : Components)
		{
			Classes.Add(Component.Value.GetAssetName().ToString());
		}
		Classes.Sort();
		Out += ComponentsResult.HasOutput() ? FString::Printf(TEXT("; components %s"), *FString::Join(Classes, TEXT(", "))) : FString(TEXT("; components unavailable"));
	}
	return Out;
}

/** The same of a loaded entity: its mesh component (the one its initialization kept). */
static FString LiveMesh(const verse::entity* InEntity)
{
	if (InEntity == nullptr)
	{
		return TEXT("not found");
	}
	const verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(*InEntity);
	FString Out = Mesh != nullptr ? FString::Printf(TEXT("%s sort %lld"), *Mesh->GetClass()->GetName(), GetInt64Value(*Mesh, "TranslucencySortPriority")) : FString(TEXT("none"));
	TArray<FString> Classes;
	for (TNonNullPtr<verse::component> Component : InEntity->GetComponents())
	{
		// Transient components are not part of the metadata
		if (!Component->HasAnyFlags(RF_Transient))
		{
			Classes.Add(Component->GetClass()->GetName());
		}
	}
	Classes.Sort();
	return Out + FString::Printf(TEXT("; components %s"), *FString::Join(Classes, TEXT(", ")));
}

} // namespace UE::EntityMetaData::Tests::LoadingRuleCoverage

/**
 * Whether a level's entity written with no base folds onto an inherited entity of the same name that the prefab gained since
 * (HierarchyLoadingRules::CanInheritedEntityBeArchetype).
 *
 * Content: an empty prefab P and a map holding an instance of P. The instance adds a child entity X (class verse::entity) with a mesh
 * (sort 3), and the map is saved. P then gains a child under the same name X and is saved. 2 variants of P's child X:
 * - SameClass: of class verse::entity, with a mesh of sort 5.
 * - OtherClass: of the class of the test's truck prefab (MakeTruckPrefab), a subclass of verse::entity. Loading (pinned): the instance's X
 *   keeps its class verse::entity and gets the components of P's child, rotate_self among them (the archetype is the entity of X's name
 *   whose class is X's or a subclass of it).
 *
 * In each variant, loading's result for X (its mesh and the classes of its components) is compared with the metadata's, read without
 * loading.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataLoadingRuleSameNameChildTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.LoadingRuleCoverage.SameNameChildGainedByThePrefab", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataLoadingRuleSameNameChildTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::LoadingRuleCoverage;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("RuleCoverageSameName"));
	const FString Folder = TestContent.GetPackagePath();
	const UEntityPrefab* Truck = UE::EntityMetaData::Tests::Content::PrepareTruckPrefab(*this, Folder);
	if (Truck == nullptr)
	{
		return true;
	}
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	UClass* TruckClass = Truck->GeneratedClass.Get();
	UTEST_NOT_NULL("The truck prefab's class", TruckClass);
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(8);

	for (const bool bOtherClass : { false, true })
	{
		const FString Variant = bOtherClass ? TEXT("OtherClass") : TEXT("SameClass");
		UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *FString::Printf(TEXT("SN_%s_%s"), *Variant, *RunId), Folder / FString::Printf(TEXT("SN_%s_%s"), *Variant, *RunId));
		UTEST_NOT_NULL("Prefab made", Prefab);
		FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
		UTEST_TRUE("Prefab saved", UEditorLoadingAndSavingUtils::SavePackages({ Prefab->GetPackage() }, /*bOnlyDirty*/ false));

		const FString MapPath = Folder / FString::Printf(TEXT("SN_Map_%s_%s"), *Variant, *RunId);
		UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();
		verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName(TEXT("SN_Instance")));
		UTEST_NOT_NULL("Instance placed", Instance);
		verse::entity* Added = UE::SceneGraphAPI::CreateEntity(Instance, verse::entity::StaticClass(), FName(TEXT("SN_X")));
		UTEST_NOT_NULL("The instance adds X", Added);
		verse::mesh_component* AddedMesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Added, verse::mesh_component::StaticClass()));
		UTEST_NOT_NULL("X has a mesh", AddedMesh);
		SetInt64("TranslucencySortPriority", 3, *AddedMesh);
		const FName ChildName = Added->GetFName();
		const FSoftObjectPath ChildPath(Added);
		const FName InstanceName = Instance->GetFName();
		UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));

		// The prefab gains a child under X's name
		verse::entity* Template = Prefab->GeneratedClass->GetDefaultObject<verse::entity>();
		verse::entity* PrefabChild = UE::SceneGraphAPI::CreateEntity(Template, bOtherClass ? TruckClass : verse::entity::StaticClass(), FName(*(ChildName.ToString() + TEXT("_Prefab"))));
		UTEST_NOT_NULL("The prefab gains a child", PrefabChild);
		UTEST_TRUE("The prefab's child takes X's name", PrefabChild->Rename(*ChildName.ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional));
		if (!bOtherClass)
		{
			verse::mesh_component* PrefabMesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(PrefabChild, verse::mesh_component::StaticClass()));
			UTEST_NOT_NULL("The prefab's child has a mesh", PrefabMesh);
			SetInt64("TranslucencySortPriority", 5, *PrefabMesh);
		}
		FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
		UTEST_TRUE("Prefab saved with its child", UEditorLoadingAndSavingUtils::SavePackages({ Prefab->GetPackage() }, /*bOnlyDirty*/ false));
		if (UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get())
		{
			ClassMetaData->InvalidatePackage(Prefab->GetPackage()->GetFName());
		}
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

		FEntityMetaDataStore Store;
		ReadMap(MapPath, Store);
		const FString FromMetaData = ReadMesh(Store, ChildPath);
		World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
		UTEST_NOT_NULL("Map loaded", World);
		const verse::entity* LoadedInstance = FindNamedChild(*RootOfLevel(World), InstanceName);
		const verse::entity* LoadedChild = LoadedInstance != nullptr ? FindNamedChild(*LoadedInstance, ChildName) : nullptr;
		int32 NumNamed = 0;
		if (LoadedInstance != nullptr)
		{
			for (TNonNullPtr<verse::entity> Child : LoadedInstance->GetEntities())
			{
				NumNamed += Child->GetFName() == ChildName ? 1 : 0;
			}
		}
		const FString FromLoading = LiveMesh(LoadedChild);
		AddInfo(FString::Printf(TEXT("%s: loading gives X (class %s, %d of that name) %s; the metadata reads %s."), *Variant, LoadedChild != nullptr ? *LoadedChild->GetClass()->GetName() : TEXT("-"), NumNamed, *FromLoading, *FromMetaData));
		TestNotNull(*FString::Printf(TEXT("%s: X loads"), *Variant), LoadedChild);
		TestNotEqual(*FString::Printf(TEXT("%s: the metadata lists X"), *Variant), FromMetaData, FString(TEXT("not found")));
		TestEqual(*FString::Printf(TEXT("%s: the metadata gives X's mesh and components as loading does"), *Variant), FromMetaData, FromLoading);
		if (bOtherClass)
		{
			// Pinned: the archetype is the entity of X's name whose class is X's or a subclass (the truck prefab's is): X keeps its class and gets
			// the prefab child's components (its rotate component)
			TestTrue(TEXT("OtherClass: Loading (pinned): X keeps its class and gets the prefab child's components"), LoadedChild != nullptr && LoadedChild->GetClass() == verse::entity::StaticClass() && FromLoading.Contains(TEXT("rotate_self")));
		}
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	}
	return true;
}

/**
 * Whether a component a level added folds onto an inherited component of the same name and of a subclass of its class, gained since
 * (RecordLoadingRules::PairsWithArchetype, FindArchetypeComponent, IsArchetypeOfSubclass).
 *
 * Content: an empty prefab P and a map holding an instance of P. The instance adds a mesh component of the plain mesh class mesh_component
 * (nothing set on the component), and the map is saved. P then gains a component under the same name, of the tests' truck mesh class
 * (SM_TestTruck's, a class deriving from mesh_component), with sort 5, and is saved.
 *
 * Outcome (pinned): loading makes P's component the archetype of the instance's component, so the instance has one mesh component, of the
 * instance's class mesh_component, with P's sort 5. The metadata, read without loading, is compared with loading.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataLoadingRuleSameNameSubclassComponentTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.LoadingRuleCoverage.SameNameComponentOfSubclassGainedByThePrefab", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataLoadingRuleSameNameSubclassComponentTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::LoadingRuleCoverage;

	if (!UE::EntityMetaData::Tests::Content::HasTruckContentPlugins(*this))
	{
		return true;
	}
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	UClass* SubclassMeshClass = UE::EntityMetaData::Tests::Content::FindTruckMeshClass(*this);
	UTEST_TRUE("A mesh class deriving from the plain mesh class", SubclassMeshClass != nullptr && SubclassMeshClass != verse::mesh_component::StaticClass() && SubclassMeshClass->IsChildOf(verse::mesh_component::StaticClass()));
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("RuleCoverageSubclassComponent"));
	const FString Folder = TestContent.GetPackagePath();
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(8);

	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *FString::Printf(TEXT("SC_%s"), *RunId), Folder / FString::Printf(TEXT("SC_%s"), *RunId));
	UTEST_NOT_NULL("Prefab made", Prefab);
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	UTEST_TRUE("Prefab saved", UEditorLoadingAndSavingUtils::SavePackages({ Prefab->GetPackage() }, /*bOnlyDirty*/ false));

	const FString MapPath = Folder / FString::Printf(TEXT("SC_Map_%s"), *RunId);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName(TEXT("SC_Instance")));
	UTEST_NOT_NULL("Instance placed", Instance);
	verse::mesh_component* AddedMesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Instance, verse::mesh_component::StaticClass()));
	UTEST_NOT_NULL("The instance adds a mesh", AddedMesh);
	const FName ComponentName = AddedMesh->GetFName();
	const FSoftObjectPath InstancePath(Instance);
	const FName InstanceName = Instance->GetFName();
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));

	// The prefab gains a component of the subclass under the instance's component's name
	verse::entity* Template = Prefab->GeneratedClass->GetDefaultObject<verse::entity>();
	verse::mesh_component* PrefabMesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Template, SubclassMeshClass));
	UTEST_NOT_NULL("The prefab gains a mesh of the subclass", PrefabMesh);
	if (PrefabMesh->GetFName() != ComponentName)
	{
		UTEST_TRUE("The prefab's mesh takes the instance's mesh's name", PrefabMesh->Rename(*ComponentName.ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional));
	}
	SetInt64("TranslucencySortPriority", 5, *PrefabMesh);
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	UTEST_TRUE("Prefab saved with its mesh", UEditorLoadingAndSavingUtils::SavePackages({ Prefab->GetPackage() }, /*bOnlyDirty*/ false));
	if (UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get())
	{
		ClassMetaData->InvalidatePackage(Prefab->GetPackage()->GetFName());
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	FEntityMetaDataStore Store;
	ReadMap(MapPath, Store);
	const FString FromMetaData = ReadMesh(Store, InstancePath);
	World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
	UTEST_NOT_NULL("Map loaded", World);
	const verse::entity* LoadedInstance = FindNamedChild(*RootOfLevel(World), InstanceName);
	const FString FromLoading = LiveMesh(LoadedInstance);
	AddInfo(FString::Printf(TEXT("Loading gives the instance %s; the metadata reads %s."), *FromLoading, *FromMetaData));
	// Pinned: the instance's component keeps its class and takes the prefab's sort (its archetype is the prefab's component of the subclass);
	// the instance's transform component is the one every placed entity gets
	TestEqual(TEXT("Loading (pinned): the instance's mesh keeps its class and gets the prefab's sort"), FromLoading, FString::Printf(TEXT("%s sort 5; components %s, %s"), *verse::mesh_component::StaticClass()->GetName(), *verse::mesh_component::StaticClass()->GetName(), *verse::transform_component::StaticClass()->GetName()));
	TestEqual(TEXT("The metadata gives the instance's mesh and components as loading does"), FromMetaData, FromLoading);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
