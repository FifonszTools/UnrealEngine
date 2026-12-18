// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Editor.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Compose/EntityMetaDataInheritanceChain.h"
#include "EntityMetaDataStore.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "EntityPrefab.h"
#include "EntityWorldMetaData.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/FileHelper.h"
#include "LevelEntity.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "MeshEntityComponent.h"
#include "Misc/PackageName.h"
#include "SceneGraphUtil.h"
#include "TransformEntityComponent.h"
#include "UObject/CoreRedirects.h"
#include "UObject/Linker.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "Assets/AssetTypes.h"
#include "Assets/VerseMaterialReflection.h"
#include "Colors/VerseColor.h"
#include "Engine/StaticMesh.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "Tests/EntityMetaDataGymReadersTest.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "MaterialDomain.h"
#include "Materials/MaterialInstance.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "MetaData/MeshMaterialSlots.h"
#include "MetaData/Record/EntityMetaDataRecordPath.h"
#include "MetaData/Record/EntityMetaDataComponentLevel.h"
#include "MetaData/Record/EntityMetaDataComponentLevelCodec.h"
#include "MetaData/Record/EntityMetaDataRecordFormat.h"
#include "MetaData/Record/EntityMetaDataRecordFormatInternal.h"
#include "Misc/ScopeExit.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseClass.h"
#include "Component.h"
#include "Misc/SecureHash.h"

namespace UE::EntityMetaData::Tests::NestedPrefab
{

/** The running test's content folder (UE::EntityMetaData::Tests::FScopedTestContentFolder), set by each test for its duration. */
static FString GTestFolder;

static FString PackageIn(const FString& InFolder, const TCHAR* InAssetName)
{
	return InFolder / InAssetName;
}

static FString PackageOf(const TCHAR* InAssetName)
{
	return PackageIn(GTestFolder, InAssetName);
}

static verse::entity* CreateRoot(UWorld& InOutWorld, const TCHAR* InName)
{
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(InOutWorld.PersistentLevel)->GetLevelEntity();
	verse::entity* Root = UE::SceneGraphAPI::CreateEntity(LevelRoot, verse::entity::StaticClass(), FName(InName));
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Root);
	return Root;
}

/** Makes InOutRoot and its descendants into a new prefab named InAssetName in InFolder; InOutRoot is replaced by an instance of the new prefab. */
static UEntityPrefab* MakePrefab(const TCHAR* InAssetName, verse::entity& InOutRoot, const FString& InFolder = GTestFolder)
{
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreateEmptyPrefab(InAssetName, PackageIn(InFolder, InAssetName));
	return Prefab != nullptr && UE::SceneGraphUtil::CreatePrefabFromEntity(&InOutRoot, Prefab) != nullptr ? Prefab : nullptr;
}

/**
 * Sets a boolean visualization property (InVerseName) of an entity's mesh through InSet, the way the details panel does, so the change is
 * recorded as an override. False when the entity has no mesh or the mesh has no such property.
 */
static bool OverrideMeshBool(const TCHAR* InVerseName, TFunctionRef<void(verse::mesh_component&)> InSet, verse::entity& InOutEntity)
{
	verse::mesh_component* Mesh = Tests::Utils::FindMeshComponent(InOutEntity);
	const FProperty* Property = Mesh != nullptr ? UE::EntityMetaData::Tests::Utils::FindByVerseName(Mesh->GetClass(), InVerseName) : nullptr;
	if (Property == nullptr)
	{
		return false;
	}
	Tests::Utils::EditLikeDetailsPanel(*Property, [Mesh, &InSet]() { InSet(*Mesh); }, *Mesh);
	return true;
}

static FString Describe(bool bInHasMesh, bool bInCastShadow, bool bInCastFarShadow, bool bInReceivesDecals, bool bInCastInsetShadow)
{
	return bInHasMesh ? FString::Printf(TEXT("mesh CastShadow %d CastFarShadow %d ReceivesDecals %d CastInsetShadow %d"), bInCastShadow, bInCastFarShadow, bInReceivesDecals, bInCastInsetShadow) : FString(TEXT("no mesh"));
}

static FString DescribeLive(const verse::entity& InEntity)
{
	const verse::mesh_component* Mesh = Tests::Utils::FindMeshComponent(InEntity);
	return Mesh != nullptr ? Describe(true, Mesh->GetCastShadow(), Mesh->GetCastFarShadow(), Mesh->GetReceivesDecals(), Mesh->GetCastInsetShadow()) : Describe(false, false, false, false, false);
}

static FString DescribeMetaData(const UE::EntityMetaData::FEntityMetaDataStore& InStore, UE::EntityMetaData::FEntityMetaDataId InId, UEntityClassMetaData* InClassMetaData)
{
	// Read through the record's node; a store entity loading does not create has no node, and is read from its own composed record
	const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = Tests::Utils::MakeBuiltTree(InStore, InClassMetaData);
	const UE::EntityMetaData::Read::FResolvedEntityId Node = Tree->FindByStoreEntity(InId);
	const UE::EntityMetaData::FMetaDataUseScope UseScope;
	const FEntityMetaDataComposedRecord* Record = Node.IsSet() ? UE::EntityMetaData::Read::FindComposedRecord(*Tree, Node) : InStore.FindComposedRecord(InId);
	FEntityMetaDataMeshComponentValues Visualization;
	const bool bHasMesh = Record != nullptr && UE::EntityMetaData::Read::BuildMeshComponentValues(*Record, Visualization);
	return Describe(bHasMesh, Visualization.CastShadow, Visualization.CastFarShadow, Visualization.ReceivesDecals, Visualization.CastInsetShadow);
}

/** One entity of the map, found by base names from the level root, compared live and in the metadata. */
static void CompareEntity(FAutomationTestBase& InTest, const UE::EntityMetaData::FEntityMetaDataStore& InStore, UEntityClassMetaData* InClassMetaData, TConstArrayView<FName> InBaseNames, const FString& InExpectedLive)
{
	const FString Label = Tests::GymLookup::DescribeBaseNamePath(InBaseNames);
	const UE::EntityMetaData::FEntityMetaDataId Id = Tests::GymLookup::FindRecord(InStore, InBaseNames);
	const verse::entity* Live = Id.IsSet() ? Cast<verse::entity>(InStore.GetEntityPath(Id).ResolveObject()) : nullptr;
	if (Live == nullptr)
	{
		InTest.AddError(FString::Printf(TEXT("[%s] is not in the metadata or not loaded"), *Label));
		return;
	}
	const FString LiveText = DescribeLive(*Live);
	const FString MetaDataText = DescribeMetaData(InStore, Id, InClassMetaData);
	InTest.AddInfo(FString::Printf(TEXT("[%s] live: %s; metadata: %s"), *Label, *LiveText, *MetaDataText));
	InTest.TestEqual(FString::Printf(TEXT("[%s] the live entity is what the authoring made it"), *Label), LiveText, InExpectedLive);
	InTest.TestEqual(FString::Printf(TEXT("[%s] the metadata shows what the live entity shows"), *Label), MetaDataText, LiveText);
}

/**
 * The resolved child node named InChildBaseName of the node of the record found by InParentBaseNames (base names from the level root) in
 * InTree, or an unset handle.
 */
static UE::EntityMetaData::Read::FResolvedEntityId FindResolvedChildOf(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, TConstArrayView<FName> InParentBaseNames, FName InChildBaseName)
{
	const UE::EntityMetaData::Read::FResolvedEntityId Parent = InTree.FindByStoreEntity(Tests::GymLookup::FindRecord(InTree.GetStore(), InParentBaseNames));
	return Parent.IsSet() ? Tests::GymLookup::FindResolvedChild(InTree, Parent, InChildBaseName) : UE::EntityMetaData::Read::FResolvedEntityId();
}

/** The metadata of a resolved entity's node, through the read result reader (ReadComponentValues of the mesh values), with its status. */
static FString DescribeResolved(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InNode, UE::EntityMetaData::Read::FReadResult& OutResult)
{
	FEntityMetaDataMeshComponentValues Visualization;
	OutResult = UE::EntityMetaData::Read::ReadComponentValues(InTree, InNode, Visualization);
	return Describe(OutResult.HasOutput(), Visualization.CastShadow, Visualization.CastFarShadow, Visualization.ReceivesDecals, Visualization.CastInsetShadow);
}

/**
 * A child only a prefab's template has (the map was saved before the prefab gained it, so no package has an object for it), compared
 * live and in the metadata: the live child is what loading built from the template; the metadata reaches it through the resolved
 * children of its parent's record and reads it with the read result readers.
 */
static void CompareTemplateOnlyChild(FAutomationTestBase& InTest, const UE::EntityMetaData::FEntityMetaDataStore& InStore, UEntityClassMetaData* InClassMetaData, TConstArrayView<FName> InParentBaseNames, FName InChildBaseName, const FString& InExpectedLive)
{
	const FString Label = Tests::GymLookup::DescribeBaseNamePath(InParentBaseNames) + TEXT(".") + InChildBaseName.ToString();
	const UE::EntityMetaData::FEntityMetaDataId ParentId = Tests::GymLookup::FindRecord(InStore, InParentBaseNames);
	const verse::entity* LiveParent = ParentId.IsSet() ? Cast<verse::entity>(InStore.GetEntityPath(ParentId).ResolveObject()) : nullptr;
	const verse::entity* Live = LiveParent != nullptr ? Tests::GymLookup::FindChildEntity(LiveParent, InChildBaseName) : nullptr;
	if (Live == nullptr)
	{
		InTest.AddError(FString::Printf(TEXT("[%s] loading did not create the child from the template"), *Label));
		return;
	}
	const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = Tests::Utils::MakeBuiltTree(InStore, InClassMetaData);
	const UE::EntityMetaData::Read::FResolvedEntityId Child = FindResolvedChildOf(*Tree, InParentBaseNames, InChildBaseName);
	if (!InTest.TestTrue(FString::Printf(TEXT("[%s] the metadata lists the child"), *Label), Child.IsSet()))
	{
		return;
	}
	InTest.TestFalse(FString::Printf(TEXT("[%s] the child has no record: only the template has it"), *Label), Tree->HasStoreEntity(Child));
	UE::EntityMetaData::Read::FReadResult Result;
	const FString LiveText = DescribeLive(*Live);
	const FString MetaDataText = DescribeResolved(*Tree, Child, Result);
	InTest.AddInfo(FString::Printf(TEXT("[%s] live: %s; metadata: %s (%s, issues %s)"), *Label, *LiveText, *MetaDataText, UE::EntityMetaData::Read::LexToString(Result.Status), *UE::EntityMetaData::LexToString(Result.Issues)));
	InTest.TestEqual(FString::Printf(TEXT("[%s] the live child is what the authoring made it"), *Label), LiveText, InExpectedLive);
	InTest.TestEqual(FString::Printf(TEXT("[%s] the metadata shows what the live child shows"), *Label), MetaDataText, LiveText);
	InTest.TestEqual(FString::Printf(TEXT("[%s] the metadata is Valid"), *Label), FString(UE::EntityMetaData::Read::LexToString(Result.Status)), FString(TEXT("Valid")));
}

/** The metadata of a template-only child, compared with an expected description (for states the live tree does not follow). */
static void CheckTemplateOnlyChild(FAutomationTestBase& InTest, const UE::EntityMetaData::FEntityMetaDataStore& InStore, UEntityClassMetaData* InClassMetaData, TConstArrayView<FName> InParentBaseNames, FName InChildBaseName, const FString& InExpected)
{
	const FString Label = Tests::GymLookup::DescribeBaseNamePath(InParentBaseNames) + TEXT(".") + InChildBaseName.ToString();
	const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = Tests::Utils::MakeBuiltTree(InStore, InClassMetaData);
	const UE::EntityMetaData::Read::FResolvedEntityId Child = FindResolvedChildOf(*Tree, InParentBaseNames, InChildBaseName);
	if (!InTest.TestTrue(FString::Printf(TEXT("[%s] the metadata lists the child"), *Label), Child.IsSet()))
	{
		return;
	}
	UE::EntityMetaData::Read::FReadResult Result;
	InTest.TestEqual(FString::Printf(TEXT("[%s] the metadata follows the change"), *Label), DescribeResolved(*Tree, Child, Result), InExpected);
}

/** Adds an instance of InNestedClass named InName to a prefab's template (its class default object), edits it, compiles and saves the prefab. */
static bool AddToTemplateAndSave(UClass* InNestedClass, const TCHAR* InName, TFunctionRef<bool(verse::entity&)> InEdit, UEntityPrefab& InOutPrefab)
{
	verse::entity* Template = InOutPrefab.GeneratedClass != nullptr ? InOutPrefab.GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	if (Template == nullptr)
	{
		return false;
	}
	verse::entity* Child = UE::SceneGraphAPI::CreateEntity(Template, InNestedClass, FName(InName));
	if (Child == nullptr || !InEdit(*Child))
	{
		return false;
	}
	return Tests::Utils::SavePrefab(InOutPrefab);
}

/** The metadata of one entity of the map, compared with an expected description (for states the live tree does not follow). */
static void CheckMetaData(FAutomationTestBase& InTest, const UE::EntityMetaData::FEntityMetaDataStore& InStore, UEntityClassMetaData* InClassMetaData, TConstArrayView<FName> InBaseNames, const FString& InExpected)
{
	const FString Label = Tests::GymLookup::DescribeBaseNamePath(InBaseNames);
	const UE::EntityMetaData::FEntityMetaDataId Id = Tests::GymLookup::FindRecord(InStore, InBaseNames);
	if (!InTest.TestTrue(FString::Printf(TEXT("[%s] is in the metadata"), *Label), Id.IsSet()))
	{
		return;
	}
	InTest.TestEqual(FString::Printf(TEXT("[%s] the metadata follows the change"), *Label), DescribeMetaData(InStore, Id, InClassMetaData), InExpected);
}

} // namespace UE::EntityMetaData::Tests::NestedPrefab

/**
 * A prefab nested in another prefab inherits what the containing prefab overrode on it, the way loading resolves it: the
 * archetype of a nested instance's entity is the containing prefab's template entity of that name, whose own archetype is
 * the nested prefab's root (UObjectArchetype.cpp, the archetype of a subobject is the object of the same name under its
 * outer's archetype).
 *
 * NestA: a root with a cube mesh. NestB: a root holding an instance of NestA as Nested, with CastShadow turned off on
 * Nested's mesh. NestC: a root holding an instance of NestB as Inner. The map holds:
 * - OwnRecord, an instance of NestB that flips CastFarShadow on its Nested's mesh, so it has its own record for Nested;
 * - Untouched, an instance of NestB that changes nothing on Nested;
 * - Deep, an instance of NestC that flips CastFarShadow on Inner/Nested's mesh.
 * The map is loaded back from its file, so the live tree is what loading gives, and the metadata must show the same for each
 * Nested: CastShadow off in all three (inherited from NestB), CastFarShadow flipped for OwnRecord and Deep (their own override).
 * Then NestA alone changes ReceivesDecals and only NestA is saved: no level holding NestA (NestB, NestC, the instances) overrides
 * ReceivesDecals, so every Nested must follow, which needs the class metadata of the prefabs containing NestA dropped too.
 *
 * NestLate starts as a root with no child; the map places it as LateGained and is saved; only then NestLate gains Nested (an instance
 * of NestA, with CastShadow turned off on NestLate's template entity Nested) and only NestLate is saved. The map has no object for
 * LateGained's Nested: loading builds it from NestLate's template, and the metadata reaches it only through the template (a template-only
 * child), with NestLate's override over NestA's values.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataNestedPrefabOverridesTest, UE_ENTITY_METADATA_MANUAL_TESTS ".StructureRecord.NestedPrefabOverrides", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataNestedPrefabOverridesTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::NestedPrefab;
	using UE::EntityMetaData::Tests::Utils::SavePrefab;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseEngineAssets"), TEXT("the test, built on its cube mesh component,")))
	{
		return true;
	}

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("NestedPrefabOverrides"));
	TGuardValue<FString> TestFolderGuard(GTestFolder, TestContent.GetPackagePath());
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_NOT_NULL("A blank map was created", World);

	UClass* CubeClass = LoadClass<verse::mesh_component>(nullptr, TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.BasicShapes_cube"));
	UTEST_NOT_NULL("The cube mesh class is available", CubeClass);

	verse::entity* ARoot = CreateRoot(*World, TEXT("NestARoot"));
	UTEST_NOT_NULL("NestA's root was created", ARoot);
	UE::SceneGraphAPI::CreateComponent(ARoot, CubeClass);
	UEntityPrefab* A = MakePrefab(TEXT("NestA"), *ARoot);
	UTEST_NOT_NULL("NestA was made", A);

	// Read from NestA's template rather than from an entity of the map: saving may reinstance those.
	verse::entity* ATemplate = A->GeneratedClass->GetDefaultObject<verse::entity>();
	const verse::mesh_component* ATemplateMesh = ATemplate != nullptr ? UE::EntityMetaData::Tests::Utils::FindMeshComponent(*ATemplate) : nullptr;
	UTEST_NOT_NULL("NestA's template has its mesh", ATemplateMesh);
	const bool bCastFarShadow = ATemplateMesh->GetCastFarShadow();
	const bool bReceivesDecals = ATemplateMesh->GetReceivesDecals();
	const bool bCastInsetShadow = ATemplateMesh->GetCastInsetShadow();

	verse::entity* BRoot = CreateRoot(*World, TEXT("NestBRoot"));
	UTEST_NOT_NULL("NestB's root was created", BRoot);
	verse::entity* NestedInB = UE::SceneGraphAPI::CreateEntity(BRoot, A->GeneratedClass.Get(), FName(TEXT("Nested")));
	UTEST_TRUE("NestB turned CastShadow off on Nested", NestedInB != nullptr && OverrideMeshBool(TEXT("CastShadow"), [](verse::mesh_component& Mesh) { Mesh.SetCastShadow(false); }, *NestedInB));
	UEntityPrefab* B = MakePrefab(TEXT("NestB"), *BRoot);
	UTEST_NOT_NULL("NestB was made", B);

	verse::entity* CRoot = CreateRoot(*World, TEXT("NestCRoot"));
	UTEST_NOT_NULL("NestC's root was created", CRoot);
	UE::SceneGraphAPI::CreateEntity(CRoot, B->GeneratedClass.Get(), FName(TEXT("Inner")));
	UEntityPrefab* C = MakePrefab(TEXT("NestC"), *CRoot);
	UTEST_NOT_NULL("NestC was made", C);

	verse::entity* LateRoot = CreateRoot(*World, TEXT("NestLateRoot"));
	UTEST_NOT_NULL("NestLate's root was created", LateRoot);
	UEntityPrefab* Late = MakePrefab(TEXT("NestLate"), *LateRoot);
	UTEST_NOT_NULL("NestLate was made", Late);

	// The authoring roots were replaced by instances of the prefabs; only the instances below are the map's content.
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	for (TNonNullPtr<verse::entity> Child : LevelRoot->GetEntities())
	{
		UE::SceneGraphAPI::RemoveOwnedEntity(LevelRoot, Child);
	}

	verse::entity* OwnRecord = UE::SceneGraphAPI::CreateEntity(LevelRoot, B->GeneratedClass.Get(), FName(TEXT("OwnRecord")));
	verse::entity* OwnRecordNested = OwnRecord != nullptr ? UE::EntityMetaData::Tests::GymLookup::FindChildEntity(OwnRecord, FName(TEXT("Nested"))) : nullptr;
	UTEST_TRUE("OwnRecord flipped CastFarShadow on its Nested", OwnRecordNested != nullptr && OverrideMeshBool(TEXT("CastFarShadow"), [bCastFarShadow](verse::mesh_component& Mesh) { Mesh.SetCastFarShadow(!bCastFarShadow); }, *OwnRecordNested));
	UE::SceneGraphAPI::CreateEntity(LevelRoot, B->GeneratedClass.Get(), FName(TEXT("Untouched")));
	verse::entity* Deep = UE::SceneGraphAPI::CreateEntity(LevelRoot, C->GeneratedClass.Get(), FName(TEXT("Deep")));
	verse::entity* DeepInner = Deep != nullptr ? UE::EntityMetaData::Tests::GymLookup::FindChildEntity(Deep, FName(TEXT("Inner"))) : nullptr;
	verse::entity* DeepNested = DeepInner != nullptr ? UE::EntityMetaData::Tests::GymLookup::FindChildEntity(DeepInner, FName(TEXT("Nested"))) : nullptr;
	UTEST_TRUE("Deep flipped CastFarShadow on Inner/Nested", DeepNested != nullptr && OverrideMeshBool(TEXT("CastFarShadow"), [bCastFarShadow](verse::mesh_component& Mesh) { Mesh.SetCastFarShadow(!bCastFarShadow); }, *DeepNested));
	const verse::entity* LateGained = UE::SceneGraphAPI::CreateEntity(LevelRoot, Late->GeneratedClass.Get(), FName(TEXT("LateGained")));
	UTEST_NOT_NULL("LateGained was placed", LateGained);

	UTEST_TRUE("The prefabs were saved", SavePrefab(*A) && SavePrefab(*B) && SavePrefab(*C) && SavePrefab(*Late));
	UTEST_TRUE("The map was saved", UEditorLoadingAndSavingUtils::SaveMap(World, PackageOf(TEXT("NestMap"))));

	// After the map was saved, NestLate gains Nested with CastShadow off; only NestLate is saved
	UTEST_TRUE("NestLate gained Nested with CastShadow off and was saved", AddToTemplateAndSave(A->GeneratedClass.Get(), TEXT("Nested"), [](verse::entity& Nested) { return OverrideMeshBool(TEXT("CastShadow"), [](verse::mesh_component& Mesh) { Mesh.SetCastShadow(false); }, Nested); }, *Late));

	// Loaded back from its file: the metadata of a map is read from the package, and the loaded entities are what loading gives.
	FString MapFilename;
	UTEST_TRUE("The map is on disk", FPackageName::DoesPackageExist(PackageOf(TEXT("NestMap")), &MapFilename));
	UTEST_TRUE("The map was loaded back from its file", FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false));
	World = GEditor->GetEditorWorldContext().World();
	UTEST_NOT_NULL("The map loaded", World);

	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The map has entity metadata", WorldMetaData);
	UTEST_NOT_NULL("Class metadata is available", ClassMetaData);
	WorldMetaData->Refresh();
	const UE::EntityMetaData::FEntityMetaDataStore& Store = WorldMetaData->GetStore();

	const FName OwnRecordPath[] = { FName(TEXT("OwnRecord")), FName(TEXT("Nested")) };
	const FName UntouchedPath[] = { FName(TEXT("Untouched")), FName(TEXT("Nested")) };
	const FName DeepPath[] = { FName(TEXT("Deep")), FName(TEXT("Inner")), FName(TEXT("Nested")) };
	CompareEntity(*this, Store, ClassMetaData, OwnRecordPath, Describe(true, false, !bCastFarShadow, bReceivesDecals, bCastInsetShadow));
	CompareEntity(*this, Store, ClassMetaData, UntouchedPath, Describe(true, false, bCastFarShadow, bReceivesDecals, bCastInsetShadow));
	CompareEntity(*this, Store, ClassMetaData, DeepPath, Describe(true, false, !bCastFarShadow, bReceivesDecals, bCastInsetShadow));
	const FName LateGainedPath[] = { FName(TEXT("LateGained")) };
	CompareTemplateOnlyChild(*this, Store, ClassMetaData, LateGainedPath, FName(TEXT("Nested")), Describe(true, false, bCastFarShadow, bReceivesDecals, bCastInsetShadow));

	// NestA alone changes a property no derived level overrides, and only NestA is saved.
	// Fetched again: the class default object read before the saves and the map load may have been replaced since.
	ATemplate = A->GeneratedClass->GetDefaultObject<verse::entity>();
	UTEST_TRUE("NestA changed ReceivesDecals", ATemplate != nullptr && OverrideMeshBool(TEXT("ReceivesDecals"), [bReceivesDecals](verse::mesh_component& Mesh) { Mesh.SetReceivesDecals(!bReceivesDecals); }, *ATemplate));
	UTEST_TRUE("NestA was saved", SavePrefab(*A));
	WorldMetaData->Refresh();
	CheckMetaData(*this, Store, ClassMetaData, OwnRecordPath, Describe(true, false, !bCastFarShadow, !bReceivesDecals, bCastInsetShadow));
	CheckMetaData(*this, Store, ClassMetaData, UntouchedPath, Describe(true, false, bCastFarShadow, !bReceivesDecals, bCastInsetShadow));
	CheckMetaData(*this, Store, ClassMetaData, DeepPath, Describe(true, false, !bCastFarShadow, !bReceivesDecals, bCastInsetShadow));
	CheckTemplateOnlyChild(*this, Store, ClassMetaData, LateGainedPath, FName(TEXT("Nested")), Describe(true, false, bCastFarShadow, !bReceivesDecals, bCastInsetShadow));

	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/**
 * The nested chain through a derived prefab: NestA is a root with a cube mesh; NestB holds an instance of NestA as Nested with
 * CastShadow turned off on Nested's mesh; NestBDerived derives from NestB and flips CastFarShadow on that same Nested. The
 * archetype chain of an instance's Nested, direct archetype first, is then NestBDerived's Nested, NestB's Nested, NestA's root: values fold
 * the other way, NestA's root first and the instance's own record last.
 * The map holds:
 * - DerivedOwn, an instance of NestBDerived that flips ReceivesDecals on its Nested's mesh, so it has its own record for Nested;
 * - DerivedUntouched, an instance of NestBDerived that changes nothing on Nested.
 * Loaded back from its file, each Nested must show NestB's CastShadow off, NestBDerived's CastFarShadow and the instance's own
 * change, in the metadata as in the live tree. Then NestB alone flips CastInsetShadow on its Nested and only NestB is saved:
 * neither NestBDerived nor the instances override it, so both Nested must follow, which needs the class metadata of the prefab
 * deriving from NestB dropped too.
 *
 * NestLateBase starts as a root with no child and NestLateDerived derives from it; the map places NestLateDerived as LateDerived and is
 * saved; only then NestLateBase gains Nested (an instance of NestA, CastShadow off) and NestLateDerived flips CastFarShadow on that
 * inherited Nested, each saved. The map has no object for LateDerived's Nested: the metadata reaches it through the templates only
 * (a template-only child) and must fold NestLateDerived's level over NestLateBase's over NestA's, as loading does.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataNestedPrefabOverridesDerivedTest, UE_ENTITY_METADATA_MANUAL_TESTS ".StructureRecord.NestedPrefabOverridesDerived", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataNestedPrefabOverridesDerivedTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::NestedPrefab;
	using UE::EntityMetaData::Tests::Utils::SavePrefab;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseEngineAssets"), TEXT("the test, built on its cube mesh component,")))
	{
		return true;
	}

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("NestedPrefabOverridesDerived"));
	TGuardValue<FString> TestFolderGuard(GTestFolder, TestContent.GetPackagePath());
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_NOT_NULL("A blank map was created", World);

	UClass* CubeClass = LoadClass<verse::mesh_component>(nullptr, TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.BasicShapes_cube"));
	UTEST_NOT_NULL("The cube mesh class is available", CubeClass);

	verse::entity* ARoot = CreateRoot(*World, TEXT("NestARoot"));
	UTEST_NOT_NULL("NestA's root was created", ARoot);
	UE::SceneGraphAPI::CreateComponent(ARoot, CubeClass);
	UEntityPrefab* A = MakePrefab(TEXT("NestA"), *ARoot, GTestFolder);
	UTEST_NOT_NULL("NestA was made", A);

	verse::entity* ATemplate = A->GeneratedClass->GetDefaultObject<verse::entity>();
	const verse::mesh_component* ATemplateMesh = ATemplate != nullptr ? UE::EntityMetaData::Tests::Utils::FindMeshComponent(*ATemplate) : nullptr;
	UTEST_NOT_NULL("NestA's template has its mesh", ATemplateMesh);
	const bool bCastFarShadow = ATemplateMesh->GetCastFarShadow();
	const bool bReceivesDecals = ATemplateMesh->GetReceivesDecals();
	const bool bCastInsetShadow = ATemplateMesh->GetCastInsetShadow();

	verse::entity* BRoot = CreateRoot(*World, TEXT("NestBRoot"));
	UTEST_NOT_NULL("NestB's root was created", BRoot);
	verse::entity* NestedInB = UE::SceneGraphAPI::CreateEntity(BRoot, A->GeneratedClass.Get(), FName(TEXT("Nested")));
	UTEST_TRUE("NestB turned CastShadow off on Nested", NestedInB != nullptr && OverrideMeshBool(TEXT("CastShadow"), [](verse::mesh_component& Mesh) { Mesh.SetCastShadow(false); }, *NestedInB));
	UEntityPrefab* B = MakePrefab(TEXT("NestB"), *BRoot, GTestFolder);
	UTEST_NOT_NULL("NestB was made", B);

	// A prefab deriving from NestB edits its inherited Nested on its own template, the class default object.
	UEntityPrefab* BDerived = UE::SceneGraphUtil::CreatePrefabOfType(static_cast<TSubclassOf<verse::entity>>(B->GeneratedClass.Get()), TEXT("NestBDerived"), PackageIn(GTestFolder, TEXT("NestBDerived")));
	UTEST_NOT_NULL("NestBDerived was made", BDerived);
	verse::entity* BDerivedTemplate = BDerived->GeneratedClass->GetDefaultObject<verse::entity>();
	verse::entity* BDerivedNested = BDerivedTemplate != nullptr ? UE::EntityMetaData::Tests::GymLookup::FindChildEntity(BDerivedTemplate, FName(TEXT("Nested"))) : nullptr;
	UTEST_TRUE("NestBDerived flipped CastFarShadow on Nested", BDerivedNested != nullptr && OverrideMeshBool(TEXT("CastFarShadow"), [bCastFarShadow](verse::mesh_component& Mesh) { Mesh.SetCastFarShadow(!bCastFarShadow); }, *BDerivedNested));

	verse::entity* LateBaseRoot = CreateRoot(*World, TEXT("NestLateBaseRoot"));
	UTEST_NOT_NULL("NestLateBase's root was created", LateBaseRoot);
	UEntityPrefab* LateBase = MakePrefab(TEXT("NestLateBase"), *LateBaseRoot, GTestFolder);
	UTEST_NOT_NULL("NestLateBase was made", LateBase);
	UEntityPrefab* LateDerived = UE::SceneGraphUtil::CreatePrefabOfType(static_cast<TSubclassOf<verse::entity>>(LateBase->GeneratedClass.Get()), TEXT("NestLateDerived"), PackageIn(GTestFolder, TEXT("NestLateDerived")));
	UTEST_NOT_NULL("NestLateDerived was made", LateDerived);

	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	for (TNonNullPtr<verse::entity> Child : LevelRoot->GetEntities())
	{
		UE::SceneGraphAPI::RemoveOwnedEntity(LevelRoot, Child);
	}

	verse::entity* DerivedOwn = UE::SceneGraphAPI::CreateEntity(LevelRoot, BDerived->GeneratedClass.Get(), FName(TEXT("DerivedOwn")));
	verse::entity* DerivedOwnNested = DerivedOwn != nullptr ? UE::EntityMetaData::Tests::GymLookup::FindChildEntity(DerivedOwn, FName(TEXT("Nested"))) : nullptr;
	UTEST_TRUE("DerivedOwn flipped ReceivesDecals on its Nested", DerivedOwnNested != nullptr && OverrideMeshBool(TEXT("ReceivesDecals"), [bReceivesDecals](verse::mesh_component& Mesh) { Mesh.SetReceivesDecals(!bReceivesDecals); }, *DerivedOwnNested));
	UE::SceneGraphAPI::CreateEntity(LevelRoot, BDerived->GeneratedClass.Get(), FName(TEXT("DerivedUntouched")));
	const verse::entity* LateDerivedInstance = UE::SceneGraphAPI::CreateEntity(LevelRoot, LateDerived->GeneratedClass.Get(), FName(TEXT("LateDerived")));
	UTEST_NOT_NULL("LateDerived was placed", LateDerivedInstance);

	UTEST_TRUE("The prefabs were saved", SavePrefab(*A) && SavePrefab(*B) && SavePrefab(*BDerived) && SavePrefab(*LateBase) && SavePrefab(*LateDerived));
	UTEST_TRUE("The map was saved", UEditorLoadingAndSavingUtils::SaveMap(World, PackageIn(GTestFolder, TEXT("NestMap"))));

	// After the map was saved, NestLateBase gains Nested with CastShadow off, then NestLateDerived flips CastFarShadow on it; each saved
	UTEST_TRUE("NestLateBase gained Nested with CastShadow off and was saved", AddToTemplateAndSave(A->GeneratedClass.Get(), TEXT("Nested"), [](verse::entity& Nested) { return OverrideMeshBool(TEXT("CastShadow"), [](verse::mesh_component& Mesh) { Mesh.SetCastShadow(false); }, Nested); }, *LateBase));
	FKismetEditorUtilities::CompileBlueprint(LateDerived, EBlueprintCompileOptions::SkipSave);
	verse::entity* LateDerivedTemplate = LateDerived->GeneratedClass->GetDefaultObject<verse::entity>();
	verse::entity* LateDerivedNested = LateDerivedTemplate != nullptr ? UE::EntityMetaData::Tests::GymLookup::FindChildEntity(LateDerivedTemplate, FName(TEXT("Nested"))) : nullptr;
	UTEST_TRUE("NestLateDerived flipped CastFarShadow on its inherited Nested", LateDerivedNested != nullptr && OverrideMeshBool(TEXT("CastFarShadow"), [bCastFarShadow](verse::mesh_component& Mesh) { Mesh.SetCastFarShadow(!bCastFarShadow); }, *LateDerivedNested));
	UTEST_TRUE("NestLateDerived was saved", SavePrefab(*LateDerived));

	// Loaded back from its file: the metadata of a map is read from the package, and the loaded entities are what loading gives.
	FString MapFilename;
	UTEST_TRUE("The map is on disk", FPackageName::DoesPackageExist(PackageIn(GTestFolder, TEXT("NestMap")), &MapFilename));
	UTEST_TRUE("The map was loaded back from its file", FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false));
	World = GEditor->GetEditorWorldContext().World();
	UTEST_NOT_NULL("The map loaded", World);

	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The map has entity metadata", WorldMetaData);
	UTEST_NOT_NULL("Class metadata is available", ClassMetaData);
	WorldMetaData->Refresh();
	const UE::EntityMetaData::FEntityMetaDataStore& Store = WorldMetaData->GetStore();

	const FName OwnPath[] = { FName(TEXT("DerivedOwn")), FName(TEXT("Nested")) };
	const FName UntouchedPath[] = { FName(TEXT("DerivedUntouched")), FName(TEXT("Nested")) };
	CompareEntity(*this, Store, ClassMetaData, OwnPath, Describe(true, false, !bCastFarShadow, !bReceivesDecals, bCastInsetShadow));
	CompareEntity(*this, Store, ClassMetaData, UntouchedPath, Describe(true, false, !bCastFarShadow, bReceivesDecals, bCastInsetShadow));
	const FName LateDerivedPath[] = { FName(TEXT("LateDerived")) };
	CompareTemplateOnlyChild(*this, Store, ClassMetaData, LateDerivedPath, FName(TEXT("Nested")), Describe(true, false, !bCastFarShadow, bReceivesDecals, bCastInsetShadow));

	// NestB alone changes a property neither NestBDerived nor the instances override, and only NestB is saved.
	verse::entity* BTemplate = B->GeneratedClass->GetDefaultObject<verse::entity>();
	verse::entity* BTemplateNested = BTemplate != nullptr ? UE::EntityMetaData::Tests::GymLookup::FindChildEntity(BTemplate, FName(TEXT("Nested"))) : nullptr;
	UTEST_TRUE("NestB flipped CastInsetShadow on Nested", BTemplateNested != nullptr && OverrideMeshBool(TEXT("CastInsetShadow"), [bCastInsetShadow](verse::mesh_component& Mesh) { Mesh.SetCastInsetShadow(!bCastInsetShadow); }, *BTemplateNested));
	UTEST_TRUE("NestB was saved", SavePrefab(*B));
	WorldMetaData->Refresh();
	CheckMetaData(*this, Store, ClassMetaData, OwnPath, Describe(true, false, !bCastFarShadow, !bReceivesDecals, !bCastInsetShadow));
	CheckMetaData(*this, Store, ClassMetaData, UntouchedPath, Describe(true, false, !bCastFarShadow, bReceivesDecals, !bCastInsetShadow));

	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/**
 * Read results of entities only a template has (no package has an object for them, so no record): the issues composing decides over
 * the tree for a record are decided for them from their levels and from what their parent passes down (GetResolvedEntityIssues), so each
 * read status a record can get, a template-only entity gets too, compared with what loading builds.
 *
 * TA: a root with a cube mesh. TB: a root with no child. TC and TD: a root holding an instance of TA as Nested. The map places Gained (TB),
 * Dropped (TC) and StoredRef (TD) and is saved. Then, each prefab saved alone: TB gains Nested (an instance of TA, CastShadow off) and
 * Empty (an entity with no component); TC loses Nested; TA gains Sub (a transform, no mesh). The map is loaded from its file:
 * - Valid: Gained's Nested, template-only, draws what loading built; its children (Sub) are listed;
 * - NotPresent: Gained's Nested's Sub has no mesh (the mesh reader), nor Gained's Empty a transform; Dropped's Nested is a record loading
 *   does not create (its template child is gone, TemplateChildMissing), and the Sub below it, template-only, is not created either:
 *   NotPresent with the same issue;
 * - Unavailable: with TA's file unreadable while its class stays in memory, loading still builds every Nested from the class, and the
 *   metadata cannot read TA's template, which every Nested folds from: Gained's Nested (template-only) and StoredRef's Nested (a record) are both
 *   BaseUnavailable, nothing drawn from a guess;
 * - Stale: with TA's mesh class redirected to a class that does not exist in its package, TA's template record is stale; Gained's Nested
 *   (template-only) inherits it (InheritsStaleRecord) as StoredRef's Nested (a record) does, and its children list is Stale.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataTemplateOnlyReadResultsTest, UE_ENTITY_METADATA_MANUAL_TESTS ".StructureRecord.TemplateOnlyReadResults", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataTemplateOnlyReadResultsTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::NestedPrefab;
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::Utils::SavePrefab;
	namespace GymLookup = UE::EntityMetaData::Tests::GymLookup;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseEngineAssets"), TEXT("the test, built on its cube mesh component,")))
	{
		return true;
	}

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("TemplateOnlyReadResults"));
	TGuardValue<FString> TestFolderGuard(GTestFolder, TestContent.GetPackagePath());
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_NOT_NULL("A blank map was created", World);
	UClass* CubeClass = LoadClass<verse::mesh_component>(nullptr, TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.BasicShapes_cube"));
	UTEST_NOT_NULL("The cube mesh class is available", CubeClass);

	verse::entity* ARoot = CreateRoot(*World, TEXT("TARoot"));
	UTEST_NOT_NULL("TA's root was created", ARoot);
	UE::SceneGraphAPI::CreateComponent(ARoot, CubeClass);
	UEntityPrefab* A = MakePrefab(TEXT("TA"), *ARoot, GTestFolder);
	UTEST_NOT_NULL("TA was made", A);
	const verse::mesh_component* ATemplateMesh = UE::EntityMetaData::Tests::Utils::FindMeshComponent(*A->GeneratedClass->GetDefaultObject<verse::entity>());
	UTEST_NOT_NULL("TA's template has its mesh", ATemplateMesh);
	const bool bCastFarShadow = ATemplateMesh->GetCastFarShadow();
	const bool bReceivesDecals = ATemplateMesh->GetReceivesDecals();
	const bool bCastInsetShadow = ATemplateMesh->GetCastInsetShadow();

	verse::entity* BRoot = CreateRoot(*World, TEXT("TBRoot"));
	UEntityPrefab* B = BRoot != nullptr ? MakePrefab(TEXT("TB"), *BRoot, GTestFolder) : nullptr;
	UTEST_NOT_NULL("TB was made", B);
	UEntityPrefab* NestingPrefabs[2] = {};
	const TCHAR* const NestingNames[2] = { TEXT("TC"), TEXT("TD") };
	for (int32 Index = 0; Index < 2; ++Index)
	{
		verse::entity* Root = CreateRoot(*World, *(FString(NestingNames[Index]) + TEXT("Root")));
		UTEST_NOT_NULL(*FString::Printf(TEXT("%s's root was created"), NestingNames[Index]), Root);
		const verse::entity* RootNested = UE::SceneGraphAPI::CreateEntity(Root, A->GeneratedClass.Get(), FName(TEXT("Nested")));
		UTEST_NOT_NULL(*FString::Printf(TEXT("%s's root holds Nested"), NestingNames[Index]), RootNested);
		NestingPrefabs[Index] = MakePrefab(NestingNames[Index], *Root, GTestFolder);
		UTEST_NOT_NULL(*FString::Printf(TEXT("%s was made"), NestingNames[Index]), NestingPrefabs[Index]);
	}
	UEntityPrefab* C = NestingPrefabs[0];
	UEntityPrefab* D = NestingPrefabs[1];

	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	for (TNonNullPtr<verse::entity> Child : LevelRoot->GetEntities())
	{
		UE::SceneGraphAPI::RemoveOwnedEntity(LevelRoot, Child);
	}
	for (const TPair<UEntityPrefab*, const TCHAR*>& Placed : { TPair<UEntityPrefab*, const TCHAR*>(B, TEXT("Gained")), TPair<UEntityPrefab*, const TCHAR*>(C, TEXT("Dropped")), TPair<UEntityPrefab*, const TCHAR*>(D, TEXT("StoredRef")) })
	{
		const verse::entity* Instance = UE::SceneGraphAPI::CreateEntity(LevelRoot, Placed.Key->GeneratedClass.Get(), FName(Placed.Value));
		UTEST_NOT_NULL(*FString::Printf(TEXT("%s was placed"), Placed.Value), Instance);
	}
	UTEST_TRUE("The prefabs were saved", SavePrefab(*A) && SavePrefab(*B) && SavePrefab(*C) && SavePrefab(*D));
	UTEST_TRUE("The map was saved", UEditorLoadingAndSavingUtils::SaveMap(World, PackageIn(GTestFolder, TEXT("TMap"))));

	// After the map was saved, each prefab saved alone
	UTEST_TRUE("TB gained Nested with CastShadow off", AddToTemplateAndSave(A->GeneratedClass.Get(), TEXT("Nested"), [](verse::entity& Nested) { return OverrideMeshBool(TEXT("CastShadow"), [](verse::mesh_component& Mesh) { Mesh.SetCastShadow(false); }, Nested); }, *B));
	UTEST_TRUE("TB gained Empty, with no component", AddToTemplateAndSave(verse::entity::StaticClass(), TEXT("Empty"), [](verse::entity& Empty) { return Empty.GetComponents().IsEmpty(); }, *B));
	{
		verse::entity* CTemplate = C->GeneratedClass->GetDefaultObject<verse::entity>();
		verse::entity* CNested = CTemplate != nullptr ? GymLookup::FindChildEntity(CTemplate, FName(TEXT("Nested"))) : nullptr;
		UTEST_TRUE("TC lost Nested", CNested != nullptr && UE::SceneGraphAPI::RemoveOwnedEntity(CTemplate, CNested));
		FKismetEditorUtilities::CompileBlueprint(C, EBlueprintCompileOptions::SkipSave);
		UTEST_TRUE("TC was saved", SavePrefab(*C));
	}
	UTEST_TRUE("TA gained Sub, a transform and no mesh", AddToTemplateAndSave(verse::entity::StaticClass(), TEXT("Sub"), [](verse::entity& Sub) { return UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(&Sub) != nullptr; }, *A));

	FString MapFilename;
	UTEST_TRUE("The map is on disk", FPackageName::DoesPackageExist(PackageIn(GTestFolder, TEXT("TMap")), &MapFilename));
	UTEST_TRUE("The map was loaded back from its file", FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false));
	World = GEditor->GetEditorWorldContext().World();
	UTEST_NOT_NULL("The map loaded", World);
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The map has entity metadata", WorldMetaData);
	UTEST_NOT_NULL("Class metadata is available", ClassMetaData);
	WorldMetaData->Refresh();
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

	const FName GainedPath[] = { FName(TEXT("Gained")) };
	const FName DroppedPath[] = { FName(TEXT("Dropped")) };
	const FName StoredNestedPath[] = { FName(TEXT("StoredRef")), FName(TEXT("Nested")) };
	auto LiveChild = [&Store](TConstArrayView<FName> ParentBaseNames, FName ChildBaseName) -> const verse::entity*
	{
		const FEntityMetaDataId Id = GymLookup::FindRecord(Store, ParentBaseNames);
		const verse::entity* Parent = Id.IsSet() ? Cast<verse::entity>(Store.GetEntityPath(Id).ResolveObject()) : nullptr;
		return Parent != nullptr ? GymLookup::FindChildEntity(Parent, ChildBaseName) : nullptr;
	};

	// Valid: Gained's Nested, template-only, as loading built it
	CompareTemplateOnlyChild(*this, Store, ClassMetaData, GainedPath, FName(TEXT("Nested")), Describe(true, false, bCastFarShadow, bReceivesDecals, bCastInsetShadow));
	TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	const Read::FResolvedEntityId Nested = FindResolvedChildOf(*Tree, GainedPath, FName(TEXT("Nested")));
	UTEST_TRUE("Gained's Nested is listed, template-only", Nested.IsSet() && !Tree->HasStoreEntity(Nested));
	TestEqual(TEXT("Valid: Gained's Nested has no issue"), LexToString(Read::GetResolvedEntityIssues(*Tree, Nested)), LexToString(EIssue::None));
	TArray<Read::FResolvedEntityId> NestedChildren;
	Read::FReadResult ChildrenResult = Read::ReadResolvedChildren(*Tree, Nested, NestedChildren);
	TestEqual(TEXT("Valid: Gained's Nested's children are Valid"), FString(LexToString(ChildrenResult.Status)), FString(TEXT("Valid")));
	const Read::FResolvedEntityId Sub = GymLookup::FindResolvedChild(*Tree, Nested, FName(TEXT("Sub")));
	const verse::entity* LiveNested = LiveChild(GainedPath, FName(TEXT("Nested")));
	TestTrue(TEXT("Valid: Sub is listed below Gained's Nested, as loading creates it"), Sub.IsSet() && LiveNested != nullptr && GymLookup::FindChildEntity(LiveNested, FName(TEXT("Sub"))) != nullptr);

	// NotPresent: Sub has no mesh; Dropped's Nested is not created, nor the template-only Sub below it
	if (Sub.IsSet())
	{
		FEntityMetaDataMeshComponentValues Visualization;
		const Read::FReadResult SubMesh = Read::ReadComponentValues(*Tree, Sub, Visualization);
		TestEqual(TEXT("NotPresent: Sub draws no mesh, as loading built it"), FString(LexToString(SubMesh.Status)), FString(TEXT("NotPresent")));
		TestTrue(TEXT("NotPresent: the live Sub has no mesh"), LiveNested != nullptr && GymLookup::FindChildEntity(LiveNested, FName(TEXT("Sub"))) != nullptr && UE::EntityMetaData::Tests::Utils::FindMeshComponent(*GymLookup::FindChildEntity(LiveNested, FName(TEXT("Sub")))) == nullptr);
	}
	{
		const FEntityMetaDataId DroppedNestedId = GymLookup::FindChildRecord(Store, GymLookup::FindRecord(Store, DroppedPath), FName(TEXT("Nested")));
		UTEST_TRUE("Dropped's Nested is a record of the map", DroppedNestedId.IsSet());
		TestTrue(TEXT("NotPresent: Dropped's Nested is TemplateChildMissing"), EnumHasAnyFlags(Store.GetEntityIssues(DroppedNestedId), EIssue::TemplateChildMissing));
		TestNull(TEXT("NotPresent: loading does not create Dropped's Nested"), LiveChild(DroppedPath, FName(TEXT("Nested"))));
		// What loading does not create has no node: Dropped's Nested is left out of the resolved tree, and so is the template-only Sub below it
		const Read::FResolvedEntityId DroppedNested = Tree->FindByStoreEntity(DroppedNestedId);
		TestFalse(TEXT("NotPresent: Dropped's Nested has no node in the resolved tree"), DroppedNested.IsSet());
		TestFalse(TEXT("NotPresent: Dropped lists no child Nested, so no template-only Sub below it"), FindResolvedChildOf(*Tree, DroppedPath, FName(TEXT("Nested"))).IsSet());
		// Read from Dropped's Nested's own chain, as no node reaches it: its template-only child Sub inherits TemplateChildMissing
		const FMetaDataUseScope UseScope;
		const Compose::Private::FPrefabInheritanceChain DroppedNestedChain = Compose::Private::MakeInheritanceChain(Store, DroppedNestedId, ClassMetaData);
		TArray<Compose::Private::FPrefabInheritanceChain> DroppedNestedChildren;
		Read::GetResolvedChildren(DroppedNestedChain, ClassMetaData, DroppedNestedChildren);
		const Compose::Private::FPrefabInheritanceChain* DroppedSub = DroppedNestedChildren.FindByPredicate([](const Compose::Private::FPrefabInheritanceChain& Child) { return GymLookup::BaseNameOf(Child.Name) == FName(TEXT("Sub")); });
		TestTrue(TEXT("NotPresent: Dropped's Nested lists its template-only child Sub"), DroppedSub != nullptr && !DroppedSub->HasStoreEntity());
		TestTrue(TEXT("NotPresent: Sub below Dropped's Nested inherits TemplateChildMissing"), DroppedSub != nullptr && EnumHasAnyFlags(Read::GetResolvedEntityIssues(*DroppedSub, ClassMetaData), EIssue::TemplateChildMissing));
	}

	// NotPresent: Gained's Empty has no transform, as loading built it
	{
		const Read::FResolvedEntityId Empty = FindResolvedChildOf(*Tree, GainedPath, FName(TEXT("Empty")));
		const verse::entity* LiveEmpty = LiveChild(GainedPath, FName(TEXT("Empty")));
		TestTrue(TEXT("NotPresent: loading created Empty, with no component"), LiveEmpty != nullptr && LiveEmpty->GetComponents().IsEmpty());
		if (TestTrue(TEXT("Gained's Empty is listed, template-only"), Empty.IsSet() && !Tree->HasStoreEntity(Empty)))
		{
			AddInfo(FString::Printf(TEXT("Gained's Empty: issues %s."), *LexToString(Read::GetResolvedEntityIssues(*Tree, Empty))));
			FEntityMetaDataTransformComponentValues Local;
			TestEqual(TEXT("NotPresent: Empty's transform reader says NotPresent"), FString(LexToString(Read::ReadComponentValues(*Tree, Empty, Local).Status)), FString(TEXT("NotPresent")));
		}
	}

	// The Stale and Unavailable steps report not usable the template entities and the instances that fold from TA, at each read that
	// gives one of them an issue it did not have: StaleRecord and InheritsStaleRecord under the redirect (with TemplateChildMissing on Dropped's Nested),
	// then BaseUnavailable while TA's file is unreadable (12 then 9: 21 in all). Under the redirect, each of the three reads of a record
	// holding TA's cube mesh component (TA's template, and TB's Nested twice) leaves the component out, its class not found
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 21);
	AddExpectedMessagePlain(TEXT("which is not in memory; it is left out"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);
	// Reading TA's unreadable file fails once: the linker finds no package summary in its 8 bytes, the metadata cannot open it as a
	// package, and the instances of TA read as Unavailable
	AddExpectedMessagePlain(TEXT("Failed to read package file summary"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("as a package"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("the readers return Unavailable for the instances of"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	// Stale: TA's template record stale (its mesh class redirected to a class its package does not have)
	{
		const FString MeshClassPath = CubeClass->GetPathName();
		const TArray<FCoreRedirect> Redirects = { FCoreRedirect(ECoreRedirectFlags::Type_Class, FCoreRedirectObjectName(MeshClassPath), FCoreRedirectObjectName(A->GetPackage()->GetName() + TEXT(".NoSuchClassForTemplateOnlyReadResults"))) };
		auto Reread = [ClassMetaData, WorldMetaData, A, B, D]()
		{
			for (const UEntityPrefab* Prefab : { A, B, D })
			{
				ClassMetaData->InvalidatePackage(Prefab->GetPackage()->GetFName());
			}
			WorldMetaData->Refresh();
		};
		FCoreRedirects::AddRedirectList(Redirects, TEXT("EntityMetaDataTemplateOnlyReadResultsTest"));
		Reread();
		Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		const FEntityMetaDataId StoredNestedId = GymLookup::FindRecord(Store, StoredNestedPath);
		const Read::FResolvedEntityId StaleNested = FindResolvedChildOf(*Tree, GainedPath, FName(TEXT("Nested")));
		if (TestTrue(TEXT("Stale: Gained's Nested and StoredRef's Nested are found"), StaleNested.IsSet() && StoredNestedId.IsSet()))
		{
			const EIssue RecordOnly = EIssue::StaleRecord | EIssue::DuplicateMetadata;
			const EIssue TemplateOnlyIssues = Read::GetResolvedEntityIssues(*Tree, StaleNested);
			const EIssue StoredIssues = Store.GetEntityIssues(StoredNestedId) & ~RecordOnly;
			AddInfo(FString::Printf(TEXT("Stale: Gained's Nested (template-only) %s; StoredRef's Nested (record) %s."), *LexToString(TemplateOnlyIssues), *LexToString(Store.GetEntityIssues(StoredNestedId))));
			TestTrue(TEXT("Stale: Gained's Nested inherits the stale record"), EnumHasAnyFlags(TemplateOnlyIssues, EIssue::InheritsStaleRecord));
			TestEqual(TEXT("Stale: the template-only entity has the hierarchy issues of the record of the same chain"), LexToString(TemplateOnlyIssues), LexToString(StoredIssues));
			TArray<Read::FResolvedEntityId> Children;
			TestEqual(TEXT("Stale: Gained's Nested's children are Stale"), FString(LexToString(Read::ReadResolvedChildren(*Tree, StaleNested, Children).Status)), FString(TEXT("Stale")));
			Read::FReadResult Visualization;
			DescribeResolved(*Tree, StaleNested, Visualization);
			TestNotEqual(TEXT("Stale: Gained's Nested's visualization is not Valid"), FString(LexToString(Visualization.Status)), FString(TEXT("Valid")));
		}
		FCoreRedirects::RemoveRedirectList(Redirects, TEXT("EntityMetaDataTemplateOnlyReadResultsTest"));
		Reread();
		Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		const Read::FResolvedEntityId RestoredNested = FindResolvedChildOf(*Tree, GainedPath, FName(TEXT("Nested")));
		TestTrue(TEXT("Control: without the redirect Gained's Nested has no issue again"), RestoredNested.IsSet() && Read::GetResolvedEntityIssues(*Tree, RestoredNested) == EIssue::None);
	}

	// Unavailable: TA's file unreadable while its class stays in memory
	AddExpectedMessagePlain(TEXT("Package is unloadable"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	{
		const FString APackage = A->GetPackage()->GetName();
		FString AFilename;
		TArray<uint8> ABytes;
		UTEST_TRUE("TA's file was kept, to be put back", FPackageName::DoesPackageExist(APackage, &AFilename) && FFileHelper::LoadFileToArray(ABytes, *AFilename));
		auto Reread = [ClassMetaData, WorldMetaData, A, B, D]()
		{
			for (const UEntityPrefab* Prefab : { A, B, D })
			{
				ClassMetaData->InvalidatePackage(Prefab->GetPackage()->GetFName());
			}
			WorldMetaData->Refresh();
		};
		// The loader holds the file open: detached after a full load, as for any write over a loaded package's file
		A->GetPackage()->FullyLoad();
		ResetLoaders(A->GetPackage());
		const TArray<uint8> NotAPackage = { 0, 0, 0, 0, 0, 0, 0, 0 };
		UTEST_TRUE("TA's file was made unreadable", FFileHelper::SaveArrayToFile(NotAPackage, *AFilename));
		Reread();
		Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		const FName StoredRefPath[] = { FName(TEXT("StoredRef")) };
		const FEntityMetaDataId StoredNestedId = GymLookup::FindRecord(Store, StoredNestedPath);
		const Read::FResolvedEntityId UnreadableNested = FindResolvedChildOf(*Tree, GainedPath, FName(TEXT("Nested")));
		const verse::entity* LiveStoredNested = LiveChild(StoredRefPath, FName(TEXT("Nested")));
		AddInfo(FString::Printf(TEXT("Unavailable: Gained's Nested %s; StoredRef's Nested %s; loading built StoredRef's Nested as %s."), UnreadableNested.IsSet() ? *LexToString(Read::GetResolvedEntityIssues(*Tree, UnreadableNested)) : TEXT("<not listed>"), StoredNestedId.IsSet() ? *LexToString(Store.GetEntityIssues(StoredNestedId)) : TEXT("<none>"), LiveStoredNested != nullptr ? *DescribeLive(*LiveStoredNested) : TEXT("<none>")));
		if (TestTrue(TEXT("Unavailable: StoredRef's Nested is a record of the map"), StoredNestedId.IsSet()))
		{
			Read::FReadResult Result;
			DescribeResolved(*Tree, Tree->FindByStoreEntity(StoredNestedId), Result);
			TestEqual(TEXT("Unavailable: StoredRef's Nested (a record) reads Unavailable"), FString(LexToString(Result.Status)), FString(TEXT("Unavailable")));
			TestTrue(TEXT("Unavailable: StoredRef's Nested is BaseUnavailable"), EnumHasAnyFlags(Result.Issues, EIssue::BaseUnavailable));
		}
		if (TestTrue(TEXT("Unavailable: Gained's Nested is still listed"), UnreadableNested.IsSet()))
		{
			Read::FReadResult Result;
			DescribeResolved(*Tree, UnreadableNested, Result);
			TestEqual(TEXT("Unavailable: Gained's Nested (template-only) reads Unavailable"), FString(LexToString(Result.Status)), FString(TEXT("Unavailable")));
			TestTrue(TEXT("Unavailable: Gained's Nested is BaseUnavailable"), EnumHasAnyFlags(Result.Issues, EIssue::BaseUnavailable));
		}
		UTEST_TRUE("TA's file was put back", FFileHelper::SaveArrayToFile(ABytes, *AFilename));
		Reread();
		Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		const Read::FResolvedEntityId RestoredNested = FindResolvedChildOf(*Tree, GainedPath, FName(TEXT("Nested")));
		TestTrue(TEXT("Control: with TA readable again Gained's Nested has no issue"), RestoredNested.IsSet() && Read::GetResolvedEntityIssues(*Tree, RestoredNested) == EIssue::None);
	}

	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/**
 * A prefab cooked for editor loads its class without compile on load, so the prefab-level rules the metadata mirrors do not apply to it,
 * and the metadata detects such a package from its summary and does not use it (EEntityClassPackageState::CookedForEditor, instances read
 * as BaseUnavailable). Canary of the engine's rule: FBlueprintEditorUtils::IsCompileOnLoadDisabled is true for a prefab whose package is
 * marked cooked for editor (UPackage::bIsCookedForEditor, which loading sets from PKG_FilterEditorOnly), false otherwise. Detection: a
 * prefab package saved with PKG_FilterEditorOnly reads as CookedForEditor, and as WithMetaData once saved again without it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataCookedForEditorPrefabTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".StructureRecord.CookedForEditorPrefab", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataCookedForEditorPrefabTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::NestedPrefab;
	using UE::EntityMetaData::Tests::Utils::SavePrefab;
	using UE::EntityMetaData::EEntityClassPackageState;
	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseEngineAssets"), TEXT("the test, built on its cube mesh component,")))
	{
		return true;
	}

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("CookedForEditorPrefab"));
	TGuardValue<FString> TestFolderGuard(GTestFolder, TestContent.GetPackagePath());
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_NOT_NULL("A blank map was created", World);
	UClass* CubeClass = LoadClass<verse::mesh_component>(nullptr, TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.BasicShapes_cube"));
	UTEST_NOT_NULL("The cube mesh class is available", CubeClass);
	verse::entity* Root = CreateRoot(*World, TEXT("CookedRoot"));
	UTEST_NOT_NULL("The root was created", Root);
	UE::SceneGraphAPI::CreateComponent(Root, CubeClass);
	UEntityPrefab* Prefab = MakePrefab(TEXT("CookedPrefab"), *Root, GTestFolder);
	UTEST_NOT_NULL("The prefab was made", Prefab);
	UPackage* Package = Prefab->GetPackage();
	const FTopLevelAssetPath ClassPath(Prefab->GeneratedClass->GetPathName());
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available", ClassMetaData);

	// The engine's rule
	TestFalse(TEXT("Engine: a prefab not cooked for editor compiles on load"), FBlueprintEditorUtils::IsCompileOnLoadDisabled(Prefab));
	Package->bIsCookedForEditor = true;
	TestTrue(TEXT("Engine: a prefab whose package is cooked for editor does not compile on load"), FBlueprintEditorUtils::IsCompileOnLoadDisabled(Prefab));
	Package->bIsCookedForEditor = false;

	// The detection: saved with PKG_FilterEditorOnly, then without it. Saved with UPackage::SavePackage, the prefab's package alone and
	// without a compile, so that the package flag the test sets is the only thing that changes between the two saves.
	const auto SavePackageOnly = [Package]()
	{
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		return UPackage::SavePackage(Package, nullptr, *FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension()), Args);
	};
	AddExpectedMessagePlain(TEXT("is cooked for editor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	Package->SetPackageFlags(PKG_FilterEditorOnly);
	const bool bSavedCooked = SavePackageOnly();
	Package->ClearPackageFlags(PKG_FilterEditorOnly);
	UTEST_TRUE("The prefab was saved with PKG_FilterEditorOnly", bSavedCooked);
	ClassMetaData->InvalidatePackage(Package->GetFName());
	const EEntityClassPackageState CookedState = ClassMetaData->GetPackageState(ClassPath);
	TestTrue(FString::Printf(TEXT("A prefab package saved cooked for editor is not used (state %d)"), int32(CookedState)), CookedState == EEntityClassPackageState::CookedForEditor && ClassMetaData->FindOrLoad(ClassPath) == nullptr);
	UTEST_TRUE("The prefab was saved again without it", SavePackageOnly());
	ClassMetaData->InvalidatePackage(Package->GetFName());
	TestTrue(TEXT("Control: saved again, the prefab is read with its metadata"), ClassMetaData->GetPackageState(ClassPath) == EEntityClassPackageState::WithMetaData && ClassMetaData->FindOrLoad(ClassPath) != nullptr);

	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

namespace UE::EntityMetaData::Tests::PrefabLevel
{

using namespace UE::EntityMetaData::Tests::Utils;

/** What a sparseness check found: how many keys it looked at, and one message per key that should not be there. */
struct FSparseCheck
{
	int32 NumKeys = 0;
	TArray<FString> Errors;
	TArray<FString> Keys;
};

/** How deep CheckGeneratedOperations follows members and subobjects before it stops. */
static constexpr int32 MaxCheckDepth = 32;

/** The field of InFieldsStruct whose node InID is InID, or null: a node InID only tells which property it names when compared with one. */
static const FProperty* FindFieldOfNode(const UStruct* InFieldsStruct, const FOverriddenPropertyNodeID& InID)
{
	if (InFieldsStruct == nullptr)
	{
		return nullptr;
	}
	for (TFieldIterator<FProperty> It(InFieldsStruct); It; ++It)
	{
		if (FOverriddenPropertyNodeID(*It) == InID)
		{
			return *It;
		}
	}
	return nullptr;
}

/**
 * Checks that every operation of one level of a component (an override set of
 * UE::EntityMetaData::Record::FComponentLevel, over the fields of its generated header or payload struct, which carry the
 * names of the properties they stand for) is an override the override system reports on the live object; adds an error to InOutCheck
 * for each operation that is not. A field overridden member by member is followed into the struct's members, or into the
 * subobject the field stands for. InFieldsStruct: the struct whose fields InNode's sub nodes are the operations of (the generated
 * header or payload struct, then the struct of the field followed).
 */
static void CheckGeneratedOperations(UObject& InObject, const UStruct& InObjectStruct, const UStruct* InFieldsStruct, const FOverriddenPropertyNode& InNode, const FString& InWhere, int32 InDepth, TArray<FPropertyVisitorInfo, TInlineAllocator<4>>& InOutPath, FSparseCheck& InOutCheck)
{
	if (InDepth > MaxCheckDepth)
	{
		return;
	}
	if (InOutPath.IsEmpty() && !UE::EntityMetaData::Tests::Utils::IsTrackedByOverrideSystem(InObject))
	{
		InOutCheck.Errors.Add(FString::Printf(TEXT("%s: '%s' is not tracked by the override system, so the writer records all of it"), *InWhere, *InObject.GetPathName()));
		return;
	}

	for (const FOverriddenPropertyNode& SubNode : InNode.GetSubPropertyNodes())
	{
		const EOverriddenPropertyOperation Operation = SubNode.GetOperation();
		if (Operation == EOverriddenPropertyOperation::None && SubNode.GetSubPropertyNodes().IsEmpty())
		{
			continue;
		}
		// The field's name is the path segment of the property it stands for ("Name", or "Name[Element]" for an element)
		const FProperty* Field = FindFieldOfNode(InFieldsStruct, SubNode.GetNodeID());
		if (Field == nullptr)
		{
			InOutCheck.Errors.Add(FString::Printf(TEXT("%s: an operation's node %s names no field of %s"), *InWhere, *SubNode.GetNodeID().ToDebugString(), InFieldsStruct != nullptr ? *InFieldsStruct->GetName() : TEXT("(no struct)")));
			continue;
		}
		const FStructProperty* StructField = CastField<FStructProperty>(Field);
		const UStruct* SubFieldsStruct = StructField != nullptr ? StructField->Struct.Get() : nullptr;
		const FEntityMetaDataRecordPathSegment Segment(Field->GetFName());
		FName Name = Segment.Field;
		FName Element = Segment.Element;
		if (InOutPath.IsEmpty() && InDepth == 0 && (Name == UE::EntityMetaData::Generated::GetUnrecordedSavedValuesFieldName() || Name == GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentHeader, SubObjects)))
		{
			// The header's own fields (FEntityMetaDataSavedComponentHeader), not properties of the component: its subobject entries are checked
			// through the payload, whose values at each subobject property path follow the subobject's own overrides below
			continue;
		}
		const FString KeyWhere = FString::Printf(TEXT("%s.%s"), *InWhere, *UE::EntityMetaData::Rules::GetVerseNameOfRecordKey(Name).ToString());
		const FProperty* Property = InObjectStruct.FindPropertyByName(Name);
		if (Property == nullptr)
		{
			InOutCheck.Errors.Add(FString::Printf(TEXT("%s: '%s' has an operation but %s has no such property"), *InWhere, *Name.ToString(), *InObjectStruct.GetName()));
			continue;
		}

		if (!Element.IsNone())
		{
			// An element of an array of subobjects, by name: its operations are the element's own
			const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property);
			const FObjectProperty* Inner = ArrayProperty != nullptr && InOutPath.IsEmpty() ? CastField<FObjectProperty>(ArrayProperty->Inner) : nullptr;
			UObject* ElementObject = nullptr;
			if (Inner != nullptr)
			{
				FScriptArrayHelper Helper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(&InObject));
				for (int32 Index = 0; Index < Helper.Num() && ElementObject == nullptr; ++Index)
				{
					UObject* Candidate = Inner->GetObjectPropertyValue(Helper.GetRawPtr(Index));
					ElementObject = Candidate != nullptr && Candidate->GetFName() == Element ? Candidate : nullptr;
				}
			}
			if (ElementObject == nullptr)
			{
				InOutCheck.Errors.Add(FString::Printf(TEXT("%s: '%s' names element '%s', which the array does not hold"), *InWhere, *Name.ToString(), *Element.ToString()));
				continue;
			}
			TArray<FPropertyVisitorInfo, TInlineAllocator<4>> ElementPath;
			CheckGeneratedOperations(*ElementObject, *ElementObject->GetClass(), SubFieldsStruct, SubNode, KeyWhere + TEXT("[") + Element.ToString() + TEXT("]"), InDepth + 1, ElementPath, InOutCheck);
			continue;
		}

		if (Operation == EOverriddenPropertyOperation::Modified && !SubNode.GetSubPropertyNodes().IsEmpty())
		{
			if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
			{
				InOutPath.Emplace(Property);
				CheckGeneratedOperations(InObject, *StructProperty->Struct, SubFieldsStruct, SubNode, KeyWhere, InDepth + 1, InOutPath, InOutCheck);
				InOutPath.Pop();
				continue;
			}
			if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property); ObjectProperty != nullptr && InOutPath.IsEmpty())
			{
				if (UObject* SubObject = ObjectProperty->GetObjectPropertyValue_InContainer(&InObject))
				{
					TArray<FPropertyVisitorInfo, TInlineAllocator<4>> SubObjectPath;
					CheckGeneratedOperations(*SubObject, *SubObject->GetClass(), SubFieldsStruct, SubNode, KeyWhere, InDepth + 1, SubObjectPath, InOutCheck);
				}
				else
				{
					InOutCheck.Errors.Add(FString::Printf(TEXT("%s: '%s' is overridden member by member but names no subobject"), *InWhere, *Name.ToString()));
				}
				continue;
			}
		}

		++InOutCheck.NumKeys;
		InOutCheck.Keys.Add(KeyWhere);
		InOutPath.Emplace(Property);
		if (FOverridableManager::Get().GetOverriddenPropertyOperation(&InObject, FPropertyVisitorPath(MakeArrayView(InOutPath.GetData(), InOutPath.Num()))) == EOverriddenPropertyOperation::None)
		{
			InOutCheck.Errors.Add(FString::Printf(TEXT("%s: '%s' is recorded but not overridden"), *InWhere, *UE::EntityMetaData::Rules::GetVerseNameOfRecordKey(Name).ToString()));
		}
		InOutPath.Pop();
	}
}

/** The slot-aligned materials the resolved record of the node InNode of InTree rebuilds to; one null per slot when the entity has no record. */
static void RebuildMaterials(const UObject& InMeshAsset, const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InNode, TArray<TObjectPtr<UMaterialInterface>>& OutMaterials)
{
	using namespace UE::EntityMetaData;

	const FMetaDataUseScope UseScope;
	const FEntityMetaDataComposedRecord* Record = Read::FindComposedRecord(InTree, InNode);
	if (Record != nullptr)
	{
		UE::EntityMetaData::Tests::Utils::BuildRecordMaterials(*Record, InMeshAsset, nullptr, OutMaterials);
		return;
	}
	OutMaterials.Reset();
	OutMaterials.SetNum(UE::SceneGraph::MeshMaterialSlots::GetNumSlots(InMeshAsset));
}

/** What a slot draws according to the rebuilt array: the rebuilt material, else the mesh asset's own, else the engine default. */
static UMaterialInterface* GetDrawnMaterial(const TArray<TObjectPtr<UMaterialInterface>>& InRebuilt, const UObject& InMeshAsset, int32 InSlotIndex)
{
	if (InRebuilt.IsValidIndex(InSlotIndex) && InRebuilt[InSlotIndex] != nullptr)
	{
		return InRebuilt[InSlotIndex];
	}
	UMaterialInterface* Own = UE::SceneGraph::MeshMaterialSlots::GetSlotMaterial(InMeshAsset, InSlotIndex);
	return Own != nullptr ? Own : UMaterial::GetDefaultMaterial(MD_Surface);
}

/** The live component's material wrapper for a slot, found by slot name, or null. */
static verse::material* FindSlotWrapper(const verse::mesh_component& InMesh, FName InSlotName)
{
	for (TFieldIterator<FObjectProperty> It(InMesh.GetClass()); It; ++It)
	{
		if (It->HasAnyPropertyFlags(CPF_Net) && It->PropertyClass != nullptr && It->PropertyClass->IsChildOf<verse::material>() && ::Verse::Names::UEPropToVerseFName(It->GetFName()) == InSlotName)
		{
			return Cast<verse::material>(It->GetObjectPropertyValue_InContainer(&InMesh));
		}
	}
	return nullptr;
}

/** The wrapper's parameter property the MID knows as InParameterName, or null. */
static const FProperty* FindWrapperParameter(const verse::material& InWrapper, FName InParameterName)
{
	for (TFieldIterator<FProperty> It(InWrapper.GetClass()); It; ++It)
	{
		const FName PublicName = verse::MaterialReflection::GetAccessorStoragePublicName(*It);
		if ((PublicName.IsNone() ? ::Verse::Names::UEPropToVerseFName(It->GetFName()) : PublicName) == InParameterName)
		{
			return *It;
		}
	}
	return nullptr;
}

/** The live component's material slot field named InSlotName (its Verse name), or null. */
static const FObjectProperty* FindSlotProperty(const verse::mesh_component& InMesh, FName InSlotName)
{
	for (TFieldIterator<FObjectProperty> It(InMesh.GetClass()); It; ++It)
	{
		if (It->HasAnyPropertyFlags(CPF_Net) && It->PropertyClass != nullptr && It->PropertyClass->IsChildOf<verse::material>() && ::Verse::Names::UEPropToVerseFName(It->GetFName()) == InSlotName)
		{
			return *It;
		}
	}
	return nullptr;
}

/**
 * Whether some inheritance level of InMesh (the component itself and its archetypes, up to but not including the class default object)
 * overrides the slot named InSlotName: the slot's field, or any property of the slot's material wrapper. With InParameterName set: whether
 * some level overrides that parameter of the slot's wrapper. Asked of the live objects, independently of the record.
 */
static bool IsSlotOverriddenBySomeLevel(const verse::mesh_component& InMesh, FName InSlotName, FName InParameterName = NAME_None)
{
	FOverridableManager& Overrides = FOverridableManager::Get();
	for (const UObject* Level = &InMesh; Level != nullptr && !Level->HasAnyFlags(RF_ClassDefaultObject); Level = Level->GetArchetype())
	{
		const verse::mesh_component* LevelMesh = Cast<verse::mesh_component>(Level);
		const FObjectProperty* SlotProperty = LevelMesh != nullptr ? FindSlotProperty(*LevelMesh, InSlotName) : nullptr;
		if (SlotProperty == nullptr)
		{
			continue;
		}
		const verse::material* Wrapper = Cast<verse::material>(SlotProperty->GetObjectPropertyValue_InContainer(LevelMesh));
		if (InParameterName.IsNone())
		{
			if (Overrides.GetOverriddenPropertyOperation(const_cast<verse::mesh_component*>(LevelMesh), FPropertyVisitorPath{ FPropertyVisitorInfo(SlotProperty) }) != EOverriddenPropertyOperation::None)
			{
				return true;
			}
			for (TFieldIterator<FProperty> It(Wrapper != nullptr ? Wrapper->GetClass() : nullptr); Wrapper != nullptr && It; ++It)
			{
				if (Overrides.GetOverriddenPropertyOperation(const_cast<verse::material*>(Wrapper), FPropertyVisitorPath{ FPropertyVisitorInfo(*It) }) != EOverriddenPropertyOperation::None)
				{
					return true;
				}
			}
		}
		else if (const FProperty* Parameter = Wrapper != nullptr ? FindWrapperParameter(*Wrapper, InParameterName) : nullptr)
		{
			if (Overrides.GetOverriddenPropertyOperation(const_cast<verse::material*>(Wrapper), FPropertyVisitorPath{ FPropertyVisitorInfo(Parameter) }) != EOverriddenPropertyOperation::None)
			{
				return true;
			}
		}
	}
	return false;
}

/**
 * Whether some slot wrapper of InMesh has a color or scalar parameter that no inheritance level of InMesh overrides
 * (IsSlotOverriddenBySomeLevel with the parameter's name): what the parameter default check of AssetDefaultsPropagate needs.
 */
static bool HasParameterNoLevelOverrides(const verse::mesh_component& InMesh)
{
	for (TFieldIterator<FObjectProperty> SlotIt(InMesh.GetClass()); SlotIt; ++SlotIt)
	{
		const bool bIsSlot = SlotIt->HasAnyPropertyFlags(CPF_Net) && SlotIt->PropertyClass != nullptr && SlotIt->PropertyClass->IsChildOf<verse::material>();
		const verse::material* Wrapper = bIsSlot ? Cast<verse::material>(SlotIt->GetObjectPropertyValue_InContainer(&InMesh)) : nullptr;
		for (TFieldIterator<FProperty> It(Wrapper != nullptr ? Wrapper->GetClass() : nullptr); Wrapper != nullptr && It; ++It)
		{
			const FStructProperty* StructParameter = CastField<FStructProperty>(*It);
			const bool bIsColor = StructParameter != nullptr && StructParameter->Struct->GetFName() == StaticStruct<verse::color>()->GetFName();
			if (!bIsColor && !It->IsA<FDoubleProperty>())
			{
				continue;
			}
			const FName PublicName = verse::MaterialReflection::GetAccessorStoragePublicName(*It);
			const FName ParameterName = PublicName.IsNone() ? ::Verse::Names::UEPropToVerseFName(It->GetFName()) : PublicName;
			if (!IsSlotOverriddenBySomeLevel(InMesh, ::Verse::Names::UEPropToVerseFName(SlotIt->GetFName()), ParameterName))
			{
				return true;
			}
		}
	}
	return false;
}

} // namespace UE::EntityMetaData::Tests::PrefabLevel

/**
 * A prefab's own override record lists only what the prefab overrode, relative to its generated classes' defaults.
 *
 * The level with no metadata base used to store a complete snapshot, which goes stale when an asset or class default
 * changes. The record is sparse there too, and this reads each prefab's own record -- not the resolved one -- and checks
 * every key against the override system on the prefab's template objects: each must be overridden there. A key that is
 * not is a snapshot of an inherited value, and an untracked template object (which the writer records whole) fails too.
 *
 * Only prefabs whose parent class has no prefab metadata are checked, and only their template entities that are not
 * nested prefab instances: class templates are composed with their parents', so elsewhere the stored value is no longer
 * the prefab's own. The prefabs are the truck prefab and the gym's prefabs, generated in the test's own folder (PrepareTruckPrefab,
 * PrepareGym), whichever this project has the plugins of.
 */
bool FEntityMetaDataGymReadersTestBase::CheckPrefabRecordIsSparse(const FGym& Gym)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::PrefabLevel;

	// Every prefab whose own record is checked. Derived prefabs are reported and skipped.
	TArray<FString> PrefabsUnderTest;
	if (!Gym.TruckPrefabPath.IsEmpty())
	{
		PrefabsUnderTest.Add(Gym.TruckPrefabPath);
	}
	// The material family's prefabs exist only where the gym's material cases are built
	const bool bMaterialCases = UE::EntityMetaData::Tests::Content::HasGymMaterialCasePlugins();
	for (const TCHAR* GymPrefabName : UE::EntityMetaData::Tests::Content::GymPrefabNames)
	{
		if (bMaterialCases || !UE::EntityMetaData::Tests::Content::IsGymMaterialPrefab(GymPrefabName))
		{
			PrefabsUnderTest.Add(UE::EntityMetaData::Tests::Content::GymPrefabPath(Gym.GymFolder, GymPrefabName));
		}
	}

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available", ClassMetaData);

	int32 NumRecords = 0;
	int32 NumKeys = 0;
	int32 NumPrefabsPresent = 0;
	for (const FString& PrefabPathString : PrefabsUnderTest)
	{
		const TCHAR* PrefabPath = *PrefabPathString;
		++NumPrefabsPresent;

		UEntityPrefab* Prefab = LoadObject<UEntityPrefab>(nullptr, PrefabPath);
		if (!TestNotNull(FString::Printf(TEXT("'%s' loads"), PrefabPath), Prefab) || !TestTrue(FString::Printf(TEXT("'%s' loads with a generated class"), PrefabPath), Prefab->GeneratedClass != nullptr))
		{
			continue;
		}

		const FEntityClassMetaData* Class = ClassMetaData->FindOrLoad(FTopLevelAssetPath(Prefab->GeneratedClass));
		if (!TestNotNull(FString::Printf(TEXT("'%s' has class metadata"), PrefabPath), Class))
		{
			continue;
		}
		if (ClassMetaData->FindOrLoad(Class->ParentClassPath) != nullptr)
		{
			AddInfo(FString::Printf(TEXT("'%s' derives from prefab '%s': its template values are composed with its parent's, not checked."), PrefabPath, *Class->ParentClassPath.ToString()));
			continue;
		}

		TArray<UE::EntityMetaData::FEntityMetaDataId> Indices;
		Class->Templates.ForEachEntityDepthFirst([&Indices](UE::EntityMetaData::FEntityMetaDataId StoreEntityId, int32 Depth) { Indices.Add(StoreEntityId); });
		for (const UE::EntityMetaData::FEntityMetaDataId StoreEntityId : Indices)
		{
			const FSoftObjectPath EntityPath = Class->Templates.GetEntityPath(StoreEntityId);
			verse::entity* Entity = Cast<verse::entity>(EntityPath.ResolveObject());
			if (Entity == nullptr)
			{
				AddWarning(FString::Printf(TEXT("'%s': template entity '%s' is not in memory."), PrefabPath, *EntityPath.ToString()));
				continue;
			}
			if (StoreEntityId != Indices[0] && GetPrefab(Entity->GetClass()) != nullptr)
			{
				AddInfo(FString::Printf(TEXT("'%s': '%s' is a nested prefab instance, composed with its own prefab's values, not checked."), PrefabPath, *Entity->GetName()));
				continue;
			}

			// The level's own component map, each component's operations checked against that component.
			const FEntityMetaDataSavedRecord* LevelRecord = Class->Templates.FindMetadata<FEntityMetaDataSavedRecord>(StoreEntityId);
			if (LevelRecord == nullptr || LevelRecord->ComponentsDelta.IsEmpty())
			{
				continue;
			}
			if (LevelRecord->Base == EEntityMetaDataRecordBase::Prefab)
			{
				AddInfo(FString::Printf(TEXT("'%s': '%s' has a metadata base, its record is relative to it, not checked."), PrefabPath, *Entity->GetName()));
				continue;
			}
			FEntityMetaDataSavedComponentLevelMap Map;
			TMap<FName, EOverriddenPropertyOperation> Operations;
			if (!TestTrue(FString::Printf(TEXT("'%s': the prefab-level record's components decode"), *EntityPath.ToString()), UE::EntityMetaData::Record::DecodeComponentsDelta(*LevelRecord, {}, Map, Operations)))
			{
				continue;
			}
			for (TNonNullPtr<verse::component> Component : Entity->GetComponents())
			{
				const FEntityMetaDataSavedComponentLevel* Entry = Map.Components.Find(Component->GetFName());
				if (!TestNotNull(FString::Printf(TEXT("'%s': the prefab-level record lists component '%s'"), *EntityPath.ToString(), *Component->GetName()), Entry))
				{
					continue;
				}
				const UE::EntityMetaData::FMetaDataUseScope UseScope;
				const UE::EntityMetaData::Record::FComponentLevel* Defaults = UE::EntityMetaData::Record::GetDefaultsLevel(*Component->GetClass());
				UE::EntityMetaData::Record::FComponentLevel Level;
				const UE::EntityMetaData::Record::FRecordTables Tables(LevelRecord->NameTable, LevelRecord->AssetPathTable);
				if (!TestTrue(FString::Printf(TEXT("'%s': the record's level of component '%s' resolves over its class defaults"), *EntityPath.ToString(), *Component->GetName()), Defaults != nullptr && UE::EntityMetaData::Record::DecodeComponentLevel(*Component->GetClass(), Entry->Header, Entry->Payload, *Defaults, LevelRecord->Decoded.ExportClasses.Get(FEntityMetaDataExportClasses()), Component->GetFName(), UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, Tables, Level)))
				{
					continue;
				}

				FSparseCheck Check;
				const FString Where = FString::Printf(TEXT("%s.%s"), *Entity->GetName(), *Component->GetName());
				TArray<FPropertyVisitorInfo, TInlineAllocator<4>> Path;
				CheckGeneratedOperations(*Component, *Component->GetClass(), FEntityMetaDataComponentHeader::StaticStruct(), Level.HeaderOverrides.GetRootOverriddenPropertyNode(), Where, 0, Path, Check);
				CheckGeneratedOperations(*Component, *Component->GetClass(), Level.Payload.GetScriptStruct(), Level.PayloadOverrides.GetRootOverriddenPropertyNode(), Where, 0, Path, Check);
				for (const FString& Error : Check.Errors)
				{
					AddError(FString::Printf(TEXT("'%s': %s"), PrefabPath, *Error));
				}
				if (Check.NumKeys > 0)
				{
					AddInfo(FString::Printf(TEXT("'%s' own record on %s: %d key(s): %s"), PrefabPath, *Where, Check.NumKeys, *FString::Join(Check.Keys, TEXT(", "))));
					++NumRecords;
				}
				NumKeys += Check.NumKeys;
			}
		}
	}

	AddInfo(FString::Printf(TEXT("Checked %d prefab-level records, %d keys, in %d prefabs present."), NumRecords, NumKeys, NumPrefabsPresent));
	if (NumPrefabsPresent == 0)
	{
		AddInfo(TEXT("Neither the truck prefab nor the gym can be made in this project. Nothing to check."));
	}
	else if (NumRecords == 0)
	{
		AddError(FString::Printf(TEXT("%d prefabs under test are present, yet no prefab-level record with keys was checked: every one was skipped or recorded nothing."), NumPrefabsPresent));
	}
	return true;
}

/**
 * An asset change reaches instances through the metadata with no resave of the map or the prefab.
 *
 * On the truck map generated in the test's own folder (PrepareTruckMap), its prefab's Tan wrapper reset to its default for MyColorParam
 * first (the content overrides every parameter of the wrappers it makes, as the editor does), for a prefab instance with a resolved record,
 * two edits are made in memory, on the assets only:
 *   - a mesh slot no inheritance level overrides is pointed at another material on the mesh asset;
 *   - a material parameter no level overrides gets a new default on its material.
 *
 * Expected, for the materials the metadata rebuilds for the instance from its record:
 *   - a slot without a material wrapper draws the new slot material and the new parameter value (no level stores a copy of them);
 *   - a slot with a material wrapper draws what the live component's wrapper holds after the edits. Why: a slot no level overrides holds
 *     its class defaults' wrapper value, which follows an asset change only once the Verse classes are regenerated, and the material
 *     instance takes every parameter from the wrapper, as the runtime's does; the edits regenerate no class.
 * Reported for information: what the live component says after the edits.
 *
 * The component class and mesh are taken from the metadata where a consumer would take them: the resolved record names
 * the component class, whose default object names the mesh. Before the map is opened, the test also reports whether that
 * class is in memory without loading the entity. The assets are restored afterwards.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataAssetDefaultsPropagateTest, UE_ENTITY_METADATA_MANUAL_TESTS ".PrefabLevel.AssetDefaultsPropagate", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataAssetDefaultsPropagateTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::PrefabLevel;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("PrefabLevelAssetDefaultsPropagate"));
	UE::EntityMetaData::Tests::Content::FTruckMapContent Truck;
	if (!UE::EntityMetaData::Tests::Content::PrepareTruckMap(*this, TestContent.GetPackagePath(), Truck))
	{
		return true;
	}
	const FString TruckPrefabPackage = Truck.Prefab->GetPackage()->GetName();

	// A material parameter no level overrides. The truck content enables the parameters of the prefab's Tan slot as the details panel's
	// Enable Parameters button does, which records every parameter of the new wrapper as overridden (UE::VerseAssetsEditor::NewVerseAsset
	// overrides all its properties), and Truck_Instance's own Tan wrapper is made the same way. Clearing the override of MyColorParam on
	// the prefab's Tan wrapper, as a reset to default does, keeps its value (the wrapper class's default: the content never sets it) and
	// leaves Truck_Instance2, which edits nothing in its Tan slot, with a parameter no level overrides.
	{
		verse::entity* Template = Truck.Prefab->GeneratedClass != nullptr ? Truck.Prefab->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
		verse::mesh_component* TemplateMesh = Template != nullptr ? FindMeshComponent(*Template) : nullptr;
		verse::material* TemplateTan = TemplateMesh != nullptr ? FindSlotWrapper(*TemplateMesh, "Tan") : nullptr;
		UTEST_NOT_NULL("The truck prefab's Tan slot wrapper", TemplateTan);
		const FProperty* ColorParameter = FindWrapperParameter(*TemplateTan, "MyColorParam");
		UTEST_NOT_NULL("The truck prefab's Tan slot wrapper has the parameter MyColorParam", ColorParameter);
		const FPropertyVisitorPath ColorParameterPath{ FPropertyVisitorInfo(ColorParameter) };
		FOverridableManager::Get().ClearOverriddenProperty(TemplateTan, ColorParameterPath);
		TestTrue(TEXT("MyColorParam is no longer overridden on the truck prefab's Tan wrapper"), UE::EntityMetaData::Tests::Utils::GetPropertyOverrideOperation(*TemplateTan, *ColorParameter) == EOverriddenPropertyOperation::None);
		UTEST_TRUE("The truck prefab saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Truck.Prefab));
	}

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available", ClassMetaData);

	// Before anything of the map is loaded: can the component class be found from the metadata alone?
	{
		const bool bMapLoaded = FindPackage(nullptr, *Truck.MapPackage) != nullptr;
		const bool bPrefabLoadedBefore = FindPackage(nullptr, *TruckPrefabPackage) != nullptr;
		const FEntityClassMetaData* PrefabClass = ClassMetaData->FindOrLoad(FTopLevelAssetPath(Truck.Prefab->GeneratedClass));
		const bool bPrefabLoadedAfter = FindPackage(nullptr, *TruckPrefabPackage) != nullptr;
		const FEntityMetaDataComposedRecord* PrefabRecord = PrefabClass != nullptr && PrefabClass->Templates.Num() > 0 ? PrefabClass->Templates.FindComposedRecord(FindFirstRoot(PrefabClass->Templates)) : nullptr;
		const FTopLevelAssetPath ComponentClassPath = PrefabRecord != nullptr ? UE::EntityMetaData::Tests::Utils::GetMeshComponentClassOfRecord(*PrefabRecord) : FTopLevelAssetPath();
		const UClass* ComponentClass = ComponentClassPath.IsValid() ? FindObject<UClass>(ComponentClassPath) : nullptr;
		AddInfo(FString::Printf(TEXT("Before opening the map (map package already in memory: %s; prefab package in memory before/after reading its metadata: %s/%s): the prefab's record names component class '%s', which FindObject %s."), bMapLoaded ? TEXT("yes") : TEXT("no"), bPrefabLoadedBefore ? TEXT("yes") : TEXT("no"), bPrefabLoadedAfter ? TEXT("yes") : TEXT("no"), *ComponentClassPath.ToString(), ComponentClass != nullptr ? TEXT("finds") : TEXT("does not find")));
	}

	FEditorFileUtils::LoadMap(Truck.MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor->GetEditorWorldContext().World();
	UTEST_NOT_NULL("The truck map loaded", World);
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The world has entity metadata", WorldMetaData);
	WorldMetaData->Refresh();
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	// The store's entities as nodes: the store does not change below (only the mesh asset and the materials do)
	const TUniquePtr<Read::FResolvedEntityTree> Tree = MakeBuiltTree(Store, ClassMetaData);

	// A prefab instance with a resolved record, whose class and mesh the record leads to: the first one with a material parameter no
	// level overrides (HasParameterNoLevelOverrides), which the parameter default check needs, else the first one.
	verse::mesh_component* InstanceMesh = nullptr;
	Read::FResolvedEntityId RecordNode;
	// The mesh component class the instance's composed record lists, read while the record is in use
	FTopLevelAssetPath ComposedMeshClass;
	bool bInstanceHasFreeParameter = false;
	for (TObjectIterator<verse::entity> It; It && !bInstanceHasFreeParameter; ++It)
	{
		// Entities of the map, in its package or in their own (one file per entity)
		if (It->GetTypedOuter<UWorld>() != World || It->IsTemplate() || GetPrefab(It->GetClass()) == nullptr)
		{
			continue;
		}
		verse::mesh_component* Mesh = FindMeshComponent(**It);
		const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = Mesh != nullptr ? Store.FindEntity(FSoftObjectPath(*It)) : UE::EntityMetaData::FEntityMetaDataId();
		const Read::FResolvedEntityId Node = Tree->FindByStoreEntity(StoreEntityId);
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const FEntityMetaDataComposedRecord* Record = Node.IsSet() ? Read::FindComposedRecord(*Tree, Node) : nullptr;
		if (Record != nullptr && Mesh != nullptr && Cast<UStaticMesh>(Mesh->GetUEAsset()) != nullptr)
		{
			const bool bHasFreeParameter = HasParameterNoLevelOverrides(*Mesh);
			if (InstanceMesh == nullptr || bHasFreeParameter)
			{
				InstanceMesh = Mesh;
				RecordNode = Node;
				ComposedMeshClass = UE::EntityMetaData::Tests::Utils::GetMeshComponentClassOfRecord(*Record);
				bInstanceHasFreeParameter = bHasFreeParameter;
			}
		}
	}
	if (InstanceMesh == nullptr)
	{
		AddError(TEXT("No prefab instance of the truck map has a resolved record and a static mesh."));
		return true;
	}
	const FString Where = InstanceMesh->GetEntity()->GetPathName();

	UTEST_TRUE(FString::Printf(TEXT("'%s': the composed record lists a mesh component"), *Where), ComposedMeshClass.IsValid());
	const UClass* ComponentClass = FindObject<UClass>(ComposedMeshClass);
	UTEST_NOT_NULL(FString::Printf(TEXT("'%s': the composed record names a component class in memory"), *Where), ComponentClass);
	TestEqual(FString::Printf(TEXT("'%s': the record's component class is the live component's"), *Where), GetPathNameSafe(ComponentClass), GetPathNameSafe(InstanceMesh->GetClass()));
	const verse::mesh_component* Defaults = Cast<verse::mesh_component>(ComponentClass->GetDefaultObject());
	UStaticMesh* MeshAsset = Defaults != nullptr ? Cast<UStaticMesh>(Defaults->GetUEAsset()) : nullptr;
	if (MeshAsset == nullptr)
	{
		AddInfo(TEXT("The component class's default object names no mesh; the live component's mesh is used instead."));
		MeshAsset = Cast<UStaticMesh>(InstanceMesh->GetUEAsset());
	}
	UTEST_NOT_NULL("The mesh asset is known", MeshAsset);

	// The slot no level overrides, and a parameter no level overrides on a slot's base material. A slot the component has a
	// field for is preferred: a slot name that is not a Verse identifier gets no field, so nothing can override it and the
	// live component draws the mesh's own material for it by construction.
	int32 FreeSlot = INDEX_NONE;
	bool bFreeSlotHasField = false;
	int32 OtherSlot = INDEX_NONE;
	int32 ParameterSlot = INDEX_NONE;
	UMaterial* ParameterMaterial = nullptr;
	UMaterialExpressionVectorParameter* VectorExpression = nullptr;
	UMaterialExpressionScalarParameter* ScalarExpression = nullptr;
	const TArray<FStaticMaterial>& StaticMaterials = MeshAsset->GetStaticMaterials();
	for (int32 Slot = 0; Slot < StaticMaterials.Num(); ++Slot)
	{
		const FName SlotName = StaticMaterials[Slot].MaterialSlotName;
		// Overridden by some level: the slot replaced, or some property of its material wrapper set, on the instance or a prefab level.
		const bool bSlotOverridden = IsSlotOverriddenBySomeLevel(*InstanceMesh, SlotName);
		const bool bHasField = FindSlotWrapper(*InstanceMesh, SlotName) != nullptr;
		AddInfo(FString::Printf(TEXT("'%s' slot %d '%s': asset material '%s', component field %s, overridden by some level: %s."), *Where, Slot, *SlotName.ToString(), *GetNameSafe(StaticMaterials[Slot].MaterialInterface), bHasField ? TEXT("yes") : TEXT("no"), bSlotOverridden ? TEXT("yes") : TEXT("no")));
		if (!bSlotOverridden && (FreeSlot == INDEX_NONE || (bHasField && !bFreeSlotHasField)))
		{
			FreeSlot = Slot;
			bFreeSlotHasField = bHasField;
		}

		TArray<TObjectPtr<UMaterialInterface>> Rebuilt;
		RebuildMaterials(*MeshAsset, *Tree, RecordNode, Rebuilt);
		UMaterialInterface* Drawn = GetDrawnMaterial(Rebuilt, *MeshAsset, Slot);
		UMaterial* Base = Drawn != nullptr ? Drawn->GetMaterial() : nullptr;
		if (ParameterMaterial == nullptr && Base != nullptr && Base != UMaterial::GetDefaultMaterial(MD_Surface))
		{
			for (UMaterialExpression* Expression : Base->GetPartial<FMaterialBuildData>().GetExpressions())
			{
				UMaterialExpressionVectorParameter* Vector = Cast<UMaterialExpressionVectorParameter>(Expression);
				UMaterialExpressionScalarParameter* Scalar = Cast<UMaterialExpressionScalarParameter>(Expression);
				const FName Name = Vector != nullptr ? Vector->ParameterName : Scalar != nullptr ? Scalar->ParameterName : NAME_None;
				if (!Name.IsNone() && !IsSlotOverriddenBySomeLevel(*InstanceMesh, SlotName, Name))
				{
					ParameterSlot = Slot;
					ParameterMaterial = Base;
					VectorExpression = Vector;
					ScalarExpression = Vector != nullptr ? nullptr : Scalar;
					break;
				}
			}
		}
	}
	for (int32 Slot = 0; Slot < StaticMaterials.Num(); ++Slot)
	{
		if (Slot != FreeSlot && StaticMaterials[Slot].MaterialInterface != nullptr && FreeSlot != INDEX_NONE && StaticMaterials[Slot].MaterialInterface != StaticMaterials[FreeSlot].MaterialInterface)
		{
			OtherSlot = Slot;
			break;
		}
	}
	UTEST_TRUE(FString::Printf(TEXT("'%s' has a slot no level overrides, and another slot with a different material"), *Where), FreeSlot != INDEX_NONE && OtherSlot != INDEX_NONE);

	const FName FreeSlotName = StaticMaterials[FreeSlot].MaterialSlotName;
	UMaterialInterface* const OriginalSlotMaterial = StaticMaterials[FreeSlot].MaterialInterface;
	UMaterialInterface* const NewSlotMaterial = StaticMaterials[OtherSlot].MaterialInterface;

	TArray<TObjectPtr<UMaterialInterface>> LiveBefore;
	InstanceMesh->GetUEMaterials(LiveBefore);
	verse::material* FreeSlotWrapper = FindSlotWrapper(*InstanceMesh, FreeSlotName);
	const UMaterialInterface* WrapperBefore = FreeSlotWrapper != nullptr ? FreeSlotWrapper->Get<UMaterialInterface>() : nullptr;

	bool bSlotRestored = false;
	ON_SCOPE_EXIT
	{
		if (!bSlotRestored)
		{
			MeshAsset->GetStaticMaterials()[FreeSlot].MaterialInterface = OriginalSlotMaterial;
			MeshAsset->PostEditChange();
		}
	};

	// The slot material, changed on the mesh asset only.
	MeshAsset->GetStaticMaterials()[FreeSlot].MaterialInterface = NewSlotMaterial;
	MeshAsset->PostEditChange();
	AddInfo(FString::Printf(TEXT("'%s': slot '%s' of '%s' changed on the asset from '%s' to '%s'."), *Where, *FreeSlotName.ToString(), *MeshAsset->GetName(), *GetNameSafe(OriginalSlotMaterial), *GetNameSafe(NewSlotMaterial)));

	TArray<TObjectPtr<UMaterialInterface>> Rebuilt;
	RebuildMaterials(*MeshAsset, *Tree, RecordNode, Rebuilt);
	if (FreeSlotWrapper != nullptr)
	{
		// The record holds every slot's wrapper value, the class defaults' for a slot no level overrides, which follow an asset
		// change once the Verse classes are regenerated: the slot draws what the live component's wrapper names, as the runtime does
		const UMaterialInterface* WrapperMaterial = FreeSlotWrapper->Get<UMaterialInterface>();
		TestEqual(FString::Printf(TEXT("'%s' slot '%s' draws what the live component's slot wrapper names"), *Where, *FreeSlotName.ToString()), GetPathNameSafe(GetDrawnMaterial(Rebuilt, *MeshAsset, FreeSlot)), GetPathNameSafe(WrapperMaterial));
		AddInfo(FString::Printf(TEXT("Slot '%s' draws '%s' after the asset edit (the asset now names '%s')."), *FreeSlotName.ToString(), *GetPathNameSafe(GetDrawnMaterial(Rebuilt, *MeshAsset, FreeSlot)), *GetPathNameSafe(NewSlotMaterial)));
	}
	else
	{
		TestEqual(FString::Printf(TEXT("'%s' slot '%s' draws the asset's new material with no resave"), *Where, *FreeSlotName.ToString()), GetPathNameSafe(GetDrawnMaterial(Rebuilt, *MeshAsset, FreeSlot)), GetPathNameSafe(NewSlotMaterial));
	}

	{
		TArray<TObjectPtr<UMaterialInterface>> LiveAfter;
		InstanceMesh->GetUEMaterials(LiveAfter);
		const UMaterialInterface* WrapperAfter = FreeSlotWrapper != nullptr ? FreeSlotWrapper->Get<UMaterialInterface>() : nullptr;
		AddInfo(FString::Printf(TEXT("Live component after the slot edit: material cache slot '%s' '%s' -> '%s', slot wrapper asset '%s' -> '%s'."), *FreeSlotName.ToString(), LiveBefore.IsValidIndex(FreeSlot) ? *GetPathNameSafe(LiveBefore[FreeSlot]) : TEXT("<none>"), LiveAfter.IsValidIndex(FreeSlot) ? *GetPathNameSafe(LiveAfter[FreeSlot]) : TEXT("<none>"), *GetPathNameSafe(WrapperBefore), *GetPathNameSafe(WrapperAfter)));
	}

	MeshAsset->GetStaticMaterials()[FreeSlot].MaterialInterface = OriginalSlotMaterial;
	MeshAsset->PostEditChange();
	bSlotRestored = true;

	// The parameter default, changed on the material only.
	if (ParameterMaterial == nullptr)
	{
		AddWarning(FString::Printf(TEXT("'%s': no slot's material has a scalar or vector parameter that no level overrides, so parameter defaults are not checked."), *Where));
		return true;
	}

	const FName ParameterSlotName = StaticMaterials[ParameterSlot].MaterialSlotName;
	const FName ParameterName = VectorExpression != nullptr ? VectorExpression->ParameterName : ScalarExpression->ParameterName; //-V595
	const FLinearColor OriginalVector = VectorExpression != nullptr ? VectorExpression->DefaultValue : FLinearColor::Black;
	const float OriginalScalar = ScalarExpression != nullptr ? ScalarExpression->DefaultValue : 0.f;
	const FLinearColor NewVector(OriginalVector.R < 0.5f ? OriginalVector.R + 0.35f : OriginalVector.R - 0.35f, OriginalVector.G < 0.5f ? OriginalVector.G + 0.25f : OriginalVector.G - 0.25f, OriginalVector.B, OriginalVector.A);
	const float NewScalar = OriginalScalar + 0.625f;

	verse::material* ParameterWrapper = FindSlotWrapper(*InstanceMesh, ParameterSlotName);
	const FProperty* WrapperParameter = ParameterWrapper != nullptr ? FindWrapperParameter(*ParameterWrapper, ParameterName) : nullptr;
	auto DescribeWrapperParameter = [&]() -> FString
	{
		FString Text = TEXT("<no such wrapper parameter>");
		if (const FStructProperty* StructParameter = CastField<FStructProperty>(WrapperParameter); StructParameter != nullptr && StructParameter->Struct->GetFName() == StaticStruct<verse::color>()->GetFName())
		{
			Text = verse::Colors::ToFLinearColor(*StructParameter->ContainerPtrToValuePtr<verse::color>(ParameterWrapper)).ToString();
		}
		else if (const FDoubleProperty* DoubleParameter = CastField<FDoubleProperty>(WrapperParameter))
		{
			Text = FString::SanitizeFloat(DoubleParameter->GetPropertyValue_InContainer(ParameterWrapper));
		}

		// What the live component draws for the slot, read back through the material.
		TArray<TObjectPtr<UMaterialInterface>> Live;
		InstanceMesh->GetUEMaterials(Live);
		UMaterialInterface* LiveDrawn = Live.IsValidIndex(ParameterSlot) ? Live[ParameterSlot].Get() : nullptr;
		FString Drawn = TEXT("<nothing>");
		if (LiveDrawn != nullptr && VectorExpression != nullptr)
		{
			FLinearColor Value;
			Drawn = LiveDrawn->GetVectorParameterValue(FHashedMaterialParameterInfo(ParameterName), Value) ? Value.ToString() : FString(TEXT("<no parameter>"));
		}
		else if (LiveDrawn != nullptr)
		{
			float Value = 0.f;
			Drawn = LiveDrawn->GetScalarParameterValue(FHashedMaterialParameterInfo(ParameterName), Value) ? FString::SanitizeFloat(Value) : FString(TEXT("<no parameter>"));
		}
		return FString::Printf(TEXT("wrapper %s, live material '%s' draws %s"), *Text, *GetNameSafe(LiveDrawn), *Drawn);
	};
	const FString WrapperParameterBefore = DescribeWrapperParameter();

	bool bParameterRestored = false;
	auto RestoreParameter = [&]()
	{
		if (VectorExpression != nullptr)
		{
			VectorExpression->DefaultValue = OriginalVector;
		}
		else
		{
			ScalarExpression->DefaultValue = OriginalScalar;
		}
		ParameterMaterial->UpdateCachedExpressionData();
	};
	ON_SCOPE_EXIT
	{
		if (!bParameterRestored)
		{
			RestoreParameter();
		}
	};

	if (VectorExpression != nullptr)
	{
		VectorExpression->DefaultValue = NewVector;
	}
	else
	{
		ScalarExpression->DefaultValue = NewScalar;
	}
	ParameterMaterial->UpdateCachedExpressionData();
	AddInfo(FString::Printf(TEXT("'%s': default of parameter '%s' on '%s' (slot '%s') changed on the material from %s to %s."), *Where, *ParameterName.ToString(), *ParameterMaterial->GetName(), *ParameterSlotName.ToString(), VectorExpression != nullptr ? *OriginalVector.ToString() : *FString::SanitizeFloat(OriginalScalar), VectorExpression != nullptr ? *NewVector.ToString() : *FString::SanitizeFloat(NewScalar)));

	RebuildMaterials(*MeshAsset, *Tree, RecordNode, Rebuilt);
	UMaterialInterface* Drawn = GetDrawnMaterial(Rebuilt, *MeshAsset, ParameterSlot);
	if (ParameterWrapper != nullptr && WrapperParameter != nullptr)
	{
		// The record's material instance takes every parameter from the slot's wrapper value, as the runtime's does
		// (verse::material::GetMaterialInterface): the parameter is the live wrapper's value, not the material's new default
		if (const FStructProperty* StructParameter = CastField<FStructProperty>(WrapperParameter); StructParameter != nullptr && VectorExpression != nullptr && StructParameter->Struct->GetFName() == StaticStruct<verse::color>()->GetFName())
		{
			// A color has no alpha: the runtime writes 1, or keeps the material's for content that asks for it (KEB_VerseColorReachesMIDOpaque)
			const UMaterialInstance* DrawnInstance = Cast<UMaterialInstance>(Drawn);
			const FLinearColor Expected = UE::EntityMetaData::Tests::Utils::GetVerseColorOnMaterial(verse::Colors::ToFLinearColor(*StructParameter->ContainerPtrToValuePtr<verse::color>(ParameterWrapper)), StructParameter, DrawnInstance != nullptr ? DrawnInstance->Parent.Get() : nullptr, ParameterName);
			FLinearColor Actual;
			UTEST_TRUE(FString::Printf(TEXT("'%s' draws a material with parameter '%s'"), *Where, *ParameterName.ToString()), Drawn->GetVectorParameterValue(FHashedMaterialParameterInfo(ParameterName), Actual));
			TestTrue(FString::Printf(TEXT("'%s' parameter '%s' is the live wrapper's value: expected %s, got %s"), *Where, *ParameterName.ToString(), *Expected.ToString(), *Actual.ToString()), Actual.Equals(Expected, KINDA_SMALL_NUMBER));
		}
		else if (const FDoubleProperty* DoubleParameter = CastField<FDoubleProperty>(WrapperParameter); DoubleParameter != nullptr && ScalarExpression != nullptr)
		{
			const double Expected = DoubleParameter->GetPropertyValue_InContainer(ParameterWrapper);
			float Actual = 0.f;
			UTEST_TRUE(FString::Printf(TEXT("'%s' draws a material with parameter '%s'"), *Where, *ParameterName.ToString()), Drawn->GetScalarParameterValue(FHashedMaterialParameterInfo(ParameterName), Actual));
			TestNearlyEqual(FString::Printf(TEXT("'%s' parameter '%s' is the live wrapper's value"), *Where, *ParameterName.ToString()), double(Actual), Expected, double(KINDA_SMALL_NUMBER));
		}
		else
		{
			AddWarning(FString::Printf(TEXT("'%s': the wrapper's parameter '%s' is neither a Verse color nor a double: not checked."), *Where, *ParameterName.ToString()));
		}
	}
	else if (VectorExpression != nullptr)
	{
		FLinearColor Actual;
		UTEST_TRUE(FString::Printf(TEXT("'%s' draws a material with parameter '%s'"), *Where, *ParameterName.ToString()), Drawn->GetVectorParameterValue(FHashedMaterialParameterInfo(ParameterName), Actual));
		TestTrue(FString::Printf(TEXT("'%s' parameter '%s' follows the material's new default with no resave: expected %s, got %s"), *Where, *ParameterName.ToString(), *NewVector.ToString(), *Actual.ToString()), Actual.Equals(NewVector, KINDA_SMALL_NUMBER));
	}
	else
	{
		float Actual = 0.f;
		UTEST_TRUE(FString::Printf(TEXT("'%s' draws a material with parameter '%s'"), *Where, *ParameterName.ToString()), Drawn->GetScalarParameterValue(FHashedMaterialParameterInfo(ParameterName), Actual));
		TestNearlyEqual(FString::Printf(TEXT("'%s' parameter '%s' follows the material's new default with no resave"), *Where, *ParameterName.ToString()), double(Actual), double(NewScalar), double(KINDA_SMALL_NUMBER));
	}
	AddInfo(FString::Printf(TEXT("Live component, parameter '%s': before the edit %s; after it %s."), *ParameterName.ToString(), *WrapperParameterBefore, *DescribeWrapperParameter()));

	RestoreParameter();
	bParameterRestored = true;
	return true;
}

namespace UE::EntityMetaData::Tests::PrefabEdit
{

/** Declared in this namespace so the test body's using-directive picks it up along with everything else here. */
namespace GymLookup = UE::EntityMetaData::Tests::GymLookup;


/** The base name of the child FlaggedCube of Prefab_FlaggedBase's template, which is also the child's base name on every instance. */
static const FName FlaggedCubeName(TEXT("FlaggedCube"));

/**
 * The child FlaggedCube of the gym's instance Case15_FlaggedPartial, an instance of the prefab Prefab_FlaggedBase, by base name. The
 * instance overrode one visualization property of FlaggedCube's mesh (TranslucencySortPriority 7) and inherits the rest (CastShadow off,
 * from Prefab_FlaggedBase).
 *
 * Addressed as a chain of base names from the store's root rather than as an object path, because the gym's names
 * carry a universally unique suffix that changes every time the content is rebuilt.
 */
static const FName PartialOverrideEntityPath[] = { FName(TEXT("Case15_FlaggedPartial")), FlaggedCubeName };

/** The mesh component of FlaggedCube in InPrefab's template, whose CastShadow flag this test changes; null when not found. */
static verse::mesh_component* FindFlaggedCubeMesh(UEntityPrefab& InPrefab)
{
	UClass* GeneratedClass = InPrefab.GeneratedClass.Get();
	if (GeneratedClass == nullptr)
	{
		return nullptr;
	}

	verse::entity* Template = GeneratedClass->GetDefaultObject<verse::entity>();
	if (Template == nullptr)
	{
		return nullptr;
	}

	verse::entity* Child = GymLookup::FindChildEntity(Template, FlaggedCubeName);
	if (Child == nullptr)
	{
		return nullptr;
	}

	for (TNonNullPtr<verse::component> Component : Child->GetComponents())
	{
		if (Component->GetClass()->IsChildOf(verse::mesh_component::StaticClass()))
		{
			return static_cast<verse::mesh_component*>(static_cast<verse::component*>(Component));
		}
	}

	return nullptr;
}

/**
 * Sets CastShadow of FlaggedCube's mesh in InOutPrefab's template to bInCastShadow and saves the prefab, which makes the new value visible to
 * readers.
 */
static bool SetCastShadowAndSave(bool bInCastShadow, UEntityPrefab& InOutPrefab)
{
	verse::mesh_component* Mesh = FindFlaggedCubeMesh(InOutPrefab);
	if (Mesh == nullptr)
	{
		return false;
	}

	Mesh->SetCastShadow(bInCastShadow);

	// The metadata section is written from the class default object's own export during the save, so mutating the template is enough;
	// the class metadata's package watcher drops the prefab's cached classes when the save ends
	return UE::EntityMetaData::Tests::Utils::SavePrefab(InOutPrefab);
}

} // namespace UE::EntityMetaData::Tests::PrefabEdit

/**
 * Editing a base prefab reaches instances that already overrode a different property of the same component, with no
 * resave of the map.
 *
 * This is the axis the structural gym does not cover. Every gym case is authored and saved in one pass, so a gym case can
 * only ever show that a snapshot resolves correctly; a gym case cannot show what happens when a prefab changes *after* the
 * map was written, which is the whole point of storing overrides rather than finished values.
 *
 * The case under test is the hard one: Case15_FlaggedPartial, the gym's instance of the prefab Prefab_FlaggedBase, whose child
 * FlaggedCube overrode TranslucencySortPriority (7) and left CastShadow alone (off, from the prefab), so FlaggedCube's stored payload
 * mentions one field and inherits fifteen. The prefab then turns CastShadow on, saving only the prefab. Expected: CastShadow on (the
 * inherited field follows the prefab) and TranslucencySortPriority still 7 (the overridden field does not). The prefab is then set back,
 * and CastShadow follows the prefab back to off.
 *
 * The gym is generated in the test's own folder (PrepareGym), so the edit stays there.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataPrefabEditPropagatesTest, UE_ENTITY_METADATA_MANUAL_TESTS ".PrefabEditPropagates", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataPrefabEditPropagatesTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::PrefabEdit;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("PrefabEditPropagates"));
	FString MapFilename;
	if (!UE::EntityMetaData::Tests::Content::PrepareGym(*this, TestContent.GetPackagePath(), MapFilename))
	{
		return true;
	}

	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);

	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("The gym map loaded", World);

	const UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available to resolve against", ClassMetaData);

	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = GymLookup::FindRecord(Store, PartialOverrideEntityPath);
	UTEST_TRUE("The partially overridden entity is in the metadata", StoreEntityId.IsSet());
	AddInfo(FString::Printf(TEXT("'%s' is '%s'."), *GymLookup::DescribeBaseNamePath(PartialOverrideEntityPath), *Store.GetEntityPath(StoreEntityId).ToString()));

	UEntityPrefab* Prefab = LoadObject<UEntityPrefab>(nullptr, *UE::EntityMetaData::Tests::Content::GymPrefabPath(TestContent.GetPackagePath(), TEXT("Prefab_FlaggedBase")));
	UTEST_NOT_NULL("The base prefab loaded", Prefab);

	// The instance's mesh values through its node of the world's resolved entity tree, flushed so that it is the store as it is now
	auto ReadMeshValues = [World, StoreEntityId](FEntityMetaDataMeshComponentValues& OutValues)
	{
		const Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
		return Tree != nullptr && UE::EntityMetaData::Tests::Utils::ResolveMeshValues(*Tree, Tree->FindByStoreEntity(StoreEntityId), OutValues);
	};

	// Before the edit: the prefab says false and the instance never touched this field, so it inherits false.
	FEntityMetaDataMeshComponentValues Before;
	UTEST_TRUE("The instance resolves a visualization fragment", ReadMeshValues(Before));
	UTEST_FALSE("Before the edit the instance inherits the prefab's CastShadow", Before.CastShadow);
	UTEST_EQUAL("Before the edit the instance keeps its own override", Before.TranslucencySortPriority, int64(7));

	UTEST_TRUE("The prefab's CastShadow was changed and the prefab saved", SetCastShadowAndSave(true, *Prefab));

	// Saving the prefab drops its class metadata, which is what tells the world store to fold its retained overrides
	// onto the new inherited values. Nothing resaved the map.
	FEntityMetaDataMeshComponentValues After;
	UTEST_TRUE("The instance still resolves a visualization fragment after the prefab changed", ReadMeshValues(After));
	UTEST_TRUE("The field the instance inherited follows the prefab's new value", After.CastShadow);
	UTEST_EQUAL("The field the instance overrode is not disturbed by the prefab edit", After.TranslucencySortPriority, int64(7));

	UTEST_TRUE("The prefab was restored", SetCastShadowAndSave(false, *Prefab));

	// And back again, to show the propagation is not one-way.
	FEntityMetaDataMeshComponentValues Restored;
	UTEST_TRUE("The instance resolves a visualization fragment after the prefab was restored", ReadMeshValues(Restored));
	UTEST_FALSE("The inherited field follows the prefab back", Restored.CastShadow);
	UTEST_EQUAL("The overridden field is still the instance's own", Restored.TranslucencySortPriority, int64(7));

	return true;
}

namespace UE::EntityMetaData::Tests::DerivedChainEdit
{

/** Declared in this namespace so the test body's using-directive picks it up along with everything else here. */
namespace GymLookup = UE::EntityMetaData::Tests::GymLookup;

/** The base name of the chain's surviving child, which every level of the chain and every instance shares. */
static const FName KeepMeName(TEXT("KeepMe"));

/**
 * The child KeepMe of Case19_ChainReAdd, by base name. The chain, in the gym: a prefab Prefab_ChainBase whose template has a child entity
 * KeepMe, a prefab Prefab_ChainDerived that derives from Prefab_ChainBase, a prefab Prefab_ChainReAdd that derives from
 * Prefab_ChainDerived, and Case19_ChainReAdd, an instance of Prefab_ChainReAdd placed in the gym map.
 *
 * 'KeepMe' is the one child that survives every level of the chain: Prefab_ChainBase authors KeepMe, Prefab_ChainDerived
 * leaves KeepMe alone, and Prefab_ChainReAdd changes nothing at all. Whatever the instance's KeepMe reports therefore came
 * through both intermediate levels (Prefab_ChainDerived and Prefab_ChainReAdd).
 *
 * Addressed as a chain of base names under the store's root rather than as an object path, because the gym's names
 * carry a universally unique suffix that changes every time the content is rebuilt.
 */
static const FName ChainReAddKeepMePath[] = { FName(TEXT("Case19_ChainReAdd")), KeepMeName };

/** Sort priority written onto the base prefab; any value the gym does not otherwise use will do. */
static constexpr int32 BaseSortPriority = 42;

/** The mesh component of the child of a prefab's template with this base name, or null. */
static verse::mesh_component* FindChildMesh(UEntityPrefab& InPrefab, FName InChildBaseName)
{
	UClass* GeneratedClass = InPrefab.GeneratedClass.Get();
	if (GeneratedClass == nullptr)
	{
		return nullptr;
	}

	// Fetched afresh rather than held: the class default object is the template instances resolve against, and a
	// compile anywhere in between would have replaced it.
	verse::entity* Template = GeneratedClass->GetDefaultObject<verse::entity>();
	if (Template == nullptr)
	{
		return nullptr;
	}

	verse::entity* Child = GymLookup::FindChildEntity(Template, InChildBaseName);
	if (Child == nullptr)
	{
		return nullptr;
	}

	for (TNonNullPtr<verse::component> Component : Child->GetComponents())
	{
		if (Component->GetClass()->IsChildOf(verse::mesh_component::StaticClass()))
		{
			return static_cast<verse::mesh_component*>(static_cast<verse::component*>(Component));
		}
	}

	return nullptr;
}

using UE::EntityMetaData::Tests::Utils::SavePrefab;

static bool SetCastShadowAndSave(FName InChildBaseName, bool bInCastShadow, UEntityPrefab& InOutPrefab)
{
	verse::mesh_component* Mesh = FindChildMesh(InOutPrefab, InChildBaseName);
	if (Mesh == nullptr)
	{
		return false;
	}

	Mesh->SetCastShadow(bInCastShadow);
	return SavePrefab(InOutPrefab);
}

static bool SetSortPriorityAndSave(FName InChildBaseName, int32 InSortPriority, UEntityPrefab& InOutPrefab)
{
	verse::mesh_component* Mesh = FindChildMesh(InOutPrefab, InChildBaseName);
	if (Mesh == nullptr)
	{
		return false;
	}

	Mesh->SetTranslucencySortPriority(InSortPriority);
	return SavePrefab(InOutPrefab);
}

/** The hash of a package's file, or empty when there is none. */
static FString HashOfPackageFile(const FString& InPackageName)
{
	FString Filename;
	return FPackageName::DoesPackageExist(InPackageName, &Filename) ? LexToString(FMD5Hash::HashFile(*Filename)) : FString();
}

} // namespace UE::EntityMetaData::Tests::DerivedChainEdit

/**
 * Editing a base prefab reaches instances of a prefab that derives from it through another prefab.
 *
 * A prefab's template store is folded against the template store of the prefab it derives from when the store is read, so a derived
 * prefab holds finished values that are only as current as the base prefab was at that moment. Dropping the classes of the saved package
 * alone would therefore leave every level derived from the saved prefab -- and every instance of those levels -- answering with what the
 * base used to say. PrefabEditPropagates covers base -> instance, where there is no level in between to go stale; this test covers
 * base -> derived -> derived -> instance (Prefab_ChainBase -> Prefab_ChainDerived -> Prefab_ChainReAdd -> Case19_ChainReAdd), which is
 * the first shape where the fold can be wrong.
 *
 * The middle level has to override something of its own, or there is nothing folded to be stale: with no entry for
 * 'KeepMe' the resolution simply falls through to the base and reads the base fresh. So the test authors the condition the test
 * needs -- Prefab_ChainDerived overrides one visualization property of KeepMe's mesh component (CastShadow), and the base then changes a
 * different one (TranslucencySortPriority). Both halves are asserted afterwards: the field the base changed must arrive, and the middle
 * level's override must not be disturbed by the base edit.
 *
 * The gym is generated in the test's own folder (PrepareGym), so the edits stay there. The map is never resaved: only the
 * prefabs' packages are, and the map's file is checked to be unchanged at the end.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataDerivedChainEditTest, UE_ENTITY_METADATA_MANUAL_TESTS ".BaseEditReachesDerivedChain", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataDerivedChainEditTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::DerivedChainEdit;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("BaseEditReachesDerivedChain"));
	FString MapFilename;
	if (!UE::EntityMetaData::Tests::Content::PrepareGym(*this, TestContent.GetPackagePath(), MapFilename))
	{
		return true;
	}
	const FString& Folder = TestContent.GetPackagePath();
	const FString GymMapPackage = UE::EntityMetaData::Tests::Content::GymPackage(Folder, UE::EntityMetaData::Tests::Content::GymMapName);
	const FString MapHashBefore = HashOfPackageFile(GymMapPackage);

	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);

	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("The gym map loaded", World);

	const UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available to resolve against", ClassMetaData);

	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = GymLookup::FindRecord(Store, ChainReAddKeepMePath);
	UTEST_TRUE("The child of the deepest chain instance is in the metadata", StoreEntityId.IsSet());
	AddInfo(FString::Printf(TEXT("'%s' is '%s'."), *GymLookup::DescribeBaseNamePath(ChainReAddKeepMePath), *Store.GetEntityPath(StoreEntityId).ToString()));

	UEntityPrefab* BasePrefab = LoadObject<UEntityPrefab>(nullptr, *UE::EntityMetaData::Tests::Content::GymPrefabPath(Folder, TEXT("Prefab_ChainBase")));
	UEntityPrefab* DerivedPrefab = LoadObject<UEntityPrefab>(nullptr, *UE::EntityMetaData::Tests::Content::GymPrefabPath(Folder, TEXT("Prefab_ChainDerived")));
	UTEST_NOT_NULL("The base of the chain loaded", BasePrefab);
	UTEST_NOT_NULL("The middle level of the chain loaded", DerivedPrefab);

	// The child's mesh values through its node of the world's resolved entity tree, flushed so that it is the store as it is now
	auto ReadMeshValues = [World, StoreEntityId](FEntityMetaDataMeshComponentValues& OutValues)
	{
		const Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
		return Tree != nullptr && UE::EntityMetaData::Tests::Utils::ResolveMeshValues(*Tree, Tree->FindByStoreEntity(StoreEntityId), OutValues);
	};

	// Nothing in the chain has touched either field yet, so the instance reports what the base authored.
	FEntityMetaDataMeshComponentValues Initial;
	UTEST_TRUE("The chain instance's child reads its mesh values", ReadMeshValues(Initial));
	const bool bInitialCastShadow = Initial.CastShadow != 0;
	const int32 InitialSortPriority = int32(Initial.TranslucencySortPriority);
	UTEST_NOT_EQUAL("The sort priority the base will be given is not already in place", InitialSortPriority, BaseSortPriority);

	// The middle level overrides one field, which is what gives it a payload of its own to fold over the base's
	// value. Without this there is nothing on that level for a stale fold to be stale about.
	UTEST_TRUE("The middle level overrode the child's shadow flag and was saved", SetCastShadowAndSave(KeepMeName, !bInitialCastShadow, *DerivedPrefab));

	FEntityMetaDataMeshComponentValues Overridden;
	UTEST_TRUE("The chain instance's child still reads its mesh values", ReadMeshValues(Overridden));
	UTEST_EQUAL("The middle level's override reaches the instance two derived levels down", Overridden.CastShadow != 0, !bInitialCastShadow);
	UTEST_EQUAL("The field the middle level did not touch is still the base's", int32(Overridden.TranslucencySortPriority), InitialSortPriority);

	// The edit under test. Only the base's package is saved, so anything still holding the middle level's folded
	// values has to notice that they were folded against what the base no longer says.
	UTEST_TRUE("The base's sort priority was changed and the base saved", SetSortPriorityAndSave(KeepMeName, BaseSortPriority, *BasePrefab));

	FEntityMetaDataMeshComponentValues After;
	UTEST_TRUE("The chain instance's child reads its mesh values after the base changed", ReadMeshValues(After));
	UTEST_EQUAL("The base's new value arrives through the level that derives from it", int32(After.TranslucencySortPriority), BaseSortPriority);
	UTEST_EQUAL("The middle level's own override is not disturbed by the base edit", After.CastShadow != 0, !bInitialCastShadow);

	// Both levels back the way they were: the instance then reads what it read before the edits.
	UTEST_TRUE("The base's sort priority was put back", SetSortPriorityAndSave(KeepMeName, InitialSortPriority, *BasePrefab));
	UTEST_TRUE("The middle level's override was taken back off", SetCastShadowAndSave(KeepMeName, bInitialCastShadow, *DerivedPrefab));
	UTEST_EQUAL("The map was not resaved", HashOfPackageFile(GymMapPackage), MapHashBefore);

	// Everything is back, so the instance reads what it read before any of this ran.
	FEntityMetaDataMeshComponentValues Restored;
	UTEST_TRUE("The chain instance's child reads its mesh values once both levels are back", ReadMeshValues(Restored));
	UTEST_EQUAL("The shadow flag is the base's again", Restored.CastShadow != 0, bInitialCastShadow);
	UTEST_EQUAL("The sort priority is back to the one read before the test", int32(Restored.TranslucencySortPriority), InitialSortPriority);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
