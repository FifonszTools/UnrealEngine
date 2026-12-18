// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Editor.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "EntityMetaDataPackageScan.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/Rules/EntityMetaDataPayloadMapping.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "EntityMetaDataStore.h"
#include "Tests/EntityMetaDataGeneratedTestUtils.h"
#include "MetaData/Tests/EntityMetaDataTestHooks.h"
#include "EntityMetaDataTestHooksPrivate.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "EntityPrefab.h"
#include "EntityWorldMetaData.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "MeshEntityComponent.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "SceneGraphUtil.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"

/*
 * The use scope (UE::EntityMetaData::FMetaDataUseScope) and the guards behind it: what would free entity metadata while it is read
 * waits for the outermost scope to close, and what reaches the metadata some other way is detected (the class metadata's generation, the
 * generated structs' generation); a node handle kept across a drop of classes reads through the current classes.
 */

namespace UE::EntityMetaData::Tests::UseScope
{

using namespace UE::EntityMetaData;
using namespace UE::EntityMetaData::Tests::CombinationMatrix;
using UE::EntityMetaData::Tests::Utils::ScanAndComposeMap;


static verse::entity* RootOfLevel(UWorld* InWorld)
{
	return ALevelEntity::GetOrCreateLevelEntityActor(InWorld->PersistentLevel)->GetLevelEntity();
}

/** Adds a child named InName with a mesh component (a sort priority set) under InOutParent. */
static verse::entity* AddChildWithMesh(const TCHAR* InName, verse::entity& InOutParent)
{
	verse::entity* Child = UE::SceneGraphAPI::CreateEntity(&InOutParent, verse::entity::StaticClass(), FName(InName));
	verse::mesh_component* Mesh = Child != nullptr ? Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Child, verse::mesh_component::StaticClass())) : nullptr;
	if (Mesh != nullptr)
	{
		SetInt64("TranslucencySortPriority", 3, *Mesh);
	}
	return Mesh != nullptr ? Child : nullptr;
}

using UE::EntityMetaData::Tests::Utils::SavePrefab;

/** A prefab of entity in InFolder whose root holds a child X with a mesh, saved; OutXName gets X's name. */
static UEntityPrefab* MakePrefab(FAutomationTestBase& InTest, const FString& InFolder, const TCHAR* InName, FName* OutXName = nullptr)
{
	const FString PackagePath = InFolder / InName;
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), InName, PackagePath);
	if (!InTest.TestNotNull(*FString::Printf(TEXT("%s created"), InName), Prefab))
	{
		return nullptr;
	}
	verse::entity* Root = Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject());
	verse::entity* X = AddChildWithMesh(TEXT("X"), *Root);
	if (!InTest.TestNotNull(*FString::Printf(TEXT("%s's X"), InName), X))
	{
		return nullptr;
	}
	if (OutXName != nullptr)
	{
		*OutXName = X->GetFName();
	}
	if (!InTest.TestTrue(*FString::Printf(TEXT("%s saved"), InName), SavePrefab(*Prefab)))
	{
		return nullptr;
	}
	return Prefab;
}

/**
 * Prefabs P and Q (each with a child X), and a map holding an instance I of P, saved in a folder of their own (prefabs stay in memory
 * after a test: a later test cannot make one of the same path); the map stays open.
 */
struct FContent
{
	UEntityPrefab* P = nullptr;
	UEntityPrefab* Q = nullptr;
	FString Folder;
	FString MapPath;
	FSoftObjectPath InstancePath;
	/** The names the editor gave I and P's child X (it makes entity names unique). */
	FName InstanceName;
	FName XName;
};

static bool MakeContent(FAutomationTestBase& InTest, const FString& InFolder, FContent& Out)
{
	Out.Folder = InFolder;
	Out.P = MakePrefab(InTest, InFolder, TEXT("UseScope_P"), &Out.XName);
	Out.Q = MakePrefab(InTest, InFolder, TEXT("UseScope_Q"));
	if (Out.P == nullptr || Out.Q == nullptr)
	{
		return false;
	}
	Out.MapPath = InFolder / TEXT("UseScope_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("Empty map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, Out.MapPath)))
	{
		return false;
	}
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), TSubclassOf<verse::entity>(Out.P->GeneratedClass)).SetEntityName(TEXT("UseScope_I")));
	if (!InTest.TestNotNull(TEXT("I placed"), Instance))
	{
		return false;
	}
	Out.InstancePath = FSoftObjectPath(Instance);
	Out.InstanceName = Instance->GetFName();
	return InTest.TestTrue(TEXT("Map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, Out.MapPath));
}

static void CleanUp()
{
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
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

} // namespace UE::EntityMetaData::Tests::UseScope

/**
 * The use scope and the guards behind it, on the content of MakeContent, made once and read by each check in turn: each check is named
 * after what it checks (the names below), every event it adds has that name for its context, and a check that stops at a failed
 * condition ends that check only. Each check removes the listeners and the hooks it adds before the next one starts. The order:
 * - DefersInvalidation, WalkWithInvalidation and CachesResetBeforeListeners read the open map's world metadata; they drop classes and
 *   generated structs, which are read again, and save nothing.
 * - ClassDroppedWhileRead opens a blank map (no world reads P again once it is dropped); its class read hook is cleared at its end.
 * - ResolvedEntityGeneration last: it saves P again with a new template child Y.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataUseScopeSharedContentTest, UE_ENTITY_METADATA_MANUAL_TESTS ".UseScope.SharedContent", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataUseScopeSharedContentTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::UseScope;
	ON_SCOPE_EXIT
	{
		CleanUp();
	};
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("UseScope"));
	FContent Content;
	UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath(), Content));

	// Inside a use scope, a package invalidation and generated-structs invalidations free and broadcast nothing: the cached class stays (the same
	// pointer), no OnClassesInvalidated is broadcast, the generated structs stay. Once the scope closes, both run, in request order, the two
	// type invalidations as one: two broadcasts, one more types generation, the class dropped.
	// The check guards the deferral: without the scope, every invalidation runs at once, where the scope would have been open.
	RunSubCheck(*this, TEXT("UseScope.DefersInvalidation"), [&]() -> bool
	{
		const FTopLevelAssetPath PClass(Content.P->GeneratedClass);
		const FEntityClassMetaData* Cached = ClassMetaData->FindOrLoad(PClass);
		UTEST_NOT_NULL("P read", Cached);

		int32 NumBroadcasts = 0;
		bool bPDropped = false;
		const FDelegateHandle Handle = ClassMetaData->OnClassesInvalidated().AddLambda([&NumBroadcasts, &bPDropped, PClass](TConstArrayView<FTopLevelAssetPath> Classes)
		{
			++NumBroadcasts;
			bPDropped = bPDropped || Classes.Contains(PClass);
		});
		ON_SCOPE_EXIT
		{
			ClassMetaData->OnClassesInvalidated().Remove(Handle);
		};
		const int32 TypesGenerationBefore = UE::EntityMetaData::Generated::GetGeneratedStructsGeneration();
		const uint32 ClassGenerationBefore = ClassMetaData->GetGeneration();
		{
			const UE::EntityMetaData::FMetaDataUseScope Scope;
			TestTrue(TEXT("In a scope: metadata in use"), UE::EntityMetaData::Generated::IsMetaDataInUse());
			ClassMetaData->InvalidatePackage(Content.P->GetPackage()->GetFName());
			TestTrue(TEXT("In a scope: the class stays cached"), ClassMetaData->Find(PClass) == Cached);
			TestEqual(TEXT("In a scope: nothing broadcast"), NumBroadcasts, 0);
			UE::EntityMetaData::Generated::InvalidateGeneratedStructs();
			UE::EntityMetaData::Generated::InvalidateGeneratedStructs();
			TestEqual(TEXT("In a scope: the generated structs stay"), UE::EntityMetaData::Generated::GetGeneratedStructsGeneration(), TypesGenerationBefore);
			TestTrue(TEXT("In a scope: the class still stays cached"), ClassMetaData->Find(PClass) == Cached);
			TestEqual(TEXT("In a scope: no class dropped"), ClassMetaData->GetGeneration(), ClassGenerationBefore);
		}
		TestFalse(TEXT("Closed: metadata no longer in use"), UE::EntityMetaData::Generated::IsMetaDataInUse());
		TestEqual(TEXT("Closed: the package invalidation and the types invalidation broadcast once each"), NumBroadcasts, 2);
		TestEqual(TEXT("Closed: the two types invalidations ran as one"), UE::EntityMetaData::Generated::GetGeneratedStructsGeneration(), TypesGenerationBefore + 1);
		// The open map's instance of P makes the world read P again once dropped
		TestTrue(TEXT("Closed: P was dropped"), bPDropped);
		TestTrue(TEXT("Closed: classes were dropped"), ClassMetaData->GetGeneration() != ClassGenerationBefore);
		return true;
	});

	// A full walk of the open map's world store (the nodes of the world's resolved entity tree, read while the walk holds the metadata in use)
	// whose visitor drops the generated structs at its first entity (as a load reinstancing a class would): the walk completes over the same
	// entities as without it, with no guard ensure, the world store is not changed during the walk, and the world store is composed again (and
	// announced) once after the walk. Without the scope, the world store would be composed again during the walk.
	RunSubCheck(*this, TEXT("UseScope.WalkWithInvalidation"), [&]() -> bool
	{
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(GEditor->GetEditorWorldContext().World());
		UTEST_NOT_NULL("World metadata", WorldMetaData);
		Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(GEditor->GetEditorWorldContext().World());
		UTEST_NOT_NULL("The world's resolved entity tree", Tree);

		TArray<FString> Before;
		{
			const FMetaDataUseScope UseScope;
			Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
			{
				Before.Add(Tree->GetPath(Entity).ToString());
			});
		}
		AddInfo(FString::Printf(TEXT("Walk: %s."), *FString::Join(Before, TEXT(", "))));
		const FString IX = Content.InstanceName.ToString() + TEXT(".") + Content.XName.ToString();
		TestTrue(TEXT("The walk reaches I and its child"), Before.ContainsByPredicate([&IX](const FString& Path) { return Path.EndsWith(IX); }));

		int32 NumStoreChanges = 0;
		const FDelegateHandle Handle = WorldMetaData->OnStoreChanged().AddLambda([&NumStoreChanges](const FEntityMetaDataStore&, const FEntityMetaDataChanges&) { ++NumStoreChanges; });
		ON_SCOPE_EXIT
		{
			WorldMetaData->OnStoreChanged().Remove(Handle);
		};
		const int32 TypesGenerationBefore = UE::EntityMetaData::Generated::GetGeneratedStructsGeneration();
		TArray<FString> During;
		int32 NumStoreChangesDuring = 0;
		{
			const FMetaDataUseScope UseScope;
			Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
			{
				if (During.IsEmpty())
				{
					UE::EntityMetaData::Generated::InvalidateGeneratedStructs();
				}
				During.Add(Tree->GetPath(Entity).ToString());
				NumStoreChangesDuring = NumStoreChanges;
			});
		}
		TestEqual(TEXT("The walk visits the same entities"), FString::Join(During, TEXT(", ")), FString::Join(Before, TEXT(", ")));
		TestEqual(TEXT("The store is not changed during the walk"), NumStoreChangesDuring, 0);
		TestEqual(TEXT("The types are dropped once, after the walk"), UE::EntityMetaData::Generated::GetGeneratedStructsGeneration(), TypesGenerationBefore + 1);
		TestEqual(TEXT("The world store is composed again and announced once after the walk"), NumStoreChanges, 1);
		return true;
	});

	// The readers called by a world store's listeners while the generated structs are dropped see answers made from the new types only: the
	// caches of the Entity module reset before the class metadata's handler composes the worlds again and their listeners are told. Shown with
	// a test mapping whose source class is replaced by one that lost the copied field, as a rebuild replacing the class does (the mapping's
	// answer, usable, was decided before): an OnStoreChanged listener of the open map asks IsPayloadMappingUsable during the drop and gets
	// false. The check guards the order: the caches are reset before the listeners are told (else the listener gets the stale true).
	RunSubCheck(*this, TEXT("Parity.Guards.CachesResetBeforeListeners"), [&]() -> bool
	{
		using namespace UE::EntityMetaData::Tests::GeneratedUtils;
		RegisterSwitchableMapping();
		GetSwitchableSource() = nullptr;
		ON_SCOPE_EXIT
		{
			GetSwitchableSource() = nullptr;
			UE::EntityMetaData::Generated::InvalidateGeneratedStructs();
		};
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(GEditor->GetEditorWorldContext().World());
		UTEST_NOT_NULL("World metadata", WorldMetaData);
		UTEST_NOT_NULL("P cached by the world's compose", ClassMetaData->Find(FTopLevelAssetPath(Content.P->GeneratedClass)));

		UE::EntityMetaData::Generated::InvalidateGeneratedStructs();
		UTEST_TRUE("The mapping is usable (decided now)", UE::EntityMetaData::Rules::IsPayloadMappingUsable(SwitchableMappingName));
		AddExpectedError(TEXT("Payload mapping 'PayloadMappingTest.Switchable' does not fit"), EAutomationExpectedErrorFlags::Contains, -1);
		GetSwitchableSource() = UEntityMetaDataTestMappingSourceWithoutField::StaticClass();
		TArray<bool> SeenByListener;
		const FDelegateHandle Handle = WorldMetaData->OnStoreChanged().AddLambda([&SeenByListener](const FEntityMetaDataStore&, const FEntityMetaDataChanges&)
		{
			SeenByListener.Add(UE::EntityMetaData::Rules::IsPayloadMappingUsable(SwitchableMappingName));
		});
		ON_SCOPE_EXIT
		{
			WorldMetaData->OnStoreChanged().Remove(Handle);
		};
		UE::EntityMetaData::Generated::InvalidateGeneratedStructs();
		UTEST_TRUE("The listener was told", !SeenByListener.IsEmpty());
		TestFalse(TEXT("The listener sees the mapping unusable, as the rebuild made it"), SeenByListener[0]);
		return true;
	});

	// Classes dropped while a class is read (a drop reaching the class metadata some other way than through the use scope, here a test hook
	// in the scan's class requests bypassing it) leave the class read uncached: FindOrLoad ensures and returns null, Find gives nothing, and
	// the next request reads the class again. The check guards the check (without the check, the class is cached).
	RunSubCheck(*this, TEXT("Parity.Guards.ClassDroppedWhileRead"), [&]() -> bool
	{
		ON_SCOPE_EXIT
		{
			UE::EntityMetaData::Tests::Hooks::SetDuringClassRead(nullptr);
		};
		// No open world reads P again once it is dropped
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		const FTopLevelAssetPath PClass(Content.P->GeneratedClass);
		const FTopLevelAssetPath QClass(Content.Q->GeneratedClass);
		UTEST_NOT_NULL("Q read", ClassMetaData->FindOrLoad(QClass));
		ClassMetaData->InvalidatePackage(Content.P->GetPackage()->GetFName());
		UTEST_NULL("P not cached", ClassMetaData->Find(PClass));

		bool bDropped = false;
		UE::EntityMetaData::Tests::Hooks::SetDuringClassRead([&bDropped, ClassMetaData, &Content](const FTopLevelAssetPath&)
		{
			if (!bDropped)
			{
				bDropped = true;
				const UE::EntityMetaData::Tests::Hooks::FMetaDataUseScopeBypass Bypass;
				ClassMetaData->InvalidatePackage(Content.Q->GetPackage()->GetFName());
			}
		});
		{
			UE::EntityMetaData::Tests::FExpectedEnsureScope ExpectedEnsure(*this, TEXT("Class metadata dropped while"));
			TestNull(TEXT("Classes dropped while P was read: no metadata"), ClassMetaData->FindOrLoad(PClass));
		}
		TestTrue(TEXT("The hook dropped Q"), bDropped);
		TestNull(TEXT("P is not cached"), ClassMetaData->Find(PClass));
		UE::EntityMetaData::Tests::Hooks::SetDuringClassRead(nullptr);
		TestNotNull(TEXT("The next request reads P"), ClassMetaData->FindOrLoad(PClass));
		return true;
	});

	// A node handle kept across a drop of classes (a prefab save: InvalidatePackage; a Verse rebuild: InvalidateGeneratedStructs) reads through
	// the current classes, before and after the store is composed again: no reader keeps a class pointer across calls (each read makes the node's
	// inheritance chain again), so no freed class is read, and the kept handle reads Unavailable or the current values, never ones of the dropped
	// classes; no ensure. Shown with Y, a template-only child of the map's instance I of the prefab P (P gained Y after the map was saved), whose
	// values come from P's class alone: its mesh's sort priority is 3. Resolved again (a tree built after the store is composed again), Y reads
	// as before. The check guards that the readers keep no class pointer across calls.
	RunSubCheck(*this, TEXT("Parity.Guards.ResolvedEntityGeneration"), [&]() -> bool
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		// P gains Y after the map was saved: Y is a template-only child of I
		verse::entity* PRoot = Cast<verse::entity>(Content.P->GeneratedClass->GetDefaultObject());
		verse::entity* Y = AddChildWithMesh(TEXT("Y"), *PRoot);
		UTEST_NOT_NULL("P's Y", Y);
		const FName YName = Y->GetFName();
		UTEST_TRUE("P saved with Y", SavePrefab(*Content.P));

		FEntityMetaDataStore Store;
		ScanAndComposeMap(Content.MapPath, ClassMetaData, Store);
		AddInfo(FString::Printf(TEXT("Map store: %d entities; I %s."), Store.Num(), Store.FindEntity(Content.InstancePath).IsSet() ? TEXT("found") : TEXT("not found")));
		// The store's resolved entity tree, built again for each resolve: the kept handle is a handle of the tree it was taken from
		TUniquePtr<Read::FResolvedEntityTree> Tree;
		auto FindY = [&]() -> Read::FResolvedEntityId
		{
			Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
			const Read::FResolvedEntityId Instance = Tree->FindByStoreEntity(Store.FindEntity(Content.InstancePath));
			const Read::FResolvedEntityId Child = Instance.IsSet() ? Tree->FindChild(Instance, YName) : Read::FResolvedEntityId();
			return Child.IsSet() && !Tree->HasStoreEntity(Child) ? Child : Read::FResolvedEntityId();
		};
		// Y's visualization, with the sort priority read (-1 without output)
		auto Visualization = [&](Read::FResolvedEntityId Entity, int64* OutSortPriority = nullptr)
		{
			FEntityMetaDataMeshComponentValues Fragment;
			const Read::FReadResult Result = Read::ReadComponentValues(*Tree, Entity, Fragment);
			if (OutSortPriority != nullptr)
			{
				*OutSortPriority = Result.HasOutput() ? Fragment.TranslucencySortPriority : -1;
			}
			return Result;
		};

		Read::FResolvedEntityId Kept = FindY();
		UTEST_TRUE("I's template-only child Y", Kept.IsSet());
		TestTrue(TEXT("Current: Y's visualization reads Valid"), Visualization(Kept).Status == Read::EReadStatus::Valid);

		const TPair<const TCHAR*, TFunction<void()>> Drops[] = {
			{ TEXT("a prefab save"), [&]() { ClassMetaData->InvalidatePackage(Content.P->GetPackage()->GetFName()); } },
			{ TEXT("a Verse rebuild"), []() { UE::EntityMetaData::Generated::InvalidateGeneratedStructs(); } },
		};
		for (const TPair<const TCHAR*, TFunction<void()>>& Drop : Drops)
		{
			Kept = FindY();
			UTEST_TRUE(*FString::Printf(TEXT("Before %s: Y resolved"), Drop.Key), Kept.IsSet());
			Drop.Value();
			{
				// The kept handle, read with nothing composed again yet: through the classes read again, never the dropped ones
				int64 SortPriority = -1;
				const Read::FReadResult Kept0 = Visualization(Kept, &SortPriority);
				TestTrue(*FString::Printf(TEXT("Kept across %s: still a handle of the tree"), Drop.Key), Tree->IsValid(Kept));
				TestTrue(*FString::Printf(TEXT("Kept across %s: Unavailable, or the current values (%s, sort priority %lld)"), Drop.Key, Read::LexToString(Kept0.Status), SortPriority), Kept0.Status == Read::EReadStatus::Unavailable || (Kept0.Status == Read::EReadStatus::Valid && SortPriority == 3));
				TArray<Read::FResolvedEntityId> Children;
				Read::ReadResolvedChildren(*Tree, Kept, Children);
				TestTrue(*FString::Printf(TEXT("Kept across %s: no children"), Drop.Key), Children.IsEmpty());
			}

			// The store is composed again, as the world's would be on the broadcast: the kept handle reads the current values, and so does Y
			// resolved again
			Store.MarkAllComposeDirty();
			Compose::ComposeDirtyEntities(ClassMetaData, Store);
			int64 KeptSortPriority = -1;
			TestTrue(*FString::Printf(TEXT("After %s, kept: Y reads Valid, with the current values"), Drop.Key), Visualization(Kept, &KeptSortPriority).Status == Read::EReadStatus::Valid && KeptSortPriority == 3);
			const Read::FResolvedEntityId Again = FindY();
			TestTrue(*FString::Printf(TEXT("After %s, resolved again: Y reads Valid"), Drop.Key), Again.IsSet() && Visualization(Again).Status == Read::EReadStatus::Valid);
		}
		return true;
	});
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
