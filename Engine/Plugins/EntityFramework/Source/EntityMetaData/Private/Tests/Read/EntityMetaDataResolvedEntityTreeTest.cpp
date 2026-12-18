// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Editor.h"
#include "EntityClassMetaData.h"
#include "EntityWorldMetaData.h"
#include "EntityMetaDataEnabledForTests.h"
#include "EntityMetaDataPackageScan.h"
#include "Read/EntityMetaDataResolve.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReaders.h"
#include "HAL/IConsoleManager.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformStackWalk.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "EntityMetaDataStore.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "LevelEntity.h"
#include "MetaData/Read/TransformComponentMetaData.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Misc/AutomationTest.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "Read/EntityMetaDataResolvedEntityTreePrivate.h"
#include "SceneGraphUtil.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "Tests/Read/EntityMetaDataResolvedTreeWalk.h"
#include "Tests/EntityMetaDataStoreTestTypes.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "Compose/EntityMetaDataCompose.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "Read/EntityMetaDataWorldProviders.h"
#include "TransformEntityComponent.h"

/**
 * The resolved entity tree (FResolvedEntityTree) over hand-made stores, without class metadata (every node a stored node): the first build
 * against the walk, the handle of a node through each way a store changes a record (the same package, a move between packages in either
 * order and in one or two batches, a removal and a re-add, an adoption and a lifting, a reparent, a rebuild, every record updated), the events
 * (payload order, one capture per node per batch, a store change made from a listener), the refused nested flush, and the generic provider
 * API with providers of the tests' own.
 *
 * The stores are driven as UEntityWorldMetaData drives the world's: the tree listens to the store's OnChanging, and is given each change set
 * and the rebuilds; the tests flush it where a frame would end.
 */
namespace UE::EntityMetaData::Tests::ResolvedTree
{

using namespace UE::EntityMetaData;
using namespace UE::EntityMetaData::Read;

static const TCHAR* WorldPackage = TEXT("/Temp/ResolvedTreeTest");
static const TCHAR* BPackage = TEXT("/Temp/ResolvedTreeTest/B");
static const TCHAR* XPackage = TEXT("/Temp/ResolvedTreeTest/X");
static const TCHAR* LevelPath = TEXT("/Temp/ResolvedTreeTest.ResolvedTreeTest:PersistentLevel.LevelEntity");
static const TCHAR* APath = TEXT("/Temp/ResolvedTreeTest.ResolvedTreeTest:PersistentLevel.LevelEntity.A");
static const TCHAR* BPath = TEXT("/Temp/ResolvedTreeTest.ResolvedTreeTest:PersistentLevel.LevelEntity.A.B");
static const TCHAR* CPath = TEXT("/Temp/ResolvedTreeTest.ResolvedTreeTest:PersistentLevel.LevelEntity.C");
static const TCHAR* CBPath = TEXT("/Temp/ResolvedTreeTest.ResolvedTreeTest:PersistentLevel.LevelEntity.C.B");
static const TCHAR* XPath = TEXT("/Temp/ResolvedTreeTest.ResolvedTreeTest:PersistentLevel.LevelEntity.A.X");

/** One entity of a package: its path and a value (FEntityMetaDataStoreTestValue's translation) that a test changes to make an update. */
static void AddEntity(FPackageContents& InOutContents, const TCHAR* InPath, double InValue = 0.0, bool bInExternalPackage = false)
{
	FPackageEntity& Entity = InOutContents.Entities.AddDefaulted_GetRef();
	Entity.Path = FSoftObjectPath(InPath);
	Entity.bExternalPackage = bInExternalPackage;
	FEntityMetaDataStoreTestValue Value;
	Value.LocalTransform = FTransform(FVector(InValue, 0.0, 0.0));
	Entity.Metadata.AddDefaulted_GetRef().Value = FInstancedStruct::Make(Value);
}

static FPackageContents MakeContents(const TCHAR* InPackageName)
{
	FPackageContents Contents;
	Contents.PackageName = FName(InPackageName);
	return Contents;
}

/** The world package of the tests: LevelEntity, A, A.B and C, with A's value InAValue, C's InCValue and the level entity's InLevelValue. */
static FPackageContents MakeWorld(double InAValue = 1.0, bool bInWithB = true, double InCValue = 3.0, double InLevelValue = 0.0)
{
	FPackageContents World = MakeContents(WorldPackage);
	AddEntity(World, LevelPath, InLevelValue);
	AddEntity(World, APath, InAValue);
	if (bInWithB)
	{
		AddEntity(World, BPath, 2.0);
	}
	AddEntity(World, CPath, InCValue);
	return World;
}

/**
 * A store and its tree, driven as UEntityWorldMetaData drives a world's, and every event the tree broadcast. With InClassMetaData given, the
 * tree reads the class metadata's generation (no record of the tests' stores names a prefab class, so no prefab level is read).
 */
struct FHarness
{
	FEntityMetaDataStore Store;
	FResolvedEntityTree Tree;
	TArray<FResolvedEntityTreeChanges> Changed;
	TArray<FResolvedEntityTreeChanges> Rebuilt;
	FDelegateHandle StoreChangingHandle;

	explicit FHarness(UEntityClassMetaData* InClassMetaData = nullptr)
		: Tree(Store, InClassMetaData)
	{
		StoreChangingHandle = Store.OnChanging().AddLambda([this](const FEntityMetaDataStore& InStore, const FEntityMetaDataPendingChanges& InPending)
		{
			UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::OnStoreChanging(Tree, InStore, InPending);
		});
		Tree.OnChanged().AddLambda([this](const FResolvedEntityTree&, const FResolvedEntityTreeChanges& InChanges)
		{
			Changed.Add(InChanges);
		});
		Tree.OnRebuilt().AddLambda([this](const FResolvedEntityTree&, const FResolvedEntityTreeChanges& InChanges)
		{
			Rebuilt.Add(InChanges);
		});
	}

	void Apply(const FPackageContents& InContents)
	{
		FEntityMetaDataChanges Changes;
		Store.ApplyPackage(InContents, &Changes);
		UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::OnStoreChanged(Tree, Store, Changes);
	}

	void Remove(const TCHAR* InPackageName)
	{
		FEntityMetaDataChanges Changes;
		Store.RemovePackage(FName(InPackageName), &Changes);
		UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::OnStoreChanged(Tree, Store, Changes);
	}

	FResolvedEntityId Find(const TCHAR* InPath) const
	{
		return Tree.FindByPath(FSoftObjectPath(InPath));
	}

	void ResetEvents()
	{
		Changed.Reset();
		Rebuilt.Reset();
	}

	UE_NONCOPYABLE(FHarness);
};

/** Adds an error to InTest for each difference between the tree and a fresh walk (CompareTreeWithWalk). */
static void CheckTreeMatchesWalk(FAutomationTestBase& InTest, FResolvedEntityTree& InOutTree, const TCHAR* InLabel)
{
	TArray<FString> Differences;
	Read::Private::CompareTreeWithWalk(InOutTree, Differences);
	for (const FString& Difference : Differences)
	{
		InTest.AddError(FString::Printf(TEXT("%s: %s"), InLabel, *Difference));
	}
}

static bool ContainsId(TConstArrayView<FResolvedEntityId> InIds, FResolvedEntityId InNode)
{
	return InIds.Contains(InNode);
}

static bool HasRemoved(const FResolvedEntityTreeChanges& InChanges, FResolvedEntityId InNode, const TCHAR* InPath)
{
	return InChanges.Removed.ContainsByPredicate([InNode, InPath](const FResolvedEntityRemoved& Removed) { return Removed.Id == InNode && Removed.Path == FSoftObjectPath(InPath); });
}

static const FResolvedEntityUpdated* FindUpdated(const FResolvedEntityTreeChanges& InChanges, FResolvedEntityId InNode)
{
	return InChanges.Updated.FindByPredicate([InNode](const FResolvedEntityUpdated& Updated) { return Updated.Id == InNode; });
}

/** A provider of the tests: the node's depth, folded from its parent's value (so dropped on an updated node's whole subtree). */
struct FDepthTestProvider
{
	using FValue = int32;
	static constexpr EResolvedEntityInvalidation Invalidation = EResolvedEntityInvalidation::NodeAndSubtree;

	static FName GetName()
	{
		return FName(TEXT("DepthTest"));
	}

	static FString ToString(int32 InValue)
	{
		return FString::FromInt(InValue);
	}

	static void Compute(FResolvedEntityTree& InOutTree, FResolvedEntityId InNode, TResolvedEntityValue<int32>& Out)
	{
		const FResolvedEntityId Parent = InOutTree.GetParent(InNode);
		Out.Status = EReadStatus::Valid;
		Out.Value = Parent.IsSet() ? InOutTree.Get<FDepthTestProvider>(Parent).Value + 1 : 0;
	}
};

/** A provider of the tests that reads the node alone: its name's length (dropped on the updated node only, unless the entry is bSubtree). */
struct FNameLengthTestProvider
{
	using FValue = int32;
	static constexpr EResolvedEntityInvalidation Invalidation = EResolvedEntityInvalidation::Node;

	static FName GetName()
	{
		return FName(TEXT("NameLengthTest"));
	}

	static FString ToString(int32 InValue)
	{
		return FString::FromInt(InValue);
	}

	static void Compute(FResolvedEntityTree& InOutTree, FResolvedEntityId InNode, TResolvedEntityValue<int32>& Out)
	{
		Out.Status = EReadStatus::Valid;
		Out.Value = InOutTree.GetName(InNode).ToString().Len();
	}
};

/** A provider of the tests that ProvidersListedWhileOneRegisters registers from inside ForEachRegisteredProvider's visitor: never used before it. */
struct FRegisteredDuringVisitTestProvider
{
	using FValue = int32;
	static constexpr EResolvedEntityInvalidation Invalidation = EResolvedEntityInvalidation::Node;

	static FName GetName()
	{
		return FName(TEXT("RegisteredDuringVisitTest"));
	}

	static FString ToString(int32 InValue)
	{
		return FString::FromInt(InValue);
	}

	static void Compute(FResolvedEntityTree& InOutTree, FResolvedEntityId InNode, TResolvedEntityValue<int32>& Out)
	{
		Out.Status = EReadStatus::Valid;
		Out.Value = 1;
	}
};

/**
 * Work for FDeferringComputeTestProvider's next compute to queue: it runs when the compute's use scope ends, still inside Get, when no outer
 * use scope is held.
 */
static TFunction<void()> GWorkDeferredByNextCompute;

/** A provider of the tests whose compute holds a use scope and queues GWorkDeferredByNextCompute to its end, as a reader's scope would. */
struct FDeferringComputeTestProvider
{
	using FValue = int32;
	static constexpr EResolvedEntityInvalidation Invalidation = EResolvedEntityInvalidation::Node;

	static FName GetName()
	{
		return FName(TEXT("DeferringComputeTest"));
	}

	static FString ToString(int32 InValue)
	{
		return FString::FromInt(InValue);
	}

	static void Compute(FResolvedEntityTree& InOutTree, FResolvedEntityId InNode, TResolvedEntityValue<int32>& Out)
	{
		const FMetaDataUseScope UseScope;
		if (GWorkDeferredByNextCompute)
		{
			UE::EntityMetaData::Generated::DeferWhileMetaDataInUse(MoveTemp(GWorkDeferredByNextCompute));
			GWorkDeferredByNextCompute = nullptr;
		}
		Out.Status = EReadStatus::Valid;
		Out.Value = 1;
	}
};

/** A provider of the tests named as FDepthTestProvider, with values of another type: refused at its registration. */
struct FDepthNameTakenTestProvider
{
	using FValue = double;
	static constexpr EResolvedEntityInvalidation Invalidation = EResolvedEntityInvalidation::Node;

	static FName GetName()
	{
		return FName(TEXT("DepthTest"));
	}

	static FString ToString(double InValue)
	{
		return FString::SanitizeFloat(InValue);
	}

	static void Compute(FResolvedEntityTree& InOutTree, FResolvedEntityId InNode, TResolvedEntityValue<double>& Out)
	{
		Out.Status = EReadStatus::Valid;
		Out.Value = 1.5;
	}
};

namespace
{

/**
 * A provider of the tests declared in an anonymous namespace: refused at its registration, as another file could declare a type of the same
 * name in its own anonymous namespace, with the same type name.
 */
struct FAnonymousNamespaceTestProvider
{
	using FValue = int32;
	static constexpr EResolvedEntityInvalidation Invalidation = EResolvedEntityInvalidation::Node;

	static FName GetName()
	{
		return FName(TEXT("AnonymousNamespaceTest"));
	}

	static FString ToString(int32 InValue)
	{
		return FString::FromInt(InValue);
	}

	static void Compute(FResolvedEntityTree& InOutTree, FResolvedEntityId InNode, TResolvedEntityValue<int32>& Out)
	{
		Out.Status = EReadStatus::Valid;
		Out.Value = 1;
	}
};

} // namespace

} // namespace UE::EntityMetaData::Tests::ResolvedTree

/**
 * Before its first build the tree ignores store changes and broadcasts nothing. The build is the walk: the same entities, places, records and
 * paths (CompareTreeWithWalk), roots in the store's order, children in GetResolvedChildren's, every node in OnRebuilt's Added, parents first.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeBuildTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.BuildMatchesWalk", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeBuildTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FHarness Harness;
	Harness.Apply(MakeWorld());
	TestFalse(TEXT("Not built: no change pending"), Harness.Tree.HasPendingChanges());
	TestEqual(TEXT("Not built: no node"), Harness.Tree.Num(), 0);
	TestTrue(TEXT("Not built: nothing broadcast"), Harness.Changed.IsEmpty() && Harness.Rebuilt.IsEmpty());
	TestEqual(TEXT("Not built: nothing captured"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::NumCaptured(Harness.Tree), 0);

	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	UTEST_EQUAL("One OnRebuilt", Harness.Rebuilt.Num(), 1);
	TestTrue(TEXT("OnRebuilt says every node may have changed"), Harness.Rebuilt[0].bAllUpdated);
	TestEqual(TEXT("Four nodes"), Harness.Tree.Num(), 4);
	TestEqual(TEXT("No template-only node"), Harness.Tree.NumTemplateOnly(), 0);
	const FResolvedEntityId Level = Harness.Find(LevelPath);
	const FResolvedEntityId A = Harness.Find(APath);
	const FResolvedEntityId B = Harness.Find(BPath);
	const FResolvedEntityId C = Harness.Find(CPath);
	UTEST_TRUE("Every path found", Level.IsSet() && A.IsSet() && B.IsSet() && C.IsSet());
	// A parent's children are all created before any of their own children: C, the level entity's child, comes before B, A's child
	TestEqual(TEXT("Added, parents before children, a parent's children together"), Harness.Rebuilt[0].Added, TArray<FResolvedEntityId>{ Level, A, C, B });
	TArray<FResolvedEntityId> Order;
	Harness.Tree.ForEachDepthFirst([&Order](FResolvedEntityId Id, int32 Depth)
	{
		Order.Add(Id);
	});
	TestEqual(TEXT("Depth first order"), Order, TArray<FResolvedEntityId>{ Level, A, B, C });
	TestEqual(TEXT("B's parent"), Harness.Tree.GetParent(B), A);
	TestEqual(TEXT("B's depth"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::GetDepth(Harness.Tree, B), 2);
	TestEqual(TEXT("B by name under A"), Harness.Tree.FindChild(A, FName(TEXT("B"))), B);
	TestEqual(TEXT("B's path"), Harness.Tree.GetPath(B), FSoftObjectPath(BPath));
	TestEqual(TEXT("B by record"), Harness.Tree.FindByStoreEntity(Harness.Store.FindEntity(FSoftObjectPath(BPath))), B);
	TArray<FResolvedEntityId> Subtree;
	Harness.Tree.ForEachInSubtree(A, [&Subtree](FResolvedEntityId Id)
	{
		Subtree.Add(Id);
	});
	TestEqual(TEXT("A's subtree"), Subtree, TArray<FResolvedEntityId>{ A, B });
	TestFalse(TEXT("A default handle is not valid"), Harness.Tree.IsValid(FResolvedEntityId()));
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Built"));
	return true;
}

/**
 * A value changed in the same package keeps every handle: the node is updated alone ({A, false}: its class and issues are those captured at
 * its Updating announcement, which the tree captures from the store's OnChanging, before the store changes). An unchanged resave changes
 * nothing and broadcasts nothing.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeValuesChangedTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.ValuesChangedKeepHandles", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeValuesChangedTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FHarness Harness;
	Harness.Apply(MakeWorld(1.0));
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId A = Harness.Find(APath);
	const FResolvedEntityId B = Harness.Find(BPath);

	Harness.Apply(MakeWorld(10.0));
	TestTrue(TEXT("A's state captured at its Updating announcement, and nothing else"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::HasCapturedState(Harness.Tree, A) && UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::NumCaptured(Harness.Tree) == 1);
	TestTrue(TEXT("Pending until the flush"), Harness.Tree.HasPendingChanges() && Harness.Changed.IsEmpty());
	Harness.Tree.FlushPendingChanges();
	UTEST_EQUAL("One OnChanged", Harness.Changed.Num(), 1);
	const FResolvedEntityTreeChanges& Changes = Harness.Changed[0];
	TestTrue(TEXT("Nothing added, removed or rebound"), Changes.Added.IsEmpty() && Changes.Removed.IsEmpty() && UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::GetReboundInLastFlush(Harness.Tree).IsEmpty());
	TestEqual(TEXT("A updated alone"), Changes.Updated.Num(), 1);
	TestTrue(TEXT("{A, false}"), Changes.Updated.Num() == 1 && Changes.Updated[0].Id == A && !Changes.Updated[0].bSubtree);
	TestTrue(TEXT("Handles kept"), Harness.Tree.IsValid(A) && Harness.Tree.IsValid(B));
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Updated"));

	Harness.ResetEvents();
	Harness.Apply(MakeWorld(10.0));
	TestFalse(TEXT("An unchanged resave leaves nothing pending"), Harness.Tree.HasPendingChanges());
	Harness.Tree.FlushPendingChanges();
	TestTrue(TEXT("An unchanged resave broadcasts nothing"), Harness.Changed.IsEmpty());
	return true;
}

/**
 * B moved from the world package to a package of its own, its value unchanged (2.0 in both packages). New owner first: the store keeps B's id,
 * the node keeps its binding, and the flush reports B updated without its subtree ({B, false}: the package is not part of what marks the
 * subtree, so a tool that shows packages refreshes the rows under B itself). Old package first, both in one batch: B is removed and added again with
 * a new id, the node is bound to it (rebound, {B, true}). In two batches: the first flush deletes the node, the second creates a new one (a new
 * handle).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeMoveBetweenPackagesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.MoveBetweenPackages", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeMoveBetweenPackagesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FPackageContents Moved = MakeContents(BPackage);
	AddEntity(Moved, BPath, 2.0, /*bInExternalPackage*/ true);
	{
		FHarness Harness;
		Harness.Apply(MakeWorld());
		UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
		const FResolvedEntityId B = Harness.Find(BPath);
		const FEntityMetaDataId BRecord = Harness.Tree.GetStoreEntityId(B);
		Harness.Apply(Moved);
		Harness.Apply(MakeWorld(1.0, /*bInWithB*/ false));
		Harness.Tree.FlushPendingChanges();
		TestTrue(TEXT("New owner first: B keeps its handle"), Harness.Tree.IsValid(B) && Harness.Find(BPath) == B);
		TestEqual(TEXT("New owner first: B keeps its record"), Harness.Tree.GetStoreEntityId(B), BRecord);
		const bool bNoStructure = Harness.Changed.IsEmpty() || (Harness.Changed.Last().Added.IsEmpty() && Harness.Changed.Last().Removed.IsEmpty() && UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::GetReboundInLastFlush(Harness.Tree).IsEmpty());
		TestTrue(TEXT("New owner first: nothing added, removed or rebound"), bNoStructure);
		const FResolvedEntityUpdated* Updated = Harness.Changed.IsEmpty() ? nullptr : FindUpdated(Harness.Changed.Last(), B);
		TestTrue(TEXT("New owner first, B's value unchanged: {B, false}"), Harness.Changed.Num() == 1 && Updated != nullptr && !Updated->bSubtree);
		CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("New owner first"));
	}
	{
		FHarness Harness;
		Harness.Apply(MakeWorld());
		UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
		const FResolvedEntityId B = Harness.Find(BPath);
		const FEntityMetaDataId BRecord = Harness.Tree.GetStoreEntityId(B);
		Harness.Apply(MakeWorld(1.0, /*bInWithB*/ false));
		Harness.Apply(Moved);
		TestTrue(TEXT("Old package first: B's path captured at its removal"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::HasCapturedPath(Harness.Tree, B));
		Harness.Tree.FlushPendingChanges();
		UTEST_EQUAL("Old package first, one batch: one OnChanged", Harness.Changed.Num(), 1);
		const FResolvedEntityTreeChanges& Changes = Harness.Changed[0];
		TestTrue(TEXT("Old package first, one batch: B keeps its handle"), Harness.Tree.IsValid(B) && Harness.Find(BPath) == B);
		TestTrue(TEXT("Old package first, one batch: B bound to its new record"), Harness.Tree.GetStoreEntityId(B) != BRecord && Harness.Tree.GetStoreEntityId(B) == Harness.Store.FindEntity(FSoftObjectPath(BPath)));
		TestEqual(TEXT("Old package first, one batch: rebound"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::GetReboundInLastFlush(Harness.Tree), TArray<FResolvedEntityId>{ B });
		const FResolvedEntityUpdated* Updated = FindUpdated(Changes, B);
		TestTrue(TEXT("Old package first, one batch: {B, true}"), Updated != nullptr && Updated->bSubtree);
		TestTrue(TEXT("Old package first, one batch: nothing added or removed"), Changes.Added.IsEmpty() && Changes.Removed.IsEmpty());
		CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Old package first, one batch"));
	}
	{
		FHarness Harness;
		Harness.Apply(MakeWorld());
		UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
		const FResolvedEntityId B = Harness.Find(BPath);
		Harness.Apply(MakeWorld(1.0, /*bInWithB*/ false));
		Harness.Tree.FlushPendingChanges();
		UTEST_EQUAL("Two batches: the first OnChanged", Harness.Changed.Num(), 1);
		TestTrue(TEXT("Two batches: B removed with its path"), HasRemoved(Harness.Changed[0], B, BPath));
		TestFalse(TEXT("Two batches: B's handle is gone"), Harness.Tree.IsValid(B));
		Harness.Apply(Moved);
		Harness.Tree.FlushPendingChanges();
		UTEST_EQUAL("Two batches: the second OnChanged", Harness.Changed.Num(), 2);
		const FResolvedEntityId NewB = Harness.Find(BPath);
		TestTrue(TEXT("Two batches: a new node for B"), NewB.IsSet() && NewB != B && ContainsId(Harness.Changed[1].Added, NewB));
		CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Two batches"));
	}
	return true;
}

/**
 * Adoption and lifting change a node's parent node, so its key (parent, name): X, saved in its own package before its parent A exists, hangs
 * under the level entity; A's arrival moves it under A (a new node, the old one removed with its path); A's removal lifts it back (a new node
 * again).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeAdoptionTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.AdoptionAndLifting", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeAdoptionTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FHarness Harness;
	FPackageContents World = MakeContents(WorldPackage);
	AddEntity(World, LevelPath);
	Harness.Apply(World);
	FPackageContents External = MakeContents(XPackage);
	AddEntity(External, XPath, 5.0, /*bInExternalPackage*/ true);
	Harness.Apply(External);
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId Level = Harness.Find(LevelPath);
	const FResolvedEntityId X = Harness.Find(XPath);
	UTEST_TRUE("X hangs under the level entity", X.IsSet() && Harness.Tree.GetParent(X) == Level);

	AddEntity(World, APath);
	Harness.Apply(World);
	Harness.Tree.FlushPendingChanges();
	UTEST_EQUAL("Adoption: one OnChanged", Harness.Changed.Num(), 1);
	const FResolvedEntityId A = Harness.Find(APath);
	const FResolvedEntityId AdoptedX = Harness.Find(XPath);
	TestTrue(TEXT("Adoption: X is a new node under A"), AdoptedX.IsSet() && AdoptedX != X && Harness.Tree.GetParent(AdoptedX) == A);
	TestTrue(TEXT("Adoption: A and the new X added, A first"), Harness.Changed[0].Added == TArray<FResolvedEntityId>{ A, AdoptedX });
	TestTrue(TEXT("Adoption: the old X removed with its path"), HasRemoved(Harness.Changed[0], X, XPath));
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Adoption"));

	World.Entities.RemoveAt(1);
	Harness.Apply(World);
	Harness.Tree.FlushPendingChanges();
	UTEST_EQUAL("Lifting: a second OnChanged", Harness.Changed.Num(), 2);
	const FResolvedEntityId LiftedX = Harness.Find(XPath);
	TestTrue(TEXT("Lifting: X is a new node under the level entity"), LiftedX.IsSet() && LiftedX != AdoptedX && Harness.Tree.GetParent(LiftedX) == Level);
	TestTrue(TEXT("Lifting: A and the adopted X removed, children first"), Harness.Changed[1].Removed.Num() == 2 && Harness.Changed[1].Removed[0].Id == AdoptedX && Harness.Changed[1].Removed[1].Id == A);
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Lifting"));
	return true;
}

/**
 * A reparent within one package changes B's path (A.B to C.B): the store removes B and adds it again, the tree deletes B's node and creates one under
 * C.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeReparentTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.ReparentWithinPackage", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeReparentTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FHarness Harness;
	Harness.Apply(MakeWorld());
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId A = Harness.Find(APath);
	const FResolvedEntityId B = Harness.Find(BPath);
	const FResolvedEntityId C = Harness.Find(CPath);
	FPackageContents World = MakeWorld(1.0, /*bInWithB*/ false);
	AddEntity(World, CBPath, 2.0);
	Harness.Apply(World);
	Harness.Tree.FlushPendingChanges();
	UTEST_EQUAL("One OnChanged", Harness.Changed.Num(), 1);
	const FResolvedEntityId NewB = Harness.Find(CBPath);
	TestTrue(TEXT("B is a new node under C"), NewB.IsSet() && NewB != B && Harness.Tree.GetParent(NewB) == C);
	TestTrue(TEXT("The old B removed with its old path"), HasRemoved(Harness.Changed[0], B, BPath));
	TestEqual(TEXT("The new B added"), Harness.Changed[0].Added, TArray<FResolvedEntityId>{ NewB });
	TestTrue(TEXT("A and C, whose children changed, updated alone"), FindUpdated(Harness.Changed[0], A) != nullptr && !FindUpdated(Harness.Changed[0], A)->bSubtree && FindUpdated(Harness.Changed[0], C) != nullptr && !FindUpdated(Harness.Changed[0], C)->bSubtree);
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Reparented"));
	return true;
}

/**
 * A rebuilt store (every record id new, as Refresh makes it) binds every node again by path and name: every handle kept, one OnRebuilt with
 * bAllUpdated (a batch that is not empty, though it adds and removes no node), no OnChanged for the batch the rebuild discarded. Between the
 * rebuild and the flush a node's binding reads invalid and its readers answer Unavailable.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeRebuildTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.RebuildKeepsHandles", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeRebuildTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FHarness Harness;
	Harness.Apply(MakeWorld());
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId Level = Harness.Find(LevelPath);
	const FResolvedEntityId A = Harness.Find(APath);
	const FResolvedEntityId B = Harness.Find(BPath);
	const FResolvedEntityId C = Harness.Find(CPath);
	const FEntityMetaDataId BRecord = Harness.Tree.GetStoreEntityId(B);
	Harness.Apply(MakeWorld(7.0));
	Harness.ResetEvents();

	Harness.Store.Reset();
	FEntityMetaDataChanges Ignored;
	Harness.Store.ApplyPackage(MakeWorld(7.0), &Ignored);
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::OnStoreRebuilt(Harness.Tree, Harness.Store);
	FEntityMetaDataTransformComponentValues Transform;
	TestEqual(TEXT("Before the flush a reader of B answers Unavailable"), ReadComponentValues(Harness.Tree, B, Transform).Status, EReadStatus::Unavailable);
	Harness.Tree.FlushPendingChanges();
	TestTrue(TEXT("No OnChanged for the discarded batch"), Harness.Changed.IsEmpty());
	UTEST_EQUAL("One OnRebuilt", Harness.Rebuilt.Num(), 1);
	TestTrue(TEXT("bAllUpdated"), Harness.Rebuilt[0].bAllUpdated);
	TestTrue(TEXT("Nothing added or removed"), Harness.Rebuilt[0].Added.IsEmpty() && Harness.Rebuilt[0].Removed.IsEmpty());
	TestFalse(TEXT("The batch is not empty: every node may have changed"), Harness.Rebuilt[0].IsEmpty());
	TestTrue(TEXT("Every handle kept"), Harness.Tree.IsValid(Level) && Harness.Tree.IsValid(A) && Harness.Tree.IsValid(B) && Harness.Tree.IsValid(C));
	TestTrue(TEXT("B bound to the new store's record"), Harness.Tree.GetStoreEntityId(B) != BRecord && Harness.Tree.GetStoreEntityId(B) == Harness.Store.FindEntity(FSoftObjectPath(BPath)));
	TestEqual(TEXT("B found by its path"), Harness.Find(BPath), B);
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Rebuilt"));
	return true;
}

/**
 * A rebuilt store while nothing listens to the tree: the tree binds every node again in OnStoreRebuilt, at once, instead of at the next flush.
 * A handle kept from before the rebuild stays valid and is bound to the rebuilt store's entity before any flush is asked for, and no change
 * is left pending.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeRebuildWithoutListenerTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.RebuildWithoutListenerBindsAtOnce", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeRebuildWithoutListenerTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FEntityMetaDataStore Store;
	FResolvedEntityTree Tree(Store, nullptr);
	const FDelegateHandle StoreChangingHandle = Store.OnChanging().AddLambda([&Tree](const FEntityMetaDataStore& InStore, const FEntityMetaDataPendingChanges& InPending)
	{
		UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::OnStoreChanging(Tree, InStore, InPending);
	});
	ON_SCOPE_EXIT
	{
		Store.OnChanging().Remove(StoreChangingHandle);
	};
	FEntityMetaDataChanges Ignored;
	Store.ApplyPackage(MakeWorld(), &Ignored);
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Tree);
	const FResolvedEntityId B = Tree.FindByPath(FSoftObjectPath(BPath));
	UTEST_TRUE("B is a node", B.IsSet());
	const FEntityMetaDataId BRecord = Tree.GetStoreEntityId(B);

	Store.Reset();
	Store.ApplyPackage(MakeWorld(7.0), &Ignored);
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::OnStoreRebuilt(Tree, Store);
	TestFalse(TEXT("No change pending after the rebuild"), Tree.HasPendingChanges());
	TestTrue(TEXT("B keeps its handle"), Tree.IsValid(B));
	TestTrue(TEXT("B is bound to the rebuilt store's entity before any flush"), Tree.GetStoreEntityId(B) != BRecord && Tree.GetStoreEntityId(B) == Store.FindEntity(FSoftObjectPath(BPath)));
	CheckTreeMatchesWalk(*this, Tree, TEXT("Rebuilt without a listener"));
	return true;
}

/**
 * A provider's compute in Get counts as an update of the tree (IsUpdating): what runs at the end of a use scope inside the compute cannot
 * flush the tree under Get, which adds the computed value to the cache once the compute returns.
 *
 * Example: nothing listens to the tree, and the work the compute's use scope ran at its end rebuilt the store (B's local transform 7) and
 * told the tree. The tree does not bind its nodes again at once, as it does for a rebuild outside an update: the rebind waits for the next
 * flush, which then binds B to the rebuilt store's entity and keeps B's handle.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeComputeDefersFlushTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.ProviderComputeDefersARebuildToTheFlush", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeComputeDefersFlushTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FEntityMetaDataStore Store;
	FResolvedEntityTree Tree(Store, nullptr);
	const FDelegateHandle StoreChangingHandle = Store.OnChanging().AddLambda([&Tree](const FEntityMetaDataStore& InStore, const FEntityMetaDataPendingChanges& InPending)
	{
		UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::OnStoreChanging(Tree, InStore, InPending);
	});
	ON_SCOPE_EXIT
	{
		Store.OnChanging().Remove(StoreChangingHandle);
		GWorkDeferredByNextCompute = nullptr;
	};
	FEntityMetaDataChanges Ignored;
	Store.ApplyPackage(MakeWorld(), &Ignored);
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Tree);
	const FResolvedEntityId B = Tree.FindByPath(FSoftObjectPath(BPath));
	UTEST_TRUE("B is a node", B.IsSet());
	UTEST_FALSE("The scenario holds: no use scope is held, so the compute's own scope is the outermost", UE::EntityMetaData::Generated::IsMetaDataInUse());

	bool bWorkRan = false;
	bool bUpdatingDuringWork = false;
	GWorkDeferredByNextCompute = [&Store, &Tree, &Ignored, &bWorkRan, &bUpdatingDuringWork]()
	{
		bWorkRan = true;
		bUpdatingDuringWork = Tree.IsUpdating();
		Store.Reset();
		Store.ApplyPackage(MakeWorld(7.0), &Ignored);
		UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::OnStoreRebuilt(Tree, Store);
	};
	const TResolvedEntityValue<int32>& Value = Tree.Get<FDeferringComputeTestProvider>(B);
	UTEST_TRUE("The scenario holds: the deferred work ran inside Get", bWorkRan);
	TestTrue(TEXT("During the compute the tree is updating"), bUpdatingDuringWork);
	TestTrue(TEXT("The rebind waits for the next flush"), Tree.HasPendingChanges());
	TestEqual(TEXT("The computed value"), Value.Value, 1);
	Tree.FlushPendingChanges();
	TestTrue(TEXT("After the flush: B keeps its handle"), Tree.IsValid(B));
	TestTrue(TEXT("After the flush: B is bound to the rebuilt store's entity"), Tree.GetStoreEntityId(B) == Store.FindEntity(FSoftObjectPath(BPath)));
	CheckTreeMatchesWalk(*this, Tree, TEXT("Rebuilt from a compute"));
	return true;
}

/**
 * Every record reported Updated, as UEntityWorldMetaData reports a compose that composed the whole store again: one relist of the whole tree,
 * every handle kept, the roots as subtree entries.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeWholeStoreTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.WholeStoreUpdated", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeWholeStoreTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FHarness Harness;
	Harness.Apply(MakeWorld());
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId Level = Harness.Find(LevelPath);
	const FResolvedEntityId B = Harness.Find(BPath);
	FEntityMetaDataChanges Everything;
	Harness.Store.ForEachEntity([&Everything](FEntityMetaDataId Id)
	{
		Everything.Updated.Add(Id);
	});
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::OnStoreChanged(Harness.Tree, Harness.Store, Everything);
	Harness.Tree.FlushPendingChanges();
	UTEST_EQUAL("One OnChanged", Harness.Changed.Num(), 1);
	TestEqual(TEXT("The root as a subtree entry"), Harness.Changed[0].Updated.Num(), 1);
	TestTrue(TEXT("{Level, true}"), Harness.Changed[0].Updated.Num() == 1 && Harness.Changed[0].Updated[0].Id == Level && Harness.Changed[0].Updated[0].bSubtree);
	TestTrue(TEXT("Nothing added or removed"), Harness.Changed[0].Added.IsEmpty() && Harness.Changed[0].Removed.IsEmpty());
	TestTrue(TEXT("Handles kept"), Harness.Tree.IsValid(Level) && Harness.Tree.IsValid(B));
	return true;
}

/**
 * As many records updated as there are stored nodes, but none of a node: the level entity is the only stored node, and its child A, flagged
 * ClassMissing, has no node. A's record is updated: the change reaches no node, so the tree is not relisted as a whole and the flush
 * broadcasts nothing.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeUpdatedWithoutNodeTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.UpdatedRecordsWithoutNodeAreNotTheWholeStore", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeUpdatedWithoutNodeTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	auto MakeLevelAndA = [](double InAValue)
	{
		FPackageContents World = MakeContents(WorldPackage);
		AddEntity(World, LevelPath);
		AddEntity(World, APath, InAValue);
		return World;
	};
	FHarness Harness;
	Harness.Apply(MakeLevelAndA(1.0));
	const FEntityMetaDataId AId = Harness.Store.FindEntity(FSoftObjectPath(APath));
	// A is reported not usable when it first gets ClassMissing; flagged again while it keeps the flag, it is not reported again
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	Harness.Store.AddEntityIssue(AId, EIssue::ClassMissing);
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId Level = Harness.Find(LevelPath);
	UTEST_TRUE("The level entity is the only node", Level.IsSet() && Harness.Tree.Num() == 1 && !Harness.Tree.FindByStoreEntity(AId).IsSet());
	Harness.ResetEvents();
	{
		FEntityMetaDataChanges Changes;
		Harness.Store.ApplyPackage(MakeLevelAndA(1.5), &Changes);
		Harness.Store.AddEntityIssue(AId, EIssue::ClassMissing);
		UTEST_TRUE("The store reports A alone updated", Changes.Updated.Num() == 1 && Changes.Updated.Contains(AId));
		UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::OnStoreChanged(Harness.Tree, Harness.Store, Changes);
	}
	Harness.Tree.FlushPendingChanges();
	TestEqual(TEXT("No OnChanged for a change that reaches no node"), Harness.Changed.Num(), 0);
	TestFalse(TEXT("Nothing left pending"), Harness.Tree.HasPendingChanges());
	TestTrue(TEXT("The level entity's node kept"), Harness.Tree.IsValid(Level));
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("A record without node updated"));
	return true;
}

/**
 * One flush frees a node's slot and gives it to a node it creates: the world package saved again without C and with a new child D of A. The
 * level entity is relisted first (the shallower mark) and deletes C; A's relist then creates D, which takes C's slot. The containers that name
 * nodes through the flush and from one batch to the next name them by handle (slot and serial): C's handle reads invalid, D's is new, the
 * change set reports C removed at the path read at C's announcement and D added (neither updated nor rebound), and the next batch captures D
 * as itself.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeSlotReuseTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.SlotReusedWithinOneFlush", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeSlotReuseTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	static const TCHAR* DPath = TEXT("/Temp/ResolvedTreeTest.ResolvedTreeTest:PersistentLevel.LevelEntity.A.D");
	auto MakeWorldWithD = [](double InDValue)
	{
		FPackageContents World = MakeContents(WorldPackage);
		AddEntity(World, LevelPath);
		AddEntity(World, APath, 1.0);
		AddEntity(World, BPath, 2.0);
		AddEntity(World, DPath, InDValue);
		return World;
	};
	FHarness Harness;
	Harness.Apply(MakeWorld(1.0));
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId C = Harness.Find(CPath);
	UTEST_TRUE("C is a node", C.IsSet());

	Harness.Apply(MakeWorldWithD(4.0));
	UTEST_TRUE("C's path captured at its removal", UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::HasCapturedPath(Harness.Tree, C));
	Harness.Tree.FlushPendingChanges();
	UTEST_EQUAL("One OnChanged", Harness.Changed.Num(), 1);
	const FResolvedEntityTreeChanges& Changes = Harness.Changed[0];
	const FResolvedEntityId D = Harness.Find(DPath);
	UTEST_TRUE("D is a node", D.IsSet());
	TestEqual(TEXT("D took C's slot in the same flush"), D.Index, C.Index);
	TestNotEqual(TEXT("D's handle is not C's"), D.Serial, C.Serial);
	TestFalse(TEXT("C's handle reads invalid"), Harness.Tree.IsValid(C));
	TestTrue(TEXT("C removed, at C's path"), HasRemoved(Changes, C, CPath));
	TestTrue(TEXT("D added"), ContainsId(Changes.Added, D));
	TestTrue(TEXT("D neither updated nor rebound: it is new"), FindUpdated(Changes, D) == nullptr && !ContainsId(UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::GetReboundInLastFlush(Harness.Tree), D));
	TestEqual(TEXT("D's path"), Harness.Tree.GetPath(D), FSoftObjectPath(DPath));
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Slot reused"));

	Harness.ResetEvents();
	Harness.Apply(MakeWorldWithD(40.0));
	TestTrue(TEXT("Next batch: D's state captured, as itself"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::HasCapturedState(Harness.Tree, D) && UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::NumCaptured(Harness.Tree) == 1);
	Harness.Tree.FlushPendingChanges();
	TestTrue(TEXT("Next batch: D updated"), Harness.Changed.Num() == 1 && FindUpdated(Harness.Changed[0], D) != nullptr);
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("D updated"));
	return true;
}

/**
 * Each node's state is captured at most once per batch, at the store's first announcement of the batch (the values from before the batch): two
 * updates of A in one batch give one capture and one OnChanged. The flush empties the captures, and a new update of A is captured again.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeOncePerBatchTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.CapturedOncePerBatch", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeOncePerBatchTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FHarness Harness;
	Harness.Apply(MakeWorld(1.0));
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId A = Harness.Find(APath);
	Harness.Apply(MakeWorld(10.0));
	Harness.Apply(MakeWorld(20.0));
	TestTrue(TEXT("A captured once in the batch"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::HasCapturedState(Harness.Tree, A) && UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::NumCaptured(Harness.Tree) == 1);
	Harness.Tree.FlushPendingChanges();
	TestEqual(TEXT("One OnChanged"), Harness.Changed.Num(), 1);
	TestEqual(TEXT("The flush empties the captures"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::NumCaptured(Harness.Tree), 0);
	Harness.Apply(MakeWorld(30.0));
	TestTrue(TEXT("Captured again after the flush"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::HasCapturedState(Harness.Tree, A) && UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::NumCaptured(Harness.Tree) == 1);
	return true;
}

/**
 * A flush asked for from the visitor of a ForEach function is refused with an ensure: the walk follows the links of the nodes, which a flush
 * changes. Here the world package is saved again without A, so a flush would delete A's node while the walk visits it. The store change
 * stays pending, the walk visits every node, and the next flush deletes A's node.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeFlushFromVisitorTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.FlushFromAVisitorRefused", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeFlushFromVisitorTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FHarness Harness;
	Harness.Apply(MakeWorld());
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId A = Harness.Find(APath);
	UTEST_TRUE("A is a node", A.IsSet());
	const int32 NumNodes = Harness.Tree.Num();
	FPackageContents World = MakeContents(WorldPackage);
	AddEntity(World, LevelPath);
	AddEntity(World, CPath, 3.0);
	Harness.Apply(World);
	int32 NumVisited = 0;
	Harness.Tree.ForEachDepthFirst([this, &Harness, &NumVisited, A](FResolvedEntityId InNode, int32 InDepth)
	{
		++NumVisited;
		if (InNode == A)
		{
			TestTrue(TEXT("The tree is updating during a visit"), Harness.Tree.IsUpdating());
			UE::EntityMetaData::Tests::FExpectedEnsureScope ExpectedEnsure(*this, TEXT("FResolvedEntityTree::FlushPendingChanges during a flush, a broadcast, a provider's compute or a visit of the tree"));
			Harness.Tree.FlushPendingChanges();
		}
	});
	TestEqual(TEXT("Every node visited"), NumVisited, NumNodes);
	TestFalse(TEXT("Not updating once the visit is over"), Harness.Tree.IsUpdating());
	TestTrue(TEXT("The store change waits for the next flush, A's node kept until then"), Harness.Tree.HasPendingChanges() && Harness.Tree.IsValid(A));
	Harness.Tree.FlushPendingChanges();
	TestFalse(TEXT("The next flush deletes A's node"), Harness.Tree.IsValid(A));
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Flushed after the visit"));
	return true;
}

/**
 * Re-entrancy: a flush asked for from an OnChanged listener is refused with an ensure, and nothing is broadcast inside the broadcast. A store
 * change made from the listener goes into the next batch, with what its announcement captured.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeReentrancyTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.Reentrancy", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeReentrancyTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FHarness Harness;
	Harness.Apply(MakeWorld(1.0));
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId A = Harness.Find(APath);
	int32 Depth = 0;
	int32 MaxDepth = 0;
	bool bChangeFromListener = true;
	Harness.Tree.OnChanged().AddLambda([this, &Harness, &Depth, &MaxDepth, &bChangeFromListener](const FResolvedEntityTree&, const FResolvedEntityTreeChanges&)
	{
		++Depth;
		MaxDepth = FMath::Max(MaxDepth, Depth);
		if (bChangeFromListener)
		{
			bChangeFromListener = false;
			Harness.Apply(MakeWorld(50.0));
			UE::EntityMetaData::Tests::FExpectedEnsureScope ExpectedEnsure(*this, TEXT("FResolvedEntityTree::FlushPendingChanges during a flush, a broadcast, a provider's compute or a visit of the tree"));
			Harness.Tree.FlushPendingChanges();
		}
		--Depth;
	});
	Harness.Apply(MakeWorld(10.0));
	Harness.Tree.FlushPendingChanges();
	TestEqual(TEXT("No broadcast inside the broadcast"), MaxDepth, 1);
	TestEqual(TEXT("One OnChanged"), Harness.Changed.Num(), 1);
	TestTrue(TEXT("The listener's change captured for the next batch: A's state, and nothing else"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::HasCapturedState(Harness.Tree, A) && UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::NumCaptured(Harness.Tree) == 1);
	TestTrue(TEXT("The listener's change waits for the next flush"), Harness.Tree.HasPendingChanges());
	Harness.Tree.FlushPendingChanges();
	TestEqual(TEXT("The next flush broadcasts it"), Harness.Changed.Num(), 2);
	return true;
}

/**
 * The provider API, generic: two providers of the tests (a depth folded from the parent, NodeAndSubtree; a name length, Node) are registered by
 * their first use, cost nothing until a consumer asks (no cache), are computed once per node however many read them, and are dropped at the
 * flush where the updated entries reach them; ForEachRegisteredProvider lists them with the world transform.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeProvidersTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.GenericProviders", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeProvidersTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FHarness Harness;
	Harness.Apply(MakeWorld(1.0));
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId A = Harness.Find(APath);
	const FResolvedEntityId B = Harness.Find(BPath);
	const FResolvedEntityId C = Harness.Find(CPath);
	TestFalse(TEXT("No cache before the first Get"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::HasProviderCache<FDepthTestProvider>(Harness.Tree));
	TestEqual(TEXT("B's depth"), Harness.Tree.Get<FDepthTestProvider>(B).Value, 2);
	TestEqual(TEXT("C's depth"), Harness.Tree.Get<FDepthTestProvider>(C).Value, 1);
	TestTrue(TEXT("A cache once asked"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::HasProviderCache<FDepthTestProvider>(Harness.Tree));
	TestEqual(TEXT("Computed once per node: the level entity, A, B, C"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::GetNumComputed<FDepthTestProvider>(Harness.Tree), 4);
	TestEqual(TEXT("A second reader reads the cached value"), Harness.Tree.Get<FDepthTestProvider>(B).Value, 2);
	TestEqual(TEXT("Still four computed"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::GetNumComputed<FDepthTestProvider>(Harness.Tree), 4);
	Harness.Tree.Get<FNameLengthTestProvider>(A);
	Harness.Tree.Get<FNameLengthTestProvider>(B);

	TArray<FName> Names;
	UE::EntityMetaData::Read::FResolvedEntityTree::ForEachRegisteredProvider([&Names](const FResolvedEntityProviderInfo& Info)
	{
		Names.Add(Info.Name);
	});
	TestTrue(TEXT("ForEachRegisteredProvider lists the world transform and both providers of the tests"), Names.Contains(FName(TEXT("WorldTransform"))) && Names.Contains(FName(TEXT("DepthTest"))) && Names.Contains(FName(TEXT("NameLengthTest"))));

	// A changes alone ({A, false}): a NodeAndSubtree provider drops A and B, a Node provider A only; C is untouched
	Harness.Apply(MakeWorld(10.0));
	Harness.Tree.FlushPendingChanges();
	TestNull(TEXT("Depth of A dropped"), Harness.Tree.FindCached<FDepthTestProvider>(A));
	TestNull(TEXT("Depth of B dropped with A's subtree"), Harness.Tree.FindCached<FDepthTestProvider>(B));
	TestNotNull(TEXT("Depth of C kept"), Harness.Tree.FindCached<FDepthTestProvider>(C));
	TestNull(TEXT("Name length of A dropped"), Harness.Tree.FindCached<FNameLengthTestProvider>(A));
	TestNotNull(TEXT("Name length of B kept"), Harness.Tree.FindCached<FNameLengthTestProvider>(B));
	TestEqual(TEXT("B's depth computed again"), Harness.Tree.Get<FDepthTestProvider>(B).Value, 2);
	TestEqual(TEXT("A and B computed again"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::GetNumComputed<FDepthTestProvider>(Harness.Tree), 6);
	return true;
}

/**
 * A provider registered while ForEachRegisteredProvider visits the registry (a provider's Compute, reached from a visitor that describes values, asks for
 * a provider used for the first time): the visit goes on over the grown registry and lists the new provider too. In a session where the
 * provider was registered already (the test run again), the visitor registers nothing and the provider is listed all the same.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeProvidersListedWhileOneRegistersTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.ProvidersListedWhileOneRegisters", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeProvidersListedWhileOneRegistersTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FHarness Harness;
	Harness.Apply(MakeWorld(1.0));
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	TArray<FName> Names;
	bool bRegistered = false;
	UE::EntityMetaData::Read::FResolvedEntityTree::ForEachRegisteredProvider([&Names, &bRegistered](const FResolvedEntityProviderInfo& Info)
	{
		Names.Add(Info.Name);
		if (!bRegistered)
		{
			bRegistered = true;
			Read::Private::GetProviderIndex<FRegisteredDuringVisitTestProvider>();
		}
	});
	TestTrue(TEXT("The provider registered during the visit is listed"), Names.Contains(FRegisteredDuringVisitTestProvider::GetName()));
	TestTrue(TEXT("The world transform is listed"), Names.Contains(FName(TEXT("WorldTransform"))));
	TestEqual(TEXT("Each provider listed once"), Names.Num(), TSet<FName>(Names).Num());
	return true;
}

/**
 * Provider names are unique: FDepthNameTakenTestProvider, a provider of another type (double values) registered under the name of
 * FDepthTestProvider (int32 values), is refused with an ensure. It gets no index, is not listed, reads Unavailable and has no cache in the tree;
 * FDepthTestProvider keeps its index and its values.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeProviderNameTakenTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.ProviderNameTakenByAnotherType", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeProviderNameTakenTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FHarness Harness;
	Harness.Apply(MakeWorld(1.0));
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId B = Harness.Find(BPath);
	const int32 DepthIndex = Read::Private::GetProviderIndex<FDepthTestProvider>();
	UTEST_TRUE("The depth provider is registered", DepthIndex != INDEX_NONE);
	TestEqual(TEXT("B's depth"), Harness.Tree.Get<FDepthTestProvider>(B).Value, 2);

	int32 TakenNameIndex = 0;
	{
		UE::EntityMetaData::Tests::FExpectedEnsureScope ExpectedEnsure(*this, TEXT("the name is taken by provider type"));
		TakenNameIndex = Read::Private::GetProviderIndex<FDepthNameTakenTestProvider>();
	}
	// Read through the tree only once refused: given the name's index, its Get would read the depth cache as a cache of doubles
	UTEST_EQUAL("Another type under a taken name: refused", TakenNameIndex, INDEX_NONE);
	TestTrue(TEXT("Refused: reads Unavailable"), Harness.Tree.Get<FDepthNameTakenTestProvider>(B).Status == EReadStatus::Unavailable);
	TestFalse(TEXT("Refused: no cache"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::HasProviderCache<FDepthNameTakenTestProvider>(Harness.Tree));
	TestNull(TEXT("Refused: nothing cached"), Harness.Tree.FindCached<FDepthNameTakenTestProvider>(B));
	int32 NumNamed = 0;
	UE::EntityMetaData::Read::FResolvedEntityTree::ForEachRegisteredProvider([&NumNamed](const FResolvedEntityProviderInfo& Info)
	{
		NumNamed += Info.Name == FName(TEXT("DepthTest")) ? 1 : 0;
	});
	TestEqual(TEXT("One provider listed under the name"), NumNamed, 1);
	TestEqual(TEXT("The depth provider keeps its index"), Read::Private::GetProviderIndex<FDepthTestProvider>(), DepthIndex);
	TestEqual(TEXT("The depth provider keeps its values"), Harness.Tree.Get<FDepthTestProvider>(B).Value, 2);
	return true;
}

/**
 * A template-only entity a consumer keeps across calls reads its path, its issues and its world transform: the consumer keeps the entity's node
 * of the resolved entity tree (FResolvedEntityId), whose readers make the entity's inheritance chain from the node and its ancestors for each
 * call; no chain is kept across calls.
 *
 * Content: a prefab P_Truck whose template root TruckRoot has a child entity Cab with a transform 10 units along X, and a store holding
 * only Truck_1, an instance of P_Truck, without a record. Truck_1.Cab is then template-only, and its path, its issues and its world
 * transform all walk its parent chain.
 * Expected: Cab's kept node reads the same path (Truck_1's path, then ".Cab"), issues and world transform as Cab's node of a tree built
 * afresh over the same store (the world transform is the provider's cached value, BuildWorldTransform).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsResolvedChildOutlivesParentTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.ResolvedChildOutlivesParent", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsResolvedChildOutlivesParentTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("GuardsResolvedChildOutlivesParent"));
	const FString Folder = TestContent.GetPackagePath();
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_NOT_NULL("A blank map was created", World);
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();

	// P_Truck: TruckRoot, with a child Cab 10 units along X
	const FVector CabOffset(10.0, 0.0, 0.0);
	verse::entity* TruckRoot = UE::SceneGraphAPI::CreateEntity(LevelRoot, verse::entity::StaticClass(), FName(TEXT("TruckRoot")));
	UTEST_NOT_NULL("TruckRoot was created", TruckRoot);
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(TruckRoot);
	verse::entity* Cab = UE::SceneGraphAPI::CreateEntity(TruckRoot, verse::entity::StaticClass(), FName(TEXT("Cab")));
	UTEST_NOT_NULL("Cab was created", Cab);
	verse::transform_component* CabTransform = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Cab);
	UTEST_NOT_NULL("Cab has a transform", CabTransform);
	CabTransform->SetLocalFTransform(FTransform(CabOffset));
	UEntityPrefab* Truck = UE::SceneGraphUtil::CreateEmptyPrefab(TEXT("P_Truck"), Folder / TEXT("P_Truck"));
	UTEST_NOT_NULL("P_Truck was created empty", Truck);
	UTEST_NOT_NULL("P_Truck was made from TruckRoot", UE::SceneGraphUtil::CreatePrefabFromEntity(TruckRoot, Truck));
	UTEST_TRUE("P_Truck was saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Truck));
	const verse::entity* TruckTemplate = Truck->GeneratedClass->GetDefaultObject<verse::entity>();
	UTEST_NOT_NULL("P_Truck's template", TruckTemplate);
	UTEST_TRUE("P_Truck's template holds Cab", TruckTemplate->GetEntities().Num() == 1);
	const FName CabName = TruckTemplate->GetEntities()[0]->GetFName();

	// A store holding only Truck_1, without a record: Truck_1 is the store's root, Cab is template-only
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	FPackageContents Contents;
	Contents.PackageName = FName(*(Folder / TEXT("Outlive_Map")));
	const FSoftObjectPath TruckPath(FString::Printf(TEXT("%s.Outlive_Map:PersistentLevel.LevelRoot.Truck_1"), *Contents.PackageName.ToString()));
	FPackageEntity& Placed = Contents.Entities.AddDefaulted_GetRef();
	Placed.Path = TruckPath;
	Placed.ClassPath = FTopLevelAssetPath(Truck->GeneratedClass.Get());
	FEntityMetaDataStore Store;
	Store.ApplyPackage(Contents);
	Compose::ComposeDirtyEntities(ClassMetaData, Store);
	const FEntityMetaDataId TruckId = Store.FindEntity(TruckPath);
	UTEST_TRUE("Truck_1 is in the store", TruckId.IsSet());

	// Cab's node, kept: every chain the tree's build made is gone, and each read makes Cab's chain again
	Read::FResolvedEntityTree Tree(Store, ClassMetaData);
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Tree);
	const Read::FResolvedEntityId CabNode = Tree.FindChild(Tree.FindByStoreEntity(TruckId), CabName);
	UTEST_TRUE("Cab is a node under Truck_1's", CabNode.IsSet());
	UTEST_FALSE("Cab's node is template-only", Tree.HasStoreEntity(CabNode));

	// The reference: Cab read through a tree built afresh over the same store, after the kept tree was built
	FString ExpectedPath;
	EIssue ExpectedIssues = EIssue::None;
	Read::EReadStatus ExpectedWorldStatus = Read::EReadStatus::NotPresent;
	FTransform ExpectedWorld = FTransform::Identity;
	int32 NumCabs = 0;
	{
		const TUniquePtr<Read::FResolvedEntityTree> Fresh = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		Fresh->ForEachDepthFirst([&Fresh, CabName, &ExpectedPath, &ExpectedIssues, &ExpectedWorldStatus, &ExpectedWorld, &NumCabs](Read::FResolvedEntityId Entity, int32 Depth)
		{
			if (Fresh->GetName(Entity) != CabName || Fresh->HasStoreEntity(Entity))
			{
				return;
			}
			++NumCabs;
			ExpectedPath = Fresh->GetPath(Entity).ToString();
			ExpectedIssues = Read::GetResolvedEntityIssues(*Fresh, Entity);
			ExpectedWorldStatus = Read::BuildWorldTransform(*Fresh, Entity, ExpectedWorld).Status;
		});
	}
	UTEST_EQUAL("The fresh tree has one template-only Cab", NumCabs, 1);
	AddInfo(FString::Printf(TEXT("Cab read through a fresh tree: path '%s', issues %s, world transform %s (%s)"), *ExpectedPath, *LexToString(ExpectedIssues), *ExpectedWorld.ToString(), LexToString(ExpectedWorldStatus)));
	TestEqual(TEXT("Cab's path is Truck_1's, then Cab's name"), ExpectedPath, TruckPath.ToString() + TEXT(".") + CabName.ToString());
	TestTrue(TEXT("Cab's world transform is read"), ExpectedWorldStatus == Read::EReadStatus::Valid);
	TestTrue(TEXT("Cab's world location is its offset in P_Truck (TruckRoot at the origin)"), ExpectedWorld.GetLocation().Equals(CabOffset));

	TestEqual(TEXT("Kept node: Cab's path"), Tree.GetPath(CabNode).ToString(), ExpectedPath);
	TestEqual(TEXT("Kept node: Cab's issues"), FString(LexToString(Read::GetResolvedEntityIssues(Tree, CabNode))), FString(LexToString(ExpectedIssues)));
	FTransform CabWorld;
	const Read::FReadResult WorldResult = Read::BuildWorldTransform(Tree, CabNode, CabWorld);
	TestTrue(FString::Printf(TEXT("Kept node: Cab's world transform status %s"), LexToString(WorldResult.Status)), WorldResult.Status == ExpectedWorldStatus);
	TestTrue(FString::Printf(TEXT("Kept node: Cab's world transform %s"), *CabWorld.ToString()), CabWorld.Equals(ExpectedWorld));
	return true;
}

/**
 * A class drop reported in a later batch than the drop: a prefab class dropped while the world's store cannot change (a prefab saved from a
 * listener of its OnStoreChanged) is followed by the recompose of its instances on a later tick, after a flush already scheduled ran. Each
 * node compares the class metadata's generation with the one it was last listed or reported against, not the one of the last flush. With the
 * generation changed by UEntityClassMetaData::Reset between two batches:
 *   1. a batch updating C only is flushed first: {C, true};
 *   2. the recompose then reports A updated with nothing of its own changed: {A, true}, as its subtree's values may have changed with the drop;
 *   3. A updated again, with no class dropped since: {A, false}.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeClassDropLaterBatchTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.ClassDropReportedInALaterBatch", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeClassDropLaterBatchTest::RunTest(const FString& Parameters)
{
	UE_ENTITY_METADATA_ENABLED_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	FHarness Harness(ClassMetaData);
	Harness.Apply(MakeWorld(1.0));
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId A = Harness.Find(APath);
	const FResolvedEntityId C = Harness.Find(CPath);
	UTEST_TRUE("A and C are nodes", A.IsSet() && C.IsSet());

	// 1. C changes, then a class is dropped before the flush
	Harness.Apply(MakeWorld(1.0, /*bInWithB*/ true, /*InCValue*/ 30.0));
	const uint32 GenerationBefore = ClassMetaData->GetGeneration();
	ClassMetaData->Reset();
	UTEST_TRUE("The class metadata's generation changed", ClassMetaData->GetGeneration() != GenerationBefore);
	Harness.Tree.FlushPendingChanges();
	UTEST_EQUAL("1. One OnChanged", Harness.Changed.Num(), 1);
	const FResolvedEntityUpdated* CUpdated = FindUpdated(Harness.Changed[0], C);
	TestTrue(TEXT("1. {C, true}: a class was dropped before the flush"), CUpdated != nullptr && CUpdated->bSubtree);
	TestNull(TEXT("1. A not updated"), FindUpdated(Harness.Changed[0], A));

	// 2. The recompose of A comes in the next batch, with nothing of A's own changed
	Harness.Apply(MakeWorld(10.0, /*bInWithB*/ true, /*InCValue*/ 30.0));
	Harness.Tree.FlushPendingChanges();
	UTEST_EQUAL("2. A second OnChanged", Harness.Changed.Num(), 2);
	const FResolvedEntityUpdated* AUpdated = FindUpdated(Harness.Changed[1], A);
	TestTrue(TEXT("2. {A, true}: A was last listed before the class drop"), AUpdated != nullptr && AUpdated->bSubtree);

	// 3. No class dropped since A's last report
	Harness.Apply(MakeWorld(20.0, /*bInWithB*/ true, /*InCValue*/ 30.0));
	Harness.Tree.FlushPendingChanges();
	UTEST_EQUAL("3. A third OnChanged", Harness.Changed.Num(), 3);
	AUpdated = FindUpdated(Harness.Changed[2], A);
	TestTrue(TEXT("3. {A, false}: no class dropped since A's last report"), AUpdated != nullptr && !AUpdated->bSubtree);
	return true;
}

/**
 * A store root loading does not create (ClassMissing) has no node, as a child of the same issue is left out (GetResolvedChildren), and the
 * walk the tree is checked against leaves it out the same way. Over the world package of the tests:
 *   - built with the level entity flagged ClassMissing: no node, its subtree with it (nothing else hangs from another root);
 *   - built normally, then the level entity updated and flagged ClassMissing: the flush deletes its node and its subtree, and no node is bound
 *     to its store entity;
 *   - updated again, still flagged: the change reaches no node, so the flush broadcasts nothing;
 *   - updated again with the flag cleared: a new node for it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeRootNotCreatedTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.RootNotCreatedHasNoNode", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeRootNotCreatedTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	// The level entity is reported not usable when it gets ClassMissing without having it: in the first store, and in the second once it
	// was built without it; flagged again while it keeps the flag, it is not reported again
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	{
		FHarness Harness;
		Harness.Apply(MakeWorld());
		Harness.Store.AddEntityIssue(Harness.Store.FindEntity(FSoftObjectPath(LevelPath)), EIssue::ClassMissing);
		UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
		TestFalse(TEXT("Built: the level entity, ClassMissing, is not a node"), Harness.Find(LevelPath).IsSet());
		TestEqual(TEXT("Built: no node"), Harness.Tree.Num(), 0);
		CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Built with a root not created"));
	}

	FHarness Harness;
	Harness.Apply(MakeWorld());
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId Level = Harness.Find(LevelPath);
	const FResolvedEntityId A = Harness.Find(APath);
	UTEST_TRUE("The level entity and A are nodes", Level.IsSet() && A.IsSet());
	const FEntityMetaDataId LevelId = Harness.Store.FindEntity(FSoftObjectPath(LevelPath));
	{
		FEntityMetaDataChanges Changes;
		Harness.Store.ApplyPackage(MakeWorld(1.0, /*bInWithB*/ true, /*InCValue*/ 3.0, /*InLevelValue*/ 5.0), &Changes);
		Harness.Store.AddEntityIssue(LevelId, EIssue::ClassMissing);
		UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::OnStoreChanged(Harness.Tree, Harness.Store, Changes);
	}
	Harness.Tree.FlushPendingChanges();
	UTEST_EQUAL("Flagged: one OnChanged", Harness.Changed.Num(), 1);
	TestTrue(TEXT("Flagged: the level entity's node removed"), HasRemoved(Harness.Changed[0], Level, LevelPath));
	TestTrue(TEXT("Flagged: A's node removed with it"), HasRemoved(Harness.Changed[0], A, APath));
	TestFalse(TEXT("Flagged: no node bound to the level entity's store entity"), Harness.Tree.FindByStoreEntity(LevelId).IsSet());
	TestEqual(TEXT("Flagged: no node"), Harness.Tree.Num(), 0);
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Root flagged ClassMissing"));

	{
		FEntityMetaDataChanges Changes;
		Harness.Store.ApplyPackage(MakeWorld(1.0, /*bInWithB*/ true, /*InCValue*/ 3.0, /*InLevelValue*/ 5.5), &Changes);
		Harness.Store.AddEntityIssue(LevelId, EIssue::ClassMissing);
		TestTrue(TEXT("Still flagged: the store reports the level entity updated"), Changes.Updated.Contains(LevelId));
		UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::OnStoreChanged(Harness.Tree, Harness.Store, Changes);
	}
	TestTrue(TEXT("Still flagged: the change waits for the flush"), Harness.Tree.HasPendingChanges());
	Harness.Tree.FlushPendingChanges();
	TestEqual(TEXT("Still flagged: no OnChanged for a change that reaches no node"), Harness.Changed.Num(), 1);
	TestFalse(TEXT("Still flagged: nothing left pending"), Harness.Tree.HasPendingChanges());
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Root still flagged ClassMissing"));

	{
		FEntityMetaDataChanges Changes;
		Harness.Store.ApplyPackage(MakeWorld(1.0, /*bInWithB*/ true, /*InCValue*/ 3.0, /*InLevelValue*/ 6.0), &Changes);
		Harness.Store.ClearEntityIssues(LevelId, EIssue::ClassMissing);
		UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::OnStoreChanged(Harness.Tree, Harness.Store, Changes);
	}
	Harness.Tree.FlushPendingChanges();
	UTEST_EQUAL("Cleared: a second OnChanged", Harness.Changed.Num(), 2);
	const FResolvedEntityId NewLevel = Harness.Find(LevelPath);
	TestTrue(TEXT("Cleared: a new node for the level entity"), NewLevel.IsSet() && NewLevel != Level && Harness.Changed[1].Added.Contains(NewLevel));
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Root flag cleared"));
	return true;
}

/**
 * Two resolved children of one name: the tree keeps the first listed and leaves the second out with its subtree, and the walk it is checked
 * against does the same, so the check reports no difference. Content: the level entity's child D saved in the world package, and D saved at
 * LevelEntity.Q.D in a package of its own while Q is in no package, so the store hangs it under the level entity, as a second child named D.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeDuplicateChildNameTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.DuplicateChildNameMatchesWalk", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeDuplicateChildNameTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	static const TCHAR* DPath = TEXT("/Temp/ResolvedTreeTest.ResolvedTreeTest:PersistentLevel.LevelEntity.D");
	static const TCHAR* QDPath = TEXT("/Temp/ResolvedTreeTest.ResolvedTreeTest:PersistentLevel.LevelEntity.Q.D");
	AddExpectedMessage(TEXT("lists two children named"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ 1);
	FHarness Harness;
	FPackageContents World = MakeContents(WorldPackage);
	AddEntity(World, LevelPath);
	AddEntity(World, DPath, 1.0);
	Harness.Apply(World);
	FPackageContents External = MakeContents(TEXT("/Temp/ResolvedTreeTest/QD"));
	AddEntity(External, QDPath, 2.0, /*bInExternalPackage*/ true);
	Harness.Apply(External);
	const FEntityMetaDataId Level = Harness.Store.FindEntity(FSoftObjectPath(LevelPath));
	int32 NumNamedD = 0;
	Harness.Store.ForEachChild(Level, [&Harness, &NumNamedD](FEntityMetaDataId Child)
	{
		NumNamedD += Harness.Store.GetRecord(Child).Name == FName(TEXT("D")) ? 1 : 0;
	});
	UTEST_EQUAL("The scenario holds: the level entity has two store children named D", NumNamedD, 2);
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId LevelNode = Harness.Find(LevelPath);
	int32 NumNodesNamedD = 0;
	Harness.Tree.ForEachChild(LevelNode, [&Harness, &NumNodesNamedD](FResolvedEntityId Child)
	{
		NumNodesNamedD += Harness.Tree.GetName(Child) == FName(TEXT("D")) ? 1 : 0;
	});
	TestEqual(TEXT("The tree keeps one child named D"), NumNodesNamedD, 1);
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("Two children named D"));
	return true;
}

/**
 * The editor world's resolved entity tree (UEntityWorldMetaData::GetResolvedTree) through real saves, each change set checked (every flush
 * also checks the tree against a fresh walk: SceneGraph.EntityMetaData.ResolvedTree.VerifyAfterFlush). Content: a prefab P whose template
 * root has a child entity Cab (a transform 10 along X); a map M with two instances of P, TreeI and TreeJ.
 *   1. P gains a child Lights and is saved: a node for Lights under each instance; TreeI and its Cab keep their handles; TreeI updated with its
 *      subtree (a class was dropped in the batch: P's template values may have changed at any depth).
 *   2. TreeI is moved and M saved: TreeI updated with its subtree (its local transform changed); the world transforms of TreeI's subtree are
 *      dropped and computed again (TreeI's Cab follows the move), TreeJ's Cab's cached value is kept.
 *   3. Read twice, a world transform is computed once (the second reader reads the first one's).
 *   4. P renames its Cab to Cabin and is saved: Cab's node is removed (its key holds its name), a node Cabin is added.
 *   5. A Refresh: every handle kept, one OnRebuilt, whose batch is not empty.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeSavesTest, UE_ENTITY_METADATA_MANUAL_TESTS ".ResolvedTree.Saves", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeSavesTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Read;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ResolvedTreeSaves"));
	const FString Folder = TestContent.GetPackagePath();

	// P: a root with a child Cab
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* PRoot = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot).SetEntityName(TEXT("Tree_PRoot")));
	UTEST_NOT_NULL("P's root", PRoot);
	UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(PRoot).SetEntityName(TEXT("Cab")).SetInitialTransform(FTransform(FVector(10.0, 0.0, 0.0))));
	UEntityPrefab* P = UE::SceneGraphUtil::CreateEmptyPrefab(TEXT("Tree_P"), Folder / TEXT("Tree_P"));
	UTEST_NOT_NULL("P created empty", P);
	UTEST_TRUE("P made from its root", UE::SceneGraphUtil::CreatePrefabFromEntity(PRoot, P) != nullptr);
	UTEST_TRUE("P saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*P));

	// M: two instances of P
	const FString MapPath = Folder / TEXT("Tree_Map");
	World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("M saved empty", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* I = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(P->GeneratedClass)).SetEntityName(TEXT("TreeI")).SetInitialTransform(FTransform(FVector(100.0, 0.0, 0.0))));
	verse::entity* J = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(P->GeneratedClass)).SetEntityName(TEXT("TreeJ")).SetInitialTransform(FTransform(FVector(0.0, 100.0, 0.0))));
	UTEST_NOT_NULL("TreeI placed", I);
	UTEST_NOT_NULL("TreeI and TreeJ placed", J);
	UTEST_TRUE("M saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bInSaveMapPackages*/ true));

	UEntityWorldMetaData* TreeOwner = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The world's resolved entity tree", TreeOwner);
	UTEST_NOT_NULL("The world's resolved entity tree has a tree", TreeOwner->GetResolvedTree());
	FResolvedEntityTree& Tree = *TreeOwner->GetResolvedTree();
	Tree.FlushPendingChanges();
	TArray<FResolvedEntityTreeChanges> Changed;
	TArray<FResolvedEntityTreeChanges> Rebuilt;
	const FDelegateHandle ChangedHandle = Tree.OnChanged().AddLambda([&Changed](const FResolvedEntityTree&, const FResolvedEntityTreeChanges& InChanges)
	{
		Changed.Add(InChanges);
	});
	const FDelegateHandle RebuiltHandle = Tree.OnRebuilt().AddLambda([&Rebuilt](const FResolvedEntityTree&, const FResolvedEntityTreeChanges& InChanges)
	{
		Rebuilt.Add(InChanges);
	});
	const TWeakObjectPtr<UEntityWorldMetaData> WeakOwner(TreeOwner);
	ON_SCOPE_EXIT
	{
		if (UEntityWorldMetaData* Alive = WeakOwner.Get(); Alive != nullptr && Alive->HasResolvedTree())
		{
			Alive->GetResolvedTree()->OnChanged().Remove(ChangedHandle);
			Alive->GetResolvedTree()->OnRebuilt().Remove(RebuiltHandle);
		}
	};
	auto FindNamed = [&Tree](FResolvedEntityId InParent, const TCHAR* InBaseName)
	{
		FResolvedEntityId Found;
		Tree.ForEachChild(InParent, [&Tree, InBaseName, &Found](FResolvedEntityId Child)
		{
			Found = UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Tree.GetName(Child)) == FName(InBaseName) ? Child : Found;
		});
		return Found;
	};
	const FSoftObjectPath IPath(I);
	const FResolvedEntityId INode = Tree.FindByPath(FSoftObjectPath(I));
	const FResolvedEntityId JNode = Tree.FindByPath(FSoftObjectPath(J));
	UTEST_TRUE("TreeI and TreeJ are nodes", INode.IsSet() && JNode.IsSet());
	const FResolvedEntityId ICab = FindNamed(INode, TEXT("Cab"));
	const FResolvedEntityId JCab = FindNamed(JNode, TEXT("Cab"));
	UTEST_TRUE("Each instance has its Cab", ICab.IsSet() && JCab.IsSet());

	// 1. P gains Lights
	verse::entity* PTemplate = Cast<verse::entity>(P->GeneratedClass->GetDefaultObject());
	UTEST_NOT_NULL("P's template", PTemplate);
	UE::SceneGraphAPI::CreateEntity(PTemplate, verse::entity::StaticClass(), FName(TEXT("Lights")));
	UTEST_TRUE("P saved with Lights", UE::EntityMetaData::Tests::Utils::SavePrefab(*P));
	Tree.FlushPendingChanges();
	UTEST_EQUAL("1. One OnChanged", Changed.Num(), 1);
	const FResolvedEntityId ILights = FindNamed(INode, TEXT("Lights"));
	TestTrue(TEXT("1. Lights is a new node under TreeI"), ILights.IsSet() && Changed[0].Added.Contains(ILights));
	TestTrue(TEXT("1. Lights is a new node under TreeJ"), FindNamed(JNode, TEXT("Lights")).IsSet());
	TestTrue(TEXT("1. TreeI and its Cab keep their handles"), Tree.IsValid(INode) && Tree.IsValid(ICab));
	const FResolvedEntityUpdated* IUpdated = Changed[0].Updated.FindByPredicate([INode](const FResolvedEntityUpdated& Entry) { return Entry.Id == INode; });
	TestTrue(TEXT("1. TreeI updated with its subtree (a class dropped in the batch)"), IUpdated != nullptr && IUpdated->bSubtree);

	// 2. TreeI moved, M saved
	const FTransform ICabBefore = Tree.Get<FWorldTransformProvider>(ICab).Value;
	const FTransform JCabBefore = Tree.Get<FWorldTransformProvider>(JCab).Value;
	// P's save reinstanced the instances: TreeI found again by its path
	I = Cast<verse::entity>(IPath.ResolveObject());
	UTEST_NOT_NULL("TreeI after P's save", I);
	verse::transform_component* ITransform = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(I);
	UTEST_NOT_NULL("TreeI's transform", ITransform);
	// Edited as the details panel edits it, so that M's package is dirty and saved
	UE::EntityMetaData::Tests::CombinationMatrix::SetLocalTranslation(FVector(300.0, 0.0, 0.0), *ITransform);
	UTEST_TRUE("M saved with TreeI moved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bInSaveMapPackages*/ true));
	const int32 NumComputedBeforeMove = UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::GetNumComputed<FWorldTransformProvider>(Tree);
	Tree.FlushPendingChanges();
	UTEST_EQUAL("2. A second OnChanged", Changed.Num(), 2);
	IUpdated = Changed[1].Updated.FindByPredicate([INode](const FResolvedEntityUpdated& Entry) { return Entry.Id == INode; });
	TestTrue(TEXT("2. TreeI updated with its subtree (its local transform changed)"), IUpdated != nullptr && IUpdated->bSubtree);
	// M's save also gives each instance's Lights a record of M (the template children M saves): both Lights nodes are rebound, so updated with
	// their subtrees. The world transforms dropped are those of the nodes the updated entries reach: TreeI, its Cab and its Lights, and TreeJ's
	// Lights; never TreeJ's Cab.
	TSet<FResolvedEntityId> Reached;
	for (const FResolvedEntityUpdated& Entry : Changed[1].Updated)
	{
		Tree.ForEachInSubtree(Entry.Id, [&Reached, &Entry](FResolvedEntityId Id)
		{
			if (Entry.bSubtree || Id == Entry.Id)
			{
				Reached.Add(Id);
			}
		});
	}
	TestTrue(TEXT("2. The updated entries reach TreeI's Cab"), Reached.Contains(ICab));
	TestFalse(TEXT("2. The updated entries do not reach TreeJ's Cab"), Reached.Contains(JCab));
	// The flush's check against a fresh walk, on in every automation test, reads every world transform before the change set is broadcast: it
	// computes again exactly the dropped values, and the kept ones stay cached
	TestTrue(TEXT("2. The flush is checked against a fresh walk (an automation test runs)"), Read::Private::IsVerifyResolvedTreeAfterFlushEnabled());
	TestEqual(TEXT("2. The world transforms the updated entries reach dropped and computed again, no other"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::GetNumComputed<FWorldTransformProvider>(Tree) - NumComputedBeforeMove, Reached.Num());
	TestNotNull(TEXT("2. TreeJ's Cab's world transform kept"), Tree.FindCached<FWorldTransformProvider>(JCab));
	const TResolvedEntityValue<FTransform>& ICabAfter = Tree.Get<FWorldTransformProvider>(ICab);
	TestTrue(*FString::Printf(TEXT("2. TreeI's Cab follows the move: %s, was %s"), *ICabAfter.Value.GetLocation().ToString(), *ICabBefore.GetLocation().ToString()), ICabAfter.HasOutput() && ICabAfter.Value.GetLocation().Equals(ICabBefore.GetLocation() + FVector(200.0, 0.0, 0.0), 1.e-3));
	TestTrue(TEXT("2. TreeJ's Cab unchanged"), Tree.Get<FWorldTransformProvider>(JCab).Value.Equals(JCabBefore));

	// 3. A second reader reads the first one's value
	const int32 NumComputed = UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::GetNumComputed<FWorldTransformProvider>(Tree);
	Tree.Get<FWorldTransformProvider>(ICab);
	Tree.Get<FWorldTransformProvider>(JCab);
	TestEqual(TEXT("3. Nothing computed again"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::GetNumComputed<FWorldTransformProvider>(Tree), NumComputed);

	// 4. P renames Cab to Cabin
	PTemplate = Cast<verse::entity>(P->GeneratedClass->GetDefaultObject());
	verse::entity* PCab = nullptr;
	for (TNonNullPtr<verse::entity> Child : PTemplate->GetEntities())
	{
		PCab = UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Child->GetFName()) == FName(TEXT("Cab")) ? Child.Get() : PCab;
	}
	UTEST_NOT_NULL("P's Cab", PCab);
	UTEST_TRUE("P's Cab renamed Cabin", UE::SceneGraphUtil::RenameEntity(PCab, TEXT("Cabin")));
	UTEST_TRUE("P saved with Cabin", UE::EntityMetaData::Tests::Utils::SavePrefab(*P));
	Tree.FlushPendingChanges();
	UTEST_EQUAL("4. A third OnChanged", Changed.Num(), 3);
	TestFalse(TEXT("4. Cab's node is gone"), Tree.IsValid(ICab));
	TestTrue(TEXT("4. Cab's node removed"), Changed[2].Removed.ContainsByPredicate([ICab](const FResolvedEntityRemoved& Removed) { return Removed.Id == ICab; }));
	const FResolvedEntityId ICabin = FindNamed(INode, TEXT("Cabin"));
	TestTrue(TEXT("4. Cabin is a new node"), ICabin.IsSet() && Changed[2].Added.Contains(ICabin));

	// 5. A Refresh
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The world metadata", WorldMetaData);
	WorldMetaData->Refresh();
	Tree.FlushPendingChanges();
	UTEST_EQUAL("5. One OnRebuilt", Rebuilt.Num(), 1);
	TestTrue(TEXT("5. Every handle kept"), Tree.IsValid(INode) && Tree.IsValid(JNode) && Tree.IsValid(ICabin) && Tree.IsValid(ILights));
	TestTrue(TEXT("5. bAllUpdated"), Rebuilt[0].bAllUpdated);
	TestFalse(TEXT("5. The OnRebuilt batch is not empty"), Rebuilt[0].IsEmpty());
	return true;
}

namespace UE::EntityMetaData::Tests::ResolvedTreeListeners
{
	// TMulticastDelegateBase keeps its invocation list private; an explicit instantiation may name a private member, which this
	// accessor uses to read the list so a failure can say who is bound.
	using FMultiBase = TMulticastDelegateBase<FDefaultDelegateUserPolicy>;
	struct FTypes : FMultiBase
	{
		using FList = InvocationListType;
		using FEntry = UnicastDelegateType;
	};
	struct FListTag
	{
		using type = FTypes::FList FMultiBase::*;
		friend type GetMember(FListTag);
	};
	template<typename Tag, typename Tag::type Member>
	struct TMemberAccess
	{
		friend typename Tag::type GetMember(Tag)
		{
			return Member;
		}
	};
	template struct TMemberAccess<FListTag, &FMultiBase::InvocationList>;

	struct FEntryAccess : FTypes::FEntry
	{
		static const IDelegateInstance* Get(const FTypes::FEntry& InEntry)
		{
			return static_cast<const FEntryAccess&>(InEntry).GetModuleSafeDelegateInstanceProtected();
		}
	};

	/**
	 * Appends one entry per binding of InDelegate: the symbol of the delegate instance's first virtual function, whose class template
	 * arguments name the bound lambda (with the function that created it) or the bound class and method.
	 */
	static void DescribeBindings(const FMultiBase& InDelegate, const TCHAR* InLabel, FString& OutText)
	{
		const FTypes::FList& List = InDelegate.*GetMember(FListTag());
		for (const FTypes::FEntry& Entry : List)
		{
			const IDelegateInstance* Instance = FEntryAccess::Get(Entry);
			if (Instance == nullptr)
			{
				continue;
			}
			void* const* VTable = *reinterpret_cast<void* const* const*>(Instance);
			FProgramCounterSymbolInfo Info;
			FPlatformStackWalk::ProgramCounterToSymbolInfo(reinterpret_cast<uint64>(VTable[0]), Info);
			OutText += FString::Printf(TEXT(" [%s: %hs; bound function '%s']"), InLabel, Info.FunctionName, *Instance->TryGetBoundFunctionName().ToString());
		}
	}

	/** Names every binding of InTree's OnChanged and OnRebuilt. Only called when a check fails: it loads the debug symbols. */
	static FString DescribeListeners(UE::EntityMetaData::Read::FResolvedEntityTree& InTree)
	{
		FPlatformStackWalk::InitStackWalking();
		FString Text;
		DescribeBindings(InTree.OnChanged(), TEXT("OnChanged"), Text);
		DescribeBindings(InTree.OnRebuilt(), TEXT("OnRebuilt"), Text);
		return Text;
	}
}

/**
 * A Refresh of the editor world's metadata while nothing listens to a tree of the world's store: the tree binds its nodes again on the rebuilt
 * store from the store's OnStoreRebuilt. A handle read before the Refresh is still valid after it and reads the rebuilt store before any tick.
 *
 * The tree is one of the test's own, on the world's store and given the store's events as an owner gives them: no other code has it, so
 * nothing can listen to it. The world's own tree may have listeners (the outliner of the editor, the metadata viewer), and then waits for
 * its next flush.
 *
 * The content (single session, in the test's own folder): the map Tree_RMap with an entity TreeR, at (10, 0, 0), under its level entity.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeRefreshWithoutListenerTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.RefreshKeepsHandlesWithoutListener", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeRefreshWithoutListenerTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Read;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ResolvedTreeRefresh"));
	const FString Folder = TestContent.GetPackagePath();
	const FString MapPath = Folder / TEXT("Tree_RMap");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Tree_RMap saved empty", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot).SetEntityName(TEXT("TreeR")).SetInitialTransform(FTransform(FVector(10.0, 0.0, 0.0))));
	UTEST_NOT_NULL("TreeR placed", Entity);
	const FSoftObjectPath EntityPath(Entity);
	UTEST_TRUE("Tree_RMap saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bInSaveMapPackages*/ true));

	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The world metadata", WorldMetaData);
	// The test's own tree on the world's store, given the store's events as UEntityWorldMetaData gives them to the world's tree
	const TUniquePtr<FResolvedEntityTree> OwnTree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(WorldMetaData->GetStore(), UEntityClassMetaData::Get());
	FResolvedEntityTree* Tree = OwnTree.Get();
	const FDelegateHandle StoreChangingHandle = WorldMetaData->OnStoreChanging().AddLambda([Tree](const FEntityMetaDataStore& InStore, const FEntityMetaDataPendingChanges& InPending) { FResolvedEntityTreeOwnerAccess::OnStoreChanging(*Tree, InStore, InPending); });
	const FDelegateHandle StoreChangedHandle = WorldMetaData->OnStoreChanged().AddLambda([Tree](const FEntityMetaDataStore& InStore, const FEntityMetaDataChanges& InChanges) { FResolvedEntityTreeOwnerAccess::OnStoreChanged(*Tree, InStore, InChanges); });
	const FDelegateHandle StoreRebuiltHandle = WorldMetaData->OnStoreRebuilt().AddLambda([Tree](const FEntityMetaDataStore& InStore) { FResolvedEntityTreeOwnerAccess::OnStoreRebuilt(*Tree, InStore); });
	// Runs before the tree is destroyed, and before the map is replaced
	ON_SCOPE_EXIT
	{
		WorldMetaData->OnStoreChanging().Remove(StoreChangingHandle);
		WorldMetaData->OnStoreChanged().Remove(StoreChangedHandle);
		WorldMetaData->OnStoreRebuilt().Remove(StoreRebuiltHandle);
	};
	if (FResolvedEntityTreeTestAccess::HasListeners(*Tree))
	{
		AddError(FString::Printf(TEXT("The scenario holds: nothing listens to the test's own tree; bound:%s"), *UE::EntityMetaData::Tests::ResolvedTreeListeners::DescribeListeners(*Tree)));
		return false;
	}
	Tree->FlushPendingChanges();
	const FResolvedEntityId Node = Tree->FindByPath(EntityPath);
	UTEST_TRUE("TreeR is a stored node", Node.IsSet() && Tree->HasStoreEntity(Node));
	const FEntityMetaDataId IdBefore = Tree->GetStoreEntityId(Node);

	WorldMetaData->Refresh();
	const FEntityMetaDataId IdAfter = WorldMetaData->GetStore().FindEntity(EntityPath);
	TestTrue(TEXT("The scenario holds: the Refresh gave TreeR a new store entity id"), IdAfter.IsSet() && IdAfter != IdBefore);
	TestTrue(TEXT("TreeR's handle is still valid"), Tree->IsValid(Node));
	TestTrue(TEXT("TreeR's node is bound to the rebuilt store's entity before any tick"), Tree->GetStoreEntityId(Node) == IdAfter);
	TestFalse(TEXT("No change pending"), Tree->HasPendingChanges());
	const FMetaDataUseScope UseScope;
	FEntityMetaDataTransformComponentValues Transform;
	const FReadResult Result = ReadComponentValues(*Tree, Node, Transform);
	TestTrue(*FString::Printf(TEXT("TreeR's transform reads the rebuilt store: %s %s"), Read::LexToString(Result.Status), *Transform.LocalTransform.GetLocation().ToString()), Result.HasOutput() && Transform.LocalTransform.GetLocation().Equals(FVector(10.0, 0.0, 0.0), 1.e-3));
	return true;
}

/**
 * A store entity loading does not create (here flagged ClassMissing) is not a node, and a template-only node of the same name holds its path:
 * the template child of the same name, listed in its place (GetResolvedChildren). The lookup by path (FResolvedEntityTree::FindByPath) finds that
 * template-only node, and the tree matches a fresh walk.
 *
 * The content (single session, in the test's own folder): a prefab Tree_FP whose root has a child Cab, and the map Tree_FMap with an instance
 * TreeFI of Tree_FP, which saves TreeFI's Cab. Read without loading into a store of the test's own, TreeFI's Cab then flagged ClassMissing.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeFindByPathPastNodelessTest, UE_ENTITY_METADATA_MANUAL_TESTS ".ResolvedTree.FindByPathPastAStoreEntityWithoutNode", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeFindByPathPastNodelessTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Read;
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ResolvedTreeFindByPath"));
	const FString Folder = TestContent.GetPackagePath();
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);

	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* PRoot = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot).SetEntityName(TEXT("Tree_FPRoot")));
	UTEST_NOT_NULL("Tree_FP's root", PRoot);
	UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(PRoot).SetEntityName(TEXT("Cab")));
	UEntityPrefab* P = UE::SceneGraphUtil::CreateEmptyPrefab(TEXT("Tree_FP"), Folder / TEXT("Tree_FP"));
	UTEST_NOT_NULL("Tree_FP created empty", P);
	UTEST_TRUE("Tree_FP made from its root", UE::SceneGraphUtil::CreatePrefabFromEntity(PRoot, P) != nullptr);
	UTEST_TRUE("Tree_FP saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*P));

	const FString MapPath = Folder / TEXT("Tree_FMap");
	World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Tree_FMap saved empty", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(P->GeneratedClass)).SetEntityName(TEXT("TreeFI")));
	UTEST_NOT_NULL("TreeFI placed", Instance);
	verse::entity* Cab = nullptr;
	for (TNonNullPtr<verse::entity> Child : Instance->GetEntities())
	{
		Cab = BaseNameOf(Child->GetFName()) == FName(TEXT("Cab")) ? Child.Get() : Cab;
	}
	UTEST_NOT_NULL("TreeFI has Tree_FP's Cab", Cab);
	const FSoftObjectPath InstancePath(Instance);
	const FSoftObjectPath CabPath(Cab);
	const FName CabName = Cab->GetFName();
	UTEST_TRUE("Tree_FMap saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bInSaveMapPackages*/ true));

	FEntityMetaDataStore Store;
	UE::EntityMetaData::Tests::Utils::ScanAndComposeMap(MapPath, ClassMetaData, Store);
	const FEntityMetaDataId InstanceId = Store.FindEntity(InstancePath);
	const FEntityMetaDataId CabId = Store.FindEntity(CabPath);
	UTEST_TRUE("TreeFI and its Cab are in the store", InstanceId.IsSet() && CabId.IsSet());
	// Cab is reported not usable when it gets ClassMissing
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	Store.AddEntityIssue(CabId, EIssue::ClassMissing);
	const TUniquePtr<FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	const FResolvedEntityId InstanceNode = Tree->FindByStoreEntity(InstanceId);
	UTEST_TRUE("TreeFI is a node", InstanceNode.IsSet());
	TestFalse(TEXT("The scenario holds: TreeFI's Cab, flagged ClassMissing, is not a node"), Tree->FindByStoreEntity(CabId).IsSet());
	const FResolvedEntityId TemplateCab = Tree->FindChild(InstanceNode, CabName);
	UTEST_TRUE("The scenario holds: a template-only Cab under TreeFI, at Cab's path", TemplateCab.IsSet() && !Tree->HasStoreEntity(TemplateCab) && Tree->GetPath(TemplateCab) == CabPath);
	TestTrue(TEXT("The lookup by Cab's path finds the template-only Cab"), Tree->FindByPath(CabPath) == TemplateCab);
	CheckTreeMatchesWalk(*this, *Tree, TEXT("Template-only Cab"));
	return true;
}

/**
 * The editor world's tree follows SceneGraph.EntityMetaData.Enabled set at run time (UE::EntityMetaData::OnEnabledChanged), with the world
 * metadata that holds it.
 *
 * Removed: a store event the tree received and has not flushed yet (the store rebuilt, which the tree answers by binding every node again)
 * is applied and broadcast (OnRebuilt) before the tree goes; then the world metadata is gone and gives no tree.
 *
 * Turned off from the tree's own OnRebuilt: the flush on the stack goes on with the tree. The change of the variable waits for the metadata to
 * be out of use (the flush holds it), so the subsystems go at the end of the flush, never during its broadcast.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeEnabledAtRunTimeTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.FollowsTheMetaDataEnabledAtRunTime", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeEnabledAtRunTimeTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("Editor world", EditorWorld);

	// Removed with the metadata, a change pending
	{
		UE::EntityMetaData::Tests::Utils::FScopedBoolCVar Enabled(UE::EntityMetaData::Tests::Utils::SettingNames::MetaDataEnabled, false);
		UTEST_TRUE("SceneGraph.EntityMetaData.Enabled set off", Enabled.CheckApplied(*this));
		UTEST_NULL("Off: no world metadata, so no tree", UEntityWorldMetaData::Get(EditorWorld));
		Enabled.Variable->Set(true, ECVF_SetByCode);
		UEntityWorldMetaData* MetaData = UEntityWorldMetaData::Get(EditorWorld);
		UEntityWorldMetaData* TreeOwner = UEntityWorldMetaData::Get(EditorWorld);
		UTEST_NOT_NULL("On: the world metadata", MetaData);
		UTEST_NOT_NULL("On: the world metadata holding the tree", TreeOwner);
		FResolvedEntityTree* Tree = TreeOwner->GetResolvedTree();
		UTEST_NOT_NULL("On: the tree", Tree);
		int32 NumTreeChanges = 0;
		bool bAllUpdatedReported = false;
		const FDelegateHandle RebuiltHandle = Tree->OnRebuilt().AddLambda([&NumTreeChanges, &bAllUpdatedReported](const FResolvedEntityTree& InTree, const FResolvedEntityTreeChanges& InChanges)
		{
			++NumTreeChanges;
			bAllUpdatedReported = bAllUpdatedReported || InChanges.bAllUpdated;
		});
		// Runs before the cvar's restore: a tree that outlived the turn-off (a failed check) would broadcast to a listener writing this
		// block's locals, destroyed by then
		ON_SCOPE_EXIT
		{
			if (UEntityWorldMetaData* AliveOwner = UEntityWorldMetaData::Get(EditorWorld); AliveOwner != nullptr && AliveOwner->HasResolvedTree())
			{
				AliveOwner->GetResolvedTree()->OnRebuilt().Remove(RebuiltHandle);
			}
		};
		MetaData->OnStoreRebuilt().Broadcast(MetaData->GetStore());
		TestTrue(TEXT("On: the rebuilt store waits for the tree's next flush"), Tree->HasPendingChanges());
		Enabled.Variable->Set(false, ECVF_SetByCode);
		TestEqual(TEXT("Off: the tree bound its nodes again before it went"), NumTreeChanges, 1);
		TestTrue(TEXT("Off: the tree reported every node as updated"), bAllUpdatedReported);
		TestNull(TEXT("Off: no world metadata, so no tree, again"), UEntityWorldMetaData::Get(EditorWorld));
		TestFalse(TEXT("Off: the removed world metadata gives no tree"), TreeOwner->HasResolvedTree());
	}

	// Turned off from the tree's own OnRebuilt
	{
		UE::EntityMetaData::Tests::Utils::FScopedBoolCVar Enabled(UE::EntityMetaData::Tests::Utils::SettingNames::MetaDataEnabled, true);
		UTEST_TRUE("SceneGraph.EntityMetaData.Enabled set on", Enabled.CheckApplied(*this));
		UEntityWorldMetaData* MetaData = UEntityWorldMetaData::Get(EditorWorld);
		UEntityWorldMetaData* TreeOwner = UEntityWorldMetaData::Get(EditorWorld);
		UTEST_NOT_NULL("The world metadata holding the tree", TreeOwner);
		FResolvedEntityTree* Tree = TreeOwner != nullptr ? TreeOwner->GetResolvedTree() : nullptr;
		UTEST_NOT_NULL("The world metadata", MetaData);
		UTEST_NOT_NULL("The tree", Tree);
		bool bOwnerDuringBroadcast = false;
		bool bUpdatingDuringBroadcast = false;
		IConsoleVariable* Variable = Enabled.Variable;
		const FDelegateHandle RebuiltHandle = Tree->OnRebuilt().AddLambda([Variable, EditorWorld, &bOwnerDuringBroadcast, &bUpdatingDuringBroadcast](const FResolvedEntityTree& InTree, const FResolvedEntityTreeChanges& InChanges)
		{
			Variable->Set(false, ECVF_SetByCode);
			bOwnerDuringBroadcast = UEntityWorldMetaData::Get(EditorWorld) != nullptr;
			bUpdatingDuringBroadcast = InTree.IsUpdating();
		});
		// Runs before the cvar's restore, as above
		ON_SCOPE_EXIT
		{
			if (UEntityWorldMetaData* AliveOwner = UEntityWorldMetaData::Get(EditorWorld); AliveOwner != nullptr && AliveOwner->HasResolvedTree())
			{
				AliveOwner->GetResolvedTree()->OnRebuilt().Remove(RebuiltHandle);
			}
		};
		MetaData->OnStoreRebuilt().Broadcast(MetaData->GetStore());
		Tree->FlushPendingChanges();
		TestTrue(TEXT("During the broadcast: the tree says it is updating"), bUpdatingDuringBroadcast);
		TestTrue(TEXT("During the broadcast: the world metadata holding the tree still exists"), bOwnerDuringBroadcast);
		TestNull(TEXT("After the flush: no world metadata, so no tree"), UEntityWorldMetaData::Get(EditorWorld));
		TestNull(TEXT("After the flush: no world metadata"), UEntityWorldMetaData::Get(EditorWorld));
		TestFalse(TEXT("After the flush: the removed world metadata gives no tree"), TreeOwner->HasResolvedTree());
	}
	return true;
}

/**
 * A tree listener turns SceneGraph.EntityMetaData.Enabled off during FlushPendingChanges. The change of the variable waits for the metadata to
 * be out of use, which the flush holds to its end, so the subsystems are removed at the end of the flush, and the tree is destroyed with its
 * world metadata before the flush returns to its caller. That caller reads nothing of the tree after the flush: the world metadata gives no
 * tree any more. The metadata turned on again makes a new world metadata with a tree of its own.
 *
 * The tree's destruction is seen through a capture of its own listener: a shared token that only that listener holds, released with the
 * tree.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeDestroyedByItsFlushTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.DestroyedByTheEndOfItsFlushWhenTurnedOff", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeDestroyedByItsFlushTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("Editor world", EditorWorld);
	UE::EntityMetaData::Tests::Utils::FScopedBoolCVar Enabled(UE::EntityMetaData::Tests::Utils::SettingNames::MetaDataEnabled, true);
	UTEST_TRUE("SceneGraph.EntityMetaData.Enabled set on", Enabled.CheckApplied(*this));
	UEntityWorldMetaData* MetaData = UEntityWorldMetaData::Get(EditorWorld);
	UEntityWorldMetaData* TreeOwner = UEntityWorldMetaData::Get(EditorWorld);
	UTEST_NOT_NULL("The world metadata holding the tree", TreeOwner);
	FResolvedEntityTree* Tree = TreeOwner != nullptr ? TreeOwner->GetResolvedTree() : nullptr;
	UTEST_NOT_NULL("The world metadata", MetaData);
	UTEST_NOT_NULL("The tree", Tree);
	TSharedPtr<int32> Token = MakeShared<int32>(0);
	const TWeakPtr<int32> TreeAlive = Token;
	IConsoleVariable* Variable = Enabled.Variable;
	Tree->OnRebuilt().AddLambda([Variable, Token](const FResolvedEntityTree& InTree, const FResolvedEntityTreeChanges& InChanges)
	{
		Variable->Set(false, ECVF_SetByCode);
	});
	Token.Reset();
	MetaData->OnStoreRebuilt().Broadcast(MetaData->GetStore());
	Tree->FlushPendingChanges();
	TestNull(TEXT("After the flush: no world metadata, so no tree"), UEntityWorldMetaData::Get(EditorWorld));
	TestFalse(TEXT("After the flush: the removed world metadata gives no tree"), TreeOwner->HasResolvedTree());
	// The tree is not read from here on: once its world metadata is gone it may be freed memory
	TestFalse(TEXT("After the flush: the tree is destroyed"), TreeAlive.IsValid());

	Variable->Set(true, ECVF_SetByCode);
	UEntityWorldMetaData* NewTreeOwner = UEntityWorldMetaData::Get(EditorWorld);
	UTEST_NOT_NULL("On again: a world metadata", NewTreeOwner);
	TestTrue(TEXT("On again: a new world metadata"), NewTreeOwner != TreeOwner);
	TestTrue(TEXT("On again: the new world metadata has a tree"), NewTreeOwner->HasResolvedTree());
	return true;
}

/**
 * A tree listener turns SceneGraph.EntityMetaData.Enabled off from the OnRebuilt of the build that the world's tree makes when the store
 * announces a change (OnStoreChanging, while every flush is checked against a walk). The build holds the metadata use scope, so the subsystems
 * are removed at the end of the build, and the tree's handler returns without reading the tree it no longer has.
 *
 * The tree is not built yet: the metadata is turned on at run time, so the world metadata read its world before its tree started (the end of
 * its PostInitialize), and the tree builds at the store's next event. The listener is bound from OnResolvedTreeCreated, and the store's announcement
 * is an empty one.
 *
 * Another handler of OnResolvedTreeCreated may read the tree, which builds it inside the turn-on: the listener then turns the metadata off from
 * that build, no announcement is needed, and the same result is checked. The outliner of the editor is such a handler, and is turned off
 * here, so that the build at the store's announcement is the one this test runs.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeTurnedOffByItsFirstBuildTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.TurnedOffFromTheBuildAtAStoreAnnouncement", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeTurnedOffByItsFirstBuildTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("Editor world", EditorWorld);
	UE::EntityMetaData::Tests::Utils::FScopedBoolCVar Enabled(UE::EntityMetaData::Tests::Utils::SettingNames::MetaDataEnabled, false);
	UTEST_TRUE("SceneGraph.EntityMetaData.Enabled set off", Enabled.CheckApplied(*this));
	// The outliner of the editor builds the tree as soon as it is created: off, so that the tree is built by the store's announcement
	UE::EntityMetaData::Tests::Utils::FScopedBoolCVar OutlinerEnabled(TEXT("SceneGraph.EntityMetaData.Outliner.Enabled"), false);
	UTEST_TRUE("SceneGraph.EntityMetaData.Outliner.Enabled set off", OutlinerEnabled.CheckApplied(*this));
	IConsoleVariable* Variable = Enabled.Variable;
	bool bRebuilt = false;
	// Set by the cleanup, whose GetResolvedTree may build a tree that was not built yet: the listener then leaves the metadata on
	bool bCleaningUp = false;
	FDelegateHandle RebuiltHandle;
	const FDelegateHandle CreatedHandle = UEntityWorldMetaData::OnResolvedTreeCreated().AddLambda([Variable, &bRebuilt, &bCleaningUp, &RebuiltHandle](UWorld* InWorld, FResolvedEntityTree& InTree)
	{
		RebuiltHandle = InTree.OnRebuilt().AddLambda([Variable, &bRebuilt, &bCleaningUp](const FResolvedEntityTree& InRebuiltTree, const FResolvedEntityTreeChanges& InChanges)
		{
			if (bCleaningUp)
			{
				return;
			}
			bRebuilt = true;
			Variable->Set(false, ECVF_SetByCode);
		});
	});
	// Runs before the cvar's restore: a tree that outlived the turn-off (a failed check) would broadcast to a listener writing bRebuilt,
	// destroyed by then
	ON_SCOPE_EXIT
	{
		bCleaningUp = true;
		UEntityWorldMetaData::OnResolvedTreeCreated().Remove(CreatedHandle);
		if (UEntityWorldMetaData* AliveOwner = UEntityWorldMetaData::Get(EditorWorld); AliveOwner != nullptr && AliveOwner->HasResolvedTree())
		{
			AliveOwner->GetResolvedTree()->OnRebuilt().Remove(RebuiltHandle);
		}
	};
	Variable->Set(true, ECVF_SetByCode);
	// A handler of OnResolvedTreeCreated that reads the tree built it inside the turn-on: the listener turned the metadata off from that build
	if (!bRebuilt)
	{
		UEntityWorldMetaData* MetaData = UEntityWorldMetaData::Get(EditorWorld);
		UEntityWorldMetaData* TreeOwner = UEntityWorldMetaData::Get(EditorWorld);
		UTEST_NOT_NULL("On, the tree not built yet: the world metadata", MetaData);
		UTEST_NOT_NULL("On, the tree not built yet: the world metadata holding the tree", TreeOwner);

		MetaData->OnStoreChanging().Broadcast(MetaData->GetStore(), UE::EntityMetaData::FEntityMetaDataPendingChanges());
		TestFalse(TEXT("After the announcement: the removed world metadata gives no tree"), TreeOwner->HasResolvedTree());
	}
	TestTrue(TEXT("The tree was built, and its listener turned the metadata off"), bRebuilt);
	TestNull(TEXT("After the build: no world metadata, so no tree"), UEntityWorldMetaData::Get(EditorWorld));
	TestNull(TEXT("After the build: no world metadata"), UEntityWorldMetaData::Get(EditorWorld));
	return true;
}

/**
 * The metadata turned on at run time with the outliner of the editor on: the outliner builds the tree from OnResolvedTreeCreated, inside the
 * turn-on, and a listener of that build turns SceneGraph.EntityMetaData.Enabled off. The turn-off runs at the end of the build, still inside
 * the turn-on: UE::EntityMetaData::OnEnabledChanged broadcasts false once, and the turn-on broadcasts no true after it, so the last value a
 * listener heard matches the variable.
 *
 * Example: before the turn-on the listener of OnEnabledChanged has heard nothing; after it, it has heard one value, false, and the editor
 * world has no world metadata.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeTurnedOffFromTheOutlinersBuildTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.TurnedOffFromTheOutlinersBuildAtTheTurnOn", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeTurnedOffFromTheOutlinersBuildTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("Editor world", EditorWorld);
	UE::EntityMetaData::Tests::Utils::FScopedBoolCVar Enabled(UE::EntityMetaData::Tests::Utils::SettingNames::MetaDataEnabled, false);
	UTEST_TRUE("SceneGraph.EntityMetaData.Enabled set off", Enabled.CheckApplied(*this));
	// The outliner of the editor builds the tree as soon as it is created, inside the turn-on
	UE::EntityMetaData::Tests::Utils::FScopedBoolCVar OutlinerEnabled(TEXT("SceneGraph.EntityMetaData.Outliner.Enabled"), true);
	UTEST_TRUE("SceneGraph.EntityMetaData.Outliner.Enabled set on", OutlinerEnabled.CheckApplied(*this));
	IConsoleVariable* Variable = Enabled.Variable;
	bool bRebuilt = false;
	// Set by the cleanup, whose GetResolvedTree may build a tree that was not built yet: the listener then leaves the metadata on
	bool bCleaningUp = false;
	FDelegateHandle RebuiltHandle;
	// Bound after the outliner, so called before it: binds the listener before the outliner's handler builds the tree
	const FDelegateHandle CreatedHandle = UEntityWorldMetaData::OnResolvedTreeCreated().AddLambda([Variable, &bRebuilt, &bCleaningUp, &RebuiltHandle](UWorld* InWorld, FResolvedEntityTree& InTree)
	{
		RebuiltHandle = InTree.OnRebuilt().AddLambda([Variable, &bRebuilt, &bCleaningUp](const FResolvedEntityTree& InRebuiltTree, const FResolvedEntityTreeChanges& InChanges)
		{
			if (bCleaningUp)
			{
				return;
			}
			bRebuilt = true;
			Variable->Set(false, ECVF_SetByCode);
		});
	});
	TArray<bool> EnabledValues;
	const FDelegateHandle EnabledHandle = UE::EntityMetaData::OnEnabledChanged().AddLambda([&EnabledValues](bool bInEnabled)
	{
		EnabledValues.Add(bInEnabled);
	});
	// Runs before the cvars' restore: their restore turns the metadata on again, and broadcasts to listeners writing locals destroyed by then
	ON_SCOPE_EXIT
	{
		bCleaningUp = true;
		UEntityWorldMetaData::OnResolvedTreeCreated().Remove(CreatedHandle);
		UE::EntityMetaData::OnEnabledChanged().Remove(EnabledHandle);
		if (UEntityWorldMetaData* AliveOwner = UEntityWorldMetaData::Get(EditorWorld); AliveOwner != nullptr && AliveOwner->HasResolvedTree())
		{
			AliveOwner->GetResolvedTree()->OnRebuilt().Remove(RebuiltHandle);
		}
	};
	Variable->Set(true, ECVF_SetByCode);
	if (!TestTrue(TEXT("The outliner built the tree inside the turn-on, and the build's listener turned the metadata off"), bRebuilt))
	{
		return false;
	}
	TestNull(TEXT("After the turn-on: no world metadata"), UEntityWorldMetaData::Get(EditorWorld));
	TestEqual(TEXT("OnEnabledChanged was broadcast once"), EnabledValues.Num(), 1);
	TestTrue(TEXT("OnEnabledChanged's last value is false, as the variable"), EnabledValues.Num() > 0 && !EnabledValues.Last());
	return true;
}

/**
 * The dump command (SceneGraph.EntityMetaData.Dump) holds the metadata use scope for the whole dump, its flush included: a tree listener that
 * turns the metadata off during that flush is deferred until the dump is written, so the dump reads the store and the tree as they were, not a
 * store the turn-off reset.
 *
 * Example: a listener of the editor world's tree sets SceneGraph.EntityMetaData.Enabled off at the dump's flush. The dump file
 * (Saved/EntityMetaData/<world>_<time>.txt) is written before the metadata is turned off (UE::EntityMetaData::OnEnabledChanged), and the
 * world metadata, and the tree with it, is gone once the command returns. The order is read from the dump folder when the turn-off is
 * broadcast: one more dump file of the world than before the command.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeDumpDefersTurnOffTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.DumpDefersATurnOffMadeDuringItsFlush", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeDumpDefersTurnOffTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("Editor world", EditorWorld);
	UE::EntityMetaData::Tests::Utils::FScopedBoolCVar Enabled(UE::EntityMetaData::Tests::Utils::SettingNames::MetaDataEnabled, true);
	UTEST_TRUE("SceneGraph.EntityMetaData.Enabled set on", Enabled.CheckApplied(*this));
	UEntityWorldMetaData* MetaData = UEntityWorldMetaData::Get(EditorWorld);
	UEntityWorldMetaData* TreeOwner = UEntityWorldMetaData::Get(EditorWorld);
	UTEST_NOT_NULL("The world metadata holding the tree", TreeOwner);
	FResolvedEntityTree* Tree = TreeOwner != nullptr ? TreeOwner->GetResolvedTree() : nullptr;
	UTEST_NOT_NULL("The world metadata", MetaData);
	UTEST_NOT_NULL("The tree", Tree);

	// The world's dump files (WriteDumpFile: Saved/EntityMetaData/<world>_<time>.txt), counted before the command and when the turn-off is
	// broadcast
	const FString DumpFiles = FPaths::ProjectSavedDir() / TEXT("EntityMetaData") / (GetNameSafe(EditorWorld) + TEXT("_*.txt"));
	auto CountDumpFiles = [&DumpFiles]()
	{
		TArray<FString> Found;
		IFileManager::Get().FindFiles(Found, *DumpFiles, /*Files*/ true, /*Directories*/ false);
		return Found.Num();
	};
	const int32 NumDumpsBefore = CountDumpFiles();
	// The command names its file itself (the world's name and the time): the files it adds are deleted at the end
	TArray<FString> DumpsBefore;
	IFileManager::Get().FindFiles(DumpsBefore, *DumpFiles, /*Files*/ true, /*Directories*/ false);
	ON_SCOPE_EXIT
	{
		TArray<FString> DumpsAfter;
		IFileManager::Get().FindFiles(DumpsAfter, *DumpFiles, /*Files*/ true, /*Directories*/ false);
		for (const FString& Name : DumpsAfter)
		{
			if (!DumpsBefore.Contains(Name))
			{
				IFileManager::Get().Delete(*(FPaths::GetPath(DumpFiles) / Name), /*RequireExists*/ false, /*EvenReadOnly*/ true);
			}
		}
	};
	bool bTurnedOff = false;
	int32 NumDumpsAtTurnOff = INDEX_NONE;
	const FDelegateHandle EnabledHandle = UE::EntityMetaData::OnEnabledChanged().AddLambda([&CountDumpFiles, &bTurnedOff, &NumDumpsAtTurnOff](bool bInEnabled)
	{
		if (!bInEnabled && !bTurnedOff)
		{
			bTurnedOff = true;
			NumDumpsAtTurnOff = CountDumpFiles();
		}
	});
	ON_SCOPE_EXIT
	{
		UE::EntityMetaData::OnEnabledChanged().Remove(EnabledHandle);
	};
	IConsoleVariable* Variable = Enabled.Variable;
	const FDelegateHandle RebuiltHandle = Tree->OnRebuilt().AddLambda([Variable](const FResolvedEntityTree& InTree, const FResolvedEntityTreeChanges& InChanges)
	{
		Variable->Set(false, ECVF_SetByCode);
	});
	// Runs before the cvar's restore: a tree that outlived the turn-off (a failed check) keeps no listener of this test
	ON_SCOPE_EXIT
	{
		if (UEntityWorldMetaData* AliveOwner = UEntityWorldMetaData::Get(EditorWorld); AliveOwner != nullptr && AliveOwner->HasResolvedTree())
		{
			AliveOwner->GetResolvedTree()->OnRebuilt().Remove(RebuiltHandle);
		}
	};
	// A rebuilt store for the dump's flush to apply
	MetaData->OnStoreRebuilt().Broadcast(MetaData->GetStore());
	IConsoleManager::Get().ProcessUserConsoleInput(TEXT("SceneGraph.EntityMetaData.Dump"), *GLog, EditorWorld);

	TestEqual(TEXT("The dump wrote its file"), CountDumpFiles(), NumDumpsBefore + 1);
	TestTrue(TEXT("The metadata was turned off by the listener"), bTurnedOff);
	TestEqual(TEXT("The turn-off waited until the dump was written"), NumDumpsAtTurnOff, NumDumpsBefore + 1);
	TestNull(TEXT("After the command: no world metadata, so no tree"), UEntityWorldMetaData::Get(EditorWorld));
	return true;
}

/**
 * A node's provider values go with the node: C deleted (the world package saved again without C), the values cached for C are dropped by
 * the flush that deletes it, though no updated entry reaches C (the level entity, C's parent, is updated alone). Kept, a value would stay in
 * C's slot, hidden by the serial check, until a node created in that slot computed its own.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeDeletedNodeValuesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.DeletedNodeValuesDropped", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeDeletedNodeValuesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	using UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess;
	FHarness Harness;
	Harness.Apply(MakeWorld(1.0));
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId C = Harness.Find(CPath);
	UTEST_TRUE("C is a node", C.IsSet());
	Harness.Tree.ForEachDepthFirst([&Harness](FResolvedEntityId InNode, int32 InDepth)
	{
		Harness.Tree.Get<FNameLengthTestProvider>(InNode);
		Harness.Tree.Get<FDepthTestProvider>(InNode);
	});
	TestEqual(TEXT("A name length per node"), FResolvedEntityTreeTestAccess::GetNumValues<FNameLengthTestProvider>(Harness.Tree), Harness.Tree.Num());
	TestEqual(TEXT("A depth per node"), FResolvedEntityTreeTestAccess::GetNumValues<FDepthTestProvider>(Harness.Tree), Harness.Tree.Num());

	FPackageContents World = MakeContents(WorldPackage);
	AddEntity(World, LevelPath);
	AddEntity(World, APath, 1.0);
	AddEntity(World, BPath, 2.0);
	Harness.Apply(World);
	Harness.Tree.FlushPendingChanges();
	UTEST_EQUAL("One OnChanged", Harness.Changed.Num(), 1);
	TestTrue(TEXT("C removed"), !Harness.Tree.IsValid(C) && HasRemoved(Harness.Changed[0], C, CPath));
	int32 NumNameLengthsOfNodes = 0;
	int32 NumDepthsOfNodes = 0;
	Harness.Tree.ForEachDepthFirst([&Harness, &NumNameLengthsOfNodes, &NumDepthsOfNodes](FResolvedEntityId InNode, int32 InDepth)
	{
		NumNameLengthsOfNodes += Harness.Tree.FindCached<FNameLengthTestProvider>(InNode) != nullptr ? 1 : 0;
		NumDepthsOfNodes += Harness.Tree.FindCached<FDepthTestProvider>(InNode) != nullptr ? 1 : 0;
	});
	TestEqual(TEXT("Node provider: every name length kept is a node's (C's dropped)"), FResolvedEntityTreeTestAccess::GetNumValues<FNameLengthTestProvider>(Harness.Tree), NumNameLengthsOfNodes);
	TestEqual(TEXT("NodeAndSubtree provider: every depth kept is a node's (C's dropped)"), FResolvedEntityTreeTestAccess::GetNumValues<FDepthTestProvider>(Harness.Tree), NumDepthsOfNodes);
	CheckTreeMatchesWalk(*this, Harness.Tree, TEXT("C deleted"));
	return true;
}

/**
 * A core tick run inside an update of the editor world's tree (a listener that pumps the core ticker, as a modal dialog or a load can) while
 * the tree's flush ticker waits: the ticker waits for the next tick instead of asking for a flush, which the update refuses, and adding itself
 * again, which the same core tick would run again without end. The store event received during the update is applied by the next core tick.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeNestedCoreTickTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.NestedCoreTickDuringUpdate", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeNestedCoreTickTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("Editor world", EditorWorld);
	UE::EntityMetaData::Tests::Utils::FScopedBoolCVar Enabled(UE::EntityMetaData::Tests::Utils::SettingNames::MetaDataEnabled, true);
	UTEST_TRUE("SceneGraph.EntityMetaData.Enabled set on", Enabled.CheckApplied(*this));
	UEntityWorldMetaData* MetaData = UEntityWorldMetaData::Get(EditorWorld);
	UEntityWorldMetaData* TreeOwner = UEntityWorldMetaData::Get(EditorWorld);
	UTEST_NOT_NULL("The world metadata holding the tree", TreeOwner);
	FResolvedEntityTree* Tree = TreeOwner != nullptr ? TreeOwner->GetResolvedTree() : nullptr;
	UTEST_NOT_NULL("The world metadata", MetaData);
	UTEST_NOT_NULL("The tree", Tree);
	// Leaves nothing pending from before the test
	Tree->FlushPendingChanges();

	int32 NumChanged = 0;
	bool bUpdatingAtNestedTick = false;
	bool bPendingAfterNestedTick = false;
	const FDelegateHandle ChangedHandle = Tree->OnRebuilt().AddLambda([MetaData, &NumChanged, &bUpdatingAtNestedTick, &bPendingAfterNestedTick](const FResolvedEntityTree& InTree, const FResolvedEntityTreeChanges& InChanges)
	{
		if (++NumChanged == 1)
		{
			// The store rebuilt during the update, then a core tick before the update ends
			MetaData->OnStoreRebuilt().Broadcast(MetaData->GetStore());
			bUpdatingAtNestedTick = InTree.IsUpdating();
			FTSTicker::GetCoreTicker().Tick(0.0f);
			bPendingAfterNestedTick = InTree.HasPendingChanges();
		}
	});
	ON_SCOPE_EXIT
	{
		if (TreeOwner->HasResolvedTree())
		{
			Tree->OnRebuilt().Remove(ChangedHandle);
		}
	};
	// The world's tree schedules its flush ticker for this store event; the test flushes first, as a consumer that cannot wait for the tick does
	MetaData->OnStoreRebuilt().Broadcast(MetaData->GetStore());
	Tree->FlushPendingChanges();
	TestEqual(TEXT("One OnRebuilt in the flush"), NumChanged, 1);
	TestTrue(TEXT("The nested core tick ran during the update"), bUpdatingAtNestedTick);
	TestTrue(TEXT("The store event received during the update is still pending after the nested core tick"), bPendingAfterNestedTick);
	FTSTicker::GetCoreTicker().Tick(0.0f);
	TestFalse(TEXT("The next core tick applied it"), Tree->HasPendingChanges());
	TestEqual(TEXT("The next core tick broadcast it"), NumChanged, 2);
	return true;
}

/**
 * A consumer follows the editor world's tree through the static events alone. SceneGraph.EntityMetaData.Enabled turned on makes the world
 * metadata and its tree: OnResolvedTreeCreated gives the editor world and the world metadata's tree, once, and the tree's build broadcasts its
 * OnRebuilt. Turned off with a rebuilt store pending: the world metadata's final flush binds the nodes again and broadcasts the tree's
 * OnRebuilt first, then OnResolvedTreeRemoving gives the same world and tree, once, and the world metadata gives no tree from then on.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeCreatedRemovingEventsTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.TreeCreatedAndRemovingEvents", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeCreatedRemovingEventsTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("Editor world", EditorWorld);
	UE::EntityMetaData::Tests::Utils::FScopedBoolCVar Enabled(UE::EntityMetaData::Tests::Utils::SettingNames::MetaDataEnabled, false);
	UTEST_TRUE("SceneGraph.EntityMetaData.Enabled set off", Enabled.CheckApplied(*this));
	UTEST_NULL("Off: no world metadata, so no tree", UEntityWorldMetaData::Get(EditorWorld));

	// The order the consumer saw: 'C' for OnResolvedTreeCreated, 'U' for an OnRebuilt of the tree, 'R' for OnResolvedTreeRemoving
	FString Seen;
	UWorld* CreatedWorld = nullptr;
	FResolvedEntityTree* CreatedTree = nullptr;
	UWorld* RemovingWorld = nullptr;
	FResolvedEntityTree* RemovingTree = nullptr;
	FDelegateHandle ChangedHandle;
	const FDelegateHandle CreatedHandle = UEntityWorldMetaData::OnResolvedTreeCreated().AddLambda([&Seen, &CreatedWorld, &CreatedTree, &ChangedHandle](UWorld* InWorld, FResolvedEntityTree& InTree)
	{
		Seen += TEXT("C");
		CreatedWorld = InWorld;
		CreatedTree = &InTree;
		ChangedHandle = InTree.OnRebuilt().AddLambda([&Seen](const FResolvedEntityTree& InChangedTree, const FResolvedEntityTreeChanges& InChanges)
		{
			Seen += TEXT("U");
		});
	});
	const FDelegateHandle RemovingHandle = UEntityWorldMetaData::OnResolvedTreeRemoving().AddLambda([&Seen, &RemovingWorld, &RemovingTree, &ChangedHandle](UWorld* InWorld, FResolvedEntityTree& InTree)
	{
		Seen += TEXT("R");
		RemovingWorld = InWorld;
		RemovingTree = &InTree;
		InTree.OnRebuilt().Remove(ChangedHandle);
	});
	// Runs before the cvar's restore, whose final flush would broadcast to a handler writing Seen (destroyed by then) when a failed check
	// returns while the world metadata is alive
	ON_SCOPE_EXIT
	{
		UEntityWorldMetaData::OnResolvedTreeCreated().Remove(CreatedHandle);
		UEntityWorldMetaData::OnResolvedTreeRemoving().Remove(RemovingHandle);
		UEntityWorldMetaData* AliveOwner = UEntityWorldMetaData::Get(EditorWorld);
		if (AliveOwner != nullptr && AliveOwner->HasResolvedTree())
		{
			AliveOwner->GetResolvedTree()->OnRebuilt().Remove(ChangedHandle);
		}
	};

	Enabled.Variable->Set(true, ECVF_SetByCode);
	UEntityWorldMetaData* MetaData = UEntityWorldMetaData::Get(EditorWorld);
	UEntityWorldMetaData* TreeOwner = UEntityWorldMetaData::Get(EditorWorld);
	UTEST_NOT_NULL("On: the world metadata", MetaData);
	UTEST_NOT_NULL("On: the world metadata holding the tree", TreeOwner);
	FResolvedEntityTree* Tree = TreeOwner->GetResolvedTree();
	UTEST_NOT_NULL("On: the tree", Tree);
	TestEqual(TEXT("On: OnResolvedTreeCreated broadcast once, then the OnRebuilt of the tree's build"), Seen, FString(TEXT("CU")));
	TestTrue(TEXT("On: OnResolvedTreeCreated gave the editor world"), CreatedWorld == EditorWorld);
	TestTrue(TEXT("On: OnResolvedTreeCreated gave the world metadata's tree"), CreatedTree == Tree);

	MetaData->OnStoreRebuilt().Broadcast(MetaData->GetStore());
	TestTrue(TEXT("On: the rebuilt store waits for the tree's next flush"), Tree->HasPendingChanges());
	Enabled.Variable->Set(false, ECVF_SetByCode);
	TestEqual(TEXT("Off: the final flush's OnRebuilt, then OnResolvedTreeRemoving once"), Seen, FString(TEXT("CUUR")));
	TestTrue(TEXT("Off: OnResolvedTreeRemoving gave the editor world"), RemovingWorld == EditorWorld);
	TestTrue(TEXT("Off: OnResolvedTreeRemoving gave the same tree"), RemovingTree == Tree);
	TestNull(TEXT("Off: no world metadata, so no tree, again"), UEntityWorldMetaData::Get(EditorWorld));
	TestFalse(TEXT("Off: the removed world metadata gives no tree"), TreeOwner->HasResolvedTree());
	FTSTicker::GetCoreTicker().Tick(0.0f);
	TestEqual(TEXT("After the next tick: no other event"), Seen, FString(TEXT("CUUR")));
	return true;
}

/**
 * The world transform of a node Unavailable by its own issues lists its ancestors' issues too, as a node Unavailable for any other reason
 * does; a node with no transform of its own (NotPresent) lists its own issues only. The walk the tree is checked against gives the same
 * results.
 *
 * The store, composed: a map's entity A and its child A.B, each with an empty saved record (no transform component). A is then flagged
 * StaleRecord and A.B BaseUnavailable: A's world transform is NotPresent with StaleRecord alone, A.B's is Unavailable with BaseUnavailable
 * and A's StaleRecord.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeUnavailableWorldTransformIssuesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.WorldTransformUnavailableByOwnIssuesListsAncestors", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeUnavailableWorldTransformIssuesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Read;
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	static const TCHAR* const MapPackage = TEXT("/Temp/EntityMetaDataWorldTransformIssues");
	static const TCHAR* const IssuesAPath = TEXT("/Temp/EntityMetaDataWorldTransformIssues.EntityMetaDataWorldTransformIssues:PersistentLevel.LevelEntity.A");
	static const TCHAR* const IssuesBPath = TEXT("/Temp/EntityMetaDataWorldTransformIssues.EntityMetaDataWorldTransformIssues:PersistentLevel.LevelEntity.A.B");

	// Flagged StaleRecord and BaseUnavailable, A and A.B are each reported not usable
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	const UE::EntityMetaData::Tests::Utils::FScopedMetaDataEnabled MetaDataEnabled;
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The class metadata, which compose needs", ClassMetaData);
	FEntityMetaDataStore Store;
	FPackageContents Contents;
	Contents.PackageName = FName(MapPackage);
	for (const TCHAR* Path : { IssuesAPath, IssuesBPath })
	{
		FPackageEntity& Entity = Contents.Entities.AddDefaulted_GetRef();
		Entity.Path = FSoftObjectPath(Path);
		Entity.Metadata.AddDefaulted_GetRef().Value = FInstancedStruct::Make(FEntityMetaDataSavedRecord());
	}
	Store.ApplyPackage(Contents);
	Compose::ComposeDirtyEntities(ClassMetaData, Store);
	const FEntityMetaDataId A = Store.FindEntity(FSoftObjectPath(IssuesAPath));
	const FEntityMetaDataId B = Store.FindEntity(FSoftObjectPath(IssuesBPath));
	UTEST_TRUE("A and A.B are in the store, A.B under A", A.IsSet() && B.IsSet() && Store.GetParent(B) == A);
	Store.AddEntityIssue(A, EIssue::StaleRecord);
	Store.AddEntityIssue(B, EIssue::BaseUnavailable);

	const TUniquePtr<FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	const FResolvedEntityId ANode = Tree->FindByStoreEntity(A);
	const FResolvedEntityId BNode = Tree->FindByStoreEntity(B);
	UTEST_TRUE("A and A.B are nodes", ANode.IsSet() && BNode.IsSet());
	const TResolvedEntityValue<FTransform>& AWorld = Tree->Get<FWorldTransformProvider>(ANode);
	TestTrue(*FString::Printf(TEXT("A, no transform of its own: NotPresent with its own issues only (%s (%s))"), Read::LexToString(AWorld.Status), *UE::EntityMetaData::LexToString(AWorld.Issues)), AWorld.Status == EReadStatus::NotPresent && EnumHasAnyFlags(AWorld.Issues, EIssue::StaleRecord) && !EnumHasAnyFlags(AWorld.Issues, EIssue::BaseUnavailable));
	const TResolvedEntityValue<FTransform>& BWorld = Tree->Get<FWorldTransformProvider>(BNode);
	TestTrue(*FString::Printf(TEXT("A.B, Unavailable by its own issues, lists A's issue too (%s (%s))"), Read::LexToString(BWorld.Status), *UE::EntityMetaData::LexToString(BWorld.Issues)), BWorld.Status == EReadStatus::Unavailable && EnumHasAllFlags(BWorld.Issues, EIssue::BaseUnavailable | EIssue::StaleRecord));
	CheckTreeMatchesWalk(*this, *Tree, TEXT("Unavailable by its own issues"));
	return true;
}

/**
 * A provider type declared in an anonymous namespace is refused with an ensure: two such types of the same name in different files have the
 * same type name, so the check of a taken name would not tell them apart. It gets no index, is not listed, reads Unavailable and has no cache
 * in the tree.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataResolvedTreeProviderInAnonymousNamespaceTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".ResolvedTree.ProviderInAnonymousNamespaceRefused", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataResolvedTreeProviderInAnonymousNamespaceTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::ResolvedTree;
	FHarness Harness;
	Harness.Apply(MakeWorld(1.0));
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Harness.Tree);
	const FResolvedEntityId B = Harness.Find(BPath);
	UTEST_TRUE("B is a node", B.IsSet());
	AddInfo(FString::Printf(TEXT("The provider's type name: '%s'"), GetGeneratedTypeName<FAnonymousNamespaceTestProvider>()));
	int32 AnonymousIndex = 0;
	{
		UE::EntityMetaData::Tests::FExpectedEnsureScope ExpectedEnsure(*this, TEXT("declared in an anonymous namespace"));
		AnonymousIndex = Read::Private::GetProviderIndex<FAnonymousNamespaceTestProvider>();
	}
	UTEST_EQUAL("A provider type in an anonymous namespace: refused", AnonymousIndex, INDEX_NONE);
	TestTrue(TEXT("Refused: reads Unavailable"), Harness.Tree.Get<FAnonymousNamespaceTestProvider>(B).Status == EReadStatus::Unavailable);
	TestFalse(TEXT("Refused: no cache"), UE::EntityMetaData::Read::FResolvedEntityTreeTestAccess::HasProviderCache<FAnonymousNamespaceTestProvider>(Harness.Tree));
	TestNull(TEXT("Refused: nothing cached"), Harness.Tree.FindCached<FAnonymousNamespaceTestProvider>(B));
	int32 NumNamed = 0;
	UE::EntityMetaData::Read::FResolvedEntityTree::ForEachRegisteredProvider([&NumNamed](const FResolvedEntityProviderInfo& Info)
	{
		NumNamed += Info.Name == FName(TEXT("AnonymousNamespaceTest")) ? 1 : 0;
	});
	TestEqual(TEXT("Refused: not listed"), NumNamed, 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
