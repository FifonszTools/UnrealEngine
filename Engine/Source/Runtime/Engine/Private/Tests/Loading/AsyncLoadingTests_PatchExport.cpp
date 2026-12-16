// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/Loading/AsyncLoadingTests_Shared.h"
#include "Containers/Array.h"
#include "Misc/AutomationTest.h"
#include "Templates/Tuple.h"
#include "UObject/LinkerLoad.h"
#include "UObject/ObjectResource.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::LoadingTests::PatchExport
{
	const TCHAR* const ChildAName = TEXT("ChildA");
	const TCHAR* const ChildBName = TEXT("ChildB");
	const TCHAR* const ChildCName = TEXT("ChildC");
	const TCHAR* const GrandchildA1Name = TEXT("GrandchildA1");
	const TCHAR* const GrandchildA2Name = TEXT("GrandchildA2");
	const TCHAR* const GrandchildB1Name = TEXT("GrandchildB1");
	const TCHAR* const LeafName = TEXT("Leaf");

	/** The objects of package 1, in the outer chains the export table records. */
	struct FLoadedTree
	{
		FLinkerLoad* Linker = nullptr;
		UAsyncLoadingTests_Shared* Root = nullptr;
		UAsyncLoadingTests_Shared* ChildA = nullptr;
		UAsyncLoadingTests_Shared* ChildB = nullptr;
		UAsyncLoadingTests_Shared* GrandchildA1 = nullptr;
		UAsyncLoadingTests_Shared* GrandchildA2 = nullptr;
		UAsyncLoadingTests_Shared* GrandchildB1 = nullptr;
		UAsyncLoadingTests_Shared* Leaf = nullptr;

		int32 RootIndex = INDEX_NONE;
		int32 ChildAIndex = INDEX_NONE;
		int32 ChildBIndex = INDEX_NONE;
		int32 GrandchildA1Index = INDEX_NONE;
		int32 GrandchildA2Index = INDEX_NONE;
		int32 GrandchildB1Index = INDEX_NONE;
		int32 LeafIndex = INDEX_NONE;
	};

	/**
	 * Root owns ChildA (GrandchildA1, GrandchildA2) and ChildB (GrandchildB1).
	 * Leaf is a second top level object with no children.
	 */
	void CreateTree(FLoadingTestsScope& Scope)
	{
		UAsyncLoadingTests_Shared* ChildA = NewObject<UAsyncLoadingTests_Shared>(Scope.Object1, ChildAName);
		UAsyncLoadingTests_Shared* ChildB = NewObject<UAsyncLoadingTests_Shared>(Scope.Object1, ChildBName);
		Scope.Object1->HardReference = ChildA;
		Scope.Object1->HardReference2 = ChildB;
		ChildA->HardReference = NewObject<UAsyncLoadingTests_Shared>(ChildA, GrandchildA1Name);
		ChildA->HardReference2 = NewObject<UAsyncLoadingTests_Shared>(ChildA, GrandchildA2Name);
		ChildB->HardReference = NewObject<UAsyncLoadingTests_Shared>(ChildB, GrandchildB1Name);
		ChildB->HardReference2 = NewObject<UAsyncLoadingTests_Shared>(Scope.Package1, LeafName, RF_Public);
	}

	bool LoadTree(FAutomationTestBase& Test, FLoadedTree& OutTree)
	{
		LoadPackage(nullptr, FLoadingTestsScope::PackagePath1, LOAD_None);

		OutTree.Root = FindObject<UAsyncLoadingTests_Shared>(nullptr, FLoadingTestsScope::ObjectPath1);
		if (!Test.TestNotNull(TEXT("The root object should have been loaded"), OutTree.Root))
		{
			return false;
		}

		OutTree.ChildA = Cast<UAsyncLoadingTests_Shared>(OutTree.Root->HardReference);
		OutTree.ChildB = Cast<UAsyncLoadingTests_Shared>(OutTree.Root->HardReference2);
		if (!Test.TestNotNull(TEXT("ChildA should have been loaded"), OutTree.ChildA) ||
			!Test.TestNotNull(TEXT("ChildB should have been loaded"), OutTree.ChildB))
		{
			return false;
		}

		OutTree.GrandchildA1 = Cast<UAsyncLoadingTests_Shared>(OutTree.ChildA->HardReference);
		OutTree.GrandchildA2 = Cast<UAsyncLoadingTests_Shared>(OutTree.ChildA->HardReference2);
		OutTree.GrandchildB1 = Cast<UAsyncLoadingTests_Shared>(OutTree.ChildB->HardReference);
		OutTree.Leaf = Cast<UAsyncLoadingTests_Shared>(OutTree.ChildB->HardReference2);
		if (!Test.TestNotNull(TEXT("GrandchildA1 should have been loaded"), OutTree.GrandchildA1) ||
			!Test.TestNotNull(TEXT("GrandchildA2 should have been loaded"), OutTree.GrandchildA2) ||
			!Test.TestNotNull(TEXT("GrandchildB1 should have been loaded"), OutTree.GrandchildB1) ||
			!Test.TestNotNull(TEXT("Leaf should have been loaded"), OutTree.Leaf))
		{
			return false;
		}

		OutTree.Linker = OutTree.Root->GetLinker();
		if (!Test.TestNotNull(TEXT("The loaded objects should still have their linker"), OutTree.Linker))
		{
			return false;
		}

		OutTree.RootIndex = OutTree.Root->GetLinkerIndex();
		OutTree.ChildAIndex = OutTree.ChildA->GetLinkerIndex();
		OutTree.ChildBIndex = OutTree.ChildB->GetLinkerIndex();
		OutTree.GrandchildA1Index = OutTree.GrandchildA1->GetLinkerIndex();
		OutTree.GrandchildA2Index = OutTree.GrandchildA2->GetLinkerIndex();
		OutTree.GrandchildB1Index = OutTree.GrandchildB1->GetLinkerIndex();
		OutTree.LeafIndex = OutTree.Leaf->GetLinkerIndex();

		for (const int32 ExportIndex : { OutTree.RootIndex, OutTree.ChildAIndex, OutTree.ChildBIndex, OutTree.GrandchildA1Index,
			OutTree.GrandchildA2Index, OutTree.GrandchildB1Index, OutTree.LeafIndex })
		{
			if (!Test.TestTrue(TEXT("Every loaded object should be an export of the linker"), OutTree.Linker->ExportMap.IsValidIndex(ExportIndex)))
			{
				return false;
			}
		}
		return true;
	}

	/** The replacement keeps ChildA and GrandchildA1, drops GrandchildA2 and all of ChildB, and adds ChildC, which has no export. */
	struct FReplacementTree
	{
		UAsyncLoadingTests_Shared* Root = nullptr;
		UAsyncLoadingTests_Shared* ChildA = nullptr;
		UAsyncLoadingTests_Shared* ChildC = nullptr;
		UAsyncLoadingTests_Shared* GrandchildA1 = nullptr;

		FReplacementTree()
		{
			Root = NewObject<UAsyncLoadingTests_Shared>(GetTransientPackage());
			ChildA = NewObject<UAsyncLoadingTests_Shared>(Root, ChildAName);
			ChildC = NewObject<UAsyncLoadingTests_Shared>(Root, ChildCName);
			GrandchildA1 = NewObject<UAsyncLoadingTests_Shared>(ChildA, GrandchildA1Name);
		}

		~FReplacementTree()
		{
			// Patching copies the flags of the replaced object, and the replaced root is standalone
			Root->ClearFlags(RF_Standalone);
		}
	};

	void TestPatched(FAutomationTestBase& Test, const TCHAR* What, const FLinkerLoad* Linker, int32 ExportIndex, const UObject* OldObject, const UObject* NewObject)
	{
		Test.TestTrue(FString::Printf(TEXT("The export of %s should hold the replacement"), What), Linker->ExportMap[ExportIndex].Object == NewObject);
		Test.TestTrue(FString::Printf(TEXT("The replacement of %s should have the linker"), What), NewObject->GetLinker() == Linker);
		Test.TestEqual(FString::Printf(TEXT("The replacement of %s should have the export index"), What), NewObject->GetLinkerIndex(), ExportIndex);
		Test.TestNull(FString::Printf(TEXT("The replaced %s should have been detached from the linker"), What), OldObject->GetLinker());
	}

	void TestInvalidated(FAutomationTestBase& Test, const TCHAR* What, const FLinkerLoad* Linker, int32 ExportIndex, const UObject* OldObject)
	{
		Test.TestTrue(FString::Printf(TEXT("The export of %s should have been invalidated"), What), Linker->ExportMap[ExportIndex].bExportLoadFailed);
		Test.TestTrue(FString::Printf(TEXT("The export of %s should still hold the old object"), What), Linker->ExportMap[ExportIndex].Object == OldObject);
	}

	void TestUntouched(FAutomationTestBase& Test, const TCHAR* What, const FLinkerLoad* Linker, int32 ExportIndex, const UObject* OldObject)
	{
		Test.TestFalse(FString::Printf(TEXT("The export of %s should not have been invalidated"), What), Linker->ExportMap[ExportIndex].bExportLoadFailed);
		Test.TestTrue(FString::Printf(TEXT("The export of %s should still hold the old object"), What), Linker->ExportMap[ExportIndex].Object == OldObject);
		Test.TestTrue(FString::Printf(TEXT("%s should still have the linker"), What), OldObject->GetLinker() == Linker);
	}

	void TestReplacementTreePatched(FAutomationTestBase& Test, const FLoadedTree& Tree, const FReplacementTree& Replacement)
	{
		TestPatched(Test, TEXT("Root"), Tree.Linker, Tree.RootIndex, Tree.Root, Replacement.Root);
		TestPatched(Test, TEXT("ChildA"), Tree.Linker, Tree.ChildAIndex, Tree.ChildA, Replacement.ChildA);
		TestPatched(Test, TEXT("GrandchildA1"), Tree.Linker, Tree.GrandchildA1Index, Tree.GrandchildA1, Replacement.GrandchildA1);
		TestInvalidated(Test, TEXT("GrandchildA2"), Tree.Linker, Tree.GrandchildA2Index, Tree.GrandchildA2);
		TestInvalidated(Test, TEXT("ChildB"), Tree.Linker, Tree.ChildBIndex, Tree.ChildB);
		TestInvalidated(Test, TEXT("GrandchildB1"), Tree.Linker, Tree.GrandchildB1Index, Tree.GrandchildB1);
		TestUntouched(Test, TEXT("Leaf"), Tree.Linker, Tree.LeafIndex, Tree.Leaf);
		Test.TestNull(TEXT("A new child with no matching export should not get a linker"), Replacement.ChildC->GetLinker());
	}
}

/**
 * Patching a new object into an export also patches the child exports that the new object has a child of the same name for,
 * at every depth, and invalidates the child exports it has none for, with everything below them.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLoadingTests_PatchExport_NestedChildren, TEXT("System.Engine.Loading.PatchExport.NestedChildren"), EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FLoadingTests_PatchExport_NestedChildren::RunTest(const FString& Parameters)
{
	using namespace UE::LoadingTests::PatchExport;

	FLoadingTestsScope LoadingTestScope(this, &CreateTree);

	FLoadedTree Tree;
	if (!LoadTree(*this, Tree))
	{
		return false;
	}

	FReplacementTree Replacement;
	Tree.Linker->PRIVATE_PatchNewObjectIntoExport(Tree.RootIndex, Replacement.Root);

	TestReplacementTreePatched(*this, Tree, Replacement);
	return true;
}

/**
 * An export with no child exports is patched on its own.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLoadingTests_PatchExport_Leaf, TEXT("System.Engine.Loading.PatchExport.Leaf"), EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FLoadingTests_PatchExport_Leaf::RunTest(const FString& Parameters)
{
	using namespace UE::LoadingTests::PatchExport;

	FLoadingTestsScope LoadingTestScope(this, &CreateTree);

	FLoadedTree Tree;
	if (!LoadTree(*this, Tree))
	{
		return false;
	}

	UAsyncLoadingTests_Shared* NewLeaf = NewObject<UAsyncLoadingTests_Shared>(GetTransientPackage());
	// A child the leaf export has no child export for
	UAsyncLoadingTests_Shared* NewLeafChild = NewObject<UAsyncLoadingTests_Shared>(NewLeaf, ChildAName);
	FLinkerLoad::PRIVATE_PatchNewObjectIntoExport(Tree.Leaf, NewLeaf);

	TestPatched(*this, TEXT("Leaf"), Tree.Linker, Tree.LeafIndex, Tree.Leaf, NewLeaf);
	TestNull(TEXT("A new child with no matching export should not get a linker"), NewLeafChild->GetLinker());
	TestUntouched(*this, TEXT("Root"), Tree.Linker, Tree.RootIndex, Tree.Root);
	TestUntouched(*this, TEXT("ChildA"), Tree.Linker, Tree.ChildAIndex, Tree.ChildA);
	TestUntouched(*this, TEXT("GrandchildA1"), Tree.Linker, Tree.GrandchildA1Index, Tree.GrandchildA1);
	TestUntouched(*this, TEXT("GrandchildA2"), Tree.Linker, Tree.GrandchildA2Index, Tree.GrandchildA2);
	TestUntouched(*this, TEXT("ChildB"), Tree.Linker, Tree.ChildBIndex, Tree.ChildB);
	TestUntouched(*this, TEXT("GrandchildB1"), Tree.Linker, Tree.GrandchildB1Index, Tree.GrandchildB1);
	return true;
}

/**
 * The batch entry point gives the same result as patching the objects one at a time.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLoadingTests_PatchExport_Batch, TEXT("System.Engine.Loading.PatchExport.Batch"), EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FLoadingTests_PatchExport_Batch::RunTest(const FString& Parameters)
{
	using namespace UE::LoadingTests::PatchExport;

	FLoadingTestsScope LoadingTestScope(this, &CreateTree);

	FLoadedTree Tree;
	if (!LoadTree(*this, Tree))
	{
		return false;
	}

	FReplacementTree Replacement;
	UAsyncLoadingTests_Shared* NewLeaf = NewObject<UAsyncLoadingTests_Shared>(GetTransientPackage());
	const TArray<TPair<UObject*, UObject*>> Replacements =
	{
		TPair<UObject*, UObject*>(Tree.Leaf, NewLeaf),
		TPair<UObject*, UObject*>(Tree.Root, Replacement.Root),
	};
	FLinkerLoad::PRIVATE_PatchNewObjectsIntoExports(Replacements);

	TestPatched(*this, TEXT("Root"), Tree.Linker, Tree.RootIndex, Tree.Root, Replacement.Root);
	TestPatched(*this, TEXT("ChildA"), Tree.Linker, Tree.ChildAIndex, Tree.ChildA, Replacement.ChildA);
	TestPatched(*this, TEXT("GrandchildA1"), Tree.Linker, Tree.GrandchildA1Index, Tree.GrandchildA1, Replacement.GrandchildA1);
	TestInvalidated(*this, TEXT("GrandchildA2"), Tree.Linker, Tree.GrandchildA2Index, Tree.GrandchildA2);
	TestInvalidated(*this, TEXT("ChildB"), Tree.Linker, Tree.ChildBIndex, Tree.ChildB);
	TestInvalidated(*this, TEXT("GrandchildB1"), Tree.Linker, Tree.GrandchildB1Index, Tree.GrandchildB1);
	TestPatched(*this, TEXT("Leaf"), Tree.Linker, Tree.LeafIndex, Tree.Leaf, NewLeaf);
	return true;
}

/**
 * Invalidating an export invalidates every export below it and leaves the rest of the table alone.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLoadingTests_PatchExport_InvalidateNestedChildren, TEXT("System.Engine.Loading.PatchExport.InvalidateNestedChildren"), EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FLoadingTests_PatchExport_InvalidateNestedChildren::RunTest(const FString& Parameters)
{
	using namespace UE::LoadingTests::PatchExport;

	FLoadingTestsScope LoadingTestScope(this, &CreateTree);

	FLoadedTree Tree;
	if (!LoadTree(*this, Tree))
	{
		return false;
	}

	FLinkerLoad::InvalidateExport(Tree.ChildA);

	TestInvalidated(*this, TEXT("ChildA"), Tree.Linker, Tree.ChildAIndex, Tree.ChildA);
	TestInvalidated(*this, TEXT("GrandchildA1"), Tree.Linker, Tree.GrandchildA1Index, Tree.GrandchildA1);
	TestInvalidated(*this, TEXT("GrandchildA2"), Tree.Linker, Tree.GrandchildA2Index, Tree.GrandchildA2);
	TestUntouched(*this, TEXT("Root"), Tree.Linker, Tree.RootIndex, Tree.Root);
	TestUntouched(*this, TEXT("ChildB"), Tree.Linker, Tree.ChildBIndex, Tree.ChildB);
	TestUntouched(*this, TEXT("GrandchildB1"), Tree.Linker, Tree.GrandchildB1Index, Tree.GrandchildB1);
	TestUntouched(*this, TEXT("Leaf"), Tree.Linker, Tree.LeafIndex, Tree.Leaf);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
