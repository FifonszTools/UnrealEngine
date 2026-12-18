// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "AssetToolsModule.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "EntityMetaDataPackageScan.h"
#include "EntityMetaDataPackageWatcher.h"
#include "EntityMetaDataStore.h"
#include "EntityMetaDataTestHooksPrivate.h"
#include "EntityPrefab.h"
#include "EntityWorldMetaData.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "IAssetTools.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "MeshEntityComponent.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/MeshComponentMetaData.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "ObjectTools.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "SceneGraphUtil.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "Tests/Read/EntityMetaDataComposedStoreDescription.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "UObject/Package.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Read/EntityMetaDataReaders.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "UObject/UObjectIterator.h"

/*
 * Saves and deletions reported while the metadata is busy with another one: a save or a deletion made by a listener of the store's
 * announcements, of a save's end or of the watcher itself; a deletion whose file stays on disk; the editor's Save As and rename of the open
 * map; the order in which the class metadata and the world metadata notify what they queued in the same frame. In every case the world
 * store ends up holding what a fresh scan of the files gives, composed whole.
 *
 * The content (MakeContent): a map saved with one file per entity whose level root holds an entity SDO_Owner, which saves its owned entities
 * in their own packages: SDO_A, SDO_B and SDO_C, each with a mesh ("sort" below: the mesh's translucency sort priority, 1, 2 and 3).
 * Deleting SDO_A's package is done as the editor does it: SDO_A is removed from SDO_Owner and its emptied package saved, which the editor's
 * save deletes (ObjectTools::CleanupAfterSuccessfulDelete), reporting UE::Editor::Assets::OnPackageDeleted before the file is deleted; the
 * metadata hears of the deletion on the next core tick, from what is on disk then. The tests tick the core ticker as the editor's next frame
 * would (Utils::NotifyPendingPackageChanges), which confirms a deletion the editor reported and one a test reports itself alike.
 */
namespace UE::EntityMetaData::Tests::SaveDeleteOrder
{

using namespace UE::EntityMetaData;
using namespace UE::EntityMetaData::Tests::CombinationMatrix;

static UWorld* EditorWorld()
{
	return GEditor->GetEditorWorldContext().World();
}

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

static verse::mesh_component* AddMesh(int64 InSort, verse::entity& InOutEntity)
{
	verse::mesh_component* Mesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(&InOutEntity, verse::mesh_component::StaticClass()));
	if (Mesh != nullptr)
	{
		SetInt64("TranslucencySortPriority", InSort, *Mesh);
	}
	return Mesh;
}

/**
 * The sort the metadata reads for the entity at InPath in InStore: its mesh's translucency sort priority; INDEX_NONE when not listed or
 * without a mesh.
 */
static int64 ReadSort(const FEntityMetaDataStore& InStore, const FSoftObjectPath& InPath)
{
	const TUniquePtr<Read::FResolvedEntityTree> Tree = Utils::MakeBuiltTree(InStore, UEntityClassMetaData::Get());
	const Read::FResolvedEntityId Node = Tree->FindByPath(InPath);
	if (!Node.IsSet())
	{
		return INDEX_NONE;
	}
	FEntityMetaDataMeshComponentValues Values;
	return Read::ReadComponentValues(*Tree, Node, Values).HasOutput() ? Values.TranslucencySortPriority : INDEX_NONE;
}

static bool HoldsEntity(const FEntityMetaDataStore& InStore, const FSoftObjectPath& InPath)
{
	return InStore.IsValid(InStore.FindEntity(InPath));
}

/**
 * Description lines with each entity's children sorted: their order follows when a store met them, which differs between an applied save
 * and a scan.
 */
static void SortChildrenInDescription(TMap<FString, FString>& InOutLines)
{
	for (TPair<FString, FString>& Line : InOutLines)
	{
		TArray<FString> Segments;
		Line.Value.ParseIntoArray(Segments, TEXT(" | "));
		for (FString& Segment : Segments)
		{
			int32 Close = INDEX_NONE;
			if (Segment.StartsWith(TEXT("children ")) && Segment.FindChar(TEXT(')'), Close))
			{
				TArray<FString> Names;
				Segment.RightChop(Close + 1).ParseIntoArrayWS(Names);
				Names.Sort();
				Segment = Segment.Left(Close + 1) + TEXT(" ") + FString::Join(Names, TEXT(" "));
			}
		}
		Line.Value = FString::Join(Segments, TEXT(" | "));
	}
}

/**
 * The world metadata of the open map against a fresh scan of the open map's files composed whole: no difference, and nothing left dirty for
 * composing.
 */
static void CheckEqualsFreshScan(FAutomationTestBase& InTest, const FString& InWhat)
{
	const UWorld* World = EditorWorld();
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	if (!InTest.TestNotNull(*FString::Printf(TEXT("%s: the open map has its world metadata"), *InWhat), WorldMetaData))
	{
		return;
	}
	InTest.TestEqual(*FString::Printf(TEXT("%s: nothing is left dirty for composing"), *InWhat), WorldMetaData->GetStore().NumComposeDirty(), 0);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	const FString MapPath = World->GetOutermost()->GetName();
	FEntityMetaDataStore Fresh;
	FScanOptions Options;
	Options.ClassProvider = ClassMetaData;
	ScanPackageMetaData(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()), FName(*MapPath), Options, Fresh);
	Compose::ComposeDirtyEntities(ClassMetaData, Fresh);
	TMap<FString, FString> Kept;
	Tests::DescribeComposedStore(WorldMetaData->GetStore(), ClassMetaData, Kept);
	TMap<FString, FString> Scanned;
	Tests::DescribeComposedStore(Fresh, ClassMetaData, Scanned);
	SortChildrenInDescription(Kept);
	SortChildrenInDescription(Scanned);
	TArray<FString> Diffs;
	Tests::DiffComposedStoreDescriptions(Kept, Scanned, Diffs);
	for (int32 Index = 0; Index < FMath::Min(Diffs.Num(), 10); ++Index)
	{
		InTest.AddError(FString::Printf(TEXT("%s: differs from a fresh scan composed whole: %s"), *InWhat, *Diffs[Index]));
	}
	InTest.AddInfo(FString::Printf(TEXT("%s: %d lines compared with a fresh scan of '%s' composed whole, %d differ."), *InWhat, Scanned.Num(), *MapPath, Diffs.Num()));
	InTest.TestTrue(*FString::Printf(TEXT("%s: something was compared"), *InWhat), Scanned.Num() > 0);
	InTest.TestEqual(*FString::Printf(TEXT("%s: the world store equals a fresh scan composed whole"), *InWhat), Diffs.Num(), 0);
}

/** The content of the cases: see the file comment. The map is left open. */
struct FContent
{
	FString Folder;
	FString MapPath;
	FName OwnerName;
	/** The name each child was made with (SDO_A, SDO_B, SDO_C) to the name it took: the engine adds a unique suffix. */
	TMap<FName, FName> Names;
	TMap<FName, FSoftObjectPath> Paths;
	TMap<FName, FName> Packages;

	static FName A()
	{
		return FName(TEXT("SDO_A"));
	}

	static FName B()
	{
		return FName(TEXT("SDO_B"));
	}

	static FName C()
	{
		return FName(TEXT("SDO_C"));
	}

	verse::entity* Owner() const
	{
		return FindNamedChild(*RootOfLevel(EditorWorld()), OwnerName);
	}

	verse::entity* Child(FName InName) const
	{
		verse::entity* Parent = Owner();
		return Parent != nullptr ? FindNamedChild(*Parent, Names.FindRef(InName)) : nullptr;
	}

	UEntityWorldMetaData& WorldMetaData() const
	{
		return *UEntityWorldMetaData::Get(EditorWorld());
	}

	const FEntityMetaDataStore& Store() const
	{
		return WorldMetaData().GetStore();
	}

	int64 Sort(FName InName) const
	{
		return ReadSort(Store(), Paths.FindChecked(InName));
	}

	bool Holds(FName InName) const
	{
		return HoldsEntity(Store(), Paths.FindChecked(InName));
	}

	/** The child entity whose package InPackageName is, or None. */
	FName ChildOfPackage(FName InPackageName) const
	{
		for (const TPair<FName, FName>& Pair : Packages)
		{
			if (Pair.Value == InPackageName)
			{
				return Pair.Key;
			}
		}
		return NAME_None;
	}
};

static bool MakeContent(FAutomationTestBase& InTest, const FString& InFolder, FContent& Out)
{
	Out.Folder = InFolder;
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(8);
	Out.MapPath = Out.Folder / FString::Printf(TEXT("SDO_Map_%s"), *RunId);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("Empty map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, Out.MapPath)))
	{
		return false;
	}
	World = EditorWorld();
	verse::entity* Owner = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), verse::entity::StaticClass()).SetEntityName(TEXT("SDO_Owner")));
	if (!InTest.TestNotNull(TEXT("SDO_Owner placed"), Owner))
	{
		return false;
	}
	Out.OwnerName = Owner->GetFName();
	int64 Sort = 1;
	for (const FName Name : { FContent::A(), FContent::B(), FContent::C() })
	{
		verse::entity* Child = UE::SceneGraphAPI::CreateEntity(Owner, verse::entity::StaticClass(), Name);
		if (!InTest.TestNotNull(*FString::Printf(TEXT("%s made"), *Name.ToString()), Child))
		{
			return false;
		}
		if (!InTest.TestTrue(*FString::Printf(TEXT("%s made with a mesh"), *Name.ToString()), AddMesh(Sort++, *Child) != nullptr))
		{
			return false;
		}
		Out.Names.Add(Name, Child->GetFName());
	}
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Owner, true);
	if (!InTest.TestTrue(TEXT("Map saved with its entities"), UEditorLoadingAndSavingUtils::SaveMap(World, Out.MapPath)) || !InTest.TestTrue(TEXT("Its packages saved"), Utils::SaveOwnedDirtyPackages({ Out.Folder }, /*bSaveMapPackages*/ true)))
	{
		return false;
	}
	for (const FName Name : { FContent::A(), FContent::B(), FContent::C() })
	{
		const verse::entity* Child = Out.Child(Name);
		if (!InTest.TestNotNull(*FString::Printf(TEXT("%s found after the save"), *Name.ToString()), Child))
		{
			return false;
		}
		Out.Paths.Add(Name, FSoftObjectPath(Child));
		Out.Packages.Add(Name, Child->GetPackage()->GetFName());
	}
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(EditorWorld());
	if (!InTest.TestNotNull(TEXT("World metadata"), WorldMetaData))
	{
		return false;
	}
	WorldMetaData->FlushPendingPackageChanges();
	WorldMetaData->Refresh();
	const FName OwnerPackage = Owner->GetPackage()->GetFName();
	for (const FName Name : { FContent::A(), FContent::B(), FContent::C() })
	{
		if (!InTest.TestTrue(*FString::Printf(TEXT("The store holds %s, saved in a package of its own"), *Name.ToString()), Out.Holds(Name) && Out.Packages[Name] != OwnerPackage))
		{
			return false;
		}
	}
	return InTest.TestEqual(TEXT("Before: SDO_A's sort"), Out.Sort(FContent::A()), int64(1)) && InTest.TestEqual(TEXT("Before: SDO_C's sort"), Out.Sort(FContent::C()), int64(3));
}

/**
 * Deletes the packages of the children InNames as the editor deletes an emptied entity package: each child removed from SDO_Owner, then the
 * emptied packages saved in one call, which deletes them (one deletion event each, in that order). The watchers keep the deletions unconfirmed
 * until the next core tick, which this function then ticks (Utils::NotifyPendingPackageChanges), so they are notified before it returns.
 * With bInNotify false the deletions stay unconfirmed, for a test that makes more changes before the tick.
 */
static bool DeleteChildPackages(FAutomationTestBase& InTest, const FContent& InContent, TConstArrayView<FName> InNames, bool bInNotify = true)
{
	TArray<UPackage*> Emptied;
	for (const FName Name : InNames)
	{
		verse::entity* Child = InContent.Child(Name);
		if (!InTest.TestNotNull(*FString::Printf(TEXT("%s found"), *Name.ToString()), Child))
		{
			return false;
		}
		UPackage* Package = Child->GetPackage();
		if (!InTest.TestTrue(*FString::Printf(TEXT("%s removed"), *Name.ToString()), UE::SceneGraphAPI::RemoveOwnedEntity(InContent.Owner(), Child)) || !InTest.TestTrue(*FString::Printf(TEXT("%s's package is empty"), *Name.ToString()), UPackage::IsEmptyPackage(Package)))
		{
			return false;
		}
		Emptied.Add(Package);
	}
	if (!InTest.TestTrue(TEXT("The emptied packages saved (deleted)"), UEditorLoadingAndSavingUtils::SavePackages(Emptied, /*bOnlyDirty*/ false)))
	{
		return false;
	}
	for (const FName Name : InNames)
	{
		if (!InTest.TestFalse(*FString::Printf(TEXT("%s's package file is deleted"), *Name.ToString()), FPackageName::DoesPackageExist(InContent.Packages[Name].ToString())))
		{
			return false;
		}
	}
	if (bInNotify)
	{
		Utils::NotifyPendingPackageChanges();
	}
	return true;
}

/** Sets the sort of the child InName and saves the child's package alone. */
static bool SetSortAndSave(FAutomationTestBase& InTest, const FContent& InContent, FName InName, int64 InSort)
{
	verse::entity* Child = InContent.Child(InName);
	verse::mesh_component* Mesh = Child != nullptr ? FindComponent<verse::mesh_component>(*Child) : nullptr;
	if (!InTest.TestNotNull(*FString::Printf(TEXT("%s's mesh"), *InName.ToString()), Mesh))
	{
		return false;
	}
	SetInt64("TranslucencySortPriority", InSort, *Mesh);
	Child->GetPackage()->MarkPackageDirty();
	return InTest.TestTrue(*FString::Printf(TEXT("%s's package saved with sort %lld"), *InName.ToString(), InSort), UEditorLoadingAndSavingUtils::SavePackages({ Child->GetPackage() }, /*bOnlyDirty*/ false));
}

/** A package watcher of the test's own, listening to the packages of the map's folder. */
static void StartWatcher(FPackageWatcher& OutWatcher, const FContent& InContent, FPackageWatcher::FHandler InOnPackageChanged, FPackageWatcher::FOnEndOfChanges InOnEndOfChanges = nullptr)
{
	const FString MapPath = InContent.MapPath;
	OutWatcher.Start([MapPath](FName PackageName)
	{
		return Utils::IsPackageNameUnder(PackageName.ToString(), MapPath) && PackageName.ToString() != MapPath;
	}, MoveTemp(InOnPackageChanged), MoveTemp(InOnEndOfChanges));
}

/**
 * Runs InCheck, one check of a test that runs several in turn on shared content, with InName for the context of every event it adds: a
 * failure names its check, and a check that stops at a failed condition (a UTEST_ macro returns false from InCheck) ends that check only,
 * the next one runs. The core ticker is then ticked once (Utils::NotifyPendingPackageChanges), as the editor's next frame between two
 * tests would, so that what the check left for the next tick is applied before the next check starts. The check's time is logged as an
 * info.
 */
static void RunSubCheck(FAutomationTestBase& InTest, const TCHAR* InName, TFunctionRef<bool()> InCheck)
{
	const double Start = FPlatformTime::Seconds();
	InTest.PushContext(InName);
	const bool bRanToItsEnd = InCheck();
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	InTest.PopContext();
	InTest.AddInfo(FString::Printf(TEXT("[%s] %s in %.1f s"), InName, bRanToItsEnd ? TEXT("ran to its end") : TEXT("stopped at a failed condition"), FPlatformTime::Seconds() - Start));
}

} // namespace UE::EntityMetaData::Tests::SaveDeleteOrder

/**
 * A save made by the watcher's own handler while the watcher notifies queued deletions comes after them: SDO_A's and SDO_B's packages
 * deleted in one save (the watcher keeps both deletions unconfirmed until the next core tick, then notifies them); the handler of a watcher
 * of the test's own, told of the first deletion, saves SDO_C's package. That save is queued behind what is still pending and notified with it: the watcher reports the first
 * deletion, the second deletion, then SDO_C's save, in that order. The world metadata, which hears the same events, holds what a fresh
 * scan gives (SDO_A and SDO_B gone, SDO_C with its new sort 13).
 * The test guards notifying from the queue itself, one change at a time: a notify loop that took the queue out first would report SDO_C's
 * save before the second deletion.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataSaveDeleteOrderNestedSaveTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.SaveDeleteOrder.NestedSaveComesAfterQueuedDeletions", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataSaveDeleteOrderNestedSaveTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::SaveDeleteOrder;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("SaveDeleteOrderNestedSave"));
	FContent Content;
	UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath(), Content));

	TArray<FString> Notified;
	bool bSavedC = false;
	FPackageWatcher Watcher;
	StartWatcher(Watcher, Content, [this, &Content, &Notified, &bSavedC](const FPackageChange& Change)
	{
		const FName Child = Content.ChildOfPackage(Change.PackageName);
		Notified.Add(FString::Printf(TEXT("%s %s"), Change.IsDeleted() ? TEXT("deleted") : TEXT("saved"), Child.IsNone() ? *Change.PackageName.ToString() : *Child.ToString()));
		if (Change.IsDeleted() && !bSavedC)
		{
			bSavedC = true;
			SetSortAndSave(*this, Content, FContent::C(), 13);
		}
	});
	ON_SCOPE_EXIT
	{
		Watcher.Stop();
	};

	UTEST_TRUE("SDO_A's and SDO_B's packages deleted", DeleteChildPackages(*this, Content, { FContent::A(), FContent::B() }));
	AddInfo(FString::Printf(TEXT("Notified: %s."), *FString::Join(Notified, TEXT(", "))));
	UTEST_EQUAL("Three changes notified", Notified.Num(), 3);
	TestTrue(TEXT("First a deletion"), Notified[0].StartsWith(TEXT("deleted ")));
	TestTrue(TEXT("Then the other deletion, still queued when the handler saved"), Notified[1].StartsWith(TEXT("deleted ")) && Notified[1] != Notified[0]);
	TestEqual(TEXT("Then the save the handler made"), Notified[2], FString(TEXT("saved SDO_C")));
	TestFalse(TEXT("SDO_A is gone"), Content.Holds(FContent::A()));
	TestFalse(TEXT("SDO_B is gone"), Content.Holds(FContent::B()));
	TestEqual(TEXT("SDO_C reads its new sort"), Content.Sort(FContent::C()), int64(13));
	CheckEqualsFreshScan(*this, TEXT("After the deletion"));
	return true;
}

/**
 * A package saved while its deletion is in progress keeps what the save wrote: the editor reports a deletion before it deletes the file, and
 * a save can end in between (a save the deletion makes, or one a listener makes). SDO_B's deletion is reported
 * (UE::Editor::Assets::OnPackageDeleted) with its file deleted and SDO_B kept in memory, then SDO_B's package saved again with sort 22, which
 * writes SDO_B's file again and is applied at its end; the deletion is then notified on the next core tick with SDO_B's file on disk, so
 * SDO_B is read again from it. SDO_A's package is deleted as the editor deletes it. The world metadata holds SDO_B with sort 22
 * and not SDO_A, as a fresh scan gives.
 * The test guards that a deletion is not notified before the next core tick, a save's end included, and that it is then decided from the
 * file.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataSaveDeleteOrderSaveDuringDeletionTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.SaveDeleteOrder.SaveWhileItsDeletionIsInProgressKeepsThePackage", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataSaveDeleteOrderSaveDuringDeletionTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::SaveDeleteOrder;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("SaveDeleteOrderSaveDuringDeletion"));
	FContent Content;
	UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath(), Content));

	verse::entity* B = Content.Child(FContent::B());
	UTEST_NOT_NULL("SDO_B", B);
	FString BFilename;
	UPackage::WaitForAsyncFileWrites();
	UTEST_TRUE("SDO_B's file found", FPackageName::DoesPackageExist(Content.Packages[FContent::B()].ToString(), &BFilename));
	UTEST_TRUE("SDO_B's file deleted", IFileManager::Get().Delete(*BFilename, /*RequireExists*/ true, /*EvenReadOnly*/ true, /*Quiet*/ true));
	UE::Editor::Assets::OnPackageDeleted.Broadcast(B->GetPackage());
	TestTrue(TEXT("SDO_B's deletion unconfirmed until the next core tick: SDO_B still held"), Content.Holds(FContent::B()));

	UTEST_TRUE("SDO_B saved again with sort 22", SetSortAndSave(*this, Content, FContent::B(), 22));
	TestEqual(TEXT("The save applied at its end, the deletion still unconfirmed"), Content.Sort(FContent::B()), int64(22));
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	TestTrue(TEXT("The deletion notified with SDO_B's file on disk: SDO_B is held"), Content.Holds(FContent::B()));
	TestEqual(TEXT("SDO_B reads the sort it was saved again with"), Content.Sort(FContent::B()), int64(22));

	UTEST_TRUE("SDO_A's package deleted", DeleteChildPackages(*this, Content, { FContent::A() }));
	TestFalse(TEXT("SDO_A is gone"), Content.Holds(FContent::A()));
	TestTrue(TEXT("SDO_B is held"), Content.Holds(FContent::B()));
	CheckEqualsFreshScan(*this, TEXT("After the deletions"));
	return true;
}

/**
 * The cases that change no file but a child's package, on the content of MakeContent, made once and read by each check in turn: each check
 * is named after what it checks (the names below), every event it adds has that name for its context, and a check that stops at a failed
 * condition ends that check only. Each check removes the listeners it adds, also when it stops at a failed condition, and what it leaves
 * for the next tick is applied before the next one starts (RunSubCheck). Each check that saves SDO_C saves a sort no check before it
 * saved, and a check that reads SDO_C's sort from before its own save compares it with the sort SDO_C had when the check started, not
 * with MakeContent's 3. The order is the order of the cases in this file; none deletes a package or removes an entity, so each one finds
 * SDO_Owner and its three children as MakeContent made them, but for their sorts. The cases that delete packages, Save As and rename the
 * map, or remove SDO_Owner are tests of their own.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataSaveDeleteOrderSharedContentTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.SaveDeleteOrder.SharedContent", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataSaveDeleteOrderSharedContentTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::SaveDeleteOrder;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("SaveDeleteOrderShared"));
	FContent Content;
	UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath(), Content));

	// A save made while the world store announces a change (an OnStoreChanging listener saves a package) and a save made
	// inside a read of the metadata (FMetaDataUseScope) are read from their files on the next tick, with no ensure:
	// - SDO_A saved with sort 11; told of the change SDO_A's save makes (OnStoreChanging), the listener saves SDO_C with sort 33. Right after,
	//   SDO_A reads 11; after the tick SDO_C reads 33.
	// - SDO_C saved with sort 35 inside a use scope: the store does not change inside the scope (SDO_C still reads 33); after the tick it reads 35.
	// Each result equals a fresh scan.
	// The check guards that a save the store cannot take at its end is not lost: it is read from its file once the store can change.
	RunSubCheck(*this, TEXT("Parity.SaveDeleteOrder.SaveWhileTheStoreIsBusyIsReadOnTheNextTick"), [&]() -> bool
	{
		UEntityWorldMetaData& WorldMetaData = Content.WorldMetaData();

		bool bSavedC = false;
		const FDelegateHandle Handle = WorldMetaData.OnStoreChanging().AddLambda([this, &Content, &bSavedC](const FEntityMetaDataStore&, const FEntityMetaDataPendingChanges&)
		{
			if (!bSavedC)
			{
				bSavedC = true;
				SetSortAndSave(*this, Content, FContent::C(), 33);
			}
		});
		ON_SCOPE_EXIT
		{
			WorldMetaData.OnStoreChanging().Remove(Handle);
		};
		UTEST_TRUE("SDO_A saved with sort 11", SetSortAndSave(*this, Content, FContent::A(), 11));
		WorldMetaData.OnStoreChanging().Remove(Handle);
		UTEST_TRUE("The listener saved SDO_C", bSavedC);
		TestEqual(TEXT("Right after: SDO_A reads its new sort"), Content.Sort(FContent::A()), int64(11));
		UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
		TestEqual(TEXT("After the tick: SDO_C reads the sort the listener saved"), Content.Sort(FContent::C()), int64(33));
		CheckEqualsFreshScan(*this, TEXT("After the listener's save"));

		{
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			UTEST_TRUE("SDO_C saved with sort 35 inside a use scope", SetSortAndSave(*this, Content, FContent::C(), 35));
			TestEqual(TEXT("Inside the scope: the store has not changed"), Content.Sort(FContent::C()), int64(33));
		}
		UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
		TestEqual(TEXT("After the tick: SDO_C reads the sort saved inside the scope"), Content.Sort(FContent::C()), int64(35));
		CheckEqualsFreshScan(*this, TEXT("After the save inside a use scope"));
		return true;
	});

	// A save made by a listener of the world store's change sets (OnStoreChanged) is read from its file on the next tick, once the broadcast is
	// over, so that the listeners told after it read their change set against the store that change set describes:
	// - SDO_A saved with sort 12. Told of that save's change set, listener 1 saves SDO_C, another external entity package of the map, with
	//   sort 34. Listener 2, told after listener 1, finds every id the change set lists as added, updated or reparented valid in the store,
	//   and SDO_C still at the sort it had when the check started: the store has not taken listener 1's save.
	// - Right after, SDO_A reads 12 and SDO_C its sort from before; after the tick SDO_C reads 34. The result equals a fresh scan.
	RunSubCheck(*this, TEXT("Parity.SaveDeleteOrder.SaveFromAStoreChangedListenerIsReadOnTheNextTick"), [&]() -> bool
	{
		// SDO_C's sort as the checks before this one left it (3, as MakeContent made it, when no check before this one saved SDO_C)
		const int64 OldC = Content.Sort(FContent::C());
		UEntityWorldMetaData& WorldMetaData = Content.WorldMetaData();

		// Listener 2 is added first: a multicast delegate tells its listeners from the last added to the first, so listener 2 is told after
		// listener 1. Each acts on the first change set after SDO_A's save only
		bool bSavedC = false;
		bool bListener2Told = false;
		int32 NumInvalidIds = INDEX_NONE;
		int64 SortOfCSeenByListener2 = INDEX_NONE;
		const FDelegateHandle Listener2 = WorldMetaData.OnStoreChanged().AddLambda([&Content, &bSavedC, &bListener2Told, &NumInvalidIds, &SortOfCSeenByListener2](const FEntityMetaDataStore& InStore, const FEntityMetaDataChanges& InChanges)
		{
			if (!bSavedC || bListener2Told)
			{
				return;
			}
			bListener2Told = true;
			NumInvalidIds = 0;
			for (const TArray<FEntityMetaDataId>* Ids : { &InChanges.Added, &InChanges.Updated, &InChanges.Reparented })
			{
				for (const FEntityMetaDataId Id : *Ids)
				{
					NumInvalidIds += InStore.IsValid(Id) ? 0 : 1;
				}
			}
			SortOfCSeenByListener2 = Content.Sort(FContent::C());
		});
		const FDelegateHandle Listener1 = WorldMetaData.OnStoreChanged().AddLambda([this, &Content, &bSavedC](const FEntityMetaDataStore&, const FEntityMetaDataChanges&)
		{
			if (!bSavedC)
			{
				bSavedC = true;
				SetSortAndSave(*this, Content, FContent::C(), 34);
			}
		});
		ON_SCOPE_EXIT
		{
			WorldMetaData.OnStoreChanged().Remove(Listener1);
			WorldMetaData.OnStoreChanged().Remove(Listener2);
		};

		UTEST_TRUE("SDO_A saved with sort 12", SetSortAndSave(*this, Content, FContent::A(), 12));
		UTEST_TRUE("Listener 1 saved SDO_C", bSavedC);
		UTEST_TRUE("Listener 2 was told after listener 1's save", bListener2Told);
		TestEqual(TEXT("Listener 2: every id of its change set is valid in the store"), NumInvalidIds, 0);
		TestEqual(TEXT("Listener 2: the store has not taken listener 1's save (SDO_C's sort)"), SortOfCSeenByListener2, OldC);
		TestEqual(TEXT("Right after: SDO_A reads its new sort"), Content.Sort(FContent::A()), int64(12));
		TestEqual(TEXT("Right after: SDO_C still reads its old sort"), Content.Sort(FContent::C()), OldC);
		UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
		TestEqual(TEXT("After the tick: SDO_C reads the sort listener 1 saved"), Content.Sort(FContent::C()), int64(34));
		CheckEqualsFreshScan(*this, TEXT("After listener 1's save"));
		return true;
	});

	// Generated structs dropped while the world store announces a change stay alive through a garbage collection for as long as the store's
	// composed values are of them: SDO_C's package is saved inside a use scope (read from its file on the next tick); on that tick, told of the
	// change SDO_C's package makes (OnStoreChanging), a listener drops the generated structs (InvalidateGeneratedStructs) with the class metadata
	// holding no class (a drop that names no class), then collects garbage. The world store cannot change inside its own announcement, so
	// SDO_A's composed mesh is still of the dropped payload type: that type is renamed away and still alive after the collection. Once the
	// change is made, SDO_A's mesh is of a new type (the save's compose composes the whole store, as the drop changed what composing reads; the
	// drop names no class, so nothing waits for the next tick), and a collection frees the dropped one. SDO_C reads its new sort, and the store
	// equals a fresh scan.
	// The check guards that the stores report the types of their composed payloads to the garbage collector (without it, the collection frees
	// the type, and destroying or reading the old payloads uses the freed type).
	RunSubCheck(*this, TEXT("Parity.SaveDeleteOrder.GeneratedStructsDroppedWhileTheStoreIsBusyStayAlive"), [&]() -> bool
	{
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		UTEST_NOT_NULL("Class metadata", ClassMetaData);
		UEntityWorldMetaData& WorldMetaData = Content.WorldMetaData();

		// The payload type of SDO_A's composed mesh, compared by address only (it may be freed)
		auto MeshPayloadTypeOfA = [&Content]() -> const UScriptStruct*
		{
			const FEntityMetaDataComposedRecord* Composed = Content.Store().FindComposedRecord(Content.Store().FindEntity(Content.Paths.FindChecked(FContent::A())));
			if (Composed == nullptr)
			{
				return nullptr;
			}
			for (const TPair<FName, FEntityMetaDataComposedComponent>& Pair : Composed->Components)
			{
				if (Pair.Value.Class != nullptr && Pair.Value.Class->IsChildOf(verse::mesh_component::StaticClass()))
				{
					return Pair.Value.Payload.GetScriptStruct();
				}
			}
			return nullptr;
		};
		const UScriptStruct* OldType = MeshPayloadTypeOfA();
		UTEST_NOT_NULL("SDO_A's composed mesh has a generated payload type", OldType);
		const TWeakObjectPtr<const UScriptStruct> WeakOldType(OldType);

		{
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			UTEST_TRUE("SDO_C saved with sort 36 inside a use scope", SetSortAndSave(*this, Content, FContent::C(), 36));
		}
		bool bDropped = false;
		bool bDroppedNamedNoClass = false;
		bool bRenamedAway = false;
		bool bStillOfOldType = false;
		bool bAliveAfterCollection = false;
		const FDelegateHandle InvalidatedHandle = ClassMetaData->OnClassesInvalidated().AddLambda([&bDropped, &bDroppedNamedNoClass](TConstArrayView<FTopLevelAssetPath> Classes)
		{
			if (bDropped)
			{
				bDroppedNamedNoClass = Classes.IsEmpty();
			}
		});
		const FDelegateHandle ChangingHandle = WorldMetaData.OnStoreChanging().AddLambda([&bDropped, &bRenamedAway, &bStillOfOldType, &bAliveAfterCollection, &WeakOldType, &MeshPayloadTypeOfA, OldType, ClassMetaData](const FEntityMetaDataStore&, const FEntityMetaDataPendingChanges&)
		{
			if (bDropped)
			{
				return;
			}
			bDropped = true;
			// The class metadata holding no class: the drop names none (as a drop right after a Reset of the class metadata)
			if (!UE::EntityMetaData::Generated::IsMetaDataInUse())
			{
				ClassMetaData->Reset();
			}
			UE::EntityMetaData::Generated::InvalidateGeneratedStructs();
			bRenamedAway = WeakOldType.IsValid() && WeakOldType->GetName().Contains(TEXT("_Old"));
			bStillOfOldType = MeshPayloadTypeOfA() == OldType;
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			bAliveAfterCollection = WeakOldType.IsValid();
		});
		ON_SCOPE_EXIT
		{
			Content.WorldMetaData().OnStoreChanging().Remove(ChangingHandle);
			ClassMetaData->OnClassesInvalidated().Remove(InvalidatedHandle);
		};
		// SDO_C's package read from its file on this tick; what that defers again, on the next
		UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
		UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();

		// The scenario: the listener dropped the types, with the class metadata naming no class, while the store held values of the old type
		UTEST_TRUE("The listener dropped the generated structs", bDropped);
		TestTrue(TEXT("The drop named no class"), bDroppedNamedNoClass);
		TestTrue(TEXT("The old payload type was renamed away by the drop"), bRenamedAway);
		TestTrue(TEXT("SDO_A's composed mesh was still of the old type when garbage was collected"), bStillOfOldType);
		TestTrue(TEXT("The old payload type survived the collection"), bAliveAfterCollection);

		const UScriptStruct* NewType = MeshPayloadTypeOfA();
		TestTrue(TEXT("After the ticks: SDO_A's composed mesh is of a new type"), NewType != nullptr && NewType != OldType);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		TestFalse(TEXT("After the ticks: a collection frees the old payload type"), WeakOldType.IsValid());
		TestEqual(TEXT("SDO_C reads its new sort"), Content.Sort(FContent::C()), int64(36));
		CheckEqualsFreshScan(*this, TEXT("After the ticks"));
		return true;
	});

	// Generated structs dropped while the world store can change, with the class metadata holding no class (a drop that names no class),
	// compose the whole store at once: the class metadata is reset, then the generated structs are dropped outside any use scope and any
	// broadcast. Right after the drop, without a tick, SDO_A's composed mesh is of a new payload type, OnStoreChanged was broadcast once with
	// SDO_A among the updated entities, and the store equals a fresh scan.
	// The check guards that a drop naming no class is not lost: it adds no class to compose again, but it changes what composing reads.
	RunSubCheck(*this, TEXT("Parity.SaveDeleteOrder.GeneratedStructsDroppedNamingNoClassComposeAtOnce"), [&]() -> bool
	{
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		UTEST_NOT_NULL("Class metadata", ClassMetaData);
		UEntityWorldMetaData& WorldMetaData = Content.WorldMetaData();

		// The payload type of SDO_A's composed mesh, compared by address only (it may be freed)
		auto MeshPayloadTypeOfA = [&Content]() -> const UScriptStruct*
		{
			const FEntityMetaDataComposedRecord* Composed = Content.Store().FindComposedRecord(Content.Store().FindEntity(Content.Paths.FindChecked(FContent::A())));
			if (Composed == nullptr)
			{
				return nullptr;
			}
			for (const TPair<FName, FEntityMetaDataComposedComponent>& Pair : Composed->Components)
			{
				if (Pair.Value.Class != nullptr && Pair.Value.Class->IsChildOf(verse::mesh_component::StaticClass()))
				{
					return Pair.Value.Payload.GetScriptStruct();
				}
			}
			return nullptr;
		};
		const UScriptStruct* OldType = MeshPayloadTypeOfA();
		UTEST_NOT_NULL("SDO_A's composed mesh has a generated payload type", OldType);

		bool bDroppedNamedNoClass = false;
		int32 NumChanged = 0;
		bool bAUpdated = false;
		const FDelegateHandle InvalidatedHandle = ClassMetaData->OnClassesInvalidated().AddLambda([&bDroppedNamedNoClass](TConstArrayView<FTopLevelAssetPath> Classes)
		{
			bDroppedNamedNoClass = Classes.IsEmpty();
		});
		const FDelegateHandle ChangedHandle = WorldMetaData.OnStoreChanged().AddLambda([&NumChanged, &bAUpdated, &Content](const FEntityMetaDataStore& Store, const UE::EntityMetaData::FEntityMetaDataChanges& Changes)
		{
			++NumChanged;
			bAUpdated |= Changes.Updated.Contains(Store.FindEntity(Content.Paths.FindChecked(FContent::A())));
		});
		ON_SCOPE_EXIT
		{
			WorldMetaData.OnStoreChanged().Remove(ChangedHandle);
			ClassMetaData->OnClassesInvalidated().Remove(InvalidatedHandle);
		};

		// The class metadata holding no class: the drop names none (as a drop right after a Reset of the class metadata)
		ClassMetaData->Reset();
		UTEST_FALSE("No metadata in use: the drop runs at once", UE::EntityMetaData::Generated::IsMetaDataInUse());
		UE::EntityMetaData::Generated::InvalidateGeneratedStructs();

		TestTrue(TEXT("The drop named no class"), bDroppedNamedNoClass);
		const UScriptStruct* NewType = MeshPayloadTypeOfA();
		TestTrue(TEXT("Without a tick: SDO_A's composed mesh is of a new type"), NewType != nullptr && NewType != OldType);
		TestEqual(TEXT("Without a tick: OnStoreChanged was broadcast once"), NumChanged, 1);
		TestTrue(TEXT("Without a tick: SDO_A is listed as updated"), bAUpdated);
		CheckEqualsFreshScan(*this, TEXT("After the drop"));
		return true;
	});

	// A Refresh asked while entity metadata is in use (a listener of the world's resolved tree, a provider's Compute, any code holding an
	// FMetaDataUseScope) is done on the next tick, once nothing reads the metadata: inside a use scope, with SDO_A's store id and composed record
	// held, Refresh is called. Inside the scope no ensure fires, SDO_A's id stays valid and its composed record is the one held, and no
	// OnStoreRebuilt is broadcast; after the scope and the tick, OnStoreRebuilt has been broadcast once and the store equals a fresh scan.
	// The check guards that a reader never sees the records it holds freed by a Refresh.
	RunSubCheck(*this, TEXT("Parity.SaveDeleteOrder.RefreshWhileInUseIsDoneOnTheNextTick"), [&]() -> bool
	{
		UEntityWorldMetaData& WorldMetaData = Content.WorldMetaData();
		int32 NumRebuilt = 0;
		const FDelegateHandle RebuiltHandle = WorldMetaData.OnStoreRebuilt().AddLambda([&NumRebuilt](const FEntityMetaDataStore&) { ++NumRebuilt; });
		ON_SCOPE_EXIT
		{
			Content.WorldMetaData().OnStoreRebuilt().Remove(RebuiltHandle);
		};

		{
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			const FEntityMetaDataId IdA = Content.Store().FindEntity(Content.Paths.FindChecked(FContent::A()));
			UTEST_TRUE("SDO_A is in the store", IdA.IsSet());
			const FEntityMetaDataComposedRecord* Held = Content.Store().FindComposedRecord(IdA);
			UTEST_NOT_NULL("SDO_A's composed record is held", Held);
			WorldMetaData.Refresh();
			TestTrue(TEXT("Inside the scope: SDO_A's id is still valid"), Content.Store().IsValid(IdA));
			TestTrue(TEXT("Inside the scope: SDO_A's composed record is the one held"), Content.Store().IsValid(IdA) && Content.Store().FindComposedRecord(IdA) == Held);
			TestEqual(TEXT("Inside the scope: no OnStoreRebuilt"), NumRebuilt, 0);
		}
		UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
		TestEqual(TEXT("After the tick: OnStoreRebuilt broadcast once"), NumRebuilt, 1);
		CheckEqualsFreshScan(*this, TEXT("After the deferred Refresh"));
		return true;
	});

	// Updates that wait for a tick while the store cannot change are retried on the next run of the core ticker, also when the ticker is run with
	// a zero delta as the tests do: inside a use scope, SDO_C is saved with sort 37 and the core ticker is run once (the store still cannot
	// change, so the update waits again); SDO_C still reads its old sort inside the scope and right after it (a save waits for the ticker, not for
	// the end of the scope). One run of the core ticker with a zero delta then applies the save: SDO_C reads 37, and the store equals a fresh scan.
	// The check guards the retry of UEntityWorldMetaData::TickQueuedUpdates: a retry scheduled with a delay never runs from a zero-delta tick, as
	// FTSTicker does not advance its time then.
	RunSubCheck(*this, TEXT("Parity.SaveDeleteOrder.WaitingUpdateRetriedOnAZeroDeltaTick"), [&]() -> bool
	{
		// SDO_C's sort as the checks before this one left it (3, as MakeContent made it, when no check before this one saved SDO_C)
		const int64 OldC = Content.Sort(FContent::C());
		{
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			UTEST_TRUE("SDO_C saved with sort 37 inside a use scope", SetSortAndSave(*this, Content, FContent::C(), 37));
			UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
			TestEqual(TEXT("Inside the scope, after a tick: SDO_C still reads its old sort"), Content.Sort(FContent::C()), OldC);
		}
		TestEqual(TEXT("After the scope, before a tick: SDO_C still reads its old sort"), Content.Sort(FContent::C()), OldC);
		UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
		TestEqual(TEXT("After one zero-delta tick: SDO_C reads its new sort"), Content.Sort(FContent::C()), int64(37));
		CheckEqualsFreshScan(*this, TEXT("After the retried save"));
		return true;
	});

	// An object replacement told while entity metadata is in use patches the store at once and is composed and announced on the next tick: SDO_A's
	// composed record names its mesh component's class, which no saved value names. Inside a use scope, FCoreUObjectDelegates::OnObjectsReplaced
	// is broadcast with that class replaced by itself (a reinstancing that kept the pointer, so the composed values stay right). Inside the scope
	// SDO_A is dirty for composing and no OnStoreChanged is broadcast; after the scope, before the tick, still none; a garbage collection then
	// runs before the tick. On the tick OnStoreChanged is broadcast once, with SDO_A updated, and the store equals a fresh scan.
	RunSubCheck(*this, TEXT("Parity.SaveDeleteOrder.ReplacementWhileInUseIsComposedOnTheNextTick"), [&]() -> bool
	{
		UEntityWorldMetaData& WorldMetaData = Content.WorldMetaData();
		const FEntityMetaDataId IdA = Content.Store().FindEntity(Content.Paths.FindChecked(FContent::A()));
		const FEntityMetaDataComposedRecord* ComposedA = Content.Store().FindComposedRecord(IdA);
		UTEST_NOT_NULL("SDO_A's composed record", ComposedA);
		UClass* MeshClass = nullptr;
		for (const TPair<FName, FEntityMetaDataComposedComponent>& Pair : ComposedA->Components)
		{
			if (Pair.Value.Class != nullptr && Pair.Value.Class->IsChildOf(verse::mesh_component::StaticClass()))
			{
				MeshClass = Pair.Value.Class;
			}
		}
		UTEST_NOT_NULL("SDO_A's composed mesh names its class", MeshClass);

		int32 NumChanged = 0;
		bool bAUpdated = false;
		const FDelegateHandle ChangedHandle = WorldMetaData.OnStoreChanged().AddLambda([&NumChanged, &bAUpdated, IdA](const FEntityMetaDataStore&, const UE::EntityMetaData::FEntityMetaDataChanges& Changes)
		{
			++NumChanged;
			bAUpdated |= Changes.Updated.Contains(IdA);
		});
		ON_SCOPE_EXIT
		{
			Content.WorldMetaData().OnStoreChanged().Remove(ChangedHandle);
		};

		TMap<UObject*, UObject*> ReplacementMap;
		ReplacementMap.Add(MeshClass, MeshClass);
		{
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			FCoreUObjectDelegates::OnObjectsReplaced.Broadcast(ReplacementMap);
			TestTrue(TEXT("Inside the scope: SDO_A is dirty for composing"), Content.Store().IsComposeDirty(IdA));
			TestEqual(TEXT("Inside the scope: no OnStoreChanged"), NumChanged, 0);
		}
		TestEqual(TEXT("After the scope, before the tick: no OnStoreChanged"), NumChanged, 0);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		TestTrue(TEXT("After a collection, before the tick: SDO_A's id is still valid"), Content.Store().IsValid(IdA));
		UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
		TestEqual(TEXT("After the tick: OnStoreChanged broadcast once"), NumChanged, 1);
		TestTrue(TEXT("After the tick: SDO_A is listed as updated"), bAUpdated);
		TestFalse(TEXT("After the tick: SDO_A is composed"), Content.Store().IsComposeDirty(IdA));
		CheckEqualsFreshScan(*this, TEXT("After the replacement"));
		return true;
	});

	// A Refresh asked by a listener of the world store's announcement (OnStoreChanging) is done on the next tick, after the change being
	// announced: SDO_C is saved with sort 38, and the listener calls Refresh when told of that change. No ensure fires (a failed ensure fails the
	// test), the save is applied and broadcast (OnStoreChanged, SDO_C reads 38) with no OnStoreRebuilt yet; after the tick OnStoreRebuilt has
	// been broadcast once, after that OnStoreChanged, and the store equals a fresh scan.
	RunSubCheck(*this, TEXT("Parity.SaveDeleteOrder.RefreshFromAStoreChangingListenerIsDoneOnTheNextTick"), [&]() -> bool
	{
		UEntityWorldMetaData& WorldMetaData = Content.WorldMetaData();

		// The events in the order they come: 'C' for OnStoreChanged, 'R' for OnStoreRebuilt
		FString Events;
		bool bAsked = false;
		const FDelegateHandle ChangingHandle = WorldMetaData.OnStoreChanging().AddLambda([&bAsked, &WorldMetaData](const FEntityMetaDataStore&, const FEntityMetaDataPendingChanges&)
		{
			if (!bAsked)
			{
				bAsked = true;
				WorldMetaData.Refresh();
			}
		});
		const FDelegateHandle ChangedHandle = WorldMetaData.OnStoreChanged().AddLambda([&Events](const FEntityMetaDataStore&, const UE::EntityMetaData::FEntityMetaDataChanges&) { Events += TEXT("C"); });
		const FDelegateHandle RebuiltHandle = WorldMetaData.OnStoreRebuilt().AddLambda([&Events](const FEntityMetaDataStore&) { Events += TEXT("R"); });
		ON_SCOPE_EXIT
		{
			Content.WorldMetaData().OnStoreChanging().Remove(ChangingHandle);
			Content.WorldMetaData().OnStoreChanged().Remove(ChangedHandle);
			Content.WorldMetaData().OnStoreRebuilt().Remove(RebuiltHandle);
		};

		UTEST_TRUE("SDO_C saved with sort 38", SetSortAndSave(*this, Content, FContent::C(), 38));
		TestTrue(TEXT("The listener asked for a Refresh"), bAsked);
		TestEqual(TEXT("Before the tick: the save broadcast, no rebuild yet"), Events, FString(TEXT("C")));
		TestEqual(TEXT("Before the tick: SDO_C reads its new sort"), Content.Sort(FContent::C()), int64(38));
		UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
		TestEqual(TEXT("After the tick: OnStoreRebuilt once, after the save's OnStoreChanged"), Events, FString(TEXT("CR")));
		CheckEqualsFreshScan(*this, TEXT("After the deferred Refresh"));
		return true;
	});

	// A change asked for by a listener of the world store's rebuild (OnStoreRebuilt) is applied on the next tick, so that every listener is told
	// of the rebuild before a change set of the rebuilt store: listener 2 is added first, listener 1 last (a multicast delegate tells the last
	// added first). On the Refresh's OnStoreRebuilt, listener 1 saves SDO_C with sort 39. Listener 2 is then told of the rebuild before any
	// OnStoreChanged; SDO_C still reads its old sort right after the Refresh, and reads 39 after the tick. The store equals a fresh scan.
	RunSubCheck(*this, TEXT("Parity.SaveDeleteOrder.SaveFromAStoreRebuiltListenerIsReadOnTheNextTick"), [&]() -> bool
	{
		// SDO_C's sort as the checks before this one left it (3, as MakeContent made it, when no check before this one saved SDO_C)
		const int64 OldC = Content.Sort(FContent::C());
		UEntityWorldMetaData& WorldMetaData = Content.WorldMetaData();

		TArray<FString> Events;
		bool bSavedC = false;
		const FDelegateHandle ChangedHandle = WorldMetaData.OnStoreChanged().AddLambda([&Events](const FEntityMetaDataStore&, const FEntityMetaDataChanges&) { Events.Add(TEXT("Changed")); });
		const FDelegateHandle Listener2 = WorldMetaData.OnStoreRebuilt().AddLambda([&Events](const FEntityMetaDataStore&) { Events.Add(TEXT("Rebuilt2")); });
		const FDelegateHandle Listener1 = WorldMetaData.OnStoreRebuilt().AddLambda([this, &Content, &Events, &bSavedC](const FEntityMetaDataStore&)
		{
			Events.Add(TEXT("Rebuilt1"));
			if (!bSavedC)
			{
				bSavedC = true;
				SetSortAndSave(*this, Content, FContent::C(), 39);
			}
		});
		ON_SCOPE_EXIT
		{
			Content.WorldMetaData().OnStoreChanged().Remove(ChangedHandle);
			Content.WorldMetaData().OnStoreRebuilt().Remove(Listener1);
			Content.WorldMetaData().OnStoreRebuilt().Remove(Listener2);
		};

		WorldMetaData.Refresh();
		UTEST_TRUE("Listener 1 saved SDO_C", bSavedC);
		const int32 Rebuilt2 = Events.IndexOfByKey(FString(TEXT("Rebuilt2")));
		const int32 FirstChanged = Events.IndexOfByKey(FString(TEXT("Changed")));
		TestTrue(*FString::Printf(TEXT("Listener 2 is told of the rebuild before any change set (events: %s)"), *FString::Join(Events, TEXT(", "))), Rebuilt2 != INDEX_NONE && (FirstChanged == INDEX_NONE || Rebuilt2 < FirstChanged));
		TestEqual(TEXT("Right after: SDO_C still reads its old sort"), Content.Sort(FContent::C()), OldC);
		UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
		TestEqual(TEXT("After the tick: SDO_C reads the sort listener 1 saved"), Content.Sort(FContent::C()), int64(39));
		CheckEqualsFreshScan(*this, TEXT("After listener 1's save"));
		return true;
	});
	return true;
}

/**
 * A deletion notified while the world store announces a change is applied on the next tick, with no ensure: SDO_A's and SDO_B's packages
 * deleted in one save, notified on the next core tick; told of the change SDO_A's removal makes (OnStoreChanging), a listener saves SDO_C
 * with sort 34. That save's end notifies SDO_B's deletion, still queued, while the store still announces SDO_A's removal: the store can take
 * neither, so both are read again from disk on the next tick. Then SDO_A and SDO_B are gone, SDO_C reads 34, as a fresh scan gives.
 * The test guards that a deletion the store cannot take when it is notified is not lost.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataSaveDeleteOrderDeletionWhileBusyTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.SaveDeleteOrder.DeletionWhileTheStoreIsBusyIsAppliedOnTheNextTick", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataSaveDeleteOrderDeletionWhileBusyTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::SaveDeleteOrder;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("SaveDeleteOrderDeletionWhileBusy"));
	FContent Content;
	UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath(), Content));
	UEntityWorldMetaData& WorldMetaData = Content.WorldMetaData();

	bool bSavedC = false;
	const FDelegateHandle Handle = WorldMetaData.OnStoreChanging().AddLambda([this, &Content, &bSavedC](const FEntityMetaDataStore&, const FEntityMetaDataPendingChanges&)
	{
		if (!bSavedC)
		{
			bSavedC = true;
			SetSortAndSave(*this, Content, FContent::C(), 34);
		}
	});
	ON_SCOPE_EXIT
	{
		Content.WorldMetaData().OnStoreChanging().Remove(Handle);
	};
	UTEST_TRUE("SDO_A's and SDO_B's packages deleted", DeleteChildPackages(*this, Content, { FContent::A(), FContent::B() }));
	UTEST_TRUE("The listener saved SDO_C", bSavedC);
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	TestFalse(TEXT("SDO_A is gone"), Content.Holds(FContent::A()));
	TestFalse(TEXT("SDO_B is gone"), Content.Holds(FContent::B()));
	TestEqual(TEXT("SDO_C reads the sort the listener saved"), Content.Sort(FContent::C()), int64(34));
	CheckEqualsFreshScan(*this, TEXT("After the ticks"));
	return true;
}

/**
 * A deletion whose file stays on disk does not drop the package: the editor reports a deletion before it deletes the file, and deleting the
 * file can then fail (a source control failure, a read-only file kept). SDO_A's deletion is reported (UE::Editor::Assets::OnPackageDeleted)
 * with SDO_A's file left in place, as after such a failure; SDO_B's package is deleted as the editor deletes it, and the next core tick
 * notifies both deletions. SDO_A is then held with its sort 1, read again from its file, and SDO_B is gone, as a fresh scan gives.
 * The test guards the read of a package whose deletion did not delete its file.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataSaveDeleteOrderFailedDeletionTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.SaveDeleteOrder.DeletionWhoseFileStaysIsReadAgain", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataSaveDeleteOrderFailedDeletionTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::SaveDeleteOrder;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("SaveDeleteOrderFailedDeletion"));
	FContent Content;
	UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath(), Content));

	verse::entity* A = Content.Child(FContent::A());
	UTEST_NOT_NULL("SDO_A", A);
	UE::Editor::Assets::OnPackageDeleted.Broadcast(A->GetPackage());
	UTEST_TRUE("SDO_B's package deleted", DeleteChildPackages(*this, Content, { FContent::B() }));
	UTEST_TRUE("SDO_A's file is still on disk", FPackageName::DoesPackageExist(Content.Packages[FContent::A()].ToString()));
	TestTrue(TEXT("SDO_A is held"), Content.Holds(FContent::A()));
	TestEqual(TEXT("SDO_A reads its sort"), Content.Sort(FContent::A()), int64(1));
	TestFalse(TEXT("SDO_B is gone"), Content.Holds(FContent::B()));
	CheckEqualsFreshScan(*this, TEXT("After the deletions ended"));
	return true;
}

/**
 * A save of another package made while a deletion is unconfirmed does not confirm that deletion: the editor reports a deletion before it deletes the
 * file, and a save can end in between (a save made inside the editor's deletion, or one made later in the same frame). SDO_A's deletion is
 * reported (UE::Editor::Assets::OnPackageDeleted) with SDO_A's file still on disk, as the editor reports it; SDO_C's package is then saved
 * with sort 31, and only then is SDO_A's file deleted, as the editor's deletion does after its report. A watcher of the test's own is told of
 * SDO_C's save at its end, and of SDO_A's deletion only at the next core tick: a save's end that confirmed the unconfirmed deletion would have found
 * SDO_A's file still on disk and told SDO_A as saved. The world metadata holds SDO_A until that tick, then neither SDO_A nor its file, and
 * SDO_C with sort 31, as a fresh scan gives.
 * The test guards that an unconfirmed deletion is decided from the disk at the next core tick, not at the end of a save made before it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataSaveDeleteOrderSaveDuringUnconfirmedDeletionTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.SaveDeleteOrder.SaveOfAnotherPackageKeepsTheDeletionUnconfirmed", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataSaveDeleteOrderSaveDuringUnconfirmedDeletionTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::SaveDeleteOrder;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("SaveDeleteOrderSaveDuringUnconfirmedDeletion"));
	FContent Content;
	UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath(), Content));

	TArray<FString> Notified;
	FPackageWatcher Watcher;
	StartWatcher(Watcher, Content, [&Content, &Notified](const FPackageChange& Change)
	{
		const FName Child = Content.ChildOfPackage(Change.PackageName);
		Notified.Add(FString::Printf(TEXT("%s %s"), Change.IsDeleted() ? TEXT("deleted") : TEXT("saved"), Child.IsNone() ? *Change.PackageName.ToString() : *Child.ToString()));
	});
	ON_SCOPE_EXIT
	{
		Watcher.Stop();
	};

	verse::entity* A = Content.Child(FContent::A());
	UTEST_NOT_NULL("SDO_A", A);
	FString AFilename;
	UPackage::WaitForAsyncFileWrites();
	UTEST_TRUE("SDO_A's file found", FPackageName::DoesPackageExist(Content.Packages[FContent::A()].ToString(), &AFilename));
	UE::Editor::Assets::OnPackageDeleted.Broadcast(A->GetPackage());
	UTEST_TRUE("SDO_C saved with sort 31 while SDO_A's deletion is unconfirmed", SetSortAndSave(*this, Content, FContent::C(), 31));
	AddInfo(FString::Printf(TEXT("Notified before the tick: %s."), *FString::Join(Notified, TEXT(", "))));
	UTEST_EQUAL("Before the tick: one change notified", Notified.Num(), 1);
	TestEqual(TEXT("Before the tick: SDO_C's save, at its end"), Notified[0], FString(TEXT("saved SDO_C")));
	TestTrue(TEXT("Before the tick: SDO_A is still held by the world metadata"), Content.Holds(FContent::A()));
	TestEqual(TEXT("Before the tick: SDO_C reads its new sort"), Content.Sort(FContent::C()), int64(31));
	UTEST_TRUE("SDO_A's file deleted", IFileManager::Get().Delete(*AFilename, /*RequireExists*/ true, /*EvenReadOnly*/ true, /*Quiet*/ true));

	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	AddInfo(FString::Printf(TEXT("Notified after the tick: %s."), *FString::Join(Notified, TEXT(", "))));
	UTEST_EQUAL("After the tick: two changes notified", Notified.Num(), 2);
	TestEqual(TEXT("After the tick: SDO_A's deletion, decided from the disk"), Notified[1], FString(TEXT("deleted SDO_A")));
	TestFalse(TEXT("After the tick: SDO_A is gone"), Content.Holds(FContent::A()));
	TestEqual(TEXT("After the tick: SDO_C reads its new sort"), Content.Sort(FContent::C()), int64(31));
	CheckEqualsFreshScan(*this, TEXT("After the tick"));
	return true;
}

/**
 * The editor's Save As and rename of the open map, on a map saved with one file per entity whose entity SDO_Owner saves its owned entities
 * in their own packages. After each step, right after it and again after the tick, the world metadata of the map then open holds what a
 * fresh scan of that map's files gives:
 * - a new map, never saved, with SDO_Owner and its children, saved for the first time (the editor renames the map's package in place);
 * - that map saved to another path, then the new map opened, as the level editor's Save As does (Save As of a map on disk: the editor
 *   duplicates the world into the new package and leaves the map open until the new one is opened);
 * - the map open then renamed as the content browser renames it (IAssetTools::RenameAssets); when the editor refuses, the map stays as it
 *   was.
 * The test guards that the world metadata follows the open map through the editor's own flows.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataSaveDeleteOrderSaveAsAndRenameTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.SaveDeleteOrder.SaveAsAndRenameOfTheOpenMap", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataSaveDeleteOrderSaveAsAndRenameTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// The first save of the new map saves SDO_Owner's owned entity packages from /Temp
	if (!UE::EntityMetaData::Tests::Utils::RequireUncontrolledChangelists(*this))
	{
		return true;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::SaveDeleteOrder;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	// Not checked as a test's content is: the rename leaves SDO_Owner's owned entity packages in the folder of the map's old name (the engine
	// moves the world, not the packages of the entities it owns), where nothing loads them any more, and their records name the new map
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("SaveDeleteOrderSaveAs"), /*bCheckPackageTables*/ false);
	const FString Folder = TestContent.GetPackagePath();
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(8);

	auto CheckNowAndAfterTheTick = [this](const FString& InWhat)
	{
		AddInfo(FString::Printf(TEXT("%s: the open map is '%s'."), *InWhat, *EditorWorld()->GetOutermost()->GetName()));
		CheckEqualsFreshScan(*this, InWhat + TEXT(", right after"));
		UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
		CheckEqualsFreshScan(*this, InWhat + TEXT(", after the tick"));
	};

	// A map never saved, saved for the first time
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	verse::entity* Owner = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), verse::entity::StaticClass()).SetEntityName(TEXT("SDO_Owner")));
	UTEST_NOT_NULL("SDO_Owner placed", Owner);
	int64 Sort = 1;
	for (const FName Name : { FContent::A(), FContent::B() })
	{
		verse::entity* Child = UE::SceneGraphAPI::CreateEntity(Owner, verse::entity::StaticClass(), Name);
		UTEST_TRUE(*FString::Printf(TEXT("%s made with a mesh"), *Name.ToString()), Child != nullptr && AddMesh(Sort++, *Child) != nullptr);
	}
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Owner, true);
	const FString FirstPath = Folder / FString::Printf(TEXT("SDO_First_%s"), *RunId);
	UTEST_TRUE("The new map saved for the first time", UEditorLoadingAndSavingUtils::SaveMap(World, FirstPath));
	UTEST_TRUE("Its packages saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));
	CheckNowAndAfterTheTick(TEXT("The new map saved for the first time"));

	// Save As of a map on disk, as the level editor's Save As does it (FLevelEditorActionCallbacks::SaveCurrentAs): the map saved to the new
	// path, which duplicates the world into the new package and leaves the map open, then the new map opened
	const FString SecondPath = Folder / FString::Printf(TEXT("SDO_SaveAs_%s"), *RunId);
	UTEST_TRUE("The map saved to another path", UEditorLoadingAndSavingUtils::SaveMap(EditorWorld(), SecondPath));
	UTEST_TRUE("Its packages saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));
	CheckNowAndAfterTheTick(TEXT("The map saved to another path"));
	UTEST_NOT_NULL("The map saved to another path opened", UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(SecondPath, FPackageName::GetMapPackageExtension())));
	CheckNowAndAfterTheTick(TEXT("The map saved to another path, opened"));

	// Rename of the open map. The rename moves the world out of SDO_SaveAs's package, which marks that package deleted in the editor (its last
	// asset gone, FAssetRegistryModule::AssetDeleted); the directory watcher then reports the file the Save As wrote, and the asset registry
	// logs it as modified on disk after its deletion. The watcher decides whether that report comes after the rename, and a refused rename
	// marks nothing deleted, so any number
	AddExpectedMessagePlain(TEXT("package was marked as deleted in editor, but has been modified on disk"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	UWorld* Open = EditorWorld();
	const FString OpenBefore = Open->GetOutermost()->GetName();
	const FString RenamedName = FString::Printf(TEXT("SDO_Renamed_%s"), *RunId);
	IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
	TArray<FAssetRenameData> Renames;
	Renames.Emplace(Open, Folder, RenamedName);
	const bool bRenamed = AssetTools.RenameAssets(Renames);
	AddInfo(FString::Printf(TEXT("Rename of the open map '%s' to '%s': %s."), *OpenBefore, *(Folder / RenamedName), bRenamed ? TEXT("done") : TEXT("refused")));
	if (bRenamed)
	{
		TestTrue(TEXT("Its packages saved"), UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));
	}
	CheckNowAndAfterTheTick(bRenamed ? TEXT("The open map renamed") : TEXT("The open map, its rename refused"));
	return true;
}

/**
 * The class metadata and the world metadata notify the deletions of one frame in the order their watchers heard the first deletion of the
 * frame, whichever package it named: each watcher keeps every deletion reported (UE::Editor::Assets::OnPackageDeleted) unconfirmed until the
 * next core tick, asks its filter only then, and the core ticker runs the watchers' tickers in the order they were added. The world metadata's
 * watcher, started after the class metadata's, is told of each deletion first (a multicast delegate tells its listeners from the last added
 * to the first), so the world metadata notifies first. A prefab SDO_Q (read by the class metadata, placed nowhere) and SDO_A's package are
 * deleted in that order, then the core ticker ticked: the world metadata announces SDO_A's removal (OnStoreChanged) before the class
 * metadata drops SDO_Q's class (OnClassesInvalidated). Then SDO_B's package and a prefab SDO_R, in that order: the same order again. Each
 * result equals a fresh scan.
 * The test pins the order of the two watchers; a compose in between composes against the class metadata of that moment, and the other
 * watcher's notification composes again what it changes.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataSaveDeleteOrderTickerOrderTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.SaveDeleteOrder.ClassAndWorldNotifyInQueueOrder", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataSaveDeleteOrderTickerOrderTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::SaveDeleteOrder;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("SaveDeleteOrderTickers"));
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(8);
	auto MakePrefab = [this, &TestContent, &RunId, ClassMetaData](const TCHAR* InName) -> UEntityPrefab*
	{
		const FString Name = FString::Printf(TEXT("%s_%s"), InName, *RunId);
		UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *Name, TestContent.GetPackagePath() / Name);
		if (!TestNotNull(*FString::Printf(TEXT("%s made"), InName), Prefab) || !TestTrue(*FString::Printf(TEXT("%s saved"), InName), UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab)))
		{
			return nullptr;
		}
		// Read by the class metadata, so that its deletion is one the class metadata hears of
		TestNotNull(*FString::Printf(TEXT("%s read by the class metadata"), InName), ClassMetaData->FindOrLoad(FTopLevelAssetPath(Prefab->GeneratedClass)));
		return Prefab;
	};
	UEntityPrefab* Q = MakePrefab(TEXT("SDO_Q"));
	UEntityPrefab* R = MakePrefab(TEXT("SDO_R"));
	UTEST_TRUE("Prefabs made", Q != nullptr && R != nullptr);
	FContent Content;
	UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath(), Content));

	TArray<FString> Order;
	const FDelegateHandle ChangedHandle = Content.WorldMetaData().OnStoreChanged().AddLambda([&Order](const FEntityMetaDataStore&, const FEntityMetaDataChanges& Changes)
	{
		if (!Changes.Removed.IsEmpty())
		{
			Order.Add(TEXT("world"));
		}
	});
	const FDelegateHandle InvalidatedHandle = ClassMetaData->OnClassesInvalidated().AddLambda([&Order](TConstArrayView<FTopLevelAssetPath>)
	{
		Order.Add(TEXT("class"));
	});
	ON_SCOPE_EXIT
	{
		Content.WorldMetaData().OnStoreChanged().Remove(ChangedHandle);
		ClassMetaData->OnClassesInvalidated().Remove(InvalidatedHandle);
	};
	auto DeletePrefab = [this](UEntityPrefab* InPrefab)
	{
		TArray<UObject*> ToDelete = { InPrefab };
		return TestEqual(TEXT("The prefab deleted"), ObjectTools::ForceDeleteObjects(ToDelete, /*bShowConfirmation*/ false), 1);
	};

	const int64 BatchesBefore = UE::EntityMetaData::Tests::Hooks::GetWorkCounts().NumComposeBatches;
	UTEST_TRUE("SDO_Q deleted", DeletePrefab(Q));
	UTEST_TRUE("SDO_A's package deleted", DeleteChildPackages(*this, Content, { FContent::A() }, /*bInNotify*/ false));
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	AddInfo(FString::Printf(TEXT("Prefab, then entity package: %s; %lld composes."), *FString::Join(Order, TEXT(", ")), UE::EntityMetaData::Tests::Hooks::GetWorkCounts().NumComposeBatches - BatchesBefore));
	TestEqual(TEXT("Prefab deleted first: the world metadata still notifies first"), FString::Join(Order, TEXT(", ")), FString(TEXT("world, class")));
	TestFalse(TEXT("SDO_A is gone"), Content.Holds(FContent::A()));
	CheckEqualsFreshScan(*this, TEXT("Prefab, then entity package"));

	Order.Reset();
	const int64 BatchesBeforeSecond = UE::EntityMetaData::Tests::Hooks::GetWorkCounts().NumComposeBatches;
	UTEST_TRUE("SDO_B's package deleted", DeleteChildPackages(*this, Content, { FContent::B() }, /*bInNotify*/ false));
	UTEST_TRUE("SDO_R deleted", DeletePrefab(R));
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	AddInfo(FString::Printf(TEXT("Entity package, then prefab: %s; %lld composes."), *FString::Join(Order, TEXT(", ")), UE::EntityMetaData::Tests::Hooks::GetWorkCounts().NumComposeBatches - BatchesBeforeSecond));
	TestEqual(TEXT("Entity package deleted first: the world metadata notifies first"), FString::Join(Order, TEXT(", ")), FString(TEXT("world, class")));
	TestFalse(TEXT("SDO_B is gone"), Content.Holds(FContent::B()));
	CheckEqualsFreshScan(*this, TEXT("Entity package, then prefab"));
	return true;
}

/**
 * A save that removes an owner saving its owned entities in their own packages takes those packages out of the store, as a deletion of the
 * owner's package does: SDO_Owner, saved in the map's package, is removed from the level and the map's package is saved alone. That save
 * deletes the package files of SDO_A, SDO_B and SDO_C (the removal's delete placeholders are outered to the level, so the map's save lists
 * the children's packages among the level's external packages), but tells no deletion of them: the package watcher sees only the map's
 * package saved (measured with LogEntityMetaData at Verbose: the children's packages leave the store at the end of the map's save, "no
 * longer an external entity package of the store", and no deletion is applied). The world metadata then holds neither SDO_Owner nor its
 * children, as a fresh scan gives, and as the world metadata of the map loaded again from disk holds (loading creates none of them: their
 * owner is gone). An entity SDO_Kept with a mesh (sort 7), saved in the map's package with the same save, stays, so that both comparisons
 * have an entity to compare. A child's package file still on disk at the end (a save that kept it) is deleted before the test folder's
 * packages are checked: its owner is gone, so its record names a root package that no longer holds it.
 * The test guards the save path's owners leaving the saved package (UEntityWorldMetaData::UpdateStoreFromSavedPackage): no deletion is told,
 * so without it SDO_A, SDO_B and SDO_C stay in the store as roots.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataSaveDeleteOrderOwnerRemovedBySaveTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.SaveDeleteOrder.OwnerRemovedBySaveTakesItsOwnedPackages", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataSaveDeleteOrderOwnerRemovedBySaveTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::SaveDeleteOrder;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("SaveDeleteOrderOwnerRemovedBySave"));
	FContent Content;
	UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath(), Content));
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);

	verse::entity* Owner = Content.Owner();
	UTEST_NOT_NULL("SDO_Owner", Owner);
	UPackage* MapPackage = EditorWorld()->GetPackage();
	UTEST_TRUE("SDO_Owner is saved in the map's package", Owner->GetPackage() == MapPackage);
	const FSoftObjectPath OwnerPath(Owner);
	// An entity of the map's own package, owned by no one, which the save keeps
	verse::entity* Kept = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(EditorWorld()), verse::entity::StaticClass()).SetEntityName(TEXT("SDO_Kept")));
	UTEST_TRUE("SDO_Kept placed with a mesh, in the map's package", Kept != nullptr && AddMesh(7, *Kept) != nullptr && Kept->GetPackage() == MapPackage);
	const FSoftObjectPath KeptPath(Kept);
	UTEST_TRUE("SDO_Owner removed from the level", UE::SceneGraphAPI::RemoveOwnedEntity(RootOfLevel(EditorWorld()), Owner));
	UTEST_TRUE("The map's package saved alone", UEditorLoadingAndSavingUtils::SavePackages({ MapPackage }, /*bOnlyDirty*/ false));
	Content.WorldMetaData().FlushPendingPackageChanges();
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();

	// The scenario: the save deleted the children's package files without telling their deletion (the store drops them through the map's
	// saved package alone)
	for (const FName Name : { FContent::A(), FContent::B(), FContent::C() })
	{
		TestFalse(*FString::Printf(TEXT("%s's package file was deleted by the save"), *Name.ToString()), FPackageName::DoesPackageExist(Content.Packages[Name].ToString()));
	}
	TestFalse(TEXT("SDO_Owner is gone"), HoldsEntity(Content.Store(), OwnerPath));
	for (const FName Name : { FContent::A(), FContent::B(), FContent::C() })
	{
		TestFalse(*FString::Printf(TEXT("%s is gone with its owner"), *Name.ToString()), Content.Holds(Name));
	}
	TestEqual(TEXT("SDO_Kept reads its sort"), ReadSort(Content.Store(), KeptPath), int64(7));
	CheckEqualsFreshScan(*this, TEXT("After the save"));

	// The map loaded again from disk: its world metadata, read from the files loading reads, holds what the store held after the save
	TMap<FString, FString> AfterSave;
	UE::EntityMetaData::Tests::DescribeComposedStore(Content.Store(), ClassMetaData, AfterSave);
	SortChildrenInDescription(AfterSave);
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	FEditorFileUtils::LoadMap(FPackageName::LongPackageNameToFilename(Content.MapPath, FPackageName::GetMapPackageExtension()), /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* Loaded = EditorWorld();
	UTEST_TRUE("The map loaded", Loaded != nullptr && Loaded->GetPackage()->GetName() == Content.MapPath);
	// Loading creates none of them under the level
	TArray<const verse::entity*> ToVisit = { RootOfLevel(Loaded) };
	while (!ToVisit.IsEmpty())
	{
		const verse::entity* Entity = ToVisit.Pop();
		for (TNonNullPtr<verse::entity> Child : Entity->GetEntities())
		{
			const FName Base = UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Child->GetFName());
			TestFalse(*FString::Printf(TEXT("Loading creates no '%s'"), *Base.ToString()), Base == UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Content.OwnerName) || Base == FContent::A() || Base == FContent::B() || Base == FContent::C());
			ToVisit.Add(Child.Get());
		}
	}
	UEntityWorldMetaData* LoadedMetaData = UEntityWorldMetaData::Get(Loaded);
	UTEST_NOT_NULL("The loaded map's world metadata", LoadedMetaData);
	TMap<FString, FString> AfterLoad;
	UE::EntityMetaData::Tests::DescribeComposedStore(LoadedMetaData->GetStore(), ClassMetaData, AfterLoad);
	SortChildrenInDescription(AfterLoad);
	TArray<FString> Diffs;
	UE::EntityMetaData::Tests::DiffComposedStoreDescriptions(AfterSave, AfterLoad, Diffs);
	for (int32 Index = 0; Index < FMath::Min(Diffs.Num(), 10); ++Index)
	{
		AddError(FString::Printf(TEXT("The store after the save differs from the loaded map's: %s"), *Diffs[Index]));
	}
	TestTrue(TEXT("Something was compared with the loaded map"), AfterLoad.Num() > 0);
	TestEqual(TEXT("The store after the save equals the loaded map's"), Diffs.Num(), 0);
	TestEqual(TEXT("The loaded map's SDO_Kept reads its sort"), ReadSort(LoadedMetaData->GetStore(), KeptPath), int64(7));

	// A child's package file a save kept on disk: deleted before the test folder's packages are checked, loaders released
	for (const FName Name : { FContent::A(), FContent::B(), FContent::C() })
	{
		if (UPackage* Package = FindPackage(nullptr, *Content.Packages[Name].ToString()))
		{
			ResetLoaders(Package);
		}
		FString Filename;
		if (FPackageName::DoesPackageExist(Content.Packages[Name].ToString(), &Filename))
		{
			TestTrue(*FString::Printf(TEXT("%s's leftover package file deleted"), *Name.ToString()), IFileManager::Get().Delete(*Filename, /*RequireExists*/ true, /*EvenReadOnly*/ true));
		}
	}
	return true;
}

namespace UE::EntityMetaData::Tests::ExternalOwnerRemovals
{

/** The base names of the children the metadata gives the entity at InEntityPath of InStore (its node's children in the store's resolved entity tree), sorted. */
static TArray<FString> GetChildNames(const UE::EntityMetaData::FEntityMetaDataStore& InStore, const FSoftObjectPath& InEntityPath, UEntityClassMetaData* InClassMetaData)
{
	using namespace UE::EntityMetaData;
	TArray<FString> Names;
	const FEntityMetaDataId Id = InStore.FindEntity(InEntityPath);
	if (!Id.IsSet())
	{
		return Names;
	}
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(InStore, InClassMetaData);
	Tree->ForEachChild(Tree->FindByStoreEntity(Id), [&Tree, &Names](Read::FResolvedEntityId Child)
	{
		Names.Add(UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Tree->GetName(Child)).ToString());
	});
	Names.Sort();
	return Names;
}

/** Whether the removals InStore gives the entity at InEntityPath from its own record (FindOwnRemovedEntities) name a child of base name InName. */
static bool OwnRemovalsName(const UE::EntityMetaData::FEntityMetaDataStore& InStore, const FSoftObjectPath& InEntityPath, const TCHAR* InName)
{
	const TArray<FName>* Removed = InStore.FindOwnRemovedEntities(InStore.FindEntity(InEntityPath));
	return Removed != nullptr && Removed->ContainsByPredicate([InName](FName Removal) { return UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Removal) == FName(InName); });
}

} // namespace UE::EntityMetaData::Tests::ExternalOwnerRemovals

/**
 * An owner that saves its owned entities in their own packages takes the children it removed from the removal placeholders alone (matched by
 * archetype path), as loading does (KEB_RemovalPlaceholderCountsOnlyWhenExternal), and never from the child removals its own record holds
 * (FEntityMetaDataStore::FindOwnRemovedEntities).
 * The writer records no child removal for such an owner (RecordLoadingRules::SavesOwnedEntityRemovals), so no save gives a record both: the
 * record is made by a save while the owner keeps its owned entities in its package, and the scan's contents of that package are read twice:
 * as saved (the record's removal applies: the child is not listed), then with the owner marked as saving its owned entities in their own
 * packages (bHasExternalChildren, the flag the scan reads from the owner's export), with no placeholder: the child is listed again, as
 * loading creates the template child no placeholder removes.
 * Content: P (EOR_Prefab), a prefab with the template child EOR_Child; on the map, I (EOR_I), an instance of P that removed EOR_Child. A
 * folder of its own per run (FScopedTestContentFolder), deleted at the end.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataExternalOwnerRemovalsTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.ExternalOwnerRemovals", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataExternalOwnerRemovalsTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::ExternalOwnerRemovals;
	using namespace UE::EntityMetaData;

	// The owner keeps its owned entities in its package when it is saved: its record then holds the removal
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ false, /*bVerseMaterialsWithoutRendering*/ true);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ExternalOwnerRemovals"));
	const FString Folder = TestContent.GetPackagePath();
	const TCHAR* const ChildName = TEXT("EOR_Child");
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);

	// P, with a template child
	const FString PrefabPackage = Folder / TEXT("EOR_Prefab");
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("EOR_Prefab"), PrefabPackage);
	UTEST_NOT_NULL("P's asset", Prefab);
	UTEST_TRUE("P created", Prefab->GeneratedClass != nullptr);
	verse::entity* PrefabRoot = Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject());
	UTEST_NOT_NULL("P's root", PrefabRoot);
	const verse::entity* TemplateChild = UE::SceneGraphAPI::CreateEntity(PrefabRoot, verse::entity::StaticClass(), FName(ChildName));
	UTEST_NOT_NULL("P's template child", TemplateChild);
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	UTEST_TRUE("P saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));

	// The map, with I removing the child
	const FString MapPath = Folder / TEXT("EOR_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName(TEXT("EOR_I")));
	UTEST_NOT_NULL("I placed", Instance);
	verse::entity* Child = nullptr;
	for (TNonNullPtr<verse::entity> Candidate : Instance->GetEntities())
	{
		Child = UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Candidate->GetFName()) == FName(ChildName) ? Candidate.Get() : Child;
	}
	UTEST_NOT_NULL("I has P's template child", Child);
	UTEST_TRUE("I removes it", UE::SceneGraphAPI::RemoveOwnedEntity(Instance, Child));
	const FSoftObjectPath InstancePath(Instance);
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	UTEST_FALSE("The save kept I's owned entities in its package", Instance->HasAnyFlags(RF_HasDynamicImports));

	// The scan's contents of the map's file
	FScanOptions Options;
	Options.ClassProvider = ClassMetaData;
	FPackageContents Contents;
	UTEST_TRUE("The map's file read", ReadPackageContents(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()), FName(*MapPath), Options, Contents));
	FPackageEntity* InstanceEntity = Contents.Entities.FindByPredicate([&InstancePath](const FPackageEntity& Entity) { return Entity.Path == InstancePath; });
	UTEST_NOT_NULL("I is among the entities the map's file saves", InstanceEntity);
	UTEST_TRUE("The map's file holds no removal placeholder", Contents.RemovalPlaceholders.IsEmpty());

	// As saved: the record's removal applies
	{
		FEntityMetaDataStore Store;
		Store.ApplyPackage(Contents);
		Compose::ComposeDirtyEntities(ClassMetaData, Store);
		UTEST_TRUE("As saved: I's record holds the removal of the child (otherwise the second read checks nothing)", OwnRemovalsName(Store, InstancePath, ChildName));
		TestFalse(TEXT("As saved: the metadata does not list the child I removed"), GetChildNames(Store, InstancePath, ClassMetaData).Contains(ChildName));
	}

	// Marked as saving its owned entities in their own packages, no placeholder: the record's removal does not apply
	InstanceEntity->bHasExternalChildren = true;
	{
		FEntityMetaDataStore Store;
		Store.ApplyPackage(Contents);
		Compose::ComposeDirtyEntities(ClassMetaData, Store);
		TestFalse(TEXT("External owner: its own record's removals are not taken"), OwnRemovalsName(Store, InstancePath, ChildName));
		const TArray<FString> Children = GetChildNames(Store, InstancePath, ClassMetaData);
		AddInfo(FString::Printf(TEXT("External owner, no placeholder: the metadata lists [%s]."), *FString::Join(Children, TEXT(", "))));
		TestTrue(TEXT("External owner, no placeholder: the metadata lists the child, as loading creates it"), Children.Contains(ChildName));
	}
	return true;
}

namespace UE::EntityMetaData::Tests::ReplacedComponentReAdded
{

using UE::EntityMetaData::Tests::Utils::AddComponentNamed;
using UE::EntityMetaData::Tests::Utils::SavePrefab;
using UE::EntityMetaData::Tests::Utils::FindComponentNamed;

static const TCHAR* const MapName = TEXT("CRA_Map");
static const TCHAR* const BodyName = TEXT("Body");

/** The run's content folder (UE::EntityMetaData::Tests::FScopedTestContentFolder), set by the test for its duration. */
static FString GContentFolder;

/** The object path of the truck prefab the test makes in its folder (PrepareTruckPrefab), set by the test for its duration. */
static FString GTruckPrefabPath;

static FString PrefabPackage(const TCHAR* InKey)
{
	return GContentFolder / FString::Printf(TEXT("CRA_Prefab_%s"), InKey);
}

static FString MapPackage()
{
	return GContentFolder / MapName;
}

/**
 * The cases: the instance's name, its prefab's key, and whether the prefab's later Body is of the class the instance replaced Body with
 * (otherwise of the prefab's first Body class).
 */
struct FCase
{
	const TCHAR* Instance;
	const TCHAR* Prefab;
	bool bReAddInstanceClass;
};

static const FCase Cases[] = {
	{ TEXT("CRA_Truck_A"), TEXT("A"), false },
	{ TEXT("CRA_Truck_B"), TEXT("B"), true },
};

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

/** The truck prefab's mesh class, and another mesh class (the tests' SM_TestTruckAlt). */
struct FContent
{
	UClass* MeshClass = nullptr;
	UClass* OtherMeshClass = nullptr;

	bool Find()
	{
		const UEntityPrefab* Truck = LoadObject<UEntityPrefab>(nullptr, *GTruckPrefabPath);
		const verse::entity* TruckRoot = PrefabRootOf(Truck);
		if (TruckRoot == nullptr)
		{
			return false;
		}
		for (TNonNullPtr<verse::component> Component : TruckRoot->GetComponents())
		{
			if (Component->IsA<verse::mesh_component>())
			{
				MeshClass = Component->GetClass();
			}
		}
		if (MeshClass == nullptr)
		{
			return false;
		}
		OtherMeshClass = LoadObject<UClass>(nullptr, Content::Assets::TruckAltMeshClassPath);
		return OtherMeshClass != nullptr;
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

} // namespace UE::EntityMetaData::Tests::ReplacedComponentReAdded

/**
 * A component an instance replaced under its name, which the prefab then deletes and later adds again with another class, the instance's
 * package never saved again: metadata against loading.
 *
 * The prefabs A and B (entity roots) each have a mesh component Body of the truck prefab's mesh class (MakeTruckPrefab). The instances
 * CRA_Truck_A (of A) and CRA_Truck_B (of B), in the map CRA_Map, each replace Body with a mesh of another mesh class under the name Body
 * (code that names a component itself), so their records list Body in ComponentsReplacingInherited. Steps, the session reset between two
 * steps as a new editor process would start (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep):
 * - Author: the prefabs, the map and the instances' replacements, saved;
 * - Mutate: A and B delete Body, saved;
 * - Mutate2: A adds a Body of its first mesh class again, B a Body of the class its instance replaced Body with, saved;
 * - Check: reads the map's metadata without loading it, loads the map, compares each instance's components both ways.
 * The map is never saved after Author: each instance's record still lists Body as replacing an inherited Body.
 *
 * Content lives in a folder of its own per run (FScopedTestContentFolder), deleted at the end.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataReplacedComponentReAddedTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ReplacedComponentReAdded", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataReplacedComponentReAddedTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::ReplacedComponentReAdded;
	using namespace UE::EntityMetaData;
	// Its own, not another test's of the same translation unit in a unity build
	using UE::EntityMetaData::Tests::ReplacedComponentReAdded::PrefabRootOf;

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ true, /*bVerseMaterialsWithoutRendering*/ false);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ReplacedComponentReAdded"));
	TGuardValue<FString> ContentFolderGuard(GContentFolder, TestContent.GetPackagePath());
	const UEntityPrefab* TruckPrefab = UE::EntityMetaData::Tests::Content::PrepareTruckPrefab(*this, TestContent.GetPackagePath());
	if (TruckPrefab == nullptr)
	{
		return true;
	}
	TGuardValue<FString> TruckPrefabPathGuard(GTruckPrefabPath, TruckPrefab->GetPathName());

	const auto RunStep = [&](const FString& Step) -> bool
	{
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		UTEST_NOT_NULL("Class metadata", ClassMetaData);
		FContent Content;
		UTEST_TRUE("Truck prefab content found (mesh class, another mesh class)", Content.Find());
		const FString MapFilename = FPackageName::LongPackageNameToFilename(MapPackage(), FPackageName::GetMapPackageExtension());

		if (Step == TEXT("Author"))
		{
			TMap<FString, UEntityPrefab*> Prefabs;
			for (const FCase& Case : Cases)
			{
				UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), FPackageName::GetShortName(PrefabPackage(Case.Prefab)), PrefabPackage(Case.Prefab));
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s created"), Case.Prefab), Prefab);
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s adds Body"), Case.Prefab), AddComponentNamed(Content.MeshClass, BodyName, *PrefabRootOf(Prefab)));
				UTEST_TRUE(*FString::Printf(TEXT("%s saved"), Case.Prefab), SavePrefab(*Prefab));
				Prefabs.Add(Case.Prefab, Prefab);
			}

			UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			UTEST_TRUE("Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, MapPackage()));
			World = GEditor->GetEditorWorldContext().World();
			verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
			for (const FCase& Case : Cases)
			{
				verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefabs[Case.Prefab]->GeneratedClass)).SetEntityName(Case.Instance));
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s placed"), Case.Instance), Instance);
			}
			UTEST_TRUE("Map saved (instances)", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ GContentFolder }, /*bSaveMapPackages*/ true));
			World = GEditor->GetEditorWorldContext().World();
			for (const FCase& Case : Cases)
			{
				verse::entity* Instance = FindLevelChild(*World, Case.Instance);
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s found"), Case.Instance), Instance);
				// Destroying renames Body out of the way (TRASH_), which frees its name for one of another class
				UTEST_TRUE(*FString::Printf(TEXT("%s destroys Body"), Case.Instance), UE::SceneGraphAPI::DestroyComponent(Instance, FindComponentNamed(*Instance, BodyName)));
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s adds a Body of the other mesh class"), Case.Instance), AddComponentNamed(Content.OtherMeshClass, BodyName, *Instance));
				UE_LOGF(LogTemp, Display, "[ReplacedComponentReAdded] author %ls: %ls", Case.Instance, *ObserveLive(*Instance));
			}
			UTEST_TRUE("Instances' replacements saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ GContentFolder }, /*bSaveMapPackages*/ true));
			return true;
		}

		if (Step == TEXT("Mutate"))
		{
			for (const FCase& Case : Cases)
			{
				UEntityPrefab* Prefab = LoadPrefab(Case.Prefab);
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s loaded"), Case.Prefab), Prefab);
				UTEST_TRUE(*FString::Printf(TEXT("%s deletes Body"), Case.Prefab), UE::SceneGraphAPI::RemoveComponent(PrefabRootOf(Prefab), FindComponentNamed(*PrefabRootOf(Prefab), BodyName)));
				UTEST_TRUE(*FString::Printf(TEXT("%s saved"), Case.Prefab), SavePrefab(*Prefab));
			}
			return true;
		}

		if (Step == TEXT("Mutate2"))
		{
			for (const FCase& Case : Cases)
			{
				UEntityPrefab* Prefab = LoadPrefab(Case.Prefab);
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s loaded"), Case.Prefab), Prefab);
				UClass* Class = Case.bReAddInstanceClass ? Content.OtherMeshClass : Content.MeshClass;
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s adds Body again"), Case.Prefab), AddComponentNamed(Class, BodyName, *PrefabRootOf(Prefab)));
				UTEST_TRUE(*FString::Printf(TEXT("%s saved"), Case.Prefab), SavePrefab(*Prefab));
				UE_LOGF(LogTemp, Display, "[ReplacedComponentReAdded] mutate2 %ls: %ls", Case.Prefab, *ObserveLive(*PrefabRootOf(Prefab)));
			}
			return true;
		}

		if (Step != TEXT("Check"))
		{
			AddError(FString::Printf(TEXT("Unknown step '%s' (Author, Mutate, Mutate2 or Check)."), *Step));
			return false;
		}

		TMap<FString, FString> FromMetaData;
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
				const FString Name = UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Tree->GetName(Entity)).ToString();
				if (!Name.StartsWith(TEXT("CRA_")))
				{
					return;
				}
				// The scenario holds: the instance's record, saved before the prefab's edits, lists Body as replacing an inherited Body
				const FEntityMetaDataId StoreEntityId = Tree->GetStoreEntityId(Entity);
				const FEntityMetaDataSavedRecord* Saved = StoreEntityId.IsSet() ? Store.FindMetadata<FEntityMetaDataSavedRecord>(StoreEntityId) : nullptr;
				TestTrue(*(Name + TEXT(": its record lists Body in ComponentsReplacingInherited")), Saved != nullptr && Saved->Decoded.ComponentsReplacingInherited.Contains(FName(BodyName)));
				const FString Observed = ObserveMetaData(*Tree, Entity);
				const FString Issues = StoreEntityId.IsSet() ? LexToString(Store.GetEntityIssues(StoreEntityId)) : FString(TEXT("(no record)"));
				UE_LOGF(LogTemp, Display, "[ReplacedComponentReAdded] metadata %ls: %ls; issues %ls", *Name, *Observed, *Issues);
				FromMetaData.Add(Name, Observed);
			});
		}

		// Loaded as the editor opens a map, so that its entities are initialized
		UWorld* World = UEditorLoadingAndSavingUtils::LoadMap(MapFilename);
		UTEST_NOT_NULL("The map loads", World);
		for (const FCase& Case : Cases)
		{
			const FString Name = Case.Instance;
			const verse::entity* Loaded = FindLevelChild(*World, Case.Instance);
			if (!TestNotNull(*(Name + TEXT(": loads")), Loaded))
			{
				continue;
			}
			const FString FromLoading = ObserveLive(*Loaded);
			UE_LOGF(LogTemp, Display, "[ReplacedComponentReAdded] loading %ls: %ls", *Name, *FromLoading);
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
		.PackageRoots = { GContentFolder },
		.ClassNameTokens = { TEXT("CRA_Prefab_") },
		.RescanPaths = { GContentFolder },
	};
	for (const TCHAR* Step : { TEXT("Author"), TEXT("Mutate"), TEXT("Mutate2"), TEXT("Check") })
	{
		const bool bStepPassed = RunStep(Step);
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("ReplacedComponentReAdded after %s"), Step));
		if (!bStepPassed)
		{
			return false;
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
