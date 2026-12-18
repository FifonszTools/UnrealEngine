// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/Parity/EntityMetaDataParentChainTest.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "AssetRegistry/PackageReader.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "EntityMetaDataPackageScan.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "EntityMetaDataStore.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "LoadingRules/EntityMetaDataHierarchyLoadingRules.h"
#include "MeshEntityComponent.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "ObjectTools.h"
#include "PackageTools.h"
#include "SceneGraphUtil.h"
#include "UObject/CoreRedirects.h"
#include "UObject/ObjectRedirector.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/PackageStructuredMetadataFormat.h"
#include "UObject/PropertyBagRepository.h"
#include "UObject/ReferenceChainSearch.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectIterator.h"

/** See its declaration (EntityMetaDataTestUtils.h). */
bool UE::EntityMetaData::Tests::Utils::DamagePayloadIn(FName InPackageName, const FSoftObjectPath& InEntityPath, const UScriptStruct& InStruct)
{
	TArray<TPair<FString, FName>> Files;
	FString MainFile;
	if (FPackageName::DoesPackageExist(InPackageName.ToString(), &MainFile))
	{
		Files.Add({ MainFile, InPackageName });
	}
	TArray<FString> Below;
	IFileManager::Get().FindFilesRecursive(Below, *FPaths::ChangeExtension(FPackageName::LongPackageNameToFilename(InPackageName.ToString(), FPackageName::GetAssetPackageExtension()), TEXT("")), TEXT("*.uasset"), /*Files*/ true, /*Directories*/ false);
	for (const FString& File : Below)
	{
		FString LongName;
		if (FPackageName::TryConvertFilenameToLongPackageName(File, LongName))
		{
			Files.Add({ File, FName(*LongName) });
		}
	}
	for (const TPair<FString, FName>& File : Files)
	{
		int64 Start = INDEX_NONE;
		int32 Size = 0;
		{
			FPackageReader Reader;
			if (!Reader.OpenPackageFile(File.Key))
			{
				continue;
			}
			UE::PackageStructuredMetadata::FIndex Index;
			if (!UE::PackageStructuredMetadata::ReadIndex(Reader, Reader.GetPackageFileSummary(), Reader.GetOffsetTable(), Index) || !(Reader.GetNamesView(Index.Names) && Reader.GetImportsView(Index.ImportMap) && Reader.GetExportsView(Index.ExportMap) && Reader.GetSoftObjectPathsView(Index.SoftObjectPaths)))
			{
				continue;
			}
			Index.PackageName = File.Value;
			for (const UE::PackageStructuredMetadata::FEntry& Entry : Index.Entries)
			{
				if (Index.GetObjectPathName(Entry.ObjectIndex) == InEntityPath.ToString() && Index.GetStructPath(Entry) == InStruct.GetPathName())
				{
					Start = Index.BlobStart + Entry.PayloadOffset;
					Size = Entry.PayloadSize;
				}
			}
		}
		TArray<uint8> Bytes;
		if (Start == INDEX_NONE || Size <= 0 || !FFileHelper::LoadFileToArray(Bytes, *File.Key) || Start + Size > Bytes.Num())
		{
			continue;
		}
		FMemory::Memset(Bytes.GetData() + Start, 0xFF, Size);
		return FFileHelper::SaveArrayToFile(Bytes, *File.Key);
	}
	return false;
}

/*
 * The class chain of a prefab as the class metadata reads it from the packages: a parent that leads back to the class, a parent whose metadata
 * cannot be read, a parent reached through a class redirect, a parent whose file is older than an entity its own parent added since, and what
 * an unknown base makes of the entities below it.
 */
namespace UE::EntityMetaData::Tests::ParentChain
{

using namespace UE::EntityMetaData;
using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
using UE::EntityMetaData::Tests::Utils::ScanAndComposeMap;
using UE::EntityMetaData::Tests::Utils::DamagePayloadIn;

static verse::entity* PrefabRootOf(const UEntityPrefab* InPrefab)
{
	return InPrefab != nullptr && InPrefab->GeneratedClass != nullptr ? Cast<verse::entity>(InPrefab->GeneratedClass->GetDefaultObject()) : nullptr;
}

static FTopLevelAssetPath ClassPathOf(const UEntityPrefab* InPrefab)
{
	return InPrefab != nullptr && InPrefab->GeneratedClass != nullptr ? FTopLevelAssetPath(InPrefab->GeneratedClass->GetPathName()) : FTopLevelAssetPath();
}

using UE::EntityMetaData::Tests::Utils::SavePrefab;

/** A child entity of InOutParent with exactly the name InExactName (the editor keeps a unique suffix; code can name it anything). */
static verse::entity* AddExactChild(FName InExactName, verse::entity& InOutParent, UClass* InClass = nullptr)
{
	verse::entity* Child = UE::SceneGraphAPI::CreateEntity(&InOutParent, InClass != nullptr ? InClass : verse::entity::StaticClass(), FName(TEXT("ParentChainExact")));
	if (Child == nullptr)
	{
		return nullptr;
	}
	if (Child->GetFName() != InExactName && !UE::SceneGraphUtil::RenameEntity(Child, InExactName.ToString()))
	{
		Child->Rename(*InExactName.ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
	}
	return Child->GetFName() == InExactName ? Child : nullptr;
}

/** The issues of the store's entity at InPath; unset Found when it is not in the store. */
static EIssue IssuesOf(const FEntityMetaDataStore& InStore, const FSoftObjectPath& InPath, bool& bOutFound)
{
	const FEntityMetaDataId Id = InStore.FindEntity(InPath);
	bOutFound = Id.IsSet();
	return bOutFound ? InStore.GetEntityIssues(Id) : EIssue::None;
}

/** The resolved child node of the node InEntity of InTree with this base name; false when there is none. */
static bool FindResolvedChild(const Read::FResolvedEntityTree& InTree, Read::FResolvedEntityId InEntity, FName InBase, Read::FResolvedEntityId& OutChild)
{
	OutChild = UE::EntityMetaData::Tests::GymLookup::FindResolvedChild(InTree, InEntity, InBase);
	return OutChild.IsSet();
}

/**
 * The issues of a prefab's template node at InBaseNodePath (the names from its class default object down; none: the root); None when there
 * is no such node.
 */
static EIssue TemplateIssues(const FEntityClassMetaData& InClass, TConstArrayView<FName> InBaseNodePath, bool& bOutFound)
{
	FEntityMetaDataId Current;
	InClass.Templates.ForEachRoot([&Current](FEntityMetaDataId Root)
	{
		if (!Current.IsSet())
		{
			Current = Root;
		}
	});
	for (const FName Base : InBaseNodePath)
	{
		FEntityMetaDataId Found;
		InClass.Templates.ForEachChild(Current, [&InClass, &Found, Base](FEntityMetaDataId Child)
		{
			if (!Found.IsSet() && BaseNameOf(InClass.Templates.GetRecord(Child).Name) == Base)
			{
				Found = Child;
			}
		});
		Current = Found;
		if (!Current.IsSet())
		{
			break;
		}
	}
	bOutFound = Current.IsSet();
	return bOutFound ? InClass.Templates.GetEntityIssues(Current) : EIssue::None;
}

/** Leaves the content of a test out of memory and the class metadata (its files are deleted by the test's content folder). */
static void ForgetContent(const FString& InFolderPackage)
{
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	TArray<UPackage*> Packages;
	for (TObjectIterator<UPackage> It; It; ++It)
	{
		if (UE::EntityMetaData::Tests::Utils::IsPackageNameUnder(It->GetName(), InFolderPackage))
		{
			Packages.Add(*It);
		}
	}
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	for (UPackage* Package : Packages)
	{
		Package->ClearDirtyFlag();
		ResetLoaders(Package);
		if (ClassMetaData != nullptr)
		{
			ClassMetaData->InvalidatePackage(Package->GetFName());
		}
	}
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
}

/**
 * Saves InOutPrefab's package cooked for editor (PKG_FilterEditorOnly) through the editor's save. True when it saved.
 *
 * Why the generated class gets RF_Standalone for the save: in a cooked package the asset registry skips the blueprint
 * (FFiltering::ShouldSkipAsset), so the save takes the generated class as the package's asset, and it refuses an asset without the
 * flag (SavePackage2: saving would lose data), which a generated class does not have.
 *
 * The save compiles the prefab while its generated class has the flag, and the compile's reinstancing copy of that class (REINST_<class>,
 * in the transient package, duplicated with the class's flags) keeps it: a standalone copy that holds the class default object and the
 * parent class in memory for the rest of the session. The flag is cleared on those copies too.
 */
static bool SaveCookedForEditor(UEntityPrefab& InOutPrefab)
{
	UPackage* Package = InOutPrefab.GetPackage();
	UClass* GeneratedClass = InOutPrefab.GeneratedClass;
	const bool bWasStandalone = GeneratedClass != nullptr && GeneratedClass->HasAnyFlags(RF_Standalone);
	if (GeneratedClass != nullptr)
	{
		GeneratedClass->SetFlags(RF_Standalone);
	}
	Package->SetPackageFlags(PKG_FilterEditorOnly);
	Package->MarkPackageDirty();
	const bool bSaved = UEditorLoadingAndSavingUtils::SavePackages({ Package }, /*bOnlyDirty*/ false);
	Package->ClearPackageFlags(PKG_FilterEditorOnly);
	if (GeneratedClass != nullptr && !bWasStandalone)
	{
		GeneratedClass->ClearFlags(RF_Standalone);
		const FString ReinstancePrefix = FString(TEXT("REINST_")) + GeneratedClass->GetName();
		ForEachObjectWithOuter(GetTransientPackage(), [&ReinstancePrefix](UObject* Object)
		{
			if (Object->IsA<UClass>() && Object->HasAnyFlags(RF_Standalone) && Object->GetName().StartsWith(ReinstancePrefix))
			{
				Object->ClearFlags(RF_Standalone);
			}
		}, EGetObjectsFlags::None);
	}
	return bSaved;
}

} // namespace UE::EntityMetaData::Tests::ParentChain

/**
 * A prefab whose parent class leads back to it, as the delete dialog's Replace References leaves it.
 *
 * Content: a prefab B, a prefab A derived from B, both saved, and a map placing an instance of A. Then B is consolidated into A
 * (ObjectTools::ConsolidateObjects(A, {B})) and only the packages the consolidation reports are saved. B's package then holds redirectors
 * to A's objects, while A's file still names B_C as A's parent (A is reparented in memory only). Loading such an A in a later session
 * crashes.
 *
 * Outcome: the class metadata reads A as a class whose parent chain loops back to A, once, with one warning naming both classes, and
 * caches A unreadable (EEntityClassPackageState::ParentChainCycle) instead of walking the chain forever. The map's instance of A then reads
 * BaseUnavailable, and the read of the map finishes. The test guards both cycle guards (the class metadata's LeadsBackToClassBeingRead
 * and the visited set of WalkClassChain): without them the walk has no bound and follows the chain forever.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataParentChainCycleTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ParentChain.ParentCycle", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataParentChainCycleTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ParentChain;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ParentChainCycle"));
	const FString Folder = TestContent.GetPackagePath();
	// The files left are a parent cycle loading crashes on: they never outlive the test
	ON_SCOPE_EXIT
	{
		ForgetContent(Folder);
	};

	UEntityPrefab* B = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Cycle_B"), Folder / TEXT("Cycle_B"));
	UTEST_NOT_NULL("B created", B);
	UE::SceneGraphAPI::CreateEntity(PrefabRootOf(B), verse::entity::StaticClass(), FName(TEXT("BChild")));
	UTEST_TRUE("B saved", SavePrefab(*B));
	UEntityPrefab* A = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(B->GeneratedClass), TEXT("Cycle_A"), Folder / TEXT("Cycle_A"));
	UTEST_NOT_NULL("A created", A);
	UE::SceneGraphAPI::CreateEntity(PrefabRootOf(A), verse::entity::StaticClass(), FName(TEXT("AChild")));
	UTEST_TRUE("A saved", SavePrefab(*A));
	const FTopLevelAssetPath ClassA = ClassPathOf(A);
	const FTopLevelAssetPath ClassB = ClassPathOf(B);

	const FString MapPath = Folder / TEXT("Cycle_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(A->GeneratedClass)).SetEntityName(TEXT("Cycle_Instance")));
	UTEST_NOT_NULL("Instance of A placed", Instance);
	const FSoftObjectPath InstancePath(Instance);
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);

	// What the delete dialog's Replace References does, then the save it offers: the packages the consolidation reports
	TArray<UObject*> ToConsolidate = { B };
	ObjectTools::FConsolidationResults Results = ObjectTools::ConsolidateObjects(A, ToConsolidate, /*bShowDeleteConfirmation*/ false);
	TArray<UPackage*> Dirtied;
	for (UPackage* Package : Results.DirtiedPackages)
	{
		Dirtied.Add(Package);
	}
	UTEST_TRUE("The packages the consolidation reports saved", !Dirtied.IsEmpty() && UEditorLoadingAndSavingUtils::SavePackages(Dirtied, /*bOnlyDirty*/ false));
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	FString FileB;
	FSoftObjectPath Destination;
	UTEST_TRUE("B's file holds a redirector from B_C to A_C", FPackageName::DoesPackageExist(ClassB.GetPackageName().ToString(), &FileB) && ReadRedirectorDestination(FileB, ClassB.GetAssetName(), Destination) && Destination.GetAssetPath() == ClassA);

	AddExpectedMessage(TEXT("derives from itself through"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ 1);
	// A unreadable, the scan below reports the instance of A not usable (BaseUnavailable), and the children of A's and B's templates under it,
	// AChild and BChild
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);
	ClassMetaData->InvalidatePackage(ClassA.GetPackageName());
	ClassMetaData->InvalidatePackage(ClassB.GetPackageName());
	TestNull(TEXT("A, whose parent leads back to it, has no metadata"), ClassMetaData->FindOrLoad(ClassA));
	TestTrue(FString::Printf(TEXT("A's package state is ParentChainCycle (%d)"), int32(ClassMetaData->GetPackageState(ClassA))), ClassMetaData->GetPackageState(ClassA) == EEntityClassPackageState::ParentChainCycle);
	TestNull(TEXT("Asked again: still no metadata, from the cache (no second warning)"), ClassMetaData->FindOrLoad(ClassA));

	FEntityMetaDataStore Store;
	ScanAndComposeMap(MapPath, ClassMetaData, Store);
	bool bFound = false;
	const EIssue Issues = IssuesOf(Store, InstancePath, bFound);
	UTEST_TRUE("The read of the map finished and holds the instance of A", bFound);
	TestTrue(FString::Printf(TEXT("The instance of A reads BaseUnavailable (issues: %s)"), *LexToString(Issues)), EnumHasAnyFlags(Issues, EIssue::BaseUnavailable));
	TArray<TPair<FName, FTopLevelAssetPath>> Components;
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	const Read::FReadResult Read = Read::GetComponentClasses(*Tree, Tree->FindByStoreEntity(Store.FindEntity(InstancePath)), Components);
	TestEqual(TEXT("The instance of A's component classes read Unavailable"), FString(LexToString(Read.Status)), FString(LexToString(Read::EReadStatus::Unavailable)));
	return true;
}

/**
 * A prefab D deriving from a prefab P loading finds but whose metadata cannot be read (P saved cooked for editor: loading loads its class
 * without the compile on load the metadata's prefab rules follow, EEntityClassPackageState::CookedForEditor): what D inherits from P is unknown.
 * D's template entities read BaseUnavailable, D's template child too (an unknown base makes the subtree unknown), and so do an instance of D
 * placed in a map and the instance's template child, instead of reading D's values over class defaults as valid. With P saved again
 * normally, nothing is flagged. The test guards that such a parent does not end the chain silently, as a native class does.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataParentChainUnreadableParentTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ParentChain.UnreadableParent", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataParentChainUnreadableParentTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ParentChain;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ParentChainUnreadable"));
	const FString Folder = TestContent.GetPackagePath();
	ON_SCOPE_EXIT
	{
		ForgetContent(Folder);
	};

	UEntityPrefab* P = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Unreadable_P"), Folder / TEXT("Unreadable_P"));
	UTEST_NOT_NULL("P created", P);
	UE::SceneGraphAPI::CreateEntity(PrefabRootOf(P), verse::entity::StaticClass(), FName(TEXT("PChild")));
	UTEST_TRUE("P saved", SavePrefab(*P));
	UEntityPrefab* D = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(P->GeneratedClass), TEXT("Unreadable_D"), Folder / TEXT("Unreadable_D"));
	UTEST_NOT_NULL("D created", D);
	UE::SceneGraphAPI::CreateEntity(PrefabRootOf(D), verse::entity::StaticClass(), FName(TEXT("DChild")));
	UTEST_TRUE("D saved", SavePrefab(*D));
	const FTopLevelAssetPath ClassD = ClassPathOf(D);

	const FString MapPath = Folder / TEXT("Unreadable_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(D->GeneratedClass)).SetEntityName(TEXT("Unreadable_Instance")));
	UTEST_NOT_NULL("Instance of D placed", Instance);
	const FSoftObjectPath InstancePath(Instance);
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);

	auto Check = [this, ClassMetaData, &ClassD, &MapPath, &InstancePath](const TCHAR* Label, bool bExpectUnknown)
	{
		const FEntityClassMetaData* ClassMetaDataD = ClassMetaData->FindOrLoad(ClassD);
		if (!TestNotNull(*FString::Printf(TEXT("%s: D is read"), Label), ClassMetaDataD))
		{
			return;
		}
		bool bRoot = false;
		bool bChild = false;
		const EIssue RootIssues = TemplateIssues(*ClassMetaDataD, {}, bRoot);
		const FName DChildBase[] = { FName(TEXT("DChild")) };
		const EIssue ChildIssues = TemplateIssues(*ClassMetaDataD, DChildBase, bChild);
		TestTrue(*FString::Printf(TEXT("%s: D's root and child templates are read"), Label), bRoot && bChild);
		TestEqual(*FString::Printf(TEXT("%s: D's root template BaseUnavailable (issues: %s)"), Label, *LexToString(RootIssues)), EnumHasAnyFlags(RootIssues, EIssue::BaseUnavailable), bExpectUnknown);
		TestEqual(*FString::Printf(TEXT("%s: D's child template BaseUnavailable (issues: %s)"), Label, *LexToString(ChildIssues)), EnumHasAnyFlags(ChildIssues, EIssue::BaseUnavailable), bExpectUnknown);

		FEntityMetaDataStore Store;
		ScanAndComposeMap(MapPath, ClassMetaData, Store);
		bool bFound = false;
		const EIssue InstanceIssues = IssuesOf(Store, InstancePath, bFound);
		if (!TestTrue(*FString::Printf(TEXT("%s: the instance of D is read"), Label), bFound))
		{
			return;
		}
		TestEqual(*FString::Printf(TEXT("%s: the instance of D BaseUnavailable (issues: %s)"), Label, *LexToString(InstanceIssues)), EnumHasAnyFlags(InstanceIssues, EIssue::BaseUnavailable), bExpectUnknown);
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		const Read::FResolvedEntityId Resolved = Tree->FindByStoreEntity(Store.FindEntity(InstancePath));
		Read::FResolvedEntityId Child;
		if (TestTrue(*FString::Printf(TEXT("%s: the instance lists D's child"), Label), FindResolvedChild(*Tree, Resolved, FName(TEXT("DChild")), Child)))
		{
			const EIssue Issues = Read::GetResolvedEntityIssues(*Tree, Child);
			TestEqual(*FString::Printf(TEXT("%s: the instance's child BaseUnavailable (issues: %s)"), Label, *LexToString(Issues)), EnumHasAnyFlags(Issues, EIssue::BaseUnavailable), bExpectUnknown);
		}
	};

	// P saved cooked for editor
	AddExpectedMessagePlain(TEXT("is cooked for editor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	// With P cooked for editor, the first Check reports D's root template, DChild and the PChild D inherits not usable (BaseUnavailable), then
	// the instance of D and the same two children under it; with P saved again, nothing is reported
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 6);
	UPackage* PackageP = P->GetPackage();
	UTEST_TRUE("P saved cooked for editor", SaveCookedForEditor(*P));
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	TestTrue(TEXT("P reads CookedForEditor"), ClassMetaData->GetPackageState(ClassPathOf(P)) == EEntityClassPackageState::CookedForEditor);
	Check(TEXT("P cooked for editor"), /*bExpectUnknown*/ true);

	// P saved again normally: its metadata is used
	PackageP->MarkPackageDirty();
	UTEST_TRUE("P saved again", UEditorLoadingAndSavingUtils::SavePackages({ PackageP }, /*bOnlyDirty*/ false));
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	Check(TEXT("P saved again"), /*bExpectUnknown*/ false);
	return true;
}

/**
 * The parent class a prefab's file names follows the class redirects, as the linker follows them for the super import. Content: two
 * prefabs P and P2 (P2 with a child entity), and a prefab D saved deriving from P; then a class redirect from P's class to P2's (a plugin
 * renaming its class leaves one in its config). The class metadata reads D's parent as P2, and D's templates then fold P2's levels, as
 * loading builds D over P2, rather than the parent P the file names. Without the redirect, D's parent is P again.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataParentChainRedirectedParentTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.ParentChain.RedirectedParent", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataParentChainRedirectedParentTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ParentChain;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ParentChainRedirect"));
	const FString Folder = TestContent.GetPackagePath();
	TArray<FCoreRedirect> Redirects;
	const TCHAR* RedirectSource = TEXT("EntityMetaDataParentChainTest");
	ON_SCOPE_EXIT
	{
		if (!Redirects.IsEmpty())
		{
			FCoreRedirects::RemoveRedirectList(Redirects, RedirectSource);
		}
		ForgetContent(Folder);
	};

	UEntityPrefab* P = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Redirect_P"), Folder / TEXT("Redirect_P"));
	UTEST_NOT_NULL("P created", P);
	UTEST_TRUE("P saved", SavePrefab(*P));
	UEntityPrefab* P2 = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Redirect_P2"), Folder / TEXT("Redirect_P2"));
	UTEST_NOT_NULL("P2 created", P2);
	UE::SceneGraphAPI::CreateEntity(PrefabRootOf(P2), verse::entity::StaticClass(), FName(TEXT("P2Child")));
	UTEST_TRUE("P2 saved", SavePrefab(*P2));
	UEntityPrefab* D = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(P->GeneratedClass), TEXT("Redirect_D"), Folder / TEXT("Redirect_D"));
	UTEST_NOT_NULL("D created", D);
	UTEST_TRUE("D saved", SavePrefab(*D));
	const FTopLevelAssetPath ClassP = ClassPathOf(P);
	const FTopLevelAssetPath ClassP2 = ClassPathOf(P2);
	const FTopLevelAssetPath ClassD = ClassPathOf(D);

	{
		const FEntityClassMetaData* Before = ClassMetaData->FindOrLoad(ClassD);
		UTEST_NOT_NULL("Before: D is read", Before);
		TestEqual(TEXT("Before: D's parent is P"), Before->ParentClassPath, ClassP);
	}

	Redirects.Add(FCoreRedirect(ECoreRedirectFlags::Type_Class, FCoreRedirectObjectName(ClassP), FCoreRedirectObjectName(ClassP2)));
	FCoreRedirects::AddRedirectList(Redirects, RedirectSource);
	ClassMetaData->InvalidatePackage(ClassD.GetPackageName());
	const FEntityClassMetaData* After = ClassMetaData->FindOrLoad(ClassD);
	UTEST_NOT_NULL("Redirected: D is read", After);
	TestEqual(TEXT("Redirected: D's parent is P2, as the class redirect leads"), After->ParentClassPath, ClassP2);
	TArray<FTopLevelAssetPath> Chain;
	ClassMetaData->WalkClassChain(ClassD, [&Chain](const FTopLevelAssetPath& Path, const FEntityClassMetaData* Class)
	{
		Chain.Add(Class != nullptr ? Class->ClassPath : Path);
		return true;
	});
	TestTrue(TEXT("Redirected: D's class chain goes through P2's metadata"), Chain.Num() >= 2 && Chain[1] == ClassP2 && ClassMetaData->FindOrLoad(ClassP2) != nullptr);

	FCoreRedirects::RemoveRedirectList(Redirects, RedirectSource);
	Redirects.Reset();
	ClassMetaData->InvalidatePackage(ClassD.GetPackageName());
	const FEntityClassMetaData* Restored = ClassMetaData->FindOrLoad(ClassD);
	TestTrue(TEXT("Control: without the redirect D's parent is P again"), Restored != nullptr && Restored->ParentClassPath == ClassP);
	return true;
}

/**
 * Whether an entity of a prefab's template is inherited does not depend on its parent prefab's file alone.
 *
 * Content: a prefab G and a prefab P derived from G, both saved. G then gains a child entity E (with a child entity Child) and is saved;
 * P is never saved again, so P's file lacks E. A prefab Leaf, derived from P and created in the same session (so Leaf inherits E through
 * P in memory), saves E's children in their own packages, removes E.Child (a removal placeholder) and is saved alone. A map places
 * InstLeaf, an instance of Leaf.
 *
 * Outcome: loading InstLeaf in a fresh session keeps InstLeaf.E.Child (measured): E is inherited, and the removal placeholders of an
 * inherited template entity are not applied (HierarchyLoadingRules::IsRemovalPlaceholderAppliedByLoading). The metadata finds E inherited by
 * walking the parent chain, P then its parent G (P's file lacks E, G's file has E), and keeps Child, as for the control chain where P was
 * saved again after G gained E. The test guards that parent chain walk: asking P's file only, the stale chain would drop Child.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataParentChainStaleParentFileTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ParentChain.StaleParentFile", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataParentChainStaleParentFileTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ParentChain;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ParentChainStale"));
	const FString Folder = TestContent.GetPackagePath();
	ON_SCOPE_EXIT
	{
		ForgetContent(Folder);
	};

	// When the test's folder ends (FScopedTestContentFolder), the assets of its packages in memory are reported deleted to the asset registry
	// (FAssetRegistryModule::AssetDeleted) before the registry has processed the directory watcher's events for the files the test saved: it
	// then reports such a file, here those of Leaf's E and of the removal placeholder of E's Child, as modified on disk after its package was
	// marked deleted in the editor. When the watcher delivers the events is not up to the test, so any number is accepted
	AddExpectedMessagePlain(TEXT("package was marked as deleted in editor, but has been modified on disk"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	for (const bool bResaveP : { false, true })
	{
		const FString Chain = bResaveP ? TEXT("Fresh") : TEXT("Stale");
		UEntityPrefab* G = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), FString::Printf(TEXT("%s_G"), *Chain), Folder / FString::Printf(TEXT("%s_G"), *Chain));
		UTEST_NOT_NULL("G created", G);
		UTEST_TRUE("G saved", SavePrefab(*G));
		UEntityPrefab* P = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(G->GeneratedClass), FString::Printf(TEXT("%s_P"), *Chain), Folder / FString::Printf(TEXT("%s_P"), *Chain));
		UTEST_NOT_NULL("P created", P);
		UTEST_TRUE("P saved", SavePrefab(*P));
		verse::entity* E = UE::SceneGraphAPI::CreateEntity(PrefabRootOf(G), verse::entity::StaticClass(), FName(TEXT("E")));
		UTEST_NOT_NULL("G gains E", E);
		UE::SceneGraphAPI::CreateEntity(E, verse::entity::StaticClass(), FName(TEXT("Child")));
		UTEST_TRUE("G saved with E", SavePrefab(*G));
		if (bResaveP)
		{
			P->MarkPackageDirty();
			UTEST_TRUE("P saved again after G gained E (control)", SavePrefab(*P));
		}
		UEntityPrefab* Leaf = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(P->GeneratedClass), FString::Printf(TEXT("%s_Leaf"), *Chain), Folder / FString::Printf(TEXT("%s_Leaf"), *Chain));
		UTEST_NOT_NULL("Leaf created", Leaf);
		verse::entity* LeafRoot = PrefabRootOf(Leaf);
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(LeafRoot, true);
		verse::entity* LeafE = nullptr;
		for (TNonNullPtr<verse::entity> Child : LeafRoot->GetEntities())
		{
			LeafE = BaseNameOf(Child->GetFName()) == FName(TEXT("E")) ? Child.Get() : LeafE;
		}
		UTEST_NOT_NULL("Leaf inherits E", LeafE);
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(LeafE, true);
		verse::entity* Removed = LeafE->GetEntities().Num() > 0 ? LeafE->GetEntities()[0].Get() : nullptr;
		UTEST_NOT_NULL("Leaf's E has its child", Removed);
		UTEST_TRUE("Leaf removes E's child", UE::SceneGraphAPI::RemoveOwnedEntity(LeafE, Removed));
		UTEST_TRUE("Leaf saved alone, without a compile", UEditorLoadingAndSavingUtils::SavePackages({ Leaf->GetPackage() }, /*bOnlyDirty*/ false));
		UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();

		const FString MapPath = Folder / FString::Printf(TEXT("%s_Map"), *Chain);
		UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();
		verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
		verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Leaf->GeneratedClass)).SetEntityName(TEXT("InstLeaf")));
		UTEST_NOT_NULL("Instance of Leaf placed", Instance);
		const FSoftObjectPath InstancePath(Instance);
		UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);

		FEntityMetaDataStore Store;
		ScanAndComposeMap(MapPath, ClassMetaData, Store);
		const FEntityMetaDataId InstanceId = Store.FindEntity(InstancePath);
		UTEST_TRUE(*FString::Printf(TEXT("%s: the instance of Leaf is read"), *Chain), InstanceId.IsSet());
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		const Read::FResolvedEntityId Resolved = Tree->FindByStoreEntity(InstanceId);
		Read::FResolvedEntityId ResolvedE;
		UTEST_TRUE(*FString::Printf(TEXT("%s: the instance lists E"), *Chain), FindResolvedChild(*Tree, Resolved, FName(TEXT("E")), ResolvedE));
		Read::FResolvedEntityId ResolvedChild;
		TestTrue(*FString::Printf(TEXT("%s: E keeps Child, as loading keeps it (the placeholder of an inherited template entity is not applied)"), *Chain), FindResolvedChild(*Tree, ResolvedE, FName(TEXT("Child")), ResolvedChild));
	}
	return true;
}

/**
 * Under an entity whose base is unknown everything is unknown, the own records of the entities under it included. And a record written with
 * no base, which loading merges with a same-name entity a prefab gained since, gets the base checks of a record relative to a prefab.
 *
 * One map, four instances, each of its own prefab (P0, D1, D2, D3):
 * - I0, an instance of P0 (P0 is saved without entity metadata, so I0's base is unknown), with a child entity Added that I0's level added
 *   (a record of its own, with no base of its own): Added reads BaseUnavailable, as I0 does.
 * - I1, an instance of D1, with a child entity X added at I1's level. D1 then gains an entity of exactly X's name (code-made names; the
 *   editor keeps a unique suffix), whose record in D1's file is damaged. Loading merges I1.X with D1's X, whose values are unknown, so I1.X
 *   reads BaseUnavailable.
 * - I2, an instance of D2, with a child entity X likewise. D2 gains an X that is an instance of a prefab N saved cooked for editor (D2's X
 *   is BaseUnavailable). I2.X, merged with D2's X, reads BaseUnavailable.
 * - I3, an instance of a prefab D3 derived from a prefab P3. P3 gains a child entity Late after D3 is saved (D3's file has no Late), then
 *   P3 is saved cooked for editor (P3's metadata cannot be read, so I3's levels end at D3). I3 inherits Late in memory and the map adds a
 *   mesh to it (a record of its own, not created at I3's level). No readable level names Late, and P3, nearer than none of them, may hold
 *   it: whether loading creates I3.Late is unknown, so I3.Late reads BaseUnavailable, is kept among I3's children and reads Unavailable,
 *   not TemplateChildMissing (NotPresent, as if loading dropped it).
 *
 * The test guards that an unknown base is handed down (else I0's Added reads valid), that a whole record is checked against its bases
 * too (else I1.X and I2.X read valid), and that a child no readable level names under a parent whose levels end at an unreadable prefab is
 * kept as unknown (else I3.Late reads TemplateChildMissing).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataParentChainUnknownBaseTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ParentChain.UnknownBase", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataParentChainUnknownBaseTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ParentChain;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	// The test damages one of its own records on purpose, so the test folder's packages are not checked the way PackageTables checks them
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ParentChainUnknownBase"), /*bCheckPackageTables*/ false);
	const FString Folder = TestContent.GetPackagePath();
	ON_SCOPE_EXIT
	{
		ForgetContent(Folder);
	};
	AddExpectedMessagePlain(TEXT("was saved without entity metadata"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	AddExpectedMessagePlain(TEXT("structured metadata payload"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	AddExpectedMessagePlain(TEXT("is cooked for editor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	// The entities whose base is unknown are reported not usable (BaseUnavailable): I0, its Added and its P0Child when the map is saved (3);
	// then, read for the scan, D2's X (an instance of N, cooked for editor) and D3's root template (P3 cooked for editor) (2), and in the map
	// I0, Added and P0Child, I1.X, I2.X, I3 and I3.Late (7)
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 12);

	UEntityPrefab* P0 = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Unknown_P0"), Folder / TEXT("Unknown_P0"));
	UTEST_NOT_NULL("P0 created", P0);
	UE::SceneGraphAPI::CreateEntity(PrefabRootOf(P0), verse::entity::StaticClass(), FName(TEXT("P0Child")));
	{
		const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar WithoutMetaData(UE::EntityMetaData::Tests::Utils::SettingNames::PackageStructuredMetadata, false);
		UTEST_TRUE("Entity metadata off for P0's save", WithoutMetaData.CheckApplied(*this));
		UTEST_TRUE("P0 saved without entity metadata", SavePrefab(*P0));
	}
	UEntityPrefab* D1 = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Unknown_D1"), Folder / TEXT("Unknown_D1"));
	UTEST_NOT_NULL("D1 created", D1);
	UTEST_TRUE("D1 saved", SavePrefab(*D1));
	UEntityPrefab* D2 = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Unknown_D2"), Folder / TEXT("Unknown_D2"));
	UTEST_NOT_NULL("D2 created", D2);
	UTEST_TRUE("D2 saved", SavePrefab(*D2));
	// D3 derived from P3, saved before P3 gains Late: D3's file has no Late
	UEntityPrefab* P3 = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Unknown_P3"), Folder / TEXT("Unknown_P3"));
	UTEST_NOT_NULL("P3 created", P3);
	UTEST_TRUE("P3 saved", SavePrefab(*P3));
	UEntityPrefab* D3 = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(P3->GeneratedClass), TEXT("Unknown_D3"), Folder / TEXT("Unknown_D3"));
	UTEST_NOT_NULL("D3 created", D3);
	UTEST_TRUE("D3 saved", SavePrefab(*D3));
	// Never null (TNotNull): I3 finds Late by name below
	UE::SceneGraphAPI::CreateEntity(PrefabRootOf(P3), verse::entity::StaticClass(), FName(TEXT("Late")));
	UTEST_TRUE("P3 saved with Late", SavePrefab(*P3));

	const FString MapPath = Folder / TEXT("Unknown_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* I0 = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(P0->GeneratedClass)).SetEntityName(TEXT("Unknown_I0")));
	verse::entity* I1 = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(D1->GeneratedClass)).SetEntityName(TEXT("Unknown_I1")));
	verse::entity* I2 = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(D2->GeneratedClass)).SetEntityName(TEXT("Unknown_I2")));
	verse::entity* I3 = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(D3->GeneratedClass)).SetEntityName(TEXT("Unknown_I3")));
	UTEST_NOT_NULL("Four instances placed: Unknown_I0", I0);
	UTEST_NOT_NULL("Four instances placed: Unknown_I1", I1);
	UTEST_NOT_NULL("Four instances placed: Unknown_I2", I2);
	UTEST_NOT_NULL("Four instances placed: Unknown_I3", I3);
	verse::entity* Late3 = UE::EntityMetaData::Tests::GymLookup::FindChildEntity(I3, FName(TEXT("Late")));
	UTEST_NOT_NULL("I3 inherits Late (through D3 in memory)", Late3);
	UTEST_NOT_NULL("The map adds a mesh to I3.Late", UE::SceneGraphAPI::CreateComponent(Late3, verse::mesh_component::StaticClass()));
	const FSoftObjectPath I3Path(I3);
	const FSoftObjectPath Late3Path(Late3);
	verse::entity* Added = UE::SceneGraphAPI::CreateEntity(I0, verse::entity::StaticClass(), FName(TEXT("Added")));
	verse::entity* X1 = UE::SceneGraphAPI::CreateEntity(I1, verse::entity::StaticClass(), FName(TEXT("X")));
	verse::entity* X2 = UE::SceneGraphAPI::CreateEntity(I2, verse::entity::StaticClass(), FName(TEXT("X")));
	UTEST_NOT_NULL("Children added at the instances' level: I0's Added", Added);
	UTEST_NOT_NULL("Children added at the instances' level: I1's X", X1);
	UTEST_NOT_NULL("Children added at the instances' level: I2's X", X2);
	const FSoftObjectPath I0Path(I0);
	const FSoftObjectPath AddedPath(Added);
	const FSoftObjectPath X1Path(X1);
	const FSoftObjectPath X2Path(X2);
	const FName X1Name = X1->GetFName();
	const FName X2Name = X2->GetFName();
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);

	// D1 gains X, whose record is then damaged in D1's file
	verse::entity* D1X = AddExactChild(X1Name, *PrefabRootOf(D1));
	UTEST_NOT_NULL("D1 gains an entity of X's exact name", D1X);
	UTEST_TRUE("D1 saved with X", SavePrefab(*D1));
	const FSoftObjectPath D1XPath(FindObject<UObject>(PrefabRootOf(D1), *X1Name.ToString()));
	UTEST_TRUE("D1's X record damaged in its file", DamagePayloadIn(D1->GetPackage()->GetFName(), D1XPath, *FEntityMetaDataSavedRecord::StaticStruct()));
	ClassMetaData->InvalidatePackage(D1->GetPackage()->GetFName());

	// N cooked for editor; D2 gains X, an instance of N
	UEntityPrefab* N = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Unknown_N"), Folder / TEXT("Unknown_N"));
	UTEST_NOT_NULL("N created", N);
	FKismetEditorUtilities::CompileBlueprint(N, EBlueprintCompileOptions::SkipSave);
	UTEST_TRUE("N saved cooked for editor", SaveCookedForEditor(*N));
	verse::entity* D2X = AddExactChild(X2Name, *PrefabRootOf(D2), N->GeneratedClass);
	UTEST_NOT_NULL("D2 gains an instance of N of X's exact name", D2X);
	UTEST_TRUE("D2 saved with X", SavePrefab(*D2));

	// P3 saved cooked for editor: its metadata cannot be read
	UTEST_TRUE("P3 saved cooked for editor", SaveCookedForEditor(*P3));
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();

	FEntityMetaDataStore Store;
	ScanAndComposeMap(MapPath, ClassMetaData, Store);
	for (const TPair<const TCHAR*, FSoftObjectPath>& Case : { TPair<const TCHAR*, FSoftObjectPath>(TEXT("I0 (its prefab saved without metadata)"), I0Path), TPair<const TCHAR*, FSoftObjectPath>(TEXT("I0's Added (its parent's base unknown)"), AddedPath), TPair<const TCHAR*, FSoftObjectPath>(TEXT("I1.X (merged with D1's X, whose record is damaged)"), X1Path), TPair<const TCHAR*, FSoftObjectPath>(TEXT("I2.X (merged with D2's X, an instance of a prefab cooked for editor)"), X2Path) })
	{
		bool bFound = false;
		const EIssue Issues = IssuesOf(Store, Case.Value, bFound);
		if (TestTrue(*FString::Printf(TEXT("%s is read"), Case.Key), bFound))
		{
			TestTrue(*FString::Printf(TEXT("%s reads BaseUnavailable (issues: %s)"), Case.Key, *LexToString(Issues)), EnumHasAnyFlags(Issues, EIssue::BaseUnavailable));
		}
	}

	// I3.Late: the scenario first (D3 names no Late, P3 cannot be read, I3.Late has a record of its own not created at its level)
	TestTrue(FString::Printf(TEXT("P3 reads CookedForEditor (%d)"), int32(ClassMetaData->GetPackageState(ClassPathOf(P3)))), ClassMetaData->GetPackageState(ClassPathOf(P3)) == EEntityClassPackageState::CookedForEditor);
	if (const FEntityClassMetaData* ClassD3 = ClassMetaData->FindOrLoad(ClassPathOf(D3)); TestNotNull(TEXT("D3 is read"), ClassD3))
	{
		bool bD3HasLate = false;
		const FName LateBase[] = { FName(TEXT("Late")) };
		TemplateIssues(*ClassD3, LateBase, bD3HasLate);
		TestFalse(TEXT("D3's template has no Late (saved before P3 gained it)"), bD3HasLate);
	}
	const FEntityMetaDataId Late3Id = Store.FindEntity(Late3Path);
	UTEST_TRUE("I3.Late is read", Late3Id.IsSet());
	const FEntityMetaDataSavedRecord* Late3Record = Store.FindMetadata<FEntityMetaDataSavedRecord>(Late3Id);
	TestTrue(TEXT("I3.Late has a record of its own, not created at its level"), Late3Record != nullptr && !Late3Record->bCreatedAtThisLevel);
	const EIssue Late3Issues = Store.GetEntityIssues(Late3Id);
	TestFalse(*FString::Printf(TEXT("I3.Late is not TemplateChildMissing (issues: %s)"), *LexToString(Late3Issues)), EnumHasAnyFlags(Late3Issues, EIssue::TemplateChildMissing));
	TestTrue(*FString::Printf(TEXT("I3.Late reads BaseUnavailable (issues: %s)"), *LexToString(Late3Issues)), EnumHasAnyFlags(Late3Issues, EIssue::BaseUnavailable));
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	Read::FResolvedEntityId ResolvedLate;
	if (TestTrue(TEXT("I3 lists Late among its resolved children"), FindResolvedChild(*Tree, Tree->FindByStoreEntity(Store.FindEntity(I3Path)), FName(TEXT("Late")), ResolvedLate)))
	{
		TArray<TPair<FName, FTopLevelAssetPath>> Components;
		const Read::FReadResult Read = Read::GetComponentClasses(*Tree, ResolvedLate, Components);
		TestEqual(TEXT("I3.Late's component classes read Unavailable"), FString(LexToString(Read.Status)), FString(LexToString(Read::EReadStatus::Unavailable)));
	}
	return true;
}

/**
 * A parent prefab whose file is gone while its class is in memory (a sync deleted the file while a map using it was open): P with a mesh
 * (sort priority 4) on its root, D derived from P overriding nothing, and Q a prefab of its own (the control), with D_Instance (an instance
 * of D) and Q_Instance (an instance of Q) placed in a map M. P's file is deleted on disk, P staying loaded through D, and P's package
 * invalidated as the first read after a sync sees it. Loading in this session would build D_Instance from the P in memory, whose metadata
 * cannot be read: D_Instance reads BaseUnavailable, its component classes Unavailable, instead of D's values without P's level read as
 * valid. Q_Instance, whose chain ends at the native entity class, stays usable.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataParentChainDeletedParentFileTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ParentChain.DeletedParentFileWhileLoaded", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataParentChainDeletedParentFileTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ParentChain;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ParentChainDeletedFile"));
	const FString Folder = TestContent.GetPackagePath();
	ON_SCOPE_EXIT
	{
		ForgetContent(Folder);
	};

	UEntityPrefab* P = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("DeletedFile_P"), Folder / TEXT("DeletedFile_P"));
	UTEST_NOT_NULL("P created", P);
	verse::mesh_component* Mesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(PrefabRootOf(P), verse::mesh_component::StaticClass()));
	UTEST_NOT_NULL("P's mesh", Mesh);
	UE::EntityMetaData::Tests::CombinationMatrix::SetInt64("TranslucencySortPriority", 4, *Mesh);
	UTEST_TRUE("P saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*P));
	UEntityPrefab* D = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(P->GeneratedClass), TEXT("DeletedFile_D"), Folder / TEXT("DeletedFile_D"));
	UTEST_NOT_NULL("D created", D);
	UTEST_TRUE("D saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*D));
	UEntityPrefab* Q = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("DeletedFile_Q"), Folder / TEXT("DeletedFile_Q"));
	UTEST_NOT_NULL("Q created", Q);
	UTEST_TRUE("Q saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Q));
	const FTopLevelAssetPath ClassP = ClassPathOf(P);

	const FString MapPath = Folder / TEXT("DeletedFile_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* InstanceD = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(D->GeneratedClass)).SetEntityName(TEXT("DeletedFile_D_Instance")));
	verse::entity* InstanceQ = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Q->GeneratedClass)).SetEntityName(TEXT("DeletedFile_Q_Instance")));
	UTEST_TRUE("Instances placed", InstanceD != nullptr && InstanceQ != nullptr);
	const FSoftObjectPath InstanceDPath(InstanceD);
	const FSoftObjectPath InstanceQPath(InstanceQ);
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);

	// P's file deleted as a sync does: no editor delete, no unload
	FString PFile;
	UTEST_TRUE("P's file exists", FPackageName::DoesPackageExist(ClassP.GetPackageName().ToString(), &PFile));
	UTEST_TRUE("P's file deleted", IFileManager::Get().Delete(*PFile, /*RequireExists*/ true, /*EvenReadOnly*/ true));
	ClassMetaData->InvalidatePackage(ClassP.GetPackageName());
	// P's file gone, D's root template is reported not usable (BaseUnavailable) each time D's class metadata is read again (2), and the
	// instance of D once
	AddExpectedMessagePlain(TEXT("is not usable: BaseUnavailable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);
	// The canary: P's class is still in memory, loading builds D over it
	UTEST_NOT_NULL("P's class is still in memory", FindObject<UClass>(ClassP));
	TestFalse(TEXT("P's file is gone"), FPackageName::DoesPackageExist(ClassP.GetPackageName().ToString()));

	FEntityMetaDataStore Store;
	ScanAndComposeMap(MapPath, ClassMetaData, Store);
	bool bFoundD = false;
	bool bFoundQ = false;
	const EIssue IssuesD = IssuesOf(Store, InstanceDPath, bFoundD);
	const EIssue IssuesQ = IssuesOf(Store, InstanceQPath, bFoundQ);
	UTEST_TRUE("The map's metadata holds both instances", bFoundD && bFoundQ);
	TestTrue(FString::Printf(TEXT("The instance of D reads BaseUnavailable (issues: %s)"), *LexToString(IssuesD)), EnumHasAnyFlags(IssuesD, EIssue::BaseUnavailable));
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	TArray<TPair<FName, FTopLevelAssetPath>> Components;
	const Read::FReadResult Read = Read::GetComponentClasses(*Tree, Tree->FindByStoreEntity(Store.FindEntity(InstanceDPath)), Components);
	TestEqual(TEXT("The instance of D's component classes read Unavailable"), FString(LexToString(Read.Status)), FString(LexToString(Read::EReadStatus::Unavailable)));
	TestTrue(FString::Printf(TEXT("The instance of Q, whose chain ends at the native entity class, is usable (issues: %s)"), *LexToString(IssuesQ)), IssuesQ == EIssue::None);
	return true;
}

/**
 * A prefab renamed, then its new file deleted while its class stays in memory (a sync deleted the renamed file while the editor holds the
 * class). Content: a prefab A with a mesh (sort priority 4) on its root, and RenamedDeleted_A_Instance, an instance of A, placed in a map M,
 * both saved; A unloaded; a prefab B saved and left loaded; A's package replaced by what renaming A to B leaves in it when M is not saved
 * again: a redirector of A's asset to B's and one of A's class to B's class (as ManualOnly.EntityMetaData.Parity.ParentChain.RenamedParentPrefab
 * makes them), A's package then unloaded again, B staying loaded; B's file deleted on disk as a sync does (no editor delete), and the class
 * metadata told about A's and B's packages. M's file still names A's class.
 *
 * Outcome: loading M does not create the instance. To follow A's class redirector, the linker opens B's file, even with B's class in
 * memory, and fails ("Error opening file", then "CreateExport: Failed to load Outer" for the instance's components). A control load made
 * while B's file is still on disk creates the instance, of B's class. So the instance reads ClassMissing (PlaceholderClass with
 * placeholders on), not BaseUnavailable: the class checks that ask whether a class is in memory (HierarchyLoadingRules::DecideClassLoadResult,
 * Compose::Private::IsPrefabClassUnreadable) look at A's path only and do not follow the redirector to B's class in memory. The resolved
 * tree then has no node for it (with a placeholder class, a node whose component classes read Unavailable). The canary loads M and checks
 * that the instance is not created, or is created of a placeholder class when the metadata says PlaceholderClass.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataParentChainRenamedThenDeletedTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ParentChain.RenamedThenDeletedPrefabWhileLoaded", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataParentChainRenamedThenDeletedTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ParentChain;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ParentChainRenamedDeleted"));
	const FString Folder = TestContent.GetPackagePath();
	// Unloads the test's packages named in InPackageNames, or every package of the test when it is empty, as the content browser unloads them
	auto UnloadPackages = [this, &Folder](TConstArrayView<FString> InPackageNames, const TCHAR* InWhen)
	{
		TArray<UPackage*> Packages;
		for (TObjectIterator<UPackage> It; It; ++It)
		{
			if (UE::EntityMetaData::Tests::Utils::IsPackageNameUnder(It->GetName(), Folder) && (InPackageNames.IsEmpty() || InPackageNames.Contains(It->GetName())))
			{
				Packages.Add(*It);
			}
		}
		FText UnloadError;
		const bool bUnloaded = Packages.IsEmpty() || UPackageTools::UnloadPackages(Packages, UnloadError, /*bUnloadDirtyPackages*/ true);
		return TestTrue(*FString::Printf(TEXT("%s: the packages unloaded (%s)"), InWhen, *UnloadError.ToString()), bUnloaded);
	};
	ON_SCOPE_EXIT
	{
		ForgetContent(Folder);
		UnloadPackages({}, TEXT("The test's end"));
	};

	UEntityPrefab* A = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("RenamedDeleted_A"), Folder / TEXT("RenamedDeleted_A"));
	UTEST_NOT_NULL("A created", A);
	verse::mesh_component* Mesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(PrefabRootOf(A), verse::mesh_component::StaticClass()));
	UTEST_NOT_NULL("A's mesh", Mesh);
	UE::EntityMetaData::Tests::CombinationMatrix::SetInt64("TranslucencySortPriority", 4, *Mesh);
	UTEST_TRUE("A saved", SavePrefab(*A));
	const FTopLevelAssetPath ClassA = ClassPathOf(A);
	const FString PackageNameA = A->GetPackage()->GetName();

	const FString MapPath = Folder / TEXT("RenamedDeleted_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	const verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(A->GeneratedClass)).SetEntityName(TEXT("RenamedDeleted_A_Instance")));
	UTEST_NOT_NULL("Instance of A placed", Instance);
	const FSoftObjectPath InstancePath(Instance);
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	ForgetContent(Folder);
	UTEST_TRUE("A unloaded", UnloadPackages({}, TEXT("A and the map")));
	UTEST_NULL("A's class is not in memory", FindObject<UClass>(ClassA));

	// B, saved and left loaded
	UEntityPrefab* B = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("RenamedDeleted_B"), Folder / TEXT("RenamedDeleted_B"));
	UTEST_NOT_NULL("B created", B);
	UTEST_TRUE("B saved", SavePrefab(*B));
	const FTopLevelAssetPath ClassB = ClassPathOf(B);
	const FString PackageNameB = B->GetPackage()->GetName();

	// A's package as the rename leaves it: its asset and its class redirected to B's
	{
		UTEST_TRUE("A's file deleted", IFileManager::Get().Delete(*FPackageName::LongPackageNameToFilename(PackageNameA, FPackageName::GetAssetPackageExtension())));
		UPackage* PackageA = CreatePackage(*PackageNameA);
		UObjectRedirector* AssetRedirector = NewObject<UObjectRedirector>(PackageA, FName(*FPackageName::GetShortName(PackageNameA)), RF_Public | RF_Standalone);
		AssetRedirector->DestinationObject = B;
		UObjectRedirector* ClassRedirector = NewObject<UObjectRedirector>(PackageA, ClassA.GetAssetName(), RF_Public | RF_Standalone);
		ClassRedirector->DestinationObject = B->GeneratedClass;
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		UTEST_TRUE("A's package saved with the redirectors", UPackage::SavePackage(PackageA, nullptr, *FPackageName::LongPackageNameToFilename(PackageNameA, FPackageName::GetAssetPackageExtension()), SaveArgs));
	}
	UTEST_TRUE("A's package unloaded again", UnloadPackages({ PackageNameA }, TEXT("A's redirectors")));
	UTEST_NULL("A's package is not in memory", FindPackage(nullptr, *PackageNameA));
	UTEST_NOT_NULL("B's class is still in memory", FindObject<UClass>(ClassB));

	// The control: with B's file still on disk, loading M follows A's class redirector to B's class and creates the instance
	{
		FEditorFileUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()), /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
		const verse::entity* ControlLoaded = Cast<verse::entity>(InstancePath.ResolveObject());
		const FString ControlClassPath = ControlLoaded != nullptr ? ControlLoaded->GetClass()->GetPathName() : FString();
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		TestTrue(TEXT("Control, B's file on disk: M's load creates the instance"), ControlLoaded != nullptr);
		TestEqual(TEXT("Control, B's file on disk: the instance's class is B's generated class"), ControlClassPath, ClassB.ToString());
		const FString MapPackageName = MapPath;
		UTEST_TRUE("Control: A's package and the map unloaded again", UnloadPackages({ PackageNameA, MapPackageName }, TEXT("The control load")));
		UTEST_NULL("Control: A's package is not in memory", FindPackage(nullptr, *PackageNameA));
		UTEST_NOT_NULL("Control: B's class is still in memory", FindObject<UClass>(ClassB));
		// The control's load may leave a loader open on B's file, which would keep the file from being deleted below
		ResetLoaders(FindPackage(nullptr, *PackageNameB));
	}

	// B's file deleted as a sync does: no editor delete, no unload
	FString BFile;
	UTEST_TRUE("B's file exists", FPackageName::DoesPackageExist(PackageNameB, &BFile));
	UTEST_TRUE("B's file deleted", IFileManager::Get().Delete(*BFile, /*RequireExists*/ true, /*EvenReadOnly*/ true));
	ClassMetaData->InvalidatePackage(FName(*PackageNameA));
	ClassMetaData->InvalidatePackage(FName(*PackageNameB));
	// B's file gone, the instance is reported not usable (ClassMissing, or PlaceholderClass with placeholders on) by the scan below and by
	// the world metadata of the canary's load of M. That load logs that B's file could not be opened, then that the exports under the
	// instance could not be created ("Failed to load Outer"), as many as loading fails to create: any number of these is accepted
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	AddExpectedMessagePlain(TEXT("RenamedDeleted_B.uasset: Error opening file"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	AddExpectedMessagePlain(TEXT("CreateExport: Failed to load Outer"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	// The canary: B's class is in memory, B's file is gone, A's file (the redirectors) is there
	UTEST_NOT_NULL("Canary: B's class is in memory", FindObject<UClass>(ClassB));
	UTEST_FALSE("Canary: B's file is gone", FPackageName::DoesPackageExist(PackageNameB));
	UTEST_TRUE("Canary: A's file exists", FPackageName::DoesPackageExist(PackageNameA));
	UTEST_NULL("Canary: no class is in memory under A's path", FindObject<UClass>(ClassA));

	FEntityMetaDataStore Store;
	ScanAndComposeMap(MapPath, ClassMetaData, Store);
	bool bFound = false;
	const EIssue Issues = IssuesOf(Store, InstancePath, bFound);
	UTEST_TRUE("The map's metadata holds the instance", bFound);
	const bool bPlaceholder = EnumHasAnyFlags(Issues, EIssue::PlaceholderClass);
	TestTrue(FString::Printf(TEXT("The instance reads ClassMissing, or PlaceholderClass with placeholders on (issues: %s)"), *LexToString(Issues)), EnumHasAnyFlags(Issues, EIssue::ClassMissing) || bPlaceholder);
	TestFalse(FString::Printf(TEXT("The instance is not BaseUnavailable: loading does not find B's class through A's redirector (issues: %s)"), *LexToString(Issues)), EnumHasAnyFlags(Issues, EIssue::BaseUnavailable));
	{
		// A ClassMissing entity has no node in the resolved tree, as loading does not create it; a placeholder class instance has one
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		const Read::FResolvedEntityId Node = Tree->FindByStoreEntity(Store.FindEntity(InstancePath));
		if (bPlaceholder)
		{
			TArray<TPair<FName, FTopLevelAssetPath>> Components;
			const Read::FReadResult Read = Read::GetComponentClasses(*Tree, Node, Components);
			TestEqual(TEXT("The placeholder class instance's component classes read Unavailable"), FString(LexToString(Read.Status)), FString(LexToString(Read::EReadStatus::Unavailable)));
		}
		else
		{
			TestFalse(TEXT("The ClassMissing instance has no node in the resolved tree"), Node.IsSet());
		}
	}

	// The loading canary: loading M does not create the instance (or creates it of a placeholder class when the metadata says so)
	const bool bMapLoaded = FEditorFileUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()), /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	const verse::entity* Loaded = Cast<verse::entity>(InstancePath.ResolveObject());
	const bool bLoadedAsPlaceholder = Loaded != nullptr && UE::FPropertyBagRepository::IsPropertyBagPlaceholderType(Loaded->GetClass());
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	// A failed load would leave no instance, which the canary below reads as loading not creating it
	TestTrue(TEXT("Loading: M loads"), bMapLoaded);
	if (bPlaceholder)
	{
		TestTrue(TEXT("Loading: M's load creates the instance of a placeholder class"), bLoadedAsPlaceholder);
	}
	else
	{
		TestTrue(TEXT("Loading: M's load does not create the instance"), Loaded == nullptr);
	}
	return true;
}


/**
 * An inheritance chain that names a prefab by the path a renamed prefab left redirectors under. Content: a prefab A, a prefab C derived from
 * A, and a prefab B, all saved and unloaded; then A's package is replaced by what renaming A to B leaves in it when C is not saved again (C's
 * file not checked out): a redirector of A's asset to B's and one of A's class to B's class, named as the rename names them. So C's file
 * still names A's class as its parent. Nothing of the test's content is in memory then, as in a later session.
 *
 * Outcome: HierarchyLoadingRules::CanInheritedEntityBeArchetype finds C's class derived from B's, whether the entity's own class is named by
 * B's path or by A's old path: walking C's parent chain, the class metadata follows the redirector from A's path to B's class, as loading
 * does. The canary loads C and checks that its parent class is B's. Without the comparison with the class the redirector leads to, the walk
 * passes B's class by and answers false, and an entity of class B with a record of its own, under a level whose template entity of the
 * same name is of class C, would be composed with no base.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataParentChainRenamedParentTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ParentChain.RenamedParentPrefab", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataParentChainRenamedParentTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ParentChain;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ParentChainRenamed"));
	const FString Folder = TestContent.GetPackagePath();
	// The prefabs are standalone assets, which a collection keeps: unloaded as the content browser unloads them
	auto UnloadContent = [this, &Folder]()
	{
		ForgetContent(Folder);
		TArray<UPackage*> Packages;
		for (TObjectIterator<UPackage> It; It; ++It)
		{
			if (UE::EntityMetaData::Tests::Utils::IsPackageNameUnder(It->GetName(), Folder))
			{
				Packages.Add(*It);
			}
		}
		FText UnloadError;
		const bool bUnloaded = Packages.IsEmpty() || UPackageTools::UnloadPackages(Packages, UnloadError, /*bUnloadDirtyPackages*/ true);
		return TestTrue(*FString::Printf(TEXT("The test's packages unloaded (%s)"), *UnloadError.ToString()), bUnloaded);
	};
	ON_SCOPE_EXIT
	{
		UnloadContent();
	};

	UEntityPrefab* A = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Renamed_A"), Folder / TEXT("Renamed_A"));
	UTEST_NOT_NULL("A created", A);
	UTEST_TRUE("A saved", SavePrefab(*A));
	UEntityPrefab* C = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(A->GeneratedClass), TEXT("Renamed_C"), Folder / TEXT("Renamed_C"));
	UTEST_NOT_NULL("C created", C);
	UTEST_TRUE("C saved", SavePrefab(*C));
	UEntityPrefab* B = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Renamed_B"), Folder / TEXT("Renamed_B"));
	UTEST_NOT_NULL("B created", B);
	UTEST_TRUE("B saved", SavePrefab(*B));
	const FTopLevelAssetPath ClassA = ClassPathOf(A);
	const FTopLevelAssetPath ClassB = ClassPathOf(B);
	const FTopLevelAssetPath ClassC = ClassPathOf(C);
	const FString PackageNameA = A->GetPackage()->GetName();
	const FString AssetPathB = B->GetPathName();
	UTEST_TRUE("The content unloaded", UnloadContent());
	UTEST_NULL("A's class is not in memory", FindObject<UClass>(ClassA));

	// A's package as the rename leaves it: its asset and its class redirected to B's
	{
		UEntityPrefab* LoadedB = LoadObject<UEntityPrefab>(nullptr, *AssetPathB);
		UTEST_NOT_NULL("B's asset", LoadedB);
		UTEST_TRUE("B loaded", LoadedB->GeneratedClass != nullptr);
		UTEST_TRUE("A's file deleted", IFileManager::Get().Delete(*FPackageName::LongPackageNameToFilename(PackageNameA, FPackageName::GetAssetPackageExtension())));
		UPackage* PackageA = CreatePackage(*PackageNameA);
		UObjectRedirector* AssetRedirector = NewObject<UObjectRedirector>(PackageA, FName(*FPackageName::GetShortName(PackageNameA)), RF_Public | RF_Standalone);
		AssetRedirector->DestinationObject = LoadedB;
		UObjectRedirector* ClassRedirector = NewObject<UObjectRedirector>(PackageA, ClassA.GetAssetName(), RF_Public | RF_Standalone);
		ClassRedirector->DestinationObject = LoadedB->GeneratedClass;
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		UTEST_TRUE("A's package saved with the redirectors", UPackage::SavePackage(PackageA, nullptr, *FPackageName::LongPackageNameToFilename(PackageNameA, FPackageName::GetAssetPackageExtension()), SaveArgs));
	}
	UTEST_TRUE("The content unloaded again", UnloadContent());
	UTEST_NULL("C's class is not in memory", FindObject<UClass>(ClassC));
	UTEST_NULL("B's class is not in memory", FindObject<UClass>(ClassB));

	const FEntityClassMetaData* MetaDataC = ClassMetaData->FindOrLoad(ClassC);
	UTEST_NOT_NULL("C is read", MetaDataC);
	TestEqual(TEXT("C's file names A's class as its parent"), MetaDataC->ParentClassPath, ClassA);
	const FEntityClassMetaData* ThroughRedirector = ClassMetaData->FindOrLoad(ClassA);
	TestTrue(TEXT("A's path leads to B's class through the redirector"), ThroughRedirector != nullptr && ThroughRedirector->ClassPath == ClassB);
	TestTrue(TEXT("An entity of class C is an archetype for an entity of class B (B named by its own path)"), UE::EntityMetaData::HierarchyLoadingRules::CanInheritedEntityBeArchetype(ClassC, ClassB, ClassMetaData));
	TestTrue(TEXT("An entity of class C is an archetype for an entity of class B (B named by A's old path)"), UE::EntityMetaData::HierarchyLoadingRules::CanInheritedEntityBeArchetype(ClassC, ClassA, ClassMetaData));

	// The canary: loading builds C over B, through the redirector
	const UClass* LoadedC = LoadObject<UClass>(nullptr, *ClassC.ToString());
	UTEST_NOT_NULL("Loading: C's class loads", LoadedC);
	TestEqual(TEXT("Loading: C's parent class is B's"), LoadedC->GetSuperClass() != nullptr ? LoadedC->GetSuperClass()->GetPathName() : FString(), ClassB.ToString());
	return true;
}

/**
 * A prefab saved cooked for editor whose parent prefab is gone. Content: a prefab P_Base, and a prefab P_Lamp derived from P_Base saved cooked
 * for editor (PKG_FilterEditorOnly), then both unloaded. A class cooked for editor has no metadata, so the class metadata's walk of P_Lamp's
 * parent chain stops at it, but loading P_Lamp's class still needs its parent class ("Failed to load ... as Parent", FLinkerLoad::CreateExport):
 * HierarchyLoadingRules::DecideClassLoadResult goes on from P_Lamp's parent as P_Lamp's file names it
 * (UEntityClassMetaData::GetCookedForEditorParentClass).
 *
 * Outcome: with P_Base on disk, P_Lamp is Found. With P_Base's file deleted, P_Lamp is Missing with instance data object placeholders off,
 * and Placeholder with them on (IDO.Enable, IDO.Placeholder.Enable, IDO.Placeholder.Feature.ReplaceMissingTypeImportsOnLoad), not Found: an
 * instance of P_Lamp would otherwise be composed as a prefab level loading cannot build. Checked at the rule only: no map is loaded.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataParentChainCookedForEditorMissingParentTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ParentChain.CookedForEditorMissingParent", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataParentChainCookedForEditorMissingParentTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ParentChain;
	using UE::EntityMetaData::HierarchyLoadingRules::EClassLoadResult;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ParentChainCookedMissingParent"));
	const FString Folder = TestContent.GetPackagePath();
	// The prefabs are standalone assets, which a collection keeps: unloaded as the content browser unloads them
	auto UnloadContent = [this, &Folder]()
	{
		ForgetContent(Folder);
		TArray<UPackage*> Packages;
		for (TObjectIterator<UPackage> It; It; ++It)
		{
			if (UE::EntityMetaData::Tests::Utils::IsPackageNameUnder(It->GetName(), Folder))
			{
				Packages.Add(*It);
			}
		}
		FText UnloadError;
		const bool bUnloaded = Packages.IsEmpty() || UPackageTools::UnloadPackages(Packages, UnloadError, /*bUnloadDirtyPackages*/ true);
		return TestTrue(*FString::Printf(TEXT("The test's packages unloaded (%s)"), *UnloadError.ToString()), bUnloaded);
	};
	ON_SCOPE_EXIT
	{
		UnloadContent();
	};
	AddExpectedMessagePlain(TEXT("is cooked for editor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);

	UEntityPrefab* Base = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Cooked_P_Base"), Folder / TEXT("Cooked_P_Base"));
	UTEST_NOT_NULL("P_Base created", Base);
	UE::SceneGraphAPI::CreateEntity(PrefabRootOf(Base), verse::entity::StaticClass(), FName(TEXT("BaseChild")));
	UTEST_TRUE("P_Base saved", SavePrefab(*Base));
	UEntityPrefab* Lamp = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(Base->GeneratedClass), TEXT("Cooked_P_Lamp"), Folder / TEXT("Cooked_P_Lamp"));
	UTEST_NOT_NULL("P_Lamp created", Lamp);
	UTEST_TRUE("P_Lamp saved", SavePrefab(*Lamp));
	UTEST_TRUE("P_Lamp saved cooked for editor", SaveCookedForEditor(*Lamp));
	const FTopLevelAssetPath ClassBase = ClassPathOf(Base);
	const FTopLevelAssetPath ClassLamp = ClassPathOf(Lamp);
	const FString PackageNameBase = Base->GetPackage()->GetName();
	Base = nullptr;
	Lamp = nullptr;
	UTEST_TRUE("The content unloaded", UnloadContent());
	// The unload collects garbage once, and P_Base's class was seen still in memory right after it in a long batch of tests: collected once
	// more. A class still held after that is logged with the shortest reference chain that holds it, so that a failure below says what
	// held it
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	for (const FTopLevelAssetPath& ClassPath : { ClassBase, ClassLamp })
	{
		if (UClass* Held = FindObject<UClass>(ClassPath))
		{
			FReferenceChainSearch(Held, EReferenceChainSearchMode::Shortest | EReferenceChainSearchMode::PrintResults);
		}
	}
	UTEST_NULL("P_Base's class is not in memory", FindObject<UClass>(ClassBase));
	UTEST_NULL("P_Lamp's class is not in memory", FindObject<UClass>(ClassLamp));
	ClassMetaData->InvalidatePackage(ClassBase.GetPackageName());
	ClassMetaData->InvalidatePackage(ClassLamp.GetPackageName());
	TestTrue(FString::Printf(TEXT("P_Lamp reads CookedForEditor (%d)"), int32(ClassMetaData->GetPackageState(ClassLamp))), ClassMetaData->GetPackageState(ClassLamp) == EEntityClassPackageState::CookedForEditor);
	TestEqual(TEXT("P_Lamp's file names P_Base's class as its parent"), ClassMetaData->GetCookedForEditorParentClass(ClassLamp).ToString(), ClassBase.ToString());

	// Reads DecideClassLoadResult of P_Lamp with instance data object placeholders on or off
	const auto DecideLamp = [ClassMetaData, &ClassLamp](bool bInPlaceholders)
	{
		const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar InstanceDataObjects(TEXT("IDO.Enable"), bInPlaceholders);
		const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar Placeholders(TEXT("IDO.Placeholder.Enable"), true);
		const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar ReplaceMissingTypes(TEXT("IDO.Placeholder.Feature.ReplaceMissingTypeImportsOnLoad"), true);
		return UE::EntityMetaData::HierarchyLoadingRules::DecideClassLoadResult(ClassLamp, *ClassMetaData);
	};
	const auto Describe = [](EClassLoadResult InResult)
	{
		return InResult == EClassLoadResult::Found ? TEXT("Found") : InResult == EClassLoadResult::Placeholder ? TEXT("Placeholder") : TEXT("Missing");
	};

	// P_Base on disk: loading builds P_Lamp over it
	TestEqual(TEXT("P_Base on disk, placeholders off: P_Lamp is Found"), Describe(DecideLamp(false)), Describe(EClassLoadResult::Found));
	TestEqual(TEXT("P_Base on disk, placeholders on: P_Lamp is Found"), Describe(DecideLamp(true)), Describe(EClassLoadResult::Found));

	// P_Base's file deleted (its class not in memory): loading fails P_Lamp's class with its parent
	FString BaseFile;
	UTEST_TRUE("P_Base's file exists", FPackageName::DoesPackageExist(PackageNameBase, &BaseFile));
	UTEST_TRUE("P_Base's file deleted", IFileManager::Get().Delete(*BaseFile, /*RequireExists*/ true, /*EvenReadOnly*/ true));
	ClassMetaData->InvalidatePackage(ClassBase.GetPackageName());
	ClassMetaData->InvalidatePackage(ClassLamp.GetPackageName());
	UTEST_NULL("P_Base's class is still not in memory", FindObject<UClass>(ClassBase));
	TestTrue(FString::Printf(TEXT("P_Base reads NoPackageFile (%d)"), int32(ClassMetaData->GetPackageState(ClassBase))), ClassMetaData->GetPackageState(ClassBase) == EEntityClassPackageState::NoPackageFile);
	TestTrue(FString::Printf(TEXT("P_Lamp still reads CookedForEditor (%d)"), int32(ClassMetaData->GetPackageState(ClassLamp))), ClassMetaData->GetPackageState(ClassLamp) == EEntityClassPackageState::CookedForEditor);
	TestEqual(TEXT("P_Base gone, placeholders off: P_Lamp is Missing"), Describe(DecideLamp(false)), Describe(EClassLoadResult::Missing));
	TestEqual(TEXT("P_Base gone, placeholders on: P_Lamp is Placeholder"), Describe(DecideLamp(true)), Describe(EClassLoadResult::Placeholder));
	return true;
}

/**
 * A prefab deriving from a prefab cooked for editor whose file is deleted while its class stays in memory. Content: a prefab
 * CookedDeleted_P_Base with a mesh (sort priority 4) on its root, a prefab CookedDeleted_P_Car derived from P_Base, and CookedDeleted_Car_1,
 * an instance of P_Car placed in a map M, all saved; then P_Base saved again cooked for editor (PKG_FilterEditorOnly) and the content
 * unloaded. P_Car's class is then loaded with cooked content allowed in the editor, which loads P_Base's class from the cooked file: the
 * canary checks that this class is a blueprint generated class and comes from a package marked cooked for editor. A class the cooker wrote
 * has no ClassGeneratedBy (the save ignores the reference when cooking, PackageHarvester); this test's save, an editor save with
 * PKG_FilterEditorOnly, keeps it, so the test clears it as a load from a cooked content pack leaves it, and puts it back at the end. Then P_Base's file is deleted as a sync does, P_Base's class staying in memory through P_Car's.
 *
 * Outcome: with P_Base's file on disk, Car_1 reads BaseUnavailable (P_Base reads CookedForEditor, whose metadata is not used). With the file
 * deleted, P_Base reads NoPackageFile and Car_1 still reads BaseUnavailable, its component classes Unavailable: loading M creates Car_1 from
 * the P_Base in memory, with P_Base's mesh and its sort priority 4 (the loading canary), which the metadata cannot read. The test guards that
 * a class loaded from a package cooked for editor counts as a prefab class in memory (Compose::Private::IsPrefabClassUnreadable): otherwise
 * Car_1 would be composed without P_Base's level and read usable.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataParentChainCookedParentDeletedTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ParentChain.CookedForEditorParentDeletedWhileLoaded", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataParentChainCookedParentDeletedTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ParentChain;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ParentChainCookedParentDeleted"));
	const FString Folder = TestContent.GetPackagePath();
	// The prefabs are standalone assets, which a collection keeps: unloaded as the content browser unloads them
	auto UnloadContent = [this, &Folder]()
	{
		ForgetContent(Folder);
		TArray<UPackage*> Packages;
		for (TObjectIterator<UPackage> It; It; ++It)
		{
			if (UE::EntityMetaData::Tests::Utils::IsPackageNameUnder(It->GetName(), Folder))
			{
				Packages.Add(*It);
			}
		}
		FText UnloadError;
		const bool bUnloaded = Packages.IsEmpty() || UPackageTools::UnloadPackages(Packages, UnloadError, /*bUnloadDirtyPackages*/ true);
		return TestTrue(*FString::Printf(TEXT("The test's packages unloaded (%s)"), *UnloadError.ToString()), bUnloaded);
	};
	ON_SCOPE_EXIT
	{
		UnloadContent();
	};
	AddExpectedMessagePlain(TEXT("is cooked for editor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	// P_Base's metadata unusable, P_Car's root template and Car_1 are reported not usable (BaseUnavailable) by each of the two scans (4), and
	// Car_1 by the world metadata of the canary's load of M (1). When the test's folder is checked at its end (CheckPackageTablesUnder), its
	// classes unloaded and P_Base's file gone, P_Car's root template is reported ClassMissing (1)
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 6);

	UEntityPrefab* Base = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("CookedDeleted_P_Base"), Folder / TEXT("CookedDeleted_P_Base"));
	UTEST_NOT_NULL("P_Base created", Base);
	verse::mesh_component* Mesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(PrefabRootOf(Base), verse::mesh_component::StaticClass()));
	UTEST_NOT_NULL("P_Base's mesh", Mesh);
	UE::EntityMetaData::Tests::CombinationMatrix::SetInt64("TranslucencySortPriority", 4, *Mesh);
	UTEST_TRUE("P_Base saved", SavePrefab(*Base));
	UEntityPrefab* Car = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(Base->GeneratedClass), TEXT("CookedDeleted_P_Car"), Folder / TEXT("CookedDeleted_P_Car"));
	UTEST_NOT_NULL("P_Car created", Car);
	UTEST_TRUE("P_Car saved", SavePrefab(*Car));
	const FTopLevelAssetPath ClassBase = ClassPathOf(Base);
	const FTopLevelAssetPath ClassCar = ClassPathOf(Car);
	const FString PackageNameBase = Base->GetPackage()->GetName();

	const FString MapPath = Folder / TEXT("CookedDeleted_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	const verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Car->GeneratedClass)).SetEntityName(TEXT("CookedDeleted_Car_1")));
	UTEST_NOT_NULL("Car_1 placed", Instance);
	const FSoftObjectPath InstancePath(Instance);
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	Instance = nullptr;
	LevelRoot = nullptr;
	World = nullptr;

	UTEST_TRUE("P_Base saved cooked for editor", SaveCookedForEditor(*Base));
	Mesh = nullptr;
	Base = nullptr;
	Car = nullptr;
	UTEST_TRUE("The content unloaded", UnloadContent());
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	for (const FTopLevelAssetPath& ClassPath : { ClassBase, ClassCar })
	{
		if (UClass* Held = FindObject<UClass>(ClassPath))
		{
			FReferenceChainSearch(Held, EReferenceChainSearchMode::Shortest | EReferenceChainSearchMode::PrintResults);
		}
	}
	UTEST_NULL("P_Base's class is not in memory", FindObject<UClass>(ClassBase));
	UTEST_NULL("P_Car's class is not in memory", FindObject<UClass>(ClassCar));

	// P_Car's class loaded, which loads P_Base's class from the cooked file. Cooked content loads in the editor only when the project allows it
	// ('Allow Cooked Content In The Editor', cook.AllowCookedDataInEditorBuilds), as for a cooked content pack
	const int32 AllowCookedDataBefore = GAllowCookedDataInEditorBuilds;
	GAllowCookedDataInEditorBuilds = 1;
	ON_SCOPE_EXIT
	{
		GAllowCookedDataInEditorBuilds = AllowCookedDataBefore;
	};
	const UClass* LoadedCar = LoadObject<UClass>(nullptr, *ClassCar.ToString());
	UTEST_NOT_NULL("P_Car's class loads", LoadedCar);
	UClass* LoadedBase = FindObject<UClass>(ClassBase);
	UTEST_NOT_NULL("P_Base's class is in memory", LoadedBase);
	TestTrue(TEXT("Canary: P_Car's parent class is P_Base's"), LoadedCar->GetSuperClass() == LoadedBase);
	TestTrue(TEXT("Canary: P_Base's class is a blueprint generated class"), Cast<UBlueprintGeneratedClass>(LoadedBase) != nullptr);
	TestTrue(TEXT("Canary: P_Base's package is marked cooked for editor"), LoadedBase->GetPackage()->bIsCookedForEditor);
	const TWeakObjectPtr<UObject> GeneratedByBefore = LoadedBase->ClassGeneratedBy.Get();
	AddInfo(FString::Printf(TEXT("P_Base's class as this save left it: ClassGeneratedBy %s."), *GetPathNameSafe(GeneratedByBefore.Get())));
	LoadedBase->ClassGeneratedBy = nullptr;
	ON_SCOPE_EXIT
	{
		if (UClass* HeldBase = FindObject<UClass>(ClassBase))
		{
			HeldBase->ClassGeneratedBy = GeneratedByBefore.Get();
		}
	};

	// P_Base's file on disk: its metadata is not used
	ClassMetaData->InvalidatePackage(ClassBase.GetPackageName());
	ClassMetaData->InvalidatePackage(ClassCar.GetPackageName());
	{
		FEntityMetaDataStore Store;
		ScanAndComposeMap(MapPath, ClassMetaData, Store);
		TestTrue(FString::Printf(TEXT("P_Base on disk: P_Base reads CookedForEditor (%d)"), int32(ClassMetaData->GetPackageState(ClassBase))), ClassMetaData->GetPackageState(ClassBase) == EEntityClassPackageState::CookedForEditor);
		bool bFound = false;
		const EIssue Issues = IssuesOf(Store, InstancePath, bFound);
		UTEST_TRUE("P_Base on disk: the map's metadata holds Car_1", bFound);
		TestTrue(FString::Printf(TEXT("P_Base on disk: Car_1 reads BaseUnavailable (issues: %s)"), *LexToString(Issues)), EnumHasAnyFlags(Issues, EIssue::BaseUnavailable));
	}

	// P_Base's file deleted as a sync does: no editor delete, no unload. The load may have left a loader open on the file
	ResetLoaders(FindPackage(nullptr, *PackageNameBase));
	FString BaseFile;
	UTEST_TRUE("P_Base's file exists", FPackageName::DoesPackageExist(PackageNameBase, &BaseFile));
	UTEST_TRUE("P_Base's file deleted", IFileManager::Get().Delete(*BaseFile, /*RequireExists*/ true, /*EvenReadOnly*/ true));
	ClassMetaData->InvalidatePackage(ClassBase.GetPackageName());
	ClassMetaData->InvalidatePackage(ClassCar.GetPackageName());
	UTEST_NOT_NULL("Canary: P_Base's class is still in memory", FindObject<UClass>(ClassBase));

	FEntityMetaDataStore Store;
	ScanAndComposeMap(MapPath, ClassMetaData, Store);
	TestTrue(FString::Printf(TEXT("P_Base gone: P_Base reads NoPackageFile (%d)"), int32(ClassMetaData->GetPackageState(ClassBase))), ClassMetaData->GetPackageState(ClassBase) == EEntityClassPackageState::NoPackageFile);
	bool bFound = false;
	const EIssue Issues = IssuesOf(Store, InstancePath, bFound);
	UTEST_TRUE("P_Base gone: the map's metadata holds Car_1", bFound);
	TestTrue(FString::Printf(TEXT("P_Base gone: Car_1 reads BaseUnavailable (issues: %s)"), *LexToString(Issues)), EnumHasAnyFlags(Issues, EIssue::BaseUnavailable));
	{
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		TArray<TPair<FName, FTopLevelAssetPath>> Components;
		const Read::FReadResult Read = Read::GetComponentClasses(*Tree, Tree->FindByStoreEntity(Store.FindEntity(InstancePath)), Components);
		TestEqual(TEXT("P_Base gone: Car_1's component classes read Unavailable"), FString(LexToString(Read.Status)), FString(LexToString(Read::EReadStatus::Unavailable)));
	}

	// The loading canary: loading M creates Car_1 from the P_Base in memory, with P_Base's mesh
	FEditorFileUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()), /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	const verse::entity* Loaded = Cast<verse::entity>(InstancePath.ResolveObject());
	const verse::mesh_component* LoadedMesh = Loaded != nullptr ? UE::EntityMetaData::Tests::Utils::FindMeshComponent(*Loaded) : nullptr;
	const int64 LoadedSort = LoadedMesh != nullptr ? UE::EntityMetaData::Tests::CombinationMatrix::GetInt64Value(*LoadedMesh, "TranslucencySortPriority") : int64(-1);
	const FString LoadedClassPath = Loaded != nullptr ? Loaded->GetClass()->GetPathName() : FString();
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	TestTrue(TEXT("Loading: M's load creates Car_1"), Loaded != nullptr);
	TestEqual(TEXT("Loading: Car_1's class is P_Car's"), LoadedClassPath, ClassCar.ToString());
	TestEqual(TEXT("Loading: Car_1 has P_Base's mesh, with its sort priority 4"), LoadedSort, int64(4));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
