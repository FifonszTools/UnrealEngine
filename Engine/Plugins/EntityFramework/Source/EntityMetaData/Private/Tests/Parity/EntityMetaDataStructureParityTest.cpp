// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Editor.h"
#include "Engine/World.h"
#include "EntityClassMetaData.h"
#include "EntityMetaDataPackageScan.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "EntityMetaDataStore.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "SceneGraphUtil.h"
#include "ScopedTransaction.h"
#include "UObject/OverridableManager.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"
#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "Modules/ModuleManager.h"
#include "OverriddenObjectsExternalPackageHelpers.h"
#include "Entity.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/Record/EntityMetaDataRecordPath.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "HAL/IConsoleManager.h"
#include "UObject/Linker.h"
#include "UObject/UObjectHash.h"
#include "VerseVM/VVMNames.h"

namespace UE::EntityMetaData::Tests::ComponentStructure
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;
using UE::EntityMetaData::Tests::Utils::AddComponentNamed;
using UE::EntityMetaData::Tests::Utils::SavePrefab;
using UE::EntityMetaData::Tests::Utils::FindComponentNamed;

static const TCHAR* const MapName = TEXT("CMP_Map");
static const TCHAR* const OwnMeshName = TEXT("OwnMesh");
static const TCHAR* const OwnRotateName = TEXT("Own");
static const TCHAR* const KeyComponentName = TEXT("C");

/** The run's content folder (UE::EntityMetaData::Tests::FScopedTestContentFolder), set by the test for its duration. */
static FString GProbeFolder;

/** The object path of the base prefab, the truck prefab the test makes in its folder (MakeTruckPrefab), set by the test for its duration. */
static FString GBasePrefabPath;

static FString ProbeFolder()
{
	return GProbeFolder;
}

static FString PrefabPackage(const TCHAR* InKey)
{
	return ProbeFolder() / FString::Printf(TEXT("CMP_Prefab_%s"), InKey);
}

static FString MapPackage()
{
	return ProbeFolder() / MapName;
}

/** The map's instances: which prefab each is an instance of. */
static const TArray<TPair<const TCHAR*, const TCHAR*>>& InstanceSpecs()
{
	static const TArray<TPair<const TCHAR*, const TCHAR*>> Specs = {
		{ TEXT("CMP_I_Keep"), TEXT("P") },
		{ TEXT("CMP_I_Del"), TEXT("P") },
		{ TEXT("CMP_I_P2"), TEXT("P2") },
		{ TEXT("CMP_I_Save"), TEXT("P3") },
		{ TEXT("CMP_I_A"), TEXT("PA") },
		{ TEXT("CMP_I_QA"), TEXT("QA") },
		{ TEXT("CMP_I_P4"), TEXT("P4") },
	};
	return Specs;
}

static verse::entity* PrefabRootOf(const UEntityPrefab* InPrefab)
{
	return InPrefab != nullptr ? Cast<verse::entity>(InPrefab->GeneratedClass->GetDefaultObject()) : nullptr;
}

static UEntityPrefab* LoadPrefab(const TCHAR* InKey)
{
	const FString Package = PrefabPackage(InKey);
	return LoadObject<UEntityPrefab>(nullptr, *(Package + TEXT(".") + FPackageName::GetShortName(Package)));
}

static verse::entity* FindLevelChild(UWorld& InWorld, const TCHAR* InName)
{
	ALevelEntity* LevelActor = ALevelEntity::GetOrCreateLevelEntityActor(InWorld.PersistentLevel);
	if (LevelActor == nullptr)
	{
		return nullptr;
	}
	// Entity names get a unique suffix: matched by base name
	for (TNonNullPtr<verse::entity> Child : LevelActor->GetLevelEntity()->GetEntities())
	{
		if (UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Child->GetFName()) == FName(InName))
		{
			return Child.Get();
		}
	}
	return nullptr;
}

/** The base prefab's classes the cases use: its mesh class, another mesh class (the tests' SM_TestTruckAlt), its rotate_self class. */
struct FContent
{
	const UEntityPrefab* BasePrefab = nullptr;
	UClass* MeshClass = nullptr;
	UClass* OtherMeshClass = nullptr;
	UClass* RotateSelfClass = nullptr;

	bool Find()
	{
		BasePrefab = LoadObject<UEntityPrefab>(nullptr, *GBasePrefabPath);
		const verse::entity* BaseRoot = PrefabRootOf(BasePrefab);
		if (BaseRoot == nullptr)
		{
			return false;
		}
		for (TNonNullPtr<verse::component> Component : BaseRoot->GetComponents())
		{
			if (Component->GetClass()->GetName().Contains(TEXT("rotate_self")))
			{
				RotateSelfClass = Component->GetClass();
			}
			else if (Component->IsA<verse::mesh_component>())
			{
				MeshClass = Component->GetClass();
			}
		}
		if (MeshClass == nullptr)
		{
			return false;
		}
		OtherMeshClass = LoadObject<UClass>(nullptr, Content::Assets::TruckAltMeshClassPath);
		return OtherMeshClass != nullptr && RotateSelfClass != nullptr;
	}
};

/** An entity's components as "name class", sorted. */
static FString Describe(TArray<FString> InComponents)
{
	InComponents.Sort();
	return FString::Join(InComponents, TEXT(", "));
}

static FString ObserveLive(const verse::entity& InEntity)
{
	TArray<FString> Components;
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		Components.Add(FString::Printf(TEXT("%s %s"), *Component->GetFName().ToString(), *Component->GetClass()->GetName()));
	}
	return Describe(MoveTemp(Components));
}

static FString ObserveMetaData(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InEntity)
{
	using namespace UE::EntityMetaData;
	TArray<FString> Components;
	const UE::EntityMetaData::FMetaDataUseScope UseScope;
	if (const FEntityMetaDataComposedRecord* Record = UE::EntityMetaData::Read::FindComposedRecord(InTree, InEntity))
	{
		TArray<TPair<FName, FTopLevelAssetPath>> Classes;
		Read::GetComponentClasses(*Record, Classes);
		for (const TPair<FName, FTopLevelAssetPath>& Component : Classes)
		{
			Components.Add(FString::Printf(TEXT("%s %s"), *Component.Key.ToString(), *Component.Value.GetAssetName().ToString()));
		}
	}
	return Describe(MoveTemp(Components));
}

/** The components of one key type an entity keeps, as "name class"; the base of the expected loading results. */
static FString KeyTypeOf(const verse::entity& InEntity, const UClass* InKeyClass)
{
	TArray<FString> Components;
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		if (Component->GetComponentKeyType() == InKeyClass)
		{
			Components.Add(FString::Printf(TEXT("%s %s"), *Component->GetFName().ToString(), *Component->GetClass()->GetName()));
		}
	}
	return Describe(MoveTemp(Components));
}

/** InB's later edit of a key type: the components of that key type on InB's default object, as "name class". */
static FString BaseLaterOf(const UEntityPrefab* InB, const UClass* InKeyClass)
{
	const verse::entity* Root = PrefabRootOf(InB);
	return Root != nullptr ? KeyTypeOf(*Root, InKeyClass) : FString();
}

} // namespace UE::EntityMetaData::Tests::ComponentStructure

/**
 * Component structure after upstream changes, metadata against loading. Runs its steps Author, Mutate, Mutate2, Mutate3 and Check in one
 * session, the session reset between two steps as a new editor process would start
 * (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep: nothing of the probe in memory, so each step loads what the one before saved):
 * - Author: the prefabs B and B2 (derived from the base prefab, the truck prefab the test makes first) remove their mesh and rotate_self;
 *   the prefabs P (derived from B) and P3 (derived from B2) add a mesh of another mesh class (named OwnMesh) and a rotate_self (named Own);
 *   P2 and P4 derive P; PA (an entity root) is empty and QA derives PA, adding a component "C" of entity_metadata_test_key_component; the
 *   map holds the instances I_Keep and I_Del (of P), I_P2 (of P2), I_P4 (of P4), I_Save (of P3), I_A (of PA, adding "C" of
 *   entity_metadata_test_key_component) and I_QA (of QA);
 * - Mutate: B and B2 add a mesh of the base prefab's mesh class and a rotate_self back; PA takes "C" with
 *   entity_metadata_test_key_component_a, a subclass of the class of I_A's "C";
 * - Mutate2 (map loaded, so its instances went through the post-load dedup): I_Del deletes OwnMesh and Own; P2 deletes OwnMesh and Own on
 *   its default object; I_Save is edited elsewhere (its translation) and saved; P4 edits B's regained mesh (sort priority 7) on its
 *   default object, which holds that mesh before OwnMesh: the edited mesh keeps its place, so I_P4 still keeps OwnMesh;
 * - Mutate3: P3 deletes OwnMesh and Own;
 * - Check: reads the map's metadata without loading it, loads the map's package, compares each instance's components both ways.
 * Loading's results are pinned: one component per key type, the later in the array (KEB_OneComponentPerKeyTypeAfterLoad), duplicates on a
 * prefab's default object kept until an instance is initialized, so a derived level that removes the survivor gets the duplicate back; the
 * dedup is not saved, so a re-saved instance removes nothing; an instance's component paired with an inherited one of a subclass under its
 * name (IsA).
 *
 * Content lives in a folder of its own per run (FScopedTestContentFolder), deleted at the end.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComponentStructureTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ComponentStructure", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataComponentStructureTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::ComponentStructure;
	using namespace UE::EntityMetaData;
	// Its own, not the combination matrix's it also uses (one translation unit in a unity build)
	using UE::EntityMetaData::Tests::ComponentStructure::PrefabRootOf;

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ true, /*bVerseMaterialsWithoutRendering*/ false);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ComponentStructure"));
	TGuardValue<FString> ProbeFolderGuard(GProbeFolder, TestContent.GetPackagePath());
	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("EntityFrameworkTests"), TEXT("the component structure (its key component classes)")))
	{
		return true;
	}
	const UEntityPrefab* TruckPrefab = UE::EntityMetaData::Tests::Content::PrepareTruckPrefab(*this, TestContent.GetPackagePath());
	if (TruckPrefab == nullptr)
	{
		return true;
	}
	TGuardValue<FString> BasePrefabPathGuard(GBasePrefabPath, TruckPrefab->GetPathName());

	const auto RunStep = [&](const FString& Step) -> bool
	{
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		UTEST_NOT_NULL("Class metadata", ClassMetaData);
		FContent Content;
		UTEST_TRUE("Base prefab content found (mesh class, another mesh class, rotate_self class)", Content.Find());
		UClass* KeyBaseClass = UE::EntityMetaData::Tests::Utils::FindComponentTestSuiteClass(TEXT("entity_metadata_test_key_component"));
		UClass* KeyDerivedClass = UE::EntityMetaData::Tests::Utils::FindComponentTestSuiteClass(TEXT("entity_metadata_test_key_component_a"));
		UTEST_NOT_NULL("The entity metadata test key component class (ComponentTestSuite)", KeyBaseClass);
		UTEST_NOT_NULL("The entity metadata test key component subclass (ComponentTestSuite)", KeyDerivedClass);
		const FString MapFilename = FPackageName::LongPackageNameToFilename(MapPackage(), FPackageName::GetMapPackageExtension());
		const UClass* MeshKey = verse::component::GetComponentKeyType(TSubclassOf<verse::component>(Content.MeshClass));
		const UClass* RotateKey = verse::component::GetComponentKeyType(TSubclassOf<verse::component>(Content.RotateSelfClass));

		if (Step == TEXT("Author"))
		{
			TMap<FString, UEntityPrefab*> Prefabs;
			auto MakePrefab = [&](const TCHAR* Key, UClass* Parent) -> UEntityPrefab*
			{
				UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(Parent), FPackageName::GetShortName(PrefabPackage(Key)), PrefabPackage(Key));
				if (Prefab != nullptr)
				{
					Prefabs.Add(Key, Prefab);
				}
				return Prefab;
			};
			for (const TCHAR* BaseKey : { TEXT("B"), TEXT("B2") })
			{
				UEntityPrefab* B = MakePrefab(BaseKey, Content.BasePrefab->GeneratedClass);
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s created"), BaseKey), B);
				verse::entity* Root = PrefabRootOf(B);
				UTEST_TRUE(*FString::Printf(TEXT("%s removes its mesh"), BaseKey), UE::SceneGraphAPI::RemoveComponent(Root, FindComponent<verse::mesh_component>(*Root)));
				for (TNonNullPtr<verse::component> Component : Root->GetComponents())
				{
					if (Component->GetClass() == Content.RotateSelfClass)
					{
						UTEST_TRUE(*FString::Printf(TEXT("%s removes its rotate_self"), BaseKey), UE::SceneGraphAPI::RemoveComponent(Root, Component.Get()));
						break;
					}
				}
				UTEST_TRUE(*FString::Printf(TEXT("%s saved"), BaseKey), SavePrefab(*B));
			}
			for (const TPair<const TCHAR*, const TCHAR*>& Pair : { TPair<const TCHAR*, const TCHAR*>(TEXT("P"), TEXT("B")), TPair<const TCHAR*, const TCHAR*>(TEXT("P3"), TEXT("B2")) })
			{
				UEntityPrefab* P = MakePrefab(Pair.Key, Prefabs[Pair.Value]->GeneratedClass);
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s created"), Pair.Key), P);
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s adds OwnMesh"), Pair.Key), AddComponentNamed(Content.OtherMeshClass, OwnMeshName, *PrefabRootOf(P)));
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s adds Own"), Pair.Key), AddComponentNamed(Content.RotateSelfClass, OwnRotateName, *PrefabRootOf(P)));
				UTEST_TRUE(*FString::Printf(TEXT("%s saved"), Pair.Key), SavePrefab(*P));
			}
			UEntityPrefab* P2 = MakePrefab(TEXT("P2"), Prefabs[TEXT("P")]->GeneratedClass);
			UTEST_NOT_NULL("P2 created", P2);
			UTEST_TRUE("P2 saved", SavePrefab(*P2));
			UEntityPrefab* P4 = MakePrefab(TEXT("P4"), Prefabs[TEXT("P")]->GeneratedClass);
			UTEST_NOT_NULL("P4 created", P4);
			UTEST_TRUE("P4 saved", SavePrefab(*P4));
			UEntityPrefab* PA = MakePrefab(TEXT("PA"), verse::entity::StaticClass());
			UTEST_NOT_NULL("PA created", PA);
			UTEST_TRUE("PA saved", SavePrefab(*PA));
			UEntityPrefab* QA = MakePrefab(TEXT("QA"), PA->GeneratedClass);
			UTEST_NOT_NULL("QA created", QA);
			UTEST_NOT_NULL("QA adds C of the base key class", AddComponentNamed(KeyBaseClass, KeyComponentName, *PrefabRootOf(QA)));
			UTEST_TRUE("QA saved", SavePrefab(*QA));

			UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			UTEST_TRUE("Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, MapPackage()));
			World = GEditor->GetEditorWorldContext().World();
			verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
			for (const TPair<const TCHAR*, const TCHAR*>& Spec : InstanceSpecs())
			{
				verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefabs[Spec.Value]->GeneratedClass)).SetEntityName(Spec.Key));
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s placed"), Spec.Key), Instance);
			}
			UTEST_TRUE("Map saved (instances)", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ true));
			World = GEditor->GetEditorWorldContext().World();
			verse::entity* InstanceA = FindLevelChild(*World, TEXT("CMP_I_A"));
			UTEST_NOT_NULL("I_A found", InstanceA);
			UTEST_NOT_NULL("I_A adds C of the base key class", AddComponentNamed(KeyBaseClass, KeyComponentName, *InstanceA));
			UTEST_TRUE("Instances' edits saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ true));
			for (const TPair<const TCHAR*, const TCHAR*>& Spec : InstanceSpecs())
			{
				if (const verse::entity* Instance = FindLevelChild(*World, Spec.Key))
				{
					UE_LOGF(LogTemp, Display, "[ComponentStructure] author %ls: %ls", Spec.Key, *ObserveLive(*Instance));
				}
			}
			return true;
		}

		if (Step == TEXT("Mutate"))
		{
			for (const TCHAR* BaseKey : { TEXT("B"), TEXT("B2") })
			{
				UEntityPrefab* B = LoadPrefab(BaseKey);
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s loaded"), BaseKey), B);
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s adds a mesh back"), BaseKey), UE::SceneGraphAPI::CreateComponent(PrefabRootOf(B), TSubclassOf<verse::component>(Content.MeshClass)));
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s adds a rotate_self back"), BaseKey), UE::SceneGraphAPI::CreateComponent(PrefabRootOf(B), TSubclassOf<verse::component>(Content.RotateSelfClass)));
				UTEST_TRUE(*FString::Printf(TEXT("%s saved"), BaseKey), SavePrefab(*B));
				UE_LOGF(LogTemp, Display, "[ComponentStructure] mutate %ls: %ls", BaseKey, *ObserveLive(*PrefabRootOf(B)));
			}
			UEntityPrefab* PA = LoadPrefab(TEXT("PA"));
			UTEST_NOT_NULL("PA loaded", PA);
			UTEST_NOT_NULL("PA takes C with the subclass", AddComponentNamed(KeyDerivedClass, KeyComponentName, *PrefabRootOf(PA)));
			UTEST_TRUE("PA saved", SavePrefab(*PA));
			return true;
		}

		if (Step == TEXT("Mutate2"))
		{
			UWorld* World = UEditorLoadingAndSavingUtils::LoadMap(MapFilename);
			UTEST_NOT_NULL("Map loaded", World);
			verse::entity* Del = FindLevelChild(*World, TEXT("CMP_I_Del"));
			verse::entity* Save = FindLevelChild(*World, TEXT("CMP_I_Save"));
			UTEST_NOT_NULL("I_Del found", Del);
			UTEST_NOT_NULL("I_Del and I_Save found", Save);
			UE_LOGF(LogTemp, Display, "[ComponentStructure] mutate2 I_Del before: %ls", *ObserveLive(*Del));
			UE_LOGF(LogTemp, Display, "[ComponentStructure] mutate2 I_Save before: %ls", *ObserveLive(*Save));
			for (const TCHAR* Name : { OwnMeshName, OwnRotateName })
			{
				UTEST_TRUE(*FString::Printf(TEXT("I_Del deletes %s"), Name), UE::SceneGraphAPI::RemoveComponent(Del, FindComponentNamed(*Del, Name)));
			}
			SetLocalTranslation(FVector(0.0, 0.0, 40.0), *FindComponent<verse::transform_component>(*Save));
			UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveDirtyPackages(/*bSaveMapPackages*/ true, /*bSaveContentPackages*/ false));

			UEntityPrefab* P2 = LoadPrefab(TEXT("P2"));
			UTEST_NOT_NULL("P2 loaded", P2);
			UE_LOGF(LogTemp, Display, "[ComponentStructure] mutate2 P2's default object before: %ls", *ObserveLive(*PrefabRootOf(P2)));
			for (const TCHAR* Name : { OwnMeshName, OwnRotateName })
			{
				UTEST_TRUE(*FString::Printf(TEXT("P2 deletes %s"), Name), UE::SceneGraphAPI::RemoveComponent(PrefabRootOf(P2), FindComponentNamed(*PrefabRootOf(P2), Name)));
			}
			UTEST_TRUE("P2 saved", SavePrefab(*P2));
			UE_LOGF(LogTemp, Display, "[ComponentStructure] mutate2 I_Del after: %ls; P2 after: %ls", *ObserveLive(*Del), *ObserveLive(*PrefabRootOf(P2)));

			// P4's default object keeps both meshes (B's, regained, before P's OwnMesh): P4 edits B's, which keeps its place in the array
			// (RecordLoadingRules::PlaceInComponentOrder), so its instance still keeps OwnMesh, the later
			UEntityPrefab* P4 = LoadPrefab(TEXT("P4"));
			UTEST_NOT_NULL("P4 loaded", P4);
			verse::mesh_component* RegainedMesh = nullptr;
			for (TNonNullPtr<verse::component> Component : PrefabRootOf(P4)->GetComponents())
			{
				if (Component->GetClass() == Content.MeshClass)
				{
					RegainedMesh = Cast<verse::mesh_component>(Component.Get());
				}
			}
			UTEST_NOT_NULL("P4's default object holds B's regained mesh", RegainedMesh);
			SetInt64("TranslucencySortPriority", 7, *RegainedMesh);
			UTEST_TRUE("P4 saved", SavePrefab(*P4));
			UE_LOGF(LogTemp, Display, "[ComponentStructure] mutate2 P4 after: %ls", *ObserveLive(*PrefabRootOf(P4)));
			return true;
		}

		if (Step == TEXT("Mutate3"))
		{
			UEntityPrefab* P3 = LoadPrefab(TEXT("P3"));
			UTEST_NOT_NULL("P3 loaded", P3);
			for (const TCHAR* Name : { OwnMeshName, OwnRotateName })
			{
				UTEST_TRUE(*FString::Printf(TEXT("P3 deletes %s"), Name), UE::SceneGraphAPI::RemoveComponent(PrefabRootOf(P3), FindComponentNamed(*PrefabRootOf(P3), Name)));
			}
			UTEST_TRUE("P3 saved", SavePrefab(*P3));
			return true;
		}

		if (Step != TEXT("Check"))
		{
			AddError(FString::Printf(TEXT("Unknown step '%s' (Author, Mutate, Mutate2, Mutate3 or Check)."), *Step));
			return false;
		}

		// Two key classes sharing a name would be one key type to a comparison by name, two to the engine (it compares classes). Diagnostic
		// only: the shared names are logged, nothing is asserted
		{
			TMap<FName, TArray<const UClass*>> KeyClassesByName;
			for (TObjectIterator<UClass> It; It; ++It)
			{
				if (It->IsChildOf(verse::component::StaticClass()) && *It != verse::component::StaticClass() && !It->HasAnyClassFlags(CLASS_NewerVersionExists | CLASS_Abstract))
				{
					if (const UClass* Key = verse::component::GetComponentKeyType(TSubclassOf<verse::component>(*It)))
					{
						KeyClassesByName.FindOrAdd(Key->GetFName()).AddUnique(Key);
					}
				}
			}
			int32 NumShared = 0;
			for (const TPair<FName, TArray<const UClass*>>& Pair : KeyClassesByName)
			{
				if (Pair.Value.Num() > 1)
				{
					++NumShared;
					UE_LOGF(LogTemp, Display, "[ComponentStructure] key classes sharing the name %ls: %d", *Pair.Key.ToString(), Pair.Value.Num());
				}
			}
			UE_LOGF(LogTemp, Display, "[ComponentStructure] %d key classes loaded, %d names shared by more than one", KeyClassesByName.Num(), NumShared);
		}

		TMap<FString, FString> FromMetaData;
		{
			// Every store composed again: the levels' operations are checked against what compose decodes, also for the derived prefab
			// levels composed over a prefab level's shadowed components
			ClassMetaData->Reset();
			FScanOptions Options;
			Options.ClassProvider = ClassMetaData;
			FEntityMetaDataStore Store;
			FScanResult ScanResult;
			UTEST_TRUE("The map's metadata was read", ScanPackageMetaData(MapFilename, FName(*MapPackage()), Options, Store, &ScanResult));
			Compose::ComposeDirtyEntities(ClassMetaData, Store);
			{
				TMap<EOverriddenPropertyOperation, int32> NumByOperation;
				int32 NumCompared = UE::EntityMetaData::Tests::Utils::CompareLevelComponentOperations(*this, Store, ClassMetaData, TEXT("World"), NumByOperation);
				int32 NumShadowing = 0;
				ClassMetaData->ForEachCachedClass([this, ClassMetaData, &NumCompared, &NumByOperation, &NumShadowing](const FEntityClassMetaData& Class)
				{
					NumCompared += UE::EntityMetaData::Tests::Utils::CompareLevelComponentOperations(*this, Class.Templates, ClassMetaData, Class.ClassPath.ToString(), NumByOperation);
					Class.Templates.ForEachEntity([&Class, &NumShadowing](FEntityMetaDataId Id)
					{
						const FEntityMetaDataComposedRecord* Composed = Class.Templates.FindComposedRecord(Id);
						NumShadowing += Composed != nullptr && !Composed->ShadowedComponents.IsEmpty() ? 1 : 0;
					});
				});
				AddInfo(FString::Printf(TEXT("[ComponentStructure] level operations: %d records compared, %d prefab levels with shadowed components"), NumCompared, NumShadowing));
				TestTrue(TEXT("Level operations: records compared"), NumCompared > 0);
				TestTrue(TEXT("Level operations: prefab levels keep shadowed components, which the levels composed over them inherit"), NumShadowing > 0); //-V547
			}
			const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
			Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
			{
				const FString Name = UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Tree->GetName(Entity)).ToString();
				if (Name.StartsWith(TEXT("CMP_")))
				{
					const FString Observed = ObserveMetaData(*Tree, Entity);
					const FEntityMetaDataId StoreEntityId = Tree->GetStoreEntityId(Entity);
					const FString Issues = StoreEntityId.IsSet() ? LexToString(Store.GetEntityIssues(StoreEntityId)) : FString(TEXT("(no record)"));
					UE_LOGF(LogTemp, Display, "[ComponentStructure] metadata %ls: %ls; issues %ls", *Name, *Observed, *Issues);
					FromMetaData.Add(Name, Observed);
				}
			});
		}

		// Loaded as the editor opens a map, so that its entities are initialized: the post-load dedup (KEB_OneComponentPerKeyTypeAfterLoad)
		// runs at initialization
		UWorld* World = UEditorLoadingAndSavingUtils::LoadMap(MapFilename);
		UTEST_NOT_NULL("The map loads", World);
		const UEntityPrefab* B = LoadPrefab(TEXT("B"));
		const UEntityPrefab* B2 = LoadPrefab(TEXT("B2"));
		UTEST_NOT_NULL("B loads", B);
		UTEST_NOT_NULL("B and B2 load", B2);
		const FString OwnMesh = FString::Printf(TEXT("%s %s"), OwnMeshName, *Content.OtherMeshClass->GetName());
		const FString OwnRotate = FString::Printf(TEXT("%s %s"), OwnRotateName, *Content.RotateSelfClass->GetName());

		// What loading yields, per instance: its mesh and its rotate_self (or its "C")
		const TMap<FString, TPair<FString, FString>> Expected = {
			{ TEXT("CMP_I_Keep"), { OwnMesh, OwnRotate } },
			{ TEXT("CMP_I_Del"), { BaseLaterOf(B, MeshKey), BaseLaterOf(B, RotateKey) } },
			{ TEXT("CMP_I_P2"), { BaseLaterOf(B, MeshKey), BaseLaterOf(B, RotateKey) } },
			{ TEXT("CMP_I_Save"), { BaseLaterOf(B2, MeshKey), BaseLaterOf(B2, RotateKey) } },
			{ TEXT("CMP_I_P4"), { OwnMesh, OwnRotate } },
		};
		for (const TPair<const TCHAR*, const TCHAR*>& Spec : InstanceSpecs())
		{
			const FString Name = Spec.Key;
			const verse::entity* Loaded = FindLevelChild(*World, Spec.Key);
			if (!TestNotNull(*(Name + TEXT(": loads")), Loaded))
			{
				continue;
			}
			const FString FromLoading = ObserveLive(*Loaded);
			UE_LOGF(LogTemp, Display, "[ComponentStructure] loading %ls: %ls", *Name, *FromLoading);
			if (const TPair<FString, FString>* Pinned = Expected.Find(Name))
			{
				TestEqual(*(Name + TEXT(": Loading: its mesh (one per key type, KEB_OneComponentPerKeyTypeAfterLoad)")), KeyTypeOf(*Loaded, MeshKey), Pinned->Key);
				TestEqual(*(Name + TEXT(": Loading: its rotate_self (one per key type, KEB_OneComponentPerKeyTypeAfterLoad)")), KeyTypeOf(*Loaded, RotateKey), Pinned->Value);
			}
			else if (Name == TEXT("CMP_I_A"))
			{
				// The instance's "C" takes the prefab's "C" of a subclass as its archetype (paired by name and IsA): no rename, the instance's class
				TestEqual(*(Name + TEXT(": Loading: one C, the instance's class (IsA pairing)")), KeyTypeOf(*Loaded, KeyBaseClass), FString::Printf(TEXT("%s %s"), KeyComponentName, *KeyBaseClass->GetName()));
			}
			// The metadata has to agree with loading
			const FString* Observed = FromMetaData.Find(Name);
			if (TestNotNull(*(Name + TEXT(": metadata lists the instance")), Observed))
			{
				TestEqual(*(Name + TEXT(": metadata agrees with loading")), *Observed, FromLoading);
			}
		}
		return true;
	};

	// Each step starts as a new editor process would (ResetSessionForNextStep): every step after Author loads what the step before saved
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { ProbeFolder() },
		.ClassNameTokens = { TEXT("CMP_Prefab_") },
		.RescanPaths = { ProbeFolder() },
	};
	for (const TCHAR* Step : { TEXT("Author"), TEXT("Mutate"), TEXT("Mutate2"), TEXT("Mutate3"), TEXT("Check") })
	{
		const bool bStepPassed = RunStep(Step);
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("ComponentStructure after %s"), Step));
		if (!bStepPassed)
		{
			return false;
		}
	}
	return true;
}

/**
 * A prefab instance overridden whole reads the same components from metadata as loading creates, and the same mesh sort priority: after the
 * map is saved, and again after its prefab adds a component, removes one and modifies one and only the prefab is saved. Two ways to override
 * the instance whole:
 *   - RootReplace: its root override node is Replace, with no node for the Components array (FOverridableManager::RestoreOverrideOperation,
 *     what pasting an object copied while overridden whole, or loading one saved so, restores);
 *   - OverrideAll: FOverridableManager::OverrideAllObjectProperties (the details panel's override of every property), which overrides each
 *     property in turn: the root node stays Modified and the Components array gets a node of its own;
 *   - RootReplaceThenAdd: as RootReplace, then the tests' simple test component (VerseContent) added to I as the details panel's add component
 *     menu adds one, so the Components array gets a node of its own under the Replace root. The save consults the root first: the array is
 *     saved whole, as for RootReplace, and the metadata must read it so although the array has its own node.
 *
 * Per way: P is a prefab of a plain entity with a mesh (sort priority 1), a rotate_self and a child entity Whole_Kept; I, an instance of P
 * placed in a map, is overridden whole and the map saved. P then gets a flag component (the tests' entity_metadata_flag_component), loses its rotate_self,
 * its mesh's sort priority becomes 9, it loses its child Whole_Kept and gains a child Whole_Added; P is saved. Each time: the components (name
 * and class), the child entities and the sort priority of I from a fresh read of the map's files against I as the map loads. Measured:
 * loading takes I's components array as saved -- P's flag component is not created, I keeps its rotate_self -- while I's mesh values follow
 * P with RootReplace (sort priority 9) and stay I's own with OverrideAll (1); and it takes I's owned entities array as saved -- I keeps
 * Whole_Kept, which P lost, and has no Whole_Added (FEntityMetaDataRecordDecoded::bOwnedEntitiesWhole). RootReplaceThenAdd reads as
 * RootReplace, I also keeping the simple_test_component it added.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataEntityOverriddenWholeTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.EntityOverriddenWhole", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataEntityOverriddenWholeTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::ComponentStructure::ObserveLive;
	using UE::EntityMetaData::Tests::ComponentStructure::ObserveMetaData;
	using UE::EntityMetaData::Tests::Utils::SavePrefab;
	using UE::EntityMetaData::Tests::CombinationMatrix::SetInt64;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, UE::EntityMetaData::Tests::Utils::TestContentPlugin, TEXT("the whole-component overrides (the tests' rotate_self, flag and simple components)")))
	{
		return true;
	}
	UClass* RotateSelfClass = LoadObject<UClass>(nullptr, UE::EntityMetaData::Tests::Content::Assets::RotateSelfClassPath);
	UClass* FlagClass = LoadObject<UClass>(nullptr, UE::EntityMetaData::Tests::Content::Assets::FlagComponentClassPath);
	// The component RootReplaceThenAdd adds to I: a class neither P nor I otherwise holds
	UClass* AddedClass = LoadObject<UClass>(nullptr, UE::EntityMetaData::Tests::Content::Assets::SimpleTestComponentClassPath);
	UTEST_NOT_NULL("The rotate_self component class (VerseContent)", RotateSelfClass);
	UTEST_NOT_NULL("The flag component class (VerseContent)", FlagClass);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("EntityOverriddenWhole"));
	const FString Folder = TestContent.GetPackagePath();
	// RootReplace and RootReplaceThenAdd: after P's change, I keeps Whole_Kept, which P lost, with no record of it at any level; each of the
	// two reads of the map after P's change (the read of the map's files and the map's load) reports it not usable (RecordMissing): 2 per way
	AddExpectedMessagePlain(TEXT("is not usable: RecordMissing"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 4);
	const FProperty* ComponentsProperty = verse::entity::StaticClass()->FindPropertyByName(verse::entity::GetComponentsPropertyFName());
	UTEST_NOT_NULL("The entity's Components property", ComponentsProperty);

	enum class EWay : uint8 { RootReplace, OverrideAll, RootReplaceThenAdd };
	for (const EWay WayKind : { EWay::RootReplace, EWay::OverrideAll, EWay::RootReplaceThenAdd })
	{
		const bool bRootReplace = WayKind != EWay::OverrideAll;
		const TCHAR* Way = WayKind == EWay::RootReplace ? TEXT("RootReplace") : WayKind == EWay::OverrideAll ? TEXT("OverrideAll") : TEXT("RootReplaceThenAdd");
		// Part of prefab names, which must be Verse identifiers: the short form's "-" is not allowed
		const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8).Replace(TEXT("-"), TEXT("_"));

		// P: a mesh with sort priority 1 and a rotate_self
		const FString PName = FString::Printf(TEXT("Whole_P_%s_%s"), Way, *RunId);
		UEntityPrefab* P = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *PName, Folder / PName);
		if (!TestNotNull(*FString::Printf(TEXT("%s: P created"), Way), P) || !TestTrue(*FString::Printf(TEXT("%s: P created, with its generated class"), Way), P->GeneratedClass != nullptr))
		{
			continue;
		}
		auto PRoot = [P]() { return Cast<verse::entity>(P->GeneratedClass->GetDefaultObject()); };
		verse::mesh_component* PMesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(PRoot(), verse::mesh_component::StaticClass()));
		if (!TestNotNull(*FString::Printf(TEXT("%s: P's mesh"), Way), PMesh) || !TestNotNull(*FString::Printf(TEXT("%s: P's rotate_self"), Way), UE::SceneGraphAPI::CreateComponent(PRoot(), TSubclassOf<verse::component>(RotateSelfClass))))
		{
			continue;
		}
		SetInt64("TranslucencySortPriority", 1, *PMesh);
		verse::entity* PKept = UE::SceneGraphAPI::CreateEntity(PRoot(), verse::entity::StaticClass(), FName(TEXT("Whole_Kept")));
		if (!TestNotNull(*FString::Printf(TEXT("%s: P's child Whole_Kept"), Way), PKept))
		{
			continue;
		}
		UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(PKept);
		TestTrue(*FString::Printf(TEXT("%s: P saved"), Way), SavePrefab(*P));

		// I, overridden whole
		const FString MapPath = Folder / FString::Printf(TEXT("Whole_Map_%s_%s"), Way, *RunId);
		UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		TestTrue(*FString::Printf(TEXT("%s: empty map saved"), Way), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();
		verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
		verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(P->GeneratedClass)).SetEntityName(TEXT("Whole_I")));
		if (!TestNotNull(*FString::Printf(TEXT("%s: I placed"), Way), Instance))
		{
			continue;
		}
		const FSoftObjectPath InstancePath(Instance);
		if (bRootReplace)
		{
			FOverridableManager::Get().RestoreOverrideOperation(Instance, EOverriddenPropertyOperation::Replace, /*bNeedsSubobjectTemplateInstantiation*/ false);
		}
		else
		{
			FOverridableManager::Get().OverrideAllObjectProperties(Instance);
		}
		if (WayKind == EWay::RootReplaceThenAdd)
		{
			// A class neither I nor P holds, added as the details panel's add component menu adds one (UE::SceneGraphAPI::CreateComponent, in a
			// transaction)
			if (!TestNotNull(*FString::Printf(TEXT("%s: the simple_test_component class (VerseContent)"), Way), AddedClass))
			{
				continue;
			}
			bool bHadAddedClass = false;
			for (TNonNullPtr<verse::component> Component : Instance->GetComponents())
			{
				bHadAddedClass = bHadAddedClass || Component->IsA(AddedClass);
			}
			verse::component* Added = nullptr;
			if (!bHadAddedClass)
			{
				const FScopedTransaction Transaction(NSLOCTEXT("EntityMetaDataComponentStructureTest", "AddComponent", "Add component"));
				Added = UE::SceneGraphAPI::CreateComponent(Instance, TSubclassOf<verse::component>(AddedClass));
			}
			if (!TestTrue(*FString::Printf(TEXT("%s: a simple_test_component added to I, which had none"), Way), !bHadAddedClass && Added != nullptr))
			{
				continue;
			}
		}
		{
			const FOverriddenPropertySet* Overrides = FOverridableManager::Get().GetOverriddenProperties(Instance);
			const FOverriddenPropertyNode* ArrayNode = Overrides != nullptr ? Overrides->GetOverriddenPropertyNode(FOverriddenPropertyNodeID(ComponentsProperty)) : nullptr;
			const EOverriddenPropertyOperation RootOperation = Overrides != nullptr ? Overrides->GetRootOverriddenPropertyNode().GetOperation() : EOverriddenPropertyOperation::None;
			AddInfo(FString::Printf(TEXT("%s: I's root override node %s, Components array node %s"), Way, *UEnum::GetValueAsString(RootOperation), ArrayNode != nullptr ? *UEnum::GetValueAsString(ArrayNode->GetOperation()) : TEXT("none")));
			if (bRootReplace)
			{
				TestTrue(*FString::Printf(TEXT("%s: I's root override node is Replace"), Way), RootOperation == EOverriddenPropertyOperation::Replace);
			}
			if (WayKind == EWay::RootReplaceThenAdd)
			{
				TestNotNull(TEXT("RootReplaceThenAdd: I's Components array has a node of its own under the Replace root (the scenario)"), ArrayNode);
			}
			else if (!bRootReplace)
			{
				TestTrue(TEXT("OverrideAll: I's Components array node is Replace"), ArrayNode != nullptr && ArrayNode->GetOperation() == EOverriddenPropertyOperation::Replace);
			}
		}
		TestTrue(*FString::Printf(TEXT("%s: map saved"), Way), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		FString MapFilename;
		if (!TestTrue(*FString::Printf(TEXT("%s: the map is on disk"), Way), FPackageName::DoesPackageExist(MapPath, &MapFilename)))
		{
			continue;
		}

		// I from a fresh read of the map's files against I as the map loads
		// The base names of an entity's children, sorted
		auto JoinChildren = [](TArray<FString> InNames)
		{
			InNames.Sort();
			return FString::Join(InNames, TEXT(", "));
		};
		FString LoadedChildren;
		FString LoadedComponents;
		int64 LoadedSortPriority = -1;
		auto Compare = [this, ClassMetaData, &MapPath, &MapFilename, &InstancePath, Way, &JoinChildren, &LoadedChildren, &LoadedComponents, &LoadedSortPriority](const TCHAR* InWhen)
		{
			const FString When = FString::Printf(TEXT("%s, %s"), Way, InWhen);
			UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
			const verse::entity* Loaded = Cast<verse::entity>(InstancePath.ResolveObject());
			if (!TestNotNull(*FString::Printf(TEXT("%s: I loaded"), *When), Loaded))
			{
				return;
			}
			FEntityMetaDataStore Store;
			UE::EntityMetaData::Tests::Utils::ScanAndComposeMap(MapPath, ClassMetaData, Store);
			const FEntityMetaDataId Id = Store.FindEntity(InstancePath);
			if (!TestTrue(*FString::Printf(TEXT("%s: I is in the map's metadata"), *When), Id.IsSet()))
			{
				return;
			}
			const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
			const Read::FResolvedEntityId Resolved = Tree->FindByStoreEntity(Id);
			if (!TestTrue(*FString::Printf(TEXT("%s: I is in the metadata's resolved tree"), *When), Resolved.IsSet()))
			{
				return;
			}
			const FString Live = ObserveLive(*Loaded);
			const FString FromMetaData = ObserveMetaData(*Tree, Resolved);
			AddInfo(FString::Printf(TEXT("%s: loaded [%s], metadata [%s]"), *When, *Live, *FromMetaData));
			TestEqual(*FString::Printf(TEXT("%s: I's components from metadata are the loaded ones"), *When), FromMetaData, Live);
			LoadedComponents = Live;
			TArray<FString> LiveChildren;
			for (TNonNullPtr<verse::entity> Child : Loaded->GetEntities())
			{
				LiveChildren.Add(UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Child->GetFName()).ToString());
			}
			TArray<FString> MetaDataChildren;
			Tree->ForEachChild(Resolved, [&Tree, &MetaDataChildren](Read::FResolvedEntityId Child)
			{
				MetaDataChildren.Add(UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Tree->GetName(Child)).ToString());
			});
			LoadedChildren = JoinChildren(LiveChildren);
			// The records of I's children in the map's store, and what compose decided for them
			Store.ForEachChild(Id, [this, &Store, &When](FEntityMetaDataId Child)
			{
				const FEntityMetaDataSavedRecord* Saved = Store.FindMetadata<FEntityMetaDataSavedRecord>(Child);
				AddInfo(FString::Printf(TEXT("%s: child record '%s': issues %s, created at this level %d, base %d"), *When, *Store.GetRecord(Child).Name.ToString(), *LexToString(Store.GetEntityIssues(Child)), Saved != nullptr ? int32(Saved->bCreatedAtThisLevel) : -1, Saved != nullptr ? int32(Saved->Base) : -1));
			});
			AddInfo(FString::Printf(TEXT("%s: children loaded [%s], metadata [%s]"), *When, *LoadedChildren, *JoinChildren(MetaDataChildren)));
			TestEqual(*FString::Printf(TEXT("%s: I's child entities from metadata are the loaded ones"), *When), JoinChildren(MetaDataChildren), LoadedChildren);
			const verse::mesh_component* LiveMesh = UE::EntityMetaData::Tests::Utils::FindMeshComponent(*Loaded);
			FEntityMetaDataMeshComponentValues Values;
			const Read::FReadResult Read = Read::ReadComponentValues(*Tree, Resolved, Values);
			TestEqual(*FString::Printf(TEXT("%s: I has mesh values from metadata (%s) exactly when it has a mesh loaded"), *When, LexToString(Read.Status)), Read.HasOutput(), LiveMesh != nullptr);
			if (LiveMesh != nullptr && Read.HasOutput())
			{
				AddInfo(FString::Printf(TEXT("%s: sort priority loaded %lld, metadata %lld"), *When, LiveMesh->GetTranslucencySortPriority(), Values.TranslucencySortPriority));
				TestEqual(*FString::Printf(TEXT("%s: I's mesh sort priority from metadata is the loaded one"), *When), Values.TranslucencySortPriority, LiveMesh->GetTranslucencySortPriority());
			}
			LoadedSortPriority = LiveMesh != nullptr ? LiveMesh->GetTranslucencySortPriority() : -1;
		};
		Compare(TEXT("saved"));
		TestEqual(*FString::Printf(TEXT("%s, saved: loading creates P's child Whole_Kept under I"), Way), LoadedChildren, FString(TEXT("Whole_Kept")));
		TestEqual(*FString::Printf(TEXT("%s, saved: loading gives I's mesh the sort priority 1"), Way), LoadedSortPriority, int64(1));

		// P adds a flag component, removes its rotate_self, sets its mesh's sort priority to 9; only P is saved
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		verse::component* PRotate = nullptr;
		for (TNonNullPtr<verse::component> Component : PRoot()->GetComponents())
		{
			PRotate = Component->IsA(RotateSelfClass) ? Component.Get() : PRotate;
		}
		verse::mesh_component* PMeshNow = UE::EntityMetaData::Tests::Utils::FindMeshComponent(*PRoot());
		const bool bChanged = PRotate != nullptr && UE::SceneGraphAPI::RemoveComponent(PRoot(), PRotate) && UE::SceneGraphAPI::CreateComponent(PRoot(), TSubclassOf<verse::component>(FlagClass)) != nullptr && PMeshNow != nullptr;
		if (!TestTrue(*FString::Printf(TEXT("%s: P's rotate_self removed, a flag component added"), Way), bChanged))
		{
			continue;
		}
		verse::entity* PKeptNow = nullptr;
		for (TNonNullPtr<verse::entity> Child : PRoot()->GetEntities())
		{
			PKeptNow = UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Child->GetFName()) == FName(TEXT("Whole_Kept")) ? Child.Get() : PKeptNow;
		}
		const bool bChildrenChanged = PKeptNow != nullptr && UE::SceneGraphAPI::RemoveOwnedEntity(PRoot(), PKeptNow);
		UE::SceneGraphAPI::CreateEntity(PRoot(), verse::entity::StaticClass(), FName(TEXT("Whole_Added")));
		if (!TestTrue(*FString::Printf(TEXT("%s: P's child Whole_Kept removed"), Way), bChildrenChanged))
		{
			continue;
		}
		if (!TestNotNull(*FString::Printf(TEXT("%s: P's mesh"), Way), PMeshNow))
		{
			continue;
		}
		SetInt64("TranslucencySortPriority", 9, *PMeshNow);
		TestTrue(*FString::Printf(TEXT("%s: P saved again"), Way), SavePrefab(*P));
		Compare(TEXT("after P's change"));
		// What loading does, pinned: I's components as saved, its mesh values following P only with RootReplace
		TestFalse(*FString::Printf(TEXT("%s, after P's change: loading does not create P's flag component under I"), Way), LoadedComponents.Contains(FlagClass->GetName()));
		TestTrue(*FString::Printf(TEXT("%s, after P's change: loading keeps I's rotate_self"), Way), LoadedComponents.Contains(RotateSelfClass->GetName()));
		if (WayKind == EWay::RootReplaceThenAdd)
		{
			TestTrue(*FString::Printf(TEXT("%s, after P's change: loading keeps the simple_test_component I added"), Way), LoadedComponents.Contains(AddedClass->GetName()));
		}
		TestEqual(*FString::Printf(TEXT("%s, after P's change: loading gives I's mesh the sort priority %d"), Way, bRootReplace ? 9 : 1), LoadedSortPriority, int64(bRootReplace ? 9 : 1));
		TestEqual(*FString::Printf(TEXT("%s, after P's change: loading keeps I's child Whole_Kept and creates no Whole_Added"), Way), LoadedChildren, FString(TEXT("Whole_Kept")));
	}
	return true;
}

/**
 * The owned entities array saved whole at a prefab level, as loading reads it. A prefab WholeLvl_PT, a plain entity with a child Lvl_Kept; a
 * prefab WholeLvl_PG whose template holds GarageTruck, an instance of WholeLvl_PT overridden whole there (the two ways of
 * Parity.EntityOverriddenWhole: RootReplace and OverrideAll); a map holding Garage_1, an instance of WholeLvl_PG. WholeLvl_PT then loses
 * Lvl_Kept and gains Lvl_Added, and only WholeLvl_PT is saved. Every step runs as a new editor process would (ResetSessionForNextStep).
 * Garage_1.GarageTruck's child entities from a fresh read of the map's files against Garage_1.GarageTruck as the map loads, after the map is
 * saved and after WholeLvl_PT's change. The map moves Garage_1.GarageTruck.Lvl_Kept, so Lvl_Kept has a record of its own in the map: the
 * whole level decides for a child with its own record too (kept while WholeLvl_PG's template has it, whatever WholeLvl_PT has). WholeLvl_PG's
 * level record says it saved GarageTruck's owned entities whole.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataEntityOverriddenWholeAtPrefabLevelTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.EntityOverriddenWholeAtPrefabLevel", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataEntityOverriddenWholeAtPrefabLevelTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	UTEST_NOT_NULL("Class metadata", UEntityClassMetaData::Get());
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("EntityOverriddenWholeAtPrefabLevel"));
	const FString Folder = TestContent.GetPackagePath();
	// RootReplace: after WholeLvl_PT's change, GarageTruck in WholeLvl_PG's template keeps Lvl_Kept, which WholeLvl_PT lost, with no record of
	// it in WholeLvl_PG: it is reported not usable (RecordMissing) each time WholeLvl_PG's metadata is read, at WholeLvl_PT's save, at the
	// map's load, and when the test's folder is checked at its end (CheckPackageTablesUnder)
	AddExpectedMessagePlain(TEXT("is not usable: RecordMissing"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { Folder },
		.ClassNameTokens = { TEXT("WholeLvl_") },
		.RescanPaths = { Folder },
	};
	// The child of InParent whose name without its unique suffix is InBaseName, or null
	auto FindChildNamed = [](const verse::entity& InParent, const TCHAR* InBaseName) -> verse::entity*
	{
		verse::entity* Found = nullptr;
		for (TNonNullPtr<verse::entity> Child : InParent.GetEntities())
		{
			Found = BaseNameOf(Child->GetFName()) == FName(InBaseName) ? Child.Get() : Found;
		}
		return Found;
	};
	// The base names of the children, sorted
	auto JoinNames = [](TArray<FString> InNames)
	{
		InNames.Sort();
		return FString::Join(InNames, TEXT(", "));
	};

	for (const bool bRootReplace : { true, false })
	{
		const TCHAR* Way = bRootReplace ? TEXT("RootReplace") : TEXT("OverrideAll");
		const FString PTName = FString::Printf(TEXT("WholeLvl_PT_%s"), Way);
		const FString PGName = FString::Printf(TEXT("WholeLvl_PG_%s"), Way);
		const FString MapPath = Folder / FString::Printf(TEXT("WholeLvl_Map_%s"), Way);
		FTopLevelAssetPath PGClassPath;
		FSoftObjectPath GaragePath;
		FSoftObjectPath KeptPath;

		// Author: WholeLvl_PT with Lvl_Kept, WholeLvl_PG holding GarageTruck overridden whole, the map holding Garage_1
		{
			UEntityPrefab* PT = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *PTName, Folder / PTName);
			UTEST_NOT_NULL(*FString::Printf(TEXT("%s: WholeLvl_PT created"), Way), PT);
			UTEST_TRUE(*FString::Printf(TEXT("%s: WholeLvl_PT has its generated class"), Way), PT->GeneratedClass != nullptr);
			verse::entity* PTRoot = Cast<verse::entity>(PT->GeneratedClass->GetDefaultObject());
			const verse::entity* PTKept = UE::SceneGraphAPI::CreateEntity(PTRoot, verse::entity::StaticClass(), FName(TEXT("Lvl_Kept")));
			UTEST_NOT_NULL(*FString::Printf(TEXT("%s: WholeLvl_PT's child Lvl_Kept"), Way), PTKept);
			UTEST_TRUE(*FString::Printf(TEXT("%s: WholeLvl_PT saved"), Way), UE::EntityMetaData::Tests::Utils::SavePrefab(*PT));
			UEntityPrefab* PG = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *PGName, Folder / PGName);
			UTEST_NOT_NULL(*FString::Printf(TEXT("%s: WholeLvl_PG created"), Way), PG);
			UTEST_TRUE(*FString::Printf(TEXT("%s: WholeLvl_PG has its generated class"), Way), PG->GeneratedClass != nullptr);
			PGClassPath = FTopLevelAssetPath(PG->GeneratedClass.Get());
			verse::entity* PGRoot = Cast<verse::entity>(PG->GeneratedClass->GetDefaultObject());
			verse::entity* GarageTruck = UE::SceneGraphAPI::CreateEntity(PGRoot, PT->GeneratedClass.Get(), FName(TEXT("GarageTruck")));
			UTEST_NOT_NULL(*FString::Printf(TEXT("%s: GarageTruck in WholeLvl_PG's template"), Way), GarageTruck);
			if (bRootReplace)
			{
				FOverridableManager::Get().RestoreOverrideOperation(GarageTruck, EOverriddenPropertyOperation::Replace, /*bNeedsSubobjectTemplateInstantiation*/ false);
			}
			else
			{
				FOverridableManager::Get().OverrideAllObjectProperties(GarageTruck);
			}
			const FOverriddenPropertySet* Overrides = FOverridableManager::Get().GetOverriddenProperties(GarageTruck);
			AddInfo(FString::Printf(TEXT("%s: GarageTruck's root override node %s"), Way, Overrides != nullptr ? *UEnum::GetValueAsString(Overrides->GetRootOverriddenPropertyNode().GetOperation()) : TEXT("none")));
			UTEST_TRUE(*FString::Printf(TEXT("%s: WholeLvl_PG saved"), Way), UE::EntityMetaData::Tests::Utils::SavePrefab(*PG));
			UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			UTEST_TRUE(*FString::Printf(TEXT("%s: empty map saved"), Way), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
			World = GEditor->GetEditorWorldContext().World();
			verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
			verse::entity* Garage = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(PG->GeneratedClass)).SetEntityName(TEXT("Garage_1")));
			UTEST_NOT_NULL(*FString::Printf(TEXT("%s: Garage_1 placed"), Way), Garage);
			GaragePath = FSoftObjectPath(Garage);
			// Lvl_Kept moved in the map: a record of its own there
			verse::entity* PlacedTruck = FindChildNamed(*Garage, TEXT("GarageTruck"));
			verse::entity* PlacedKept = PlacedTruck != nullptr ? FindChildNamed(*PlacedTruck, TEXT("Lvl_Kept")) : nullptr;
			UTEST_NOT_NULL(*FString::Printf(TEXT("%s: Garage_1.GarageTruck.Lvl_Kept placed"), Way), PlacedKept);
			UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(PlacedKept)->SetLocalFTransform(FTransform(FVector(0.0, 0.0, 50.0)));
			KeptPath = FSoftObjectPath(PlacedKept);
			UTEST_TRUE(*FString::Printf(TEXT("%s: the map saved"), Way), UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bInSaveMapPackages*/ true));
		}

		FString MapFilename;
		UTEST_TRUE(*FString::Printf(TEXT("%s: the map is on disk"), Way), FPackageName::DoesPackageExist(MapPath, &MapFilename));
		FString LoadedChildren;
		FString MetaDataChildren;
		auto Compare = [this, Way, &Reset, &MapPath, &MapFilename, &GaragePath, &KeptPath, &PGClassPath, &FindChildNamed, &JoinNames, &LoadedChildren, &MetaDataChildren](const TCHAR* InWhen)
		{
			const FString When = FString::Printf(TEXT("%s, %s"), Way, InWhen);
			UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *When);
			UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
			FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
			const verse::entity* Garage = Cast<verse::entity>(GaragePath.ResolveObject());
			const verse::entity* LoadedTruck = Garage != nullptr ? FindChildNamed(*Garage, TEXT("GarageTruck")) : nullptr;
			if (!TestNotNull(*FString::Printf(TEXT("%s: Garage_1.GarageTruck loaded"), *When), LoadedTruck))
			{
				return;
			}
			TArray<FString> Live;
			for (TNonNullPtr<verse::entity> Child : LoadedTruck->GetEntities())
			{
				Live.Add(BaseNameOf(Child->GetFName()).ToString());
			}
			LoadedChildren = JoinNames(Live);

			FEntityMetaDataStore Store;
			UE::EntityMetaData::Tests::Utils::ScanAndComposeMap(MapPath, ClassMetaData, Store);
			const FEntityMetaDataId GarageId = Store.FindEntity(GaragePath);
			if (!TestTrue(*FString::Printf(TEXT("%s: Garage_1 is in the map's metadata"), *When), GarageId.IsSet()))
			{
				return;
			}
			TestTrue(*FString::Printf(TEXT("%s: Garage_1.GarageTruck.Lvl_Kept has a record of its own in the map"), *When), Store.FindEntity(KeptPath).IsSet());
			const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
			const Read::FResolvedEntityId Truck = UE::EntityMetaData::Tests::GymLookup::FindResolvedChild(*Tree, Tree->FindByStoreEntity(GarageId), FName(TEXT("GarageTruck")));
			if (!TestTrue(*FString::Printf(TEXT("%s: Garage_1.GarageTruck in the metadata's resolved tree"), *When), Truck.IsSet()))
			{
				return;
			}
			TArray<FString> FromMetaData;
			Tree->ForEachChild(Truck, [&Tree, &FromMetaData](Read::FResolvedEntityId Child)
			{
				FromMetaData.Add(BaseNameOf(Tree->GetName(Child)).ToString());
			});
			MetaDataChildren = JoinNames(FromMetaData);

			// What WholeLvl_PG's level saved for GarageTruck
			bool bLevelWhole = false;
			if (const FEntityClassMetaData* PGMetaData = ClassMetaData->FindOrLoad(PGClassPath))
			{
				PGMetaData->Templates.ForEachEntity([&PGMetaData, &bLevelWhole](FEntityMetaDataId Id)
				{
					const FEntityMetaDataSavedRecord* Saved = PGMetaData->Templates.FindMetadata<FEntityMetaDataSavedRecord>(Id);
					bLevelWhole |= BaseNameOf(PGMetaData->Templates.GetRecord(Id).Name) == FName(TEXT("GarageTruck")) && Saved != nullptr && Saved->Decoded.bOwnedEntitiesWhole;
				});
			}
			AddInfo(FString::Printf(TEXT("%s: GarageTruck's children loaded [%s], metadata [%s]; WholeLvl_PG's level saved its owned entities whole: %d"), *When, *LoadedChildren, *MetaDataChildren, int32(bLevelWhole)));
			TestTrue(*FString::Printf(TEXT("%s: WholeLvl_PG's level record of GarageTruck says its owned entities were saved whole"), *When), bLevelWhole);
			TestEqual(*FString::Printf(TEXT("%s: Garage_1.GarageTruck's child entities from metadata are the loaded ones"), *When), MetaDataChildren, LoadedChildren);
		};
		Compare(TEXT("saved"));
		TestEqual(*FString::Printf(TEXT("%s, saved: loading creates WholeLvl_PT's child Lvl_Kept under Garage_1.GarageTruck"), Way), LoadedChildren, FString(TEXT("Lvl_Kept")));

		// WholeLvl_PT loses Lvl_Kept and gains Lvl_Added; only WholeLvl_PT is saved
		{
			UEntityPrefab* PT = LoadObject<UEntityPrefab>(nullptr, *(Folder / PTName + TEXT(".") + PTName));
			UTEST_NOT_NULL(*FString::Printf(TEXT("%s: WholeLvl_PT loaded"), Way), PT);
			verse::entity* PTRoot = Cast<verse::entity>(PT->GeneratedClass->GetDefaultObject());
			verse::entity* Kept = FindChildNamed(*PTRoot, TEXT("Lvl_Kept"));
			UTEST_TRUE(*FString::Printf(TEXT("%s: WholeLvl_PT's Lvl_Kept removed"), Way), Kept != nullptr && UE::SceneGraphAPI::RemoveOwnedEntity(PTRoot, Kept));
			const verse::entity* PTAdded = UE::SceneGraphAPI::CreateEntity(PTRoot, verse::entity::StaticClass(), FName(TEXT("Lvl_Added")));
			UTEST_NOT_NULL(*FString::Printf(TEXT("%s: WholeLvl_PT's child Lvl_Added"), Way), PTAdded);
			UTEST_TRUE(*FString::Printf(TEXT("%s: WholeLvl_PT saved again"), Way), UE::EntityMetaData::Tests::Utils::SavePrefab(*PT));
		}
		Compare(TEXT("after WholeLvl_PT's change"));
		// What loading does, pinned: GarageTruck's array as WholeLvl_PG saved it, whatever WholeLvl_PT has now
		TestEqual(*FString::Printf(TEXT("%s, after WholeLvl_PT's change: loading keeps Lvl_Kept under Garage_1.GarageTruck and creates no Lvl_Added"), Way), LoadedChildren, FString(TEXT("Lvl_Kept")));
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("%s, end"), Way));
	}
	return true;
}

/**
 * An entity without an override set (FOverridableManager::Disable: as after a paste of text without override operations) reads the same
 * components from metadata as loading creates: after the map is saved, and again after its prefab adds a component and only the prefab is
 * saved.
 *
 * Why: the save writes such an entity without overridable serialization. Its Components array is then a plain property, written whole when
 * it is not Identical to the archetype's, and loading takes it as saved (RecordLoadingRules::IsComponentsArrayOverriddenWhole). The record
 * must say the same: whole, every component added.
 *
 * Cases, each with a prefab P (a plain entity) and I, an instance of P placed in a map, whose override set is removed before the map is
 * saved:
 *   - Mesh: P has a mesh, then gains a rotate_self;
 *   - Empty: P has no component, then gains a rotate_self (an empty array over an empty one is Identical: not written).
 * No case gains a mesh: the mesh's initialization then creates a transform_component on I that the metadata does not hold
 * (KEB_ComponentCreatesTransformOnInitialization, a known gap).
 * Each time: the components (name and class) of I from a fresh read of the map's files against I as the map loads. Only the agreement is
 * asserted; what loading gives is logged.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataEntityWithoutOverrideSetTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.EntityWithoutOverrideSet", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataEntityWithoutOverrideSetTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::ComponentStructure::ObserveLive;
	using UE::EntityMetaData::Tests::ComponentStructure::ObserveMetaData;
	using UE::EntityMetaData::Tests::Utils::SavePrefab;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, UE::EntityMetaData::Tests::Utils::TestContentPlugin, TEXT("the components array identical rule (the tests' rotate_self component)")))
	{
		return true;
	}
	UClass* RotateSelfClass = LoadObject<UClass>(nullptr, UE::EntityMetaData::Tests::Content::Assets::RotateSelfClassPath);
	UTEST_NOT_NULL("The rotate_self component class (VerseContent)", RotateSelfClass);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("EntityWithoutOverrideSet"));
	const FString Folder = TestContent.GetPackagePath();

	struct FCase
	{
		const TCHAR* Name;
		bool bStartsWithMesh;
		bool bWithoutOverrideSet;
	};
	const FCase Cases[] = {
		{ TEXT("Mesh"), true, true },
		{ TEXT("Empty"), false, true },
	};
	for (const FCase& TestCase : Cases)
	{
		const TCHAR* Case = TestCase.Name;
		// Part of prefab names, which must be Verse identifiers: the short form's "-" is not allowed
		const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8).Replace(TEXT("-"), TEXT("_"));

		// P: a mesh, or no component
		const FString PName = FString::Printf(TEXT("NoSet_P_%s_%s"), Case, *RunId);
		UEntityPrefab* P = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *PName, Folder / PName);
		if (!TestNotNull(*FString::Printf(TEXT("%s: P created"), Case), P) || !TestTrue(*FString::Printf(TEXT("%s: P created, with its generated class"), Case), P->GeneratedClass != nullptr))
		{
			continue;
		}
		auto PRoot = [P]() { return Cast<verse::entity>(P->GeneratedClass->GetDefaultObject()); };
		if (TestCase.bStartsWithMesh && !TestNotNull(*FString::Printf(TEXT("%s: P's mesh"), Case), UE::SceneGraphAPI::CreateComponent(PRoot(), verse::mesh_component::StaticClass())))
		{
			continue;
		}
		TestTrue(*FString::Printf(TEXT("%s: P saved"), Case), SavePrefab(*P));

		// I, without an override set
		const FString MapPath = Folder / FString::Printf(TEXT("NoSet_Map_%s_%s"), Case, *RunId);
		UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		TestTrue(*FString::Printf(TEXT("%s: empty map saved"), Case), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();
		verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
		verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(P->GeneratedClass)).SetEntityName(TEXT("NoSet_I")));
		if (!TestNotNull(*FString::Printf(TEXT("%s: I placed"), Case), Instance))
		{
			continue;
		}
		const FSoftObjectPath InstancePath(Instance);
		if (TestCase.bWithoutOverrideSet)
		{
			FOverridableManager::Get().Disable(Instance);
		}
		UTEST_EQUAL(*FString::Printf(TEXT("%s: I has an override set exactly when the case keeps it"), Case), FOverridableManager::Get().IsEnabled(Instance), !TestCase.bWithoutOverrideSet);
		AddInfo(FString::Printf(TEXT("%s: I's components before the save [%s]"), Case, *ObserveLive(*Instance)));
		TestTrue(*FString::Printf(TEXT("%s: map saved"), Case), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		if (const verse::entity* Saved = Cast<verse::entity>(InstancePath.ResolveObject()))
		{
			AddInfo(FString::Printf(TEXT("%s: I has an override set after the save: %d"), Case, int32(FOverridableManager::Get().IsEnabled(Saved))));
		}
		FString MapFilename;
		if (!TestTrue(*FString::Printf(TEXT("%s: the map is on disk"), Case), FPackageName::DoesPackageExist(MapPath, &MapFilename)))
		{
			continue;
		}

		// I from a fresh read of the map's files against I as the map loads
		auto Compare = [this, ClassMetaData, &MapPath, &MapFilename, &InstancePath, Case](const TCHAR* InWhen)
		{
			const FString When = FString::Printf(TEXT("%s, %s"), Case, InWhen);
			UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
			const verse::entity* Loaded = Cast<verse::entity>(InstancePath.ResolveObject());
			if (!TestNotNull(*FString::Printf(TEXT("%s: I loaded"), *When), Loaded))
			{
				return;
			}
			FEntityMetaDataStore Store;
			UE::EntityMetaData::Tests::Utils::ScanAndComposeMap(MapPath, ClassMetaData, Store);
			const FEntityMetaDataId Id = Store.FindEntity(InstancePath);
			if (!TestTrue(*FString::Printf(TEXT("%s: I is in the map's metadata"), *When), Id.IsSet()))
			{
				return;
			}
			const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
			const Read::FResolvedEntityId Resolved = Tree->FindByStoreEntity(Id);
			if (!TestTrue(*FString::Printf(TEXT("%s: I is in the metadata's resolved tree"), *When), Resolved.IsSet()))
			{
				return;
			}
			const FString Live = ObserveLive(*Loaded);
			const FString FromMetaData = ObserveMetaData(*Tree, Resolved);
			AddInfo(FString::Printf(TEXT("%s: loaded [%s], metadata [%s]; issues %s"), *When, *Live, *FromMetaData, *LexToString(Store.GetEntityIssues(Id))));
			TestEqual(*FString::Printf(TEXT("%s: I's components from metadata are the loaded ones"), *When), FromMetaData, Live);
		};
		Compare(TEXT("saved"));

		// P gains a component; only P is saved
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		const verse::component* Added = UE::SceneGraphAPI::CreateComponent(PRoot(), TSubclassOf<verse::component>(RotateSelfClass));
		if (!TestNotNull(*FString::Printf(TEXT("%s: P gained a component"), Case), Added))
		{
			continue;
		}
		TestTrue(*FString::Printf(TEXT("%s: P saved again"), Case), SavePrefab(*P));
		Compare(TEXT("after P gained a component"));
	}
	return true;
}

namespace UE::EntityMetaData::Tests::ChildStructure
{

static const TCHAR* const MapName = TEXT("CS_Map");

/** The prefabs: each is an entity root with children of its own (renamable: their archetype is the entity class default object). */
struct FPrefabSpec
{
	const TCHAR* Key;
	TArray<const TCHAR*> Children;
};

static const TArray<FPrefabSpec>& PrefabSpecs()
{
	static const TArray<FPrefabSpec> Specs = {
		{ TEXT("B"), { TEXT("Keep"), TEXT("Target") } },
		{ TEXT("P"), { TEXT("Keep"), TEXT("Target") } },
		{ TEXT("Q"), { TEXT("Keep"), TEXT("Target") } },
		{ TEXT("O"), { TEXT("Keep"), TEXT("Doomed") } },
		{ TEXT("R"), { TEXT("A"), TEXT("B"), TEXT("C") } },
		{ TEXT("S"), { TEXT("Keep"), TEXT("Target") } },
		{ TEXT("T"), { TEXT("Keep"), TEXT("Target") } },
		{ TEXT("U"), { TEXT("Keep"), TEXT("Target") } },
		{ TEXT("G"), { TEXT("Keep"), TEXT("Holder") } },
	};
	return Specs;
}

/** One instance on the map: which prefab, children inline or externalized, and what the instance did. */
struct FInstanceSpec
{
	FString Key;
	bool bExternal = false;
	FString Edit;

	FString Name() const
	{
		return FString::Printf(TEXT("CS_%s_%s_%s"), *Key, bExternal ? TEXT("Ext") : TEXT("Inline"), *Edit);
	}
};

static TArray<FInstanceSpec> InstanceSpecs()
{
	TArray<FInstanceSpec> Specs;
	for (bool bExternal : { false, true })
	{
		for (const TCHAR* Key : { TEXT("B"), TEXT("P"), TEXT("Q") })
		{
			Specs.Add({ Key, bExternal, TEXT("Remove") });
			Specs.Add({ Key, bExternal, TEXT("Edit") });
		}
		Specs.Add({ TEXT("O"), bExternal, TEXT("Edit") });
		// G instances remove a grandchild of the prefab (Holder's Deep): a removal below the instance's root
		Specs.Add({ TEXT("G"), bExternal, TEXT("RemoveDeep") });
		Specs.Add({ TEXT("R"), bExternal, TEXT("Order") });
	}
	// Instances of DS (derived from U, which stays where it is) and DSI (derived from S, renamed in Mutate), which removed their parent
	// prefab's Target at prefab level, children externalized (DS) or inline (DSI). The externalized layout is checked without the parent
	// prefab's rename
	Specs.Add({ TEXT("DS"), false, TEXT("None") });
	Specs.Add({ TEXT("DSI"), false, TEXT("None") });
	// Instances of the prefabs derived from T, which removed (DT externalized, DTI inline) or edited (ET externalized, ETI inline) T's
	// Target at prefab level, before T renames Target. Derived prefabs are not named after their parent: no package name is a prefix of
	// another's
	for (const TCHAR* Key : { TEXT("DT"), TEXT("DTI"), TEXT("ET"), TEXT("ETI") })
	{
		Specs.Add({ Key, false, TEXT("None") });
	}
	return Specs;
}

/** The run's content folder (UE::EntityMetaData::Tests::FScopedTestContentFolder), set by the test for its duration. */
static FString GProbeFolder;

static FString ProbeFolder()
{
	return GProbeFolder;
}

static FString PrefabPackage(const TCHAR* InKey)
{
	return ProbeFolder() / FString::Printf(TEXT("CS_Prefab_%s"), InKey);
}

static FString MapPackage()
{
	return ProbeFolder() / MapName;
}

static verse::entity* PrefabRootOf(const UEntityPrefab* InPrefab)
{
	return InPrefab != nullptr ? Cast<verse::entity>(InPrefab->GeneratedClass->GetDefaultObject()) : nullptr;
}

static UEntityPrefab* LoadPrefab(const TCHAR* InKey)
{
	const FString Package = PrefabPackage(InKey);
	return LoadObject<UEntityPrefab>(nullptr, *(Package + TEXT(".") + FPackageName::GetShortName(Package)));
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

static verse::entity* FindLevelChild(UWorld& InWorld, const FString& InBase)
{
	ALevelEntity* LevelActor = ALevelEntity::GetOrCreateLevelEntityActor(InWorld.PersistentLevel);
	return LevelActor != nullptr ? FindChildByBaseName(*LevelActor->GetLevelEntity(), *InBase) : nullptr;
}

using UE::EntityMetaData::Tests::Utils::SavePrefab;

/** One observation of an instance: its children's base names with each child's own children, sorted (membership), and the order as found. */
struct FObserved
{
	FString Members;
	FString Order;
};

static FObserved Describe(TArray<TPair<FString, TArray<FString>>> InChildren)
{
	FObserved Out;
	TArray<FString> InOrder;
	TArray<FString> Members;
	for (TPair<FString, TArray<FString>>& Child : InChildren)
	{
		InOrder.Add(Child.Key);
		Child.Value.Sort();
		Members.Add(FString::Printf(TEXT("%s{%s}"), *Child.Key, *FString::Join(Child.Value, TEXT(","))));
	}
	Members.Sort();
	Out.Members = FString::Join(Members, TEXT(" "));
	Out.Order = FString::Join(InOrder, TEXT(" "));
	return Out;
}

static FObserved ObserveLive(const verse::entity& InEntity)
{
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	TArray<TPair<FString, TArray<FString>>> Children;
	for (TNonNullPtr<verse::entity> Child : InEntity.GetEntities())
	{
		TArray<FString> Grand;
		for (TNonNullPtr<verse::entity> GrandChild : Child->GetEntities())
		{
			Grand.Add(BaseNameOf(GrandChild->GetFName()).ToString());
		}
		Children.Emplace(BaseNameOf(Child->GetFName()).ToString(), MoveTemp(Grand));
	}
	return Describe(MoveTemp(Children));
}

static FObserved ObserveMetaData(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InEntity)
{
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	TArray<TPair<FString, TArray<FString>>> Children;
	InTree.ForEachChild(InEntity, [&InTree, &Children](Read::FResolvedEntityId Child)
	{
		TArray<FString> Grand;
		InTree.ForEachChild(Child, [&InTree, &Grand](Read::FResolvedEntityId GrandChild)
		{
			Grand.Add(BaseNameOf(InTree.GetName(GrandChild)).ToString());
		});
		Children.Emplace(BaseNameOf(InTree.GetName(Child)).ToString(), MoveTemp(Grand));
	});
	return Describe(MoveTemp(Children));
}

/** What loading yields, pinned (measured by this probe). Empty: not pinned. */
static FString ExpectedLoading(const FInstanceSpec& InSpec)
{
	if (InSpec.Key == TEXT("B"))
	{
		// KEB_InheritedChildNeedsTemplateChild / KEB_ChildRemovalLostOnBaseRename, both layouts: B renamed Target to Renamed, so the
		// instances' removal of Target and their edits recorded against the old name are lost
		return TEXT("Keep{} Renamed{}");
	}
	if (InSpec.Key == TEXT("P") || InSpec.Key == TEXT("Q"))
	{
		if (InSpec.Edit == TEXT("Edit"))
		{
			return TEXT("Keep{} Target{InstanceGrandChild}");
		}
		// Inline removals are hard references (follow the prefab's redirector); externalized ones are the placeholder's soft path, which
		// loading resolves without following the redirector: the removal is lost (KEB_ExternalChildRemovalLostOnPrefabRename)
		return InSpec.bExternal ? TEXT("Keep{} Target{}") : TEXT("Keep{}");
	}
	if (InSpec.Key == TEXT("O"))
	{
		return TEXT("Keep{}");
	}
	if (InSpec.Key == TEXT("G"))
	{
		// The removal of a prefab's grandchild holds, inline (a removal of Holder's) and externalized (Holder's removal placeholder, whose
		// archetype path names the grandchild below Holder)
		return TEXT("Holder{} Keep{}");
	}
	if (InSpec.Key == TEXT("R"))
	{
		return TEXT("A{} C{} H{} X{} Y{}");
	}
	if (InSpec.Key == TEXT("DSI") || InSpec.Key == TEXT("DS"))
	{
		// An inline prefab-level removal is a hard reference: it follows the renamed parent prefab's redirector; an externalized one is the
		// placeholder's archetype path, which still resolves (the parent was not moved)
		return TEXT("Keep{}");
	}
	if (InSpec.Key == TEXT("DT") || InSpec.Key == TEXT("DTI") || InSpec.Key == TEXT("ET") || InSpec.Key == TEXT("ETI"))
	{
		// KEB_InheritedChildNeedsTemplateChild / KEB_ChildRemovalLostOnBaseRename at prefab level, both layouts: T renamed Target to Renamed,
		// so the derived prefabs' removal of Target and their edits recorded against the old name are lost
		return TEXT("Keep{} Renamed{}");
	}
	return FString();
}

} // namespace UE::EntityMetaData::Tests::ChildStructure

/**
 * Child entity structure after upstream changes, metadata against loading, children inline and externalized. Runs its steps Author, Mutate
 * and Check in one session in VersePrototypes, the session reset between two steps as a new editor process would start
 * (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep: nothing of the probe in memory, so each step loads what the one before saved):
 * - Author makes the prefabs B, P, Q, O, R, S, T, U and G (entity roots with children of their own: two children Keep and Target, except
 *   O with Keep and Doomed, R with A, B and C, and G with Keep and Holder, Holder having a child Deep) and, for each prefab, instances with
 *   children inline and externalized:
 *   B, P, Q instances remove Target or edit it (a grandchild added under it); O instances edit Doomed; R instances remove B and add Y then X;
 *   G instances remove Holder's Deep, a grandchild of the prefab (externalized: Holder saves its owned entities in their own packages too);
 * - Author also makes DS (derived from U, children externalized) and DSI (derived from S, children inline), which remove their
 *   parent's Target at prefab level, and DT / DTI (removal) and ET / ETI (a grandchild added under Target) derived from T the same way, with an
 *   instance each; T renames Target in Mutate (KEB_InheritedChildNeedsTemplateChild / KEB_ChildRemovalLostOnBaseRename at prefab level);
 * - Mutate (after the reset): B and T rename Target to Renamed; P and S are renamed and Q moved in the content browser (redirectors left); O
 *   deletes Doomed; R adds H; only the prefabs and redirectors are saved;
 * - Check (after the reset): reads the map's metadata without loading it, loads the map's package, and compares each instance's children
 *   (with their own children) both ways.
 * Loading's results are pinned (ExpectedLoading); the metadata must agree in membership. Child order is logged, not compared.
 *
 * Content lives in a folder of its own per run (FScopedTestContentFolder), deleted at the end.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataChildStructureTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ChildStructure", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataChildStructureTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::ChildStructure;
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ true, /*bVerseMaterialsWithoutRendering*/ false);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ChildStructure"));
	TGuardValue<FString> ProbeFolderGuard(GProbeFolder, TestContent.GetPackagePath());
	// Mutate renames P and S and moves Q: each rename leaves the old package empty, which the asset registry marks deleted
	// (FAssetRegistryModule::AssetRenamed), and the save of the redirector the rename leaves there writes its file. When the directory watcher
	// reports such a file, the registry reports it modified on disk after its package was marked deleted; when the watcher reports it is not
	// up to the test, so any number is accepted
	AddExpectedMessagePlain(TEXT("package was marked as deleted in editor, but has been modified on disk"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	const auto RunStep = [&](const FString& Step) -> bool
	{
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		UTEST_NOT_NULL("Class metadata", ClassMetaData);
		const FString MapFilename = FPackageName::LongPackageNameToFilename(MapPackage(), FPackageName::GetMapPackageExtension());

		if (Step == TEXT("Author"))
		{
			TMap<FString, UEntityPrefab*> Prefabs;
			for (const FPrefabSpec& Spec : PrefabSpecs())
			{
				UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), FPackageName::GetShortName(PrefabPackage(Spec.Key)), PrefabPackage(Spec.Key));
				UTEST_NOT_NULL(*FString::Printf(TEXT("Prefab %s created"), Spec.Key), Prefab);
				for (const TCHAR* Child : Spec.Children)
				{
					verse::entity* Created = UE::SceneGraphAPI::CreateEntity(PrefabRootOf(Prefab), verse::entity::StaticClass(), FName(Child));
					// G's Holder holds a grandchild of the prefab, which G's instances remove
					if (FCString::Strcmp(Child, TEXT("Holder")) == 0 && Created != nullptr)
					{
						UE::SceneGraphAPI::CreateEntity(Created, verse::entity::StaticClass(), FName(TEXT("Deep")));
					}
				}
				UTEST_TRUE(*FString::Printf(TEXT("Prefab %s saved"), Spec.Key), SavePrefab(*Prefab));
				Prefabs.Add(Spec.Key, Prefab);
			}
			// DS derives U and DSI derives S, and both remove their parent's Target at prefab level, DS with its children externalized (a
			// removal placeholder of the prefab level), DSI with them inline; S is renamed in Mutate
			// The derived prefabs' prefab-level edits: (key, parent, externalized, removes Target (else adds a grandchild under it))
			struct FDerivedSpec
			{
				const TCHAR* Key;
				const TCHAR* Parent;
				bool bExternal;
				bool bRemove;
			};
			const FDerivedSpec DerivedSpecs[] = {
				{ TEXT("DS"), TEXT("U"), true, true }, { TEXT("DSI"), TEXT("S"), false, true },
				{ TEXT("DT"), TEXT("T"), true, true }, { TEXT("DTI"), TEXT("T"), false, true },
				{ TEXT("ET"), TEXT("T"), true, false }, { TEXT("ETI"), TEXT("T"), false, false },
			};
			for (const FDerivedSpec& Derived : DerivedSpecs)
			{
				const TCHAR* Key = Derived.Key;
				UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(Prefabs[Derived.Parent]->GeneratedClass), FPackageName::GetShortName(PrefabPackage(Key)), PrefabPackage(Key));
				UTEST_NOT_NULL(*FString::Printf(TEXT("Prefab %s created"), Key), Prefab);
				// Externalized and edited before the one save, as the combination matrix does it at its prefab level P (with a save in
				// between, a child removed with UE::SceneGraphAPI::RemoveOwnedEntity keeps its own package on disk, and renaming the parent
				// prefab later crashes in the asset rename manager: an engine issue)
				if (Derived.bExternal)
				{
					UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(PrefabRootOf(Prefab), true);
				}
				verse::entity* Target = FindChildByBaseName(*PrefabRootOf(Prefab), TEXT("Target"));
				UTEST_NOT_NULL(*FString::Printf(TEXT("Prefab %s has its parent's Target"), Key), Target);
				if (Derived.bRemove)
				{
					UTEST_TRUE(*FString::Printf(TEXT("Prefab %s removes its parent's Target"), Key), UE::SceneGraphAPI::RemoveOwnedEntity(PrefabRootOf(Prefab), Target));
				}
				else
				{
					UE::SceneGraphAPI::CreateEntity(Target, verse::entity::StaticClass(), FName(TEXT("PrefabGrandChild")));
				}
				UTEST_TRUE(*FString::Printf(TEXT("Prefab %s saved"), Key), SavePrefab(*Prefab));
				Prefabs.Add(Key, Prefab);
			}

			UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			UTEST_TRUE("Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, MapPackage()));
			World = GEditor->GetEditorWorldContext().World();
			verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
			const TArray<FInstanceSpec> Specs = InstanceSpecs();
			for (const FInstanceSpec& Spec : Specs)
			{
				verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefabs[Spec.Key]->GeneratedClass)).SetEntityName(*Spec.Name()));
				UTEST_NOT_NULL(*(Spec.Name() + TEXT(" placed")), Instance);
				if (Spec.bExternal)
				{
					UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Instance, true);
				}
			}
			UTEST_TRUE("Map saved (instances)", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ true));
			World = GEditor->GetEditorWorldContext().World();

			for (const FInstanceSpec& Spec : Specs)
			{
				verse::entity* Instance = FindLevelChild(*World, Spec.Name());
				UTEST_NOT_NULL(*(Spec.Name() + TEXT(" found after the save")), Instance);
				if (Spec.Edit == TEXT("None"))
				{
				}
				else if (Spec.Edit == TEXT("RemoveDeep"))
				{
					verse::entity* Holder = FindChildByBaseName(*Instance, TEXT("Holder"));
					verse::entity* Deep = Holder != nullptr ? FindChildByBaseName(*Holder, TEXT("Deep")) : nullptr;
					UTEST_NOT_NULL(*(Spec.Name() + TEXT(": the prefab's grandchild is there")), Deep);
					if (Spec.bExternal)
					{
						UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Holder, true);
					}
					TestTrue(*(Spec.Name() + TEXT(": grandchild removed")), UE::SceneGraphAPI::RemoveOwnedEntity(Holder, Deep));
				}
				else if (Spec.Edit == TEXT("Remove") || Spec.Edit == TEXT("Edit"))
				{
					verse::entity* Child = FindChildByBaseName(*Instance, Spec.Key == TEXT("O") ? TEXT("Doomed") : TEXT("Target"));
					UTEST_NOT_NULL(*(Spec.Name() + TEXT(": the prefab's child is there")), Child);
					if (Spec.Edit == TEXT("Remove"))
					{
						TestTrue(*(Spec.Name() + TEXT(": child removed")), UE::SceneGraphAPI::RemoveOwnedEntity(Instance, Child));
					}
					else
					{
						UE::SceneGraphAPI::CreateEntity(Child, verse::entity::StaticClass(), FName(TEXT("InstanceGrandChild")));
					}
				}
				else
				{
					verse::entity* Child = FindChildByBaseName(*Instance, TEXT("B"));
					UTEST_NOT_NULL(*(Spec.Name() + TEXT(": the prefab's child B is there")), Child);
					TestTrue(*(Spec.Name() + TEXT(": B removed")), UE::SceneGraphAPI::RemoveOwnedEntity(Instance, Child));
					UE::SceneGraphAPI::CreateEntity(Instance, verse::entity::StaticClass(), FName(TEXT("Y")));
					UE::SceneGraphAPI::CreateEntity(Instance, verse::entity::StaticClass(), FName(TEXT("X")));
				}
				const FObserved Authored = ObserveLive(*Instance);
				UE_LOGF(LogTemp, Display, "[ChildStructure] author %ls: %ls (order %ls)", *Spec.Name(), *Authored.Members, *Authored.Order);
			}
			UTEST_TRUE("Instances' edits saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ true));
			return true;
		}

		if (Step == TEXT("Mutate"))
		{
			UEntityPrefab* B = LoadPrefab(TEXT("B"));
			UEntityPrefab* P = LoadPrefab(TEXT("P"));
			UEntityPrefab* Q = LoadPrefab(TEXT("Q"));
			UEntityPrefab* O = LoadPrefab(TEXT("O"));
			UEntityPrefab* R = LoadPrefab(TEXT("R"));
			UEntityPrefab* S = LoadPrefab(TEXT("S"));
			UEntityPrefab* T = LoadPrefab(TEXT("T"));
			UTEST_NOT_NULL("B loaded", B);
			UTEST_NOT_NULL("P loaded", P);
			UTEST_NOT_NULL("Q loaded", Q);
			UTEST_NOT_NULL("O loaded", O);
			UTEST_NOT_NULL("R loaded", R);
			UTEST_NOT_NULL("S loaded", S);
			UTEST_NOT_NULL("Prefabs loaded", T);

			verse::entity* BTarget = FindChildByBaseName(*PrefabRootOf(B), TEXT("Target"));
			UTEST_TRUE("B's child is renamable", BTarget != nullptr && UE::SceneGraphUtil::CanRenameEntity(BTarget));
			UTEST_TRUE("B renames its child", UE::SceneGraphUtil::RenameEntity(BTarget, TEXT("Renamed")));
			UTEST_TRUE("B saved", SavePrefab(*B));

			verse::entity* TTarget = FindChildByBaseName(*PrefabRootOf(T), TEXT("Target"));
			UTEST_TRUE("T's child is renamable", TTarget != nullptr && UE::SceneGraphUtil::CanRenameEntity(TTarget));
			UTEST_TRUE("T renames its child", UE::SceneGraphUtil::RenameEntity(TTarget, TEXT("Renamed")));
			UTEST_TRUE("T saved", SavePrefab(*T));

			verse::entity* Doomed = FindChildByBaseName(*PrefabRootOf(O), TEXT("Doomed"));
			UTEST_NOT_NULL("O's child Doomed", Doomed);
			UTEST_TRUE("O deletes Doomed", UE::SceneGraphAPI::RemoveOwnedEntity(PrefabRootOf(O), Doomed));
			UTEST_TRUE("O saved", SavePrefab(*O));

			UE::SceneGraphAPI::CreateEntity(PrefabRootOf(R), verse::entity::StaticClass(), FName(TEXT("H")));
			UTEST_TRUE("R saved", SavePrefab(*R));

			IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get();
			TArray<FAssetRenameData> Renames;
			Renames.Add(FAssetRenameData(TWeakObjectPtr<UObject>(P), ProbeFolder(), FString(TEXT("CS_Prefab_P_Renamed"))));
			Renames.Add(FAssetRenameData(TWeakObjectPtr<UObject>(Q), ProbeFolder() / TEXT("Moved"), Q->GetName()));
			Renames.Add(FAssetRenameData(TWeakObjectPtr<UObject>(S), ProbeFolder(), FString(TEXT("CS_Prefab_S_Renamed"))));
			UTEST_TRUE("P and S renamed, Q moved", AssetTools.RenameAssets(Renames));
			UTEST_TRUE("Renamed prefabs and redirectors saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ false));
			UE_LOGF(LogTemp, Display, "[ChildStructure] mutate: B children %ls; P now %ls; Q now %ls", *ObserveLive(*PrefabRootOf(B)).Members, *P->GetPathName(), *Q->GetPathName());
			return true;
		}

		if (Step != TEXT("Check"))
		{
			AddError(FString::Printf(TEXT("Unknown step '%s' (Author, Mutate or Check)."), *Step));
			return false;
		}

		// Loading a derived prefab whose children are saved in their own packages (DS, DT, ET) reports a failed import for each of them, and
		// the children load all the same (a suspected engine issue): the results equal those with entity::InjectDynamicImportsFor disabled
		// @todo_sg_metadata raise it with the external objects owners
		AddExpectedErrorPlain(FString::Printf(TEXT("Failed import for entity %s/CS_Prefab_"), *ProbeFolder()), EAutomationExpectedErrorFlags::Contains, -1);
		AddExpectedErrorPlain(FString::Printf(TEXT("Failed import for OverrideRemovePlaceholder %s/CS_Prefab_"), *ProbeFolder()), EAutomationExpectedErrorFlags::Contains, -1);

		const TArray<FInstanceSpec> Specs = InstanceSpecs();
		TMap<FString, FObserved> FromMetaData;
		{
			ClassMetaData->Reset();
			FScanOptions Options;
			Options.ClassProvider = ClassMetaData;
			FEntityMetaDataStore Store;
			FScanResult ScanResult;
			UTEST_TRUE("The map's metadata was read", ScanPackageMetaData(MapFilename, FName(*MapPackage()), Options, Store, &ScanResult));
			Compose::ComposeDirtyEntities(ClassMetaData, Store);
			const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
			Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
			{
				const FString Base = BaseNameOf(Tree->GetName(Entity)).ToString();
				if (Base.StartsWith(TEXT("CS_")))
				{
					FObserved Observed = ObserveMetaData(*Tree, Entity);
					const FString Issues = Tree->HasStoreEntity(Entity) ? LexToString(Store.GetEntityIssues(Tree->GetStoreEntityId(Entity))) : FString(TEXT("(no record)"));
					UE_LOGF(LogTemp, Display, "[ChildStructure] metadata %ls: %ls (order %ls) issues %ls", *Base, *Observed.Members, *Observed.Order, *Issues);
					FromMetaData.Add(Base, MoveTemp(Observed));
				}
			});
		}

		UPackage* MapPackageObject = LoadPackage(nullptr, *MapPackage(), LOAD_None);
		UWorld* World = MapPackageObject != nullptr ? UWorld::FindWorldInPackage(MapPackageObject) : nullptr;
		UTEST_NOT_NULL("The map loads", World);

		for (const FInstanceSpec& Spec : Specs)
		{
			const FString Name = Spec.Name();
			const verse::entity* Loaded = FindLevelChild(*World, Name);
			if (!TestNotNull(*(Name + TEXT(": loads")), Loaded))
			{
				continue;
			}
			const FObserved FromLoading = ObserveLive(*Loaded);
			UE_LOGF(LogTemp, Display, "[ChildStructure] loading %ls: %ls (order %ls)", *Name, *FromLoading.Members, *FromLoading.Order);
			if (const FString Pinned = ExpectedLoading(Spec); !Pinned.IsEmpty())
			{
				TestEqual(*(Name + TEXT(": Loading: pinned")), FromLoading.Members, Pinned);
			}
			if (Spec.bExternal)
			{
				// What loading's discovery returns for the instance (the shared engine query), logged for the record
				const UPackage* Package = Loaded->GetPackage();
				const FName PackageOnDisk = !Package->GetLoadedPath().IsEmpty() ? Package->GetLoadedPath().GetPackageFName() : Package->GetFName();
				TArray<FExternalObjectsOverrideHelper::FExternalAsset> Externals;
				FExternalObjectsOverrideHelper::GetExternalObjectOverrides(PackageOnDisk, Loaded->GetPathName(), verse::entity::GetOwnedEntitiesPropertyFName(), /*bInConsiderExternalsWithoutPropertyTagsAsAdded*/ true, /*bOnlyDiskAssets*/ true, Externals);
				for (const FExternalObjectsOverrideHelper::FExternalAsset& External : Externals)
				{
					UE_LOGF(LogTemp, Display, "[ChildStructure] discovery %ls: op %d, asset %ls, removed %ls", *Name, (int32)External.OverrideOperation, *External.AssetPath.ToString(), *External.RemovedObjectDefaultValue.ToString());
				}
			}

			const FObserved* Observed = FromMetaData.Find(Name);
			const FString Label = FString::Printf(TEXT("%s: metadata"), *Name);
			if (TestNotNull(*(Label + TEXT(" lists the instance")), Observed))
			{
				TestEqual(*(Label + TEXT(" agrees with loading")), Observed->Members, FromLoading.Members);
			}
		}
		return true;
	};

	// Each step starts as a new editor process would (ResetSessionForNextStep): Mutate and Check load what the step before saved
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { ProbeFolder() },
		.ClassNameTokens = { TEXT("CS_Prefab_") },
		.RescanPaths = { ProbeFolder() },
	};
	for (const TCHAR* Step : { TEXT("Author"), TEXT("Mutate"), TEXT("Check") })
	{
		const bool bStepPassed = RunStep(Step);
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("ChildStructure after %s"), Step));
		if (!bStepPassed)
		{
			return false;
		}
	}
	return true;
}

/*
 * An element of an array of subobjects that the save leaves out (a transient object), against loading: loading puts a new object of
 * the array's element class with class defaults in its place when the list is read without defaults, which the metadata does not represent;
 * the entity is flagged NotRepresentable (every reader of the entity returns Unavailable) instead of read wrong. The cases the metadata
 * represents are not flagged.
 */
namespace UE::EntityMetaData::Tests::ArrayElementStandIn
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;
using UE::EntityMetaData::Tests::Utils::AddComponentNamed;
using UE::EntityMetaData::Tests::Utils::SavePrefab;
using UE::EntityMetaData::Tests::Utils::FindComponentNamed;

static const TCHAR* const HolderComponentName = TEXT("H");

static UClass* FindLiveClass(const FString& InName)
{
	return UE::EntityMetaData::Tests::Utils::FindLiveVerseClass(InName, /*bInExactNameToo*/ true);
}

static verse::entity* PrefabRootOf(const UEntityPrefab* InPrefab)
{
	return InPrefab != nullptr ? Cast<verse::entity>(InPrefab->GeneratedClass->GetDefaultObject()) : nullptr;
}

static verse::entity* FindInLevel(UWorld* InWorld, FName InName)
{
	verse::entity* Root = ALevelEntity::GetOrCreateLevelEntityActor(InWorld->PersistentLevel)->GetLevelEntity();
	for (TNonNullPtr<verse::entity> Child : Root->GetEntities())
	{
		if (Child->GetFName() == InName)
		{
			return Child.Get();
		}
	}
	return nullptr;
}

static TArray<UObject*> GetArrayField(const UObject& InObject, FName InName)
{
	TArray<UObject*> Elements;
	const FArrayProperty* Field = CastField<FArrayProperty>(FindByVerseName(InObject.GetClass(), InName));
	const FObjectProperty* Inner = Field != nullptr ? CastField<FObjectProperty>(Field->Inner) : nullptr;
	if (Field != nullptr && Inner != nullptr)
	{
		FScriptArrayHelper Helper(Field, Field->ContainerPtrToValuePtr<void>(&InObject));
		for (int32 Index = 0; Index < Helper.Num(); ++Index)
		{
			Elements.Add(Inner->GetObjectPropertyValue(Helper.GetRawPtr(Index)));
		}
	}
	return Elements;
}

/** An edit of a field made through the details panel's override notifications. */
static void EditField(const FProperty* InProperty, EPropertyChangeType::Type InChangeType, TFunctionRef<void()> InChange, UObject& InOutObject)
{
	InOutObject.Modify();
	TArray<FPropertyVisitorInfo> Path = { FPropertyVisitorInfo(InProperty) };
	const FPropertyVisitorPath VisitorPath(MakeArrayView(Path.GetData(), Path.Num()));
	FOverridableManager::Get().PreOverrideProperty(&InOutObject, VisitorPath, InChangeType);
	InChange();
	FOverridableManager::Get().PostOverrideProperty(&InOutObject, VisitorPath, InChangeType);
}

/** A new subobject, created as the details panel creates one. */
static UObject* NewSubObject(UObject& InOuter, UClass* InClass, FName InName = NAME_None)
{
	EObjectFlags Flags = InOuter.GetMaskedFlags(RF_PropagateToSubObjects);
	if (InOuter.HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
	{
		Flags |= RF_ArchetypeObject;
	}
	return NewObject<UObject>(&InOuter, InClass, InName, Flags | RF_Transactional);
}

/** Puts InElement at InIndex of the array field InName, as the details panel's value set on the array does. */
static void SetElement(FName InName, int32 InIndex, UObject* InElement, UObject& InOutObject)
{
	const FArrayProperty* Field = CastFieldChecked<FArrayProperty>(FindByVerseName(InOutObject.GetClass(), InName));
	EditField(Field, EPropertyChangeType::ValueSet, [&]()
	{
		FScriptArrayHelper Helper(Field, Field->ContainerPtrToValuePtr<void>(&InOutObject));
		CastFieldChecked<FObjectProperty>(Field->Inner)->SetObjectPropertyValue(Helper.GetRawPtr(InIndex), InElement);
	}, InOutObject);
}

/** Removes the element at InIndex of the array field InName, as the details panel's remove does. */
static void RemoveElement(FName InName, int32 InIndex, UObject& InOutObject)
{
	const FArrayProperty* Field = CastFieldChecked<FArrayProperty>(FindByVerseName(InOutObject.GetClass(), InName));
	EditField(Field, EPropertyChangeType::ArrayRemove, [&]()
	{
		FScriptArrayHelper Helper(Field, Field->ContainerPtrToValuePtr<void>(&InOutObject));
		Helper.RemoveValues(InIndex, 1);
	}, InOutObject);
}

static FString ShortClassName(const UClass* InClass)
{
	const FString Name = GetNameSafe(InClass);
	return Name.RightChop(Name.Find(TEXT("-")) + 1);
}

/** An editable field of the test types. */
static bool IsDescribed(const FProperty& InProperty)
{
	return InProperty.HasAnyPropertyFlags(CPF_Edit) && InProperty.GetOwnerClass() != nullptr && InProperty.GetOwnerClass()->GetName().Contains(TEXT("entity_metadata_nested_"));
}

/**
 * The holder's record rules, the NestedSubObjects test's: every editable field of the test types, at every depth. Registered for as long as
 * the returned scope lives; none when the holder already has rules.
 */
static UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules EnsureHolderRules(const UClass& InHolderClass)
{
	if (UE::EntityMetaData::Rules::FindComponentRecordRulesClass(InHolderClass) != nullptr)
	{
		return UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules();
	}
	const FString Name = TEXT("entity_metadata_nested_holder_component");
	UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules HolderRules([Name]() -> const UClass* { return FindLiveClass(Name); }, [](const UObject&)
	{
		UE::EntityMetaData::Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [](const UObject&, const FProperty& Property) { return IsDescribed(Property); };
		return RecordRules;
	});
	UE::EntityMetaData::Tests::Hooks::NotifyComponentRecordRulesChanged();
	return HolderRules;
}

/**
 * An object's editable values, its subobjects recursively, with their names and classes:
 * "Scale=2 Noise{Noise:entity_metadata_nested_noise Frequency=3}".
 */
static FString DescribeObject(const UObject& InObject)
{
	TArray<FString> Parts;
	for (TFieldIterator<FProperty> It(InObject.GetClass()); It; ++It)
	{
		if (!IsDescribed(**It))
		{
			continue;
		}
		const FString Label = ::Verse::Names::UEPropToVerseFName(It->GetFName()).ToString();
		if (const FDoubleProperty* Double = CastField<FDoubleProperty>(*It))
		{
			Parts.Add(FString::Printf(TEXT("%s=%g"), *Label, Double->GetPropertyValue_InContainer(&InObject)));
		}
		else if (const FObjectProperty* ObjectField = CastField<FObjectProperty>(*It))
		{
			const UObject* Value = ObjectField->GetObjectPropertyValue_InContainer(&InObject);
			Parts.Add(Value != nullptr ? FString::Printf(TEXT("%s{%s:%s %s}"), *Label, *UE::EntityMetaData::Tests::Utils::UEObjectNameToVerseName(Value->GetName()), *ShortClassName(Value->GetClass()), *DescribeObject(*Value)) : FString::Printf(TEXT("%s{null}"), *Label));
		}
		else if (CastField<FArrayProperty>(*It) != nullptr)
		{
			TArray<FString> Elements;
			for (const UObject* Element : GetArrayField(InObject, ::Verse::Names::UEPropToVerseFName(It->GetFName())))
			{
				Elements.Add(Element != nullptr ? FString::Printf(TEXT("%s:%s %s"), *UE::EntityMetaData::Tests::Utils::UEObjectNameToVerseName(Element->GetName()), *ShortClassName(Element->GetClass()), *DescribeObject(*Element)) : FString(TEXT("null")));
			}
			Parts.Add(FString::Printf(TEXT("%s[%s]"), *Label, *FString::Join(Elements, TEXT(", "))));
		}
	}
	return FString::Join(Parts, TEXT(" "));
}

/**
 * DescribeObject of the metadata: the object of InClass at InSubObjectPropertyPath of a resolved holder, its value of InType at InValue, through the
 * readers.
 */
static FString DescribeRecorded(const FEntityMetaDataComposedComponent& InComponent, const UClass& InClass, const FEntityMetaDataRecordPath& InSubObjectPropertyPath, const UScriptStruct* InType, const void* InValue)
{
	using namespace UE::EntityMetaData::Generated;
	const FEntityMetaDataComponentHeader* Header = InComponent.Header.GetPtrOrNull();
	TArray<FString> Parts;
	for (TFieldIterator<FProperty> It(&InClass); It; ++It)
	{
		if (!IsDescribed(**It))
		{
			continue;
		}
		const FString Label = ::Verse::Names::UEPropToVerseFName(It->GetFName()).ToString();
		auto DescribeChild = [&](const FEntityMetaDataRecordPath& ChildPath, FString& OutName, FString& OutDescription) -> bool
		{
			const FEntityMetaDataSavedComponentSubObjectEntry* Entry = Header != nullptr ? Header->SubObjects.Find(ChildPath) : nullptr;
			const UClass* ChildClass = InComponent.FindSubObjectClass(ChildPath);
			const UScriptStruct* ChildType = nullptr;
			const void* ChildValue = InComponent.FindSubObjectValue(ChildPath, &ChildType);
			if (Entry == nullptr || ChildClass == nullptr)
			{
				return false;
			}
			OutName = FString::Printf(TEXT("%s:%s"), *UE::EntityMetaData::Tests::Utils::UEObjectNameToVerseName(Entry->SubObjectName.ToString()), *ShortClassName(ChildClass));
			OutDescription = DescribeRecorded(InComponent, *ChildClass, ChildPath, ChildType, ChildValue);
			return true;
		};
		if (CastField<FDoubleProperty>(*It) != nullptr)
		{
			const FDoubleProperty* Field = InType != nullptr ? CastField<FDoubleProperty>(InType->FindPropertyByName(It->GetFName())) : nullptr;
			Parts.Add(Field != nullptr && InValue != nullptr ? FString::Printf(TEXT("%s=%g"), *Label, Field->GetPropertyValue_InContainer(InValue)) : FString::Printf(TEXT("%s=<not recorded>"), *Label));
		}
		else if (CastField<FObjectProperty>(*It) != nullptr)
		{
			FString Name;
			FString Description;
			Parts.Add(DescribeChild(InSubObjectPropertyPath.Join(It->GetFName()), Name, Description) ? FString::Printf(TEXT("%s{%s %s}"), *Label, *Name, *Description) : FString::Printf(TEXT("%s{null}"), *Label));
		}
		else if (CastField<FArrayProperty>(*It) != nullptr)
		{
			TArray<FName> Names;
			InComponent.GetSubObjectElements(InSubObjectPropertyPath.Join(It->GetFName()), Names);
			TArray<FString> Elements;
			for (const FName Element : Names)
			{
				FString Name;
				FString Description;
				Elements.Add(DescribeChild(InSubObjectPropertyPath.Join(It->GetFName(), Element), Name, Description) ? FString::Printf(TEXT("%s %s"), *Name, *Description) : (Element.IsNone() ? FString(TEXT("null")) : FString::Printf(TEXT("%s:<no value>"), *UE::EntityMetaData::Tests::Utils::UEObjectNameToVerseName(Element.ToString()))));
			}
			Parts.Add(FString::Printf(TEXT("%s[%s]"), *Label, *FString::Join(Elements, TEXT(", "))));
		}
	}
	return FString::Join(Parts, TEXT(" "));
}

/** What the metadata says of one subject, read without loading its map. */
struct FMetaDataRead
{
	FString Holder;
	UE::EntityMetaData::EIssue Issues = UE::EntityMetaData::EIssue::None;
	UE::EntityMetaData::Read::EReadStatus ComponentsStatus = UE::EntityMetaData::Read::EReadStatus::NotPresent;
};

} // namespace UE::EntityMetaData::Tests::ArrayElementStandIn

/** The steps of Parity.ArrayElementStandIn and Parity.ArrayElementStandInNullStays, members of a base class so both tests run them. */
class FEntityMetaDataArrayElementStandInTestBase : public FAutomationTestBase
{
public:
	FEntityMetaDataArrayElementStandInTestBase(const FString& InName, const bool bInComplexTask)
		: FAutomationTestBase(InName, bInComplexTask)
	{
	}

protected:
	/**
	 * The steps (see Parity.ArrayElementStandIn). bInNullStays: run under CoreUObject.NonNullableBehavior 0, where loading leaves the null
	 * element a list saved whole holds in place of a transient one null (KEB_NullNonNullableElementDefaultConstructed), instead of making a
	 * new object there.
	 */
	bool RunStandIn(bool bInNullStays);
};

/**
 * Transient elements of a subobject array on prefab instances, compared with loading after the prefabs change the array: the metadata of
 * each instance (read without loading the map) is compared with the loaded instance. Where the two differ, the entity must read
 * NotRepresentable (every reader returns Unavailable); where the two agree, the entity must not be flagged.
 *
 * The content, made in a folder of the test's own per run (FScopedTestContentFolder), deleted at the end:
 * - 5 prefabs A0 to A4, each with an entity_metadata_nested_holder_component named H whose array Details holds Details[0] with Scale 3;
 * - a map with 8 instances of each prefab, one per kind of instance edit, saved;
 * - then each prefab changes Details[0] and is saved again.
 *
 * The prefab changes, made after the map is saved:
 * - A0: no change;
 * - A1: Details[0] replaced by a new entity_metadata_nested_detail of another name, Scale 7;
 * - A2: Details[0] replaced by a new entity_metadata_nested_detail_alt of another name, Scale 8;
 * - A3: Details[0] replaced by a new entity_metadata_nested_detail_alt of the same name, Scale 8.5;
 * - A4: Details[0] keeps its object, its Scale set to 9.
 *
 * The instance edits, saved with the map:
 * - Ctrl: no edit;
 * - TReplace / TReplaceAlt: Details[0] set to a new transient entity_metadata_nested_detail with Scale 5 / a new transient
 *   entity_metadata_nested_detail_alt with Scale 6 (the list is saved whole, with a null element in place of the transient one);
 * - TReplace1: Details[1] set to a new transient entity_metadata_nested_detail with Scale 5 (saved the same way);
 * - TInherited / TInheritedEdited: the inherited Details[0] made transient, unedited / after its Scale is set to 4;
 * - KeepWhole: Details[1] removed (the list is saved whole, Details[0] kept, with no transient element);
 * - TInheritedWhole: Details[1] removed and the inherited Details[0] made transient (the list is saved whole as [null]: the inherited element's
 *   name is the archetype's, yet the metadata must not put the archetype's element in its place).
 *
 * The cases where the metadata differs from loading, which must read NotRepresentable:
 * - the transient elements, which loading replaces with new objects with class defaults;
 * - the kept Details[0] whose prefab element was renamed away (A1, A2): loading reads that element's subobjects from class defaults
 *   (KeepWhole on A1 or A2 shows this case alone).
 *
 * Also the canary of KEB_NullNonNullableElementDefaultConstructed: in place of each transient element, loading makes a new object of the array's
 * element class (entity_metadata_nested_detail, whatever the transient element's class), with class defaults (Scale 1), named after that class under
 * the holder H, under CoreUObject.NonNullableBehavior 2 (the default).
 *
 * The nested array cases, on the same map (their events in the context Parity.ArrayElementStandInNestedArray): an array of subobjects held
 * by a subobject that starts from its class defaults at an instance's level, against loading. A new object is put in the holder's Detail
 * field, of entity_metadata_nested_list_detail, whose class defaults hold an array Noises of two entity_metadata_nested_noise objects. The
 * level saves the new object; its Noises list is not edited, so loading reads the list from the class defaults, each element continuing the
 * object of its name the level's package saved. The metadata represents an element only through the level's entry for it: where the save
 * left an element out (a transient object), the metadata does not represent the holder and the entity must read NotRepresentable (every
 * reader returns Unavailable), even though the level holds an entry for the other element. A list the level saves empty holds no element of
 * the class defaults: loading gives an empty array, which the metadata represents. Content: a prefab ASN_Prefab with an
 * entity_metadata_nested_holder_component named H, made with the prefabs A0 to A4 and left as it is when they change Details[0], and three
 * instances of it, saved with the map:
 * - NCtrl: H's Detail replaced by a new entity_metadata_nested_list_detail with Scale 2;
 * - NTransient1: the same, then the new object's Noises[1] made transient (the save leaves it out, and keeps Noises[0]);
 * - NEmptied: the same, then both elements removed from the new object's Noises (the level saves the list empty).
 * Each instance's metadata (read without loading the map) is compared with the loaded instance: where the two agree the entity must not be
 * flagged, where they differ it must read NotRepresentable. They run under the engine's default NonNullableBehavior only (not in
 * Parity.ArrayElementStandInNullStays); a step of theirs that stops at a failed condition ends those cases only.
 */
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FEntityMetaDataArrayElementStandInTest, FEntityMetaDataArrayElementStandInTestBase, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ArrayElementStandIn", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataArrayElementStandInTest::RunTest(const FString& Parameters)
{
	return RunStandIn(/*bInNullStays*/ false);
}

/**
 * Parity.ArrayElementStandIn under CoreUObject.NonNullableBehavior 0: loading leaves the null element of a list saved whole null, and logs a
 * warning, instead of making a new object there (KEB_NullNonNullableElementDefaultConstructed). The metadata must record a null element there
 * too, not the prefab's element of that name: the TReplace instances agree with loading and are not flagged, and so do the TInheritedWhole
 * instances, whose Details loading leaves as [null]. The other cases are compared as in Parity.ArrayElementStandIn, but for its nested array
 * cases, which run in Parity.ArrayElementStandIn only.
 */
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FEntityMetaDataArrayElementStandInNullStaysTest, FEntityMetaDataArrayElementStandInTestBase, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ArrayElementStandInNullStays", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataArrayElementStandInNullStaysTest::RunTest(const FString& Parameters)
{
	return RunStandIn(/*bInNullStays*/ true);
}

bool FEntityMetaDataArrayElementStandInTestBase::RunStandIn(bool bInNullStays)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ArrayElementStandIn;
	using namespace UE::EntityMetaData;

	// Set for the whole run: the save decides what the record flags, and loading what it puts in place of a null element
	IConsoleVariable* NonNullableVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("CoreUObject.NonNullableBehavior"));
	UTEST_NOT_NULL("CoreUObject.NonNullableBehavior", NonNullableVariable);
	const int32 PreviousNonNullable = NonNullableVariable->GetInt();
	const EConsoleVariableFlags PreviousNonNullableSetBy = (EConsoleVariableFlags)(NonNullableVariable->GetFlags() & ECVF_SetByMask);
	if (bInNullStays)
	{
		NonNullableVariable->Set(0, ECVF_SetByCode);
	}
	// Value and priority restored, by the rule FScopedBoolCVar follows for a bool variable
	ON_SCOPE_EXIT
	{
		if (bInNullStays && PreviousNonNullableSetBy < ECVF_SetByCode)
		{
			// Removing the code priority value gives the variable back the value and priority of the highest one remaining
			NonNullableVariable->Unset(ECVF_SetByCode);
			// A variable without priority history ignores Unset: the value goes back at code priority instead
			if ((NonNullableVariable->GetFlags() & ECVF_SetByMask) == ECVF_SetByCode)
			{
				NonNullableVariable->Set(PreviousNonNullable, ECVF_SetByCode);
			}
		}
		else if (bInNullStays && PreviousNonNullableSetBy == ECVF_SetByCode)
		{
			NonNullableVariable->Set(PreviousNonNullable, ECVF_SetByCode);
		}
	};

	// The nested array cases (see Parity.ArrayElementStandIn) run under the engine's default NonNullableBehavior only, with the events of
	// their steps in the context Parity.ArrayElementStandInNestedArray; a step of theirs that stops at a failed condition ends those cases only
	const TCHAR* const NestedArray = TEXT("Parity.ArrayElementStandInNestedArray");
	bool bNestedArrayRuns = !bInNullStays;
	const auto RunNestedArrayStep = [this, &bNestedArrayRuns, NestedArray](TFunctionRef<bool()> InStep)
	{
		if (!bNestedArrayRuns)
		{
			return;
		}
		PushContext(NestedArray);
		bNestedArrayRuns = InStep();
		PopContext();
		if (!bNestedArrayRuns)
		{
			AddInfo(FString::Printf(TEXT("[%s] stopped at a failed condition: its later steps do not run."), NestedArray));
		}
	};

	const bool bPluginEnabled = UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the array element stand-ins of the nested subobject test types (entity_metadata_nested_types.verse)"));
	if (!bPluginEnabled && bNestedArrayRuns)
	{
		PushContext(NestedArray);
		UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested array of the nested subobject test types (entity_metadata_nested_types.verse)"));
		PopContext();
	}
	if (!bPluginEnabled)
	{
		return true;
	}
	UClass* HolderClass = FindLiveClass(TEXT("entity_metadata_nested_holder_component"));
	UClass* DetailClass = FindLiveClass(TEXT("entity_metadata_nested_detail"));
	UClass* DetailAltClass = FindLiveClass(TEXT("entity_metadata_nested_detail_alt"));
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The nested subobject test type entity_metadata_nested_holder_component (VerseContent)", HolderClass);
	UTEST_NOT_NULL("The nested subobject test type entity_metadata_nested_detail (VerseContent)", DetailClass);
	UTEST_NOT_NULL("The nested subobject test types of the VerseContent plugin (entity_metadata_nested_holder_component, entity_metadata_nested_detail, entity_metadata_nested_detail_alt)", DetailAltClass);
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	// Declared before the content folder: the rules apply until the folder is deleted, and are removed when the test returns
	const UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules HolderRules = EnsureHolderRules(*HolderClass);

	// One content folder per run, deleted at the end: two editors running the test at once on the same project must not share a folder (one
	// run deleting the shared folder removed a prefab the other run had saved, whose instances then lost their components on load)
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ArrayElementStandIn"));
	const FString Folder = TestContent.GetPackagePath();
	const FString RunId = TestContent.GetRunId();
	// Loading the map logs that it failed to serialize a value for the non-nullable Details element once per null element the lists saved
	// whole hold, in place of a transient one: the TReplace, TReplaceAlt, TReplace1 and TInheritedWhole instances of the 5 prefabs (20)
	AddExpectedMessagePlain(TEXT("Failed to serialize value for non-nullable property"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 20);
	// The instances whose metadata differs from loading read NotRepresentable, the cases of the test: each compose that reads them, from the
	// map's save through the prefabs' later saves to the map's load, reports them not usable again, so any number is accepted
	AddExpectedMessagePlain(TEXT("is not usable: NotRepresentable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	const TArray<FString> Variants = { TEXT("A0_None"), TEXT("A1_OtherNameSameClass"), TEXT("A2_OtherNameOtherClass"), TEXT("A3_SameNameOtherClass"), TEXT("A4_ValuesOnly") };
	TArray<UEntityPrefab*> Prefabs;
	for (const FString& Variant : Variants)
	{
		UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *FString::Printf(TEXT("ASI_%s_%s"), *Variant, *RunId), Folder / FString::Printf(TEXT("ASI_%s_%s"), *Variant, *RunId));
		UTEST_NOT_NULL("Prefab", Prefab);
		verse::component* Holder = AddComponentNamed(HolderClass, HolderComponentName, *PrefabRootOf(Prefab));
		UTEST_NOT_NULL("Holder added", Holder);
		SetDouble("Scale", 3.0, *GetArrayField(*Holder, "Details")[0]);
		UTEST_TRUE("Prefab saved", SavePrefab(*Prefab));
		Prefabs.Add(Prefab);
	}

	// The nested array cases' prefab, made with the others; the prefabs' later change of Details[0] leaves it as it is
	UClass* ListDetailClass = nullptr;
	const FObjectProperty* DetailField = nullptr;
	const FProperty* NoisesField = nullptr;
	UEntityPrefab* NestedPrefab = nullptr;
	RunNestedArrayStep([&]() -> bool
	{
		ListDetailClass = FindLiveClass(TEXT("entity_metadata_nested_list_detail"));
		UTEST_TRUE("The nested subobject test types of the VerseContent plugin (entity_metadata_nested_holder_component, entity_metadata_nested_list_detail)", HolderClass != nullptr && ListDetailClass != nullptr);
		DetailField = CastField<FObjectProperty>(FindByVerseName(HolderClass, "Detail"));
		NoisesField = FindByVerseName(ListDetailClass, "Noises");
		UTEST_NOT_NULL("The holder type has its field Detail", DetailField);
		UTEST_NOT_NULL("The test types have their fields (Detail, Noises)", NoisesField);
		NestedPrefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *FString::Printf(TEXT("ASN_Prefab_%s"), *RunId), Folder / FString::Printf(TEXT("ASN_Prefab_%s"), *RunId));
		UTEST_NOT_NULL("Prefab", NestedPrefab);
		UTEST_NOT_NULL("Holder added", AddComponentNamed(HolderClass, HolderComponentName, *PrefabRootOf(NestedPrefab)));
		UTEST_TRUE("Prefab saved", SavePrefab(*NestedPrefab));
		return true;
	});

	const FString MapPath = Folder / FString::Printf(TEXT("ASI_Map_%s"), *RunId);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();

	const TArray<FString> Kinds = { TEXT("Ctrl"), TEXT("TReplace"), TEXT("TReplaceAlt"), TEXT("TInherited"), TEXT("TInheritedEdited"), TEXT("TReplace1"), TEXT("KeepWhole"), TEXT("TInheritedWhole") };
	TArray<FName> Subjects;
	TMap<FName, FString> KindOf;
	for (int32 Variant = 0; Variant < Variants.Num(); ++Variant)
	{
		for (const FString& Kind : Kinds)
		{
			verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefabs[Variant]->GeneratedClass)).SetEntityName(*FString::Printf(TEXT("ASI_%s_%s"), *Variants[Variant], *Kind)));
			UTEST_NOT_NULL("Instance placed", Instance);
			Subjects.Add(Instance->GetFName());
			KindOf.Add(Instance->GetFName(), Kind);
			verse::component* Holder = FindComponentNamed(*Instance, HolderComponentName);
			UTEST_NOT_NULL("Instance holder", Holder);
			if (Kind == TEXT("TReplace") || Kind == TEXT("TReplaceAlt") || Kind == TEXT("TReplace1"))
			{
				UObject* Transient = NewObject<UObject>(Holder, Kind == TEXT("TReplaceAlt") ? DetailAltClass : DetailClass, NAME_None, RF_Transactional | RF_Transient);
				SetElement("Details", Kind == TEXT("TReplace1") ? 1 : 0, Transient, *Holder);
				SetDouble("Scale", Kind == TEXT("TReplaceAlt") ? 6.0 : 5.0, *Transient);
			}
			else if (Kind == TEXT("KeepWhole"))
			{
				// The list saved whole with no transient element: Details[1] removed, Details[0] kept
				RemoveElement("Details", 1, *Holder);
			}
			else if (Kind == TEXT("TInheritedWhole"))
			{
				// The list saved whole with the inherited Details[0] transient: Details[1] removed, then Details[0] made transient
				RemoveElement("Details", 1, *Holder);
				GetArrayField(*Holder, "Details")[0]->SetFlags(RF_Transient);
			}
			else if (Kind == TEXT("TInherited") || Kind == TEXT("TInheritedEdited"))
			{
				UObject* Element = GetArrayField(*Holder, "Details")[0];
				if (Kind == TEXT("TInheritedEdited"))
				{
					SetDouble("Scale", 4.0, *Element);
				}
				Element->SetFlags(RF_Transient);
			}
		}
	}

	// The nested array cases' instances, saved with the map
	const TArray<FString> NestedKinds = { TEXT("NCtrl"), TEXT("NTransient1"), TEXT("NEmptied") };
	TArray<FName> NestedSubjects;
	RunNestedArrayStep([&]() -> bool
	{
		for (const FString& Kind : NestedKinds)
		{
			verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(NestedPrefab->GeneratedClass)).SetEntityName(*FString::Printf(TEXT("ASN_%s"), *Kind)));
			UTEST_NOT_NULL("Instance placed", Instance);
			NestedSubjects.Add(Instance->GetFName());
			verse::component* Holder = FindComponentNamed(*Instance, HolderComponentName);
			UTEST_NOT_NULL("Instance holder", Holder);
			UObject* New = NewSubObject(*Holder, ListDetailClass);
			EditField(DetailField, EPropertyChangeType::ValueSet, [DetailField, Holder, New]() { DetailField->SetObjectPropertyValue_InContainer(Holder, New); }, *Holder);
			SetDouble("Scale", 2.0, *New);
			const TArray<UObject*> Noises = GetArrayField(*New, "Noises");
			// The scenario: the new object got its class defaults' two elements
			UTEST_TRUE(*FString::Printf(TEXT("Scenario: '%s''s new Detail holds its class defaults' two Noises"), *Kind), Noises.Num() == 2 && Noises[0] != nullptr && Noises[1] != nullptr);
			if (Kind == TEXT("NTransient1"))
			{
				Noises[1]->SetFlags(RF_Transient);
			}
			else if (Kind == TEXT("NEmptied"))
			{
				RemoveElement("Noises", 1, *New);
				RemoveElement("Noises", 0, *New);
				UTEST_TRUE("Scenario: NEmptied's new Detail holds no Noises", GetArrayField(*New, "Noises").IsEmpty());
			}
		}
		return true;
	});
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	TMap<FString, FName> SubjectsByPath;
	for (const FName Name : Subjects)
	{
		SubjectsByPath.Add(FSoftObjectPath(FindInLevel(World, Name)).ToString(), Name);
	}
	TMap<FString, FName> NestedSubjectsByPath;
	if (bNestedArrayRuns)
	{
		for (const FName Name : NestedSubjects)
		{
			NestedSubjectsByPath.Add(FSoftObjectPath(FindInLevel(World, Name)).ToString(), Name);
		}
	}

	// The prefabs change Details[0]
	for (int32 Variant = 1; Variant < Variants.Num(); ++Variant)
	{
		verse::component* Holder = FindComponentNamed(*PrefabRootOf(Prefabs[Variant]), HolderComponentName);
		UObject* Old = GetArrayField(*Holder, "Details")[0];
		if (Variant == 1 || Variant == 2)
		{
			UObject* New = NewSubObject(*Holder, Variant == 1 ? DetailClass : DetailAltClass);
			SetElement("Details", 0, New, *Holder);
			SetDouble("Scale", Variant == 1 ? 7.0 : 8.0, *New);
		}
		else if (Variant == 3)
		{
			const FName OldName = Old->GetFName();
			Old->Rename(*MakeUniqueObjectName(Holder, Old->GetClass(), FName(TEXT("ASIOld"))).ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
			UObject* New = NewSubObject(*Holder, DetailAltClass, OldName);
			SetElement("Details", 0, New, *Holder);
			SetDouble("Scale", 8.5, *New);
		}
		else
		{
			SetDouble("Scale", 9.0, *Old);
		}
		UTEST_TRUE("Prefab saved again", SavePrefab(*Prefabs[Variant]));
	}

	// The metadata, the map not loaded
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	TMap<FName, FMetaDataRead> FromMetaData;
	// The nested array cases: the element entries directly under Detail's Noises, "Detail.Noises[<element>]"
	const FEntityMetaDataRecordPath DetailPath = DetailField != nullptr ? FEntityMetaDataRecordPath(DetailField->GetFName()) : FEntityMetaDataRecordPath();
	const FName NoisesName = NoisesField != nullptr ? NoisesField->GetFName() : NAME_None;
	TMap<FName, FMetaDataRead> NestedFromMetaData;
	TMap<FName, int32> NoiseEntries;
	{
		FScanOptions Options;
		Options.ClassProvider = ClassMetaData;
		FEntityMetaDataStore Store;
		UTEST_TRUE("The map's metadata is read", ScanPackageMetaData(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()), FName(*MapPath), Options, Store));
		Compose::ComposeDirtyEntities(ClassMetaData, Store);
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32)
		{
			const FString Path = Tree->GetPath(Entity).ToString();
			if (const FName* NestedName = NestedSubjectsByPath.Find(Path))
			{
				FMetaDataRead& Read = NestedFromMetaData.Add(*NestedName);
				Read.Issues = Read::GetResolvedEntityIssues(*Tree, Entity);
				TArray<TPair<FName, FTopLevelAssetPath>> Components;
				Read.ComponentsStatus = Read::GetComponentClasses(*Tree, Entity, Components).Status;
				// The entries the level's record holds for the elements of Detail's Noises: the composed record of an entity flagged
				// NotRepresentable still holds the decoded header
				const UE::EntityMetaData::FMetaDataUseScope UseScope;
				const FEntityMetaDataComposedRecord* Record = Read::FindComposedRecord(*Tree, Entity);
				const FEntityMetaDataComposedComponent* Holder = Record != nullptr ? Record->Components.Find(HolderComponentName) : nullptr;
				const FEntityMetaDataComponentHeader* Header = Holder != nullptr ? Holder->Header.GetPtrOrNull() : nullptr;
				int32& NumEntries = NoiseEntries.Add(*NestedName, 0);
				if (Header != nullptr)
				{
					for (const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& Pair : Header->SubObjects)
					{
						NumEntries += Pair.Key.Num() == 2 && Pair.Key.IsUnder(DetailPath) && Pair.Key.GetLast().Field == NoisesName && Pair.Key.GetLast().IsElement() ? 1 : 0;
					}
				}
				Read.Holder = Record == nullptr ? FString(TEXT("no record")) : Holder != nullptr && Holder->Class != nullptr ? DescribeRecorded(*Holder, *Holder->Class, FEntityMetaDataRecordPath(), Holder->Payload.GetScriptStruct(), Holder->Payload.GetMemory()) : FString(TEXT("no holder"));
				return;
			}
			const FName* Name = SubjectsByPath.Find(Path);
			if (Name == nullptr)
			{
				return;
			}
			FMetaDataRead& Read = FromMetaData.Add(*Name);
			Read.Issues = Read::GetResolvedEntityIssues(*Tree, Entity);
			TArray<TPair<FName, FTopLevelAssetPath>> Components;
			Read.ComponentsStatus = Read::GetComponentClasses(*Tree, Entity, Components).Status;
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			const FEntityMetaDataComposedRecord* Record = Read::FindComposedRecord(*Tree, Entity);
			const FEntityMetaDataComposedComponent* Holder = Record != nullptr ? Record->Components.Find(HolderComponentName) : nullptr;
			Read.Holder = Record == nullptr ? FString(TEXT("no record")) : Holder != nullptr && Holder->Class != nullptr ? DescribeRecorded(*Holder, *Holder->Class, FEntityMetaDataRecordPath(), Holder->Payload.GetScriptStruct(), Holder->Payload.GetMemory()) : FString(TEXT("no holder"));
		});
	}
	RunNestedArrayStep([&]() -> bool
	{
		// The scenario: the level's entries for the elements of Detail's Noises, both for NCtrl, one for NTransient1 (the save left the transient
		// element out)
		TestEqual(TEXT("Scenario: NCtrl's level holds an entry for each element of Detail's Noises"), NoiseEntries.FindRef(NestedSubjects[0]), 2);
		TestEqual(TEXT("Scenario: NTransient1's level holds an entry for Noises[0] only"), NoiseEntries.FindRef(NestedSubjects[1]), 1);
		AddInfo(FString::Printf(TEXT("NEmptied's level holds %d entries for elements of Detail's Noises."), NoiseEntries.FindRef(NestedSubjects[2])));
		return true;
	});

	// Loading
	World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
	UTEST_NOT_NULL("Map loaded again", World);
	int32 NumAgree = 0;
	int32 NumFlagged = 0;
	for (const FName Name : Subjects)
	{
		const verse::entity* Loaded = FindInLevel(World, Name);
		const verse::component* Holder = Loaded != nullptr ? FindComponentNamed(*Loaded, HolderComponentName) : nullptr;
		const FString Live = Loaded == nullptr ? FString(TEXT("not loaded")) : Holder != nullptr ? DescribeObject(*Holder) : FString(TEXT("no holder"));
		const FMetaDataRead* Read = FromMetaData.Find(Name);
		if (!TestNotNull(*FString::Printf(TEXT("'%s' is read from the metadata"), *Name.ToString()), Read))
		{
			continue;
		}
		const bool bAgree = Read->Holder == Live;
		const bool bFlagged = EnumHasAnyFlags(Read->Issues, EIssue::NotRepresentable);
		NumAgree += bAgree ? 1 : 0;
		NumFlagged += bFlagged ? 1 : 0;
		AddInfo(FString::Printf(TEXT("'%s': %s, %s (issues %s, components read %s). Loading: %s | metadata: %s"), *Name.ToString(), bAgree ? TEXT("agrees") : TEXT("differs"), bFlagged ? TEXT("flagged") : TEXT("not flagged"), *LexToString(Read->Issues), LexToString(Read->ComponentsStatus), *Live, *Read->Holder));
		if (bAgree)
		{
			TestFalse(*FString::Printf(TEXT("'%s': the metadata agrees with loading, so it is not flagged"), *Name.ToString()), bFlagged);
		}
		else
		{
			TestTrue(*FString::Printf(TEXT("'%s': the metadata differs from loading, so the entity reads NotRepresentable"), *Name.ToString()), bFlagged);
		}
		if (bFlagged)
		{
			TestTrue(*FString::Printf(TEXT("'%s': a reader of a NotRepresentable entity returns Unavailable"), *Name.ToString()), Read->ComponentsStatus == Read::EReadStatus::Unavailable);
		}

		// KEB_NullNonNullableElementDefaultConstructed: in place of the transient element, loading made a new object of the array's element class
		// (entity_metadata_nested_detail, whatever the transient one's class), with class defaults, named after that class under the holder
		const FString& Kind = KindOf.FindRef(Name);
		if (Holder != nullptr && Kind.StartsWith(TEXT("TReplace")) && bInNullStays)
		{
			// The scenario: loading left the element null, and the metadata records a null element too
			const TArray<UObject*> Elements = GetArrayField(*Holder, "Details");
			const int32 Index = Kind == TEXT("TReplace1") ? 1 : 0;
			TestTrue(*FString::Printf(TEXT("'%s' (KEB_NullNonNullableElementDefaultConstructed, NonNullableBehavior 0): loading left Details[%d] null"), *Name.ToString(), Index), Elements.IsValidIndex(Index) && Elements[Index] == nullptr);
			if (Index == 0)
			{
				TestTrue(*FString::Printf(TEXT("'%s': the metadata records the null element, as loading leaves it"), *Name.ToString()), bAgree && !bFlagged);
			}
			else
			{
				// Details[0] may be the kept element whose prefab element was renamed away (A1, A2), flagged on its own: only the null is checked
				TestTrue(*FString::Printf(TEXT("'%s': the metadata records the null element at Details[1], as loading leaves it"), *Name.ToString()), Read->Holder.Contains(TEXT(", null]")));
			}
		}
		else if (Holder != nullptr && Kind == TEXT("TInheritedWhole") && bInNullStays)
		{
			// The list saved whole as [null]: loading leaves it so, and the metadata records the null element, not the archetype's element
			const TArray<UObject*> Elements = GetArrayField(*Holder, "Details");
			TestTrue(*FString::Printf(TEXT("'%s' (NonNullableBehavior 0): loading leaves Details as [null]"), *Name.ToString()), Elements.Num() == 1 && Elements[0] == nullptr);
			TestTrue(*FString::Printf(TEXT("'%s': the metadata records the null element, as loading leaves it, and is not flagged"), *Name.ToString()), bAgree && !bFlagged);
		}
		else if (Holder != nullptr && Kind == TEXT("TInheritedWhole"))
		{
			// Loading makes a new object with class defaults in place of the null element (KEB_NullNonNullableElementDefaultConstructed)
			TestTrue(*FString::Printf(TEXT("'%s': loading makes a new object in place of the null element, so the entity reads NotRepresentable"), *Name.ToString()), bFlagged);
		}
		else if (Holder != nullptr && Kind.StartsWith(TEXT("TReplace")))
		{
			const TArray<UObject*> Elements = GetArrayField(*Holder, "Details");
			const int32 Index = Kind == TEXT("TReplace1") ? 1 : 0;
			const UObject* Element = Elements.IsValidIndex(Index) ? Elements[Index] : nullptr;
			const FDoubleProperty* Scale = Element != nullptr ? CastField<FDoubleProperty>(FindByVerseName(Element->GetClass(), "Scale")) : nullptr;
			TestTrue(*FString::Printf(TEXT("'%s' (KEB_NullNonNullableElementDefaultConstructed): loading put an object of the array's element class at Details[%d]"), *Name.ToString(), Index), Element != nullptr && Element->GetClass() == DetailClass);
			TestTrue(*FString::Printf(TEXT("'%s' (KEB_NullNonNullableElementDefaultConstructed): named after its class under the holder"), *Name.ToString()), Element != nullptr && Element->GetOuter() == Holder && Element->GetName().StartsWith(DetailClass->GetName() + TEXT("_")));
			TestTrue(*FString::Printf(TEXT("'%s' (KEB_NullNonNullableElementDefaultConstructed): with class defaults (Scale 1)"), *Name.ToString()), Scale != nullptr && Scale->GetPropertyValue_InContainer(Element) == 1.0);
		}
	}
	// KEB_NullNonNullableElementDefaultConstructed: the engine's default, under which loading makes those objects (2, CreateDefaultObjectIfPossible)
	if (bInNullStays)
	{
		TestTrue(TEXT("CoreUObject.NonNullableBehavior is 0 (leave the reference null) for the whole run"), NonNullableVariable->GetInt() == 0);
	}
	else
	{
		TestTrue(TEXT("KEB_NullNonNullableElementDefaultConstructed: CoreUObject.NonNullableBehavior is 2 (create a default object)"), NonNullableVariable->GetInt() == 2);
	}
	AddInfo(FString::Printf(TEXT("%d instances: %d agree with loading, %d flagged NotRepresentable."), Subjects.Num(), NumAgree, NumFlagged));
	TestTrue(TEXT("Some instances agree with loading"), NumAgree > 0);
	TestTrue(TEXT("Some instances are flagged"), NumFlagged > 0);

	// The nested array cases against loading
	RunNestedArrayStep([&]() -> bool
	{
		for (int32 Index = 0; Index < NestedSubjects.Num(); ++Index)
		{
			const FName Name = NestedSubjects[Index];
			const verse::entity* Loaded = FindInLevel(World, Name);
			const verse::component* Holder = Loaded != nullptr ? FindComponentNamed(*Loaded, HolderComponentName) : nullptr;
			const FString Live = Loaded == nullptr ? FString(TEXT("not loaded")) : Holder != nullptr ? DescribeObject(*Holder) : FString(TEXT("no holder"));
			const FMetaDataRead* Read = NestedFromMetaData.Find(Name);
			if (!TestNotNull(*FString::Printf(TEXT("'%s' is read from the metadata"), *Name.ToString()), Read))
			{
				continue;
			}
			// The scenario: loading gives the new Detail both elements of its class defaults' Noises, and none where the level saved the list empty
			const UObject* LoadedDetail = Holder != nullptr ? DetailField->GetObjectPropertyValue_InContainer(Holder) : nullptr;
			const TArray<UObject*> LoadedNoises = LoadedDetail != nullptr ? GetArrayField(*LoadedDetail, "Noises") : TArray<UObject*>();
			const int32 ExpectedNoises = NestedKinds[Index] == TEXT("NEmptied") ? 0 : 2;
			TestTrue(*FString::Printf(TEXT("Scenario: '%s' loads its Detail of entity_metadata_nested_list_detail with %d Noises"), *Name.ToString(), ExpectedNoises), LoadedDetail != nullptr && LoadedDetail->GetClass() == ListDetailClass && LoadedNoises.Num() == ExpectedNoises && !LoadedNoises.Contains(nullptr));
			if (NestedKinds[Index] == TEXT("NEmptied"))
			{
				TestTrue(TEXT("NEmptied: the list the level saved empty is represented, so the metadata agrees with loading"), Read->Holder == Live);
			}
			const bool bAgree = Read->Holder == Live;
			const bool bFlagged = EnumHasAnyFlags(Read->Issues, EIssue::NotRepresentable);
			AddInfo(FString::Printf(TEXT("'%s': %s, %s (issues %s, components read %s). Loading: %s | metadata: %s"), *Name.ToString(), bAgree ? TEXT("agrees") : TEXT("differs"), bFlagged ? TEXT("flagged") : TEXT("not flagged"), *LexToString(Read->Issues), LexToString(Read->ComponentsStatus), *Live, *Read->Holder));
			if (bAgree)
			{
				TestFalse(*FString::Printf(TEXT("'%s': the metadata agrees with loading, so it is not flagged"), *Name.ToString()), bFlagged);
			}
			else
			{
				TestTrue(*FString::Printf(TEXT("'%s': the metadata differs from loading, so the entity reads NotRepresentable"), *Name.ToString()), bFlagged);
			}
			if (bFlagged)
			{
				TestTrue(*FString::Printf(TEXT("'%s': a reader of a NotRepresentable entity returns Unavailable"), *Name.ToString()), Read->ComponentsStatus == Read::EReadStatus::Unavailable);
			}
		}
		// The element the save left out is one the metadata does not represent, though the level holds an entry for the other element
		TestTrue(TEXT("NTransient1: the level holds no entry for a class default element of Noises, so the entity reads NotRepresentable"), NestedFromMetaData.Contains(NestedSubjects[1]) && EnumHasAnyFlags(NestedFromMetaData[NestedSubjects[1]].Issues, EIssue::NotRepresentable));
		TestTrue(TEXT("NCtrl: every class default element of Noises has its entry, so the entity is not flagged"), NestedFromMetaData.Contains(NestedSubjects[0]) && !EnumHasAnyFlags(NestedFromMetaData[NestedSubjects[0]].Issues, EIssue::NotRepresentable));
		TestTrue(TEXT("NEmptied: the list the level saved empty holds no class default element, so the entity is not flagged"), NestedFromMetaData.Contains(NestedSubjects[2]) && !EnumHasAnyFlags(NestedFromMetaData[NestedSubjects[2]].Issues, EIssue::NotRepresentable));
		return true;
	});
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
