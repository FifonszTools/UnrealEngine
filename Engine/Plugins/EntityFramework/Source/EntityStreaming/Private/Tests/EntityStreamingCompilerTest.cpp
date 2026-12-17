// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

#include "Algo/Reverse.h"
#include "Compiler/GraphCompiler.h"
#include "Compiler/ProcLHGrid.h"
#include "Compiler/ProcMergeAssets.h"
#include "StreamingComponent.h"

#define TEST_NAME_ROOT "System.Engine.EntityStreaming"

/**
 * Test access helper for FGraphCompiler.
 * Feeds synthetic entity descriptors to the compiler front end instead of entities loaded from a world, then runs the
 * same processors and validations as FGraphCompiler::Compile.
 * Declared at global scope to match the friend declaration in GraphCompiler.h.
 */
struct FGraphCompilerTestAccess
{
	using FEntityDesc = FGraphCompiler::FEntityDesc;

	static bool Compile(TArray<FEntityDesc> InEntityDescs, const TArray<FGraphCompiler::IProcessor*>& InProcessors, FGraphCompiler::FCompiledGraphTree& OutIGT)
	{
		FGraphCompiler Compiler(FTopLevelAssetPath(TEXT("/Game/CompilerTest/Map.Map")), { .Type = EStreamingGenerationType::PlayInEditor, .Processors = InProcessors });

		FGraphCompiler::FFrontEnd FrontEnd;
		FrontEnd.ParseEntityDescs(MoveTemp(InEntityDescs));
		Compiler.IGT = FrontEnd.GetIntermediateGraphTree();

		const bool bResult = Compiler.ProcessIntermediateGraphTree();
		OutIGT = Compiler.GetCompiledGraphTree();
		return bResult;
	}
};

namespace EntityStreamingCompilerTests
{

using FIGT = FGraphCompiler::FCompiledGraphTree;
using FCellNode = FGraphCompiler::FCompiledCellNode;
using FEntityDesc = FGraphCompilerTestAccess::FEntityDesc;

static const TCHAR* TestPackage = TEXT("/Game/CompilerTest/Map");
static const TCHAR* TestLevelPath = TEXT("/Game/CompilerTest/Map.Map:PersistentLevel");

/**
 * Builds a synthetic entity hierarchy as the front end would gather it from a level. Entities are identified by their
 * path below the level, e.g. "Root.A.B". Every entity has a 100 cm local box around its pivot unless told otherwise.
 * Entities without a streaming policy or distance inherit them from their parent; a container without any falls back
 * to Spatial / Discrete / 3200.
 */
class FTestEntityTree
{
public:
	int32 AddContainer(const TCHAR* InName)
	{
		return AddEntity(INDEX_NONE, InName, FVector::ZeroVector);
	}

	int32 AddEntity(int32 InParentIndex, const TCHAR* InName, const FVector& InLocalLocation)
	{
		const FString ParentPath = (InParentIndex == INDEX_NONE) ? FString(TestLevelPath) : Descs[InParentIndex].EntityPath.ToString();
		const int32 Index = Descs.AddDefaulted();

		FEntityDesc& Desc = Descs[Index];
		Desc.EntityPackage = TestPackage;
		Desc.EntityPath = FSoftObjectPath(ParentPath + TEXT(".") + InName);
		Desc.ParentDescIndex = InParentIndex;
		Desc.LocalTransform = FTransform(InLocalLocation);
		Desc.LocalBounds = FBox(FVector(-50.0), FVector(50.0));

		if (InParentIndex != INDEX_NONE)
		{
			Descs[InParentIndex].ChildDescIndices.Add(Index);
		}

		return Index;
	}

	FTestEntityTree& Policy(int32 InIndex, EEntityStreamingPolicy InPolicy)
	{
		Descs[InIndex].EntityStreamingPolicy = InPolicy;
		return *this;
	}

	FTestEntityTree& Children(int32 InIndex, EChildrenStreamingPolicy InPolicy)
	{
		Descs[InIndex].ChildrenStreamingPolicy = InPolicy;
		return *this;
	}

	FTestEntityTree& Distance(int32 InIndex, double InStreamingDistance)
	{
		Descs[InIndex].StreamingDistance = InStreamingDistance;
		return *this;
	}

	FTestEntityTree& Asset(int32 InIndex, const TCHAR* InAssetName)
	{
		Descs[InIndex].Assets.Add(FTopLevelAssetPath(FString::Printf(TEXT("/Game/CompilerTest/%s.%s"), InAssetName, InAssetName)));
		return *this;
	}

	FTestEntityTree& Bounds(int32 InIndex, const FBox& InLocalBounds)
	{
		Descs[InIndex].LocalBounds = InLocalBounds;
		return *this;
	}

	/** An entity without self bounds (no mesh), as the front end gathers it when GetSelfLocalBounds is invalid. */
	FTestEntityTree& NoBounds(int32 InIndex)
	{
		Descs[InIndex].LocalBounds.Reset();
		return *this;
	}

	FTestEntityTree& Transform(int32 InIndex, const FTransform& InLocalTransform)
	{
		Descs[InIndex].LocalTransform = InLocalTransform;
		return *this;
	}

	/** Reverses the order of the children of an entity, as if the front end had enumerated them the other way. */
	FTestEntityTree& ReverseChildren(int32 InIndex)
	{
		Algo::Reverse(Descs[InIndex].ChildDescIndices);
		return *this;
	}

	/**
	 * Returns the same hierarchy with the descriptors stored in reverse order. Parent and child indices are remapped and
	 * every entity keeps its children in the same order, so only the storage order differs.
	 */
	FTestEntityTree ReversedStorage() const
	{
		const int32 Num = Descs.Num();
		FTestEntityTree Result;
		Result.Descs.SetNum(Num);
		for (int32 Index = 0; Index < Num; Index++)
		{
			FEntityDesc Desc = Descs[Index];
			if (Desc.ParentDescIndex != INDEX_NONE)
			{
				Desc.ParentDescIndex = Num - 1 - Desc.ParentDescIndex;
			}
			for (int32& ChildDescIndex : Desc.ChildDescIndices)
			{
				ChildDescIndex = Num - 1 - ChildDescIndex;
			}
			Result.Descs[Num - 1 - Index] = MoveTemp(Desc);
		}
		return Result;
	}

	FTestEntityTree& Rename(int32 InIndex, const TCHAR* InNewName)
	{
		FString Path = Descs[InIndex].EntityPath.ToString();
		int32 DotIndex;
		verify(Path.FindLastChar(TEXT('.'), DotIndex));
		Descs[InIndex].EntityPath = FSoftObjectPath(Path.Left(DotIndex + 1) + InNewName);
		return *this;
	}

	TArray<FEntityDesc> Descs;
};

static FTopLevelAssetPath TestAsset(const TCHAR* InAssetName)
{
	return FTopLevelAssetPath(FString::Printf(TEXT("/Game/CompilerTest/%s.%s"), InAssetName, InAssetName));
}

static FString GetEntityId(const FSoftObjectPath& InEntityPath)
{
	FString SubPath = InEntityPath.GetSubPathString();
	SubPath.RemoveFromStart(TEXT("PersistentLevel."));
	return SubPath;
}

static FString GetEntityId(const FCellNode::FEntity& InEntity)
{
	return GetEntityId(InEntity.Path);
}

/** The Guid the front end gives to the node of the given entity, e.g. "Root.A". */
static FGuid GetEntityGuid(const TCHAR* InEntityId)
{
	return FGuid::NewDeterministicGuid(FString(TEXT("PersistentLevel.")) + InEntityId);
}

/** Expected Guid of a cell with the given root entity ids: deterministic Guids sorted and folded with FGuid::CombineValid. */
static FGuid GetCombinedEntityGuids(std::initializer_list<const TCHAR*> InEntityIds)
{
	TArray<FGuid> Guids;
	Guids.Reserve(InEntityIds.size());
	for (const TCHAR* EntityId : InEntityIds)
	{
		Guids.Add(GetEntityGuid(EntityId));
	}
	Guids.Sort();

	FGuid Combined;
	for (const FGuid& Guid : Guids)
	{
		Combined = FGuid::CombineValid(Combined, Guid);
	}
	return Combined;
}

/** Sorted, comma separated names of the given assets, duplicates included, e.g. "Shared,Shared". */
static FString GetAssetNames(const TArray<FTopLevelAssetPath>& InAssets)
{
	TArray<FString> Names;
	for (const FTopLevelAssetPath& Asset : InAssets)
	{
		Names.Add(Asset.GetAssetName().ToString());
	}
	Names.Sort();
	return FString::Join(Names, TEXT(","));
}

/** Sorted, comma separated ids of the given entities, e.g. "Root.A,Root.B". */
static FString GetEntityIds(const TArray<FCellNode::FEntity>& InEntities)
{
	TArray<FString> Ids;
	for (const FCellNode::FEntity& Entity : InEntities)
	{
		Ids.Add(GetEntityId(Entity));
	}
	Ids.Sort();
	return FString::Join(Ids, TEXT(","));
}

/** A cell is named after its root entities, joined by '+'. */
static FString GetCellName(const FIGT& InIGT, int32 InCellIndex)
{
	return GetEntityIds(InIGT[InCellIndex].Entities).Replace(TEXT(","), TEXT("+"));
}

/** Sorted, comma separated names of the given cells. */
static FString GetCellNames(const FIGT& InIGT, const TArray<int32>& InCellIndices)
{
	TArray<FString> Names;
	for (int32 CellIndex : InCellIndices)
	{
		Names.Add(GetCellName(InIGT, CellIndex));
	}
	Names.Sort();
	return FString::Join(Names, TEXT(","));
}

/** Index of the cell that has the given entity as a root entity, INDEX_NONE if none. */
static int32 FindCell(const FIGT& InIGT, const FString& InEntityId)
{
	for (int32 CellIndex = 0; CellIndex < InIGT.Num(); CellIndex++)
	{
		for (const FCellNode::FEntity& Entity : InIGT[CellIndex].Entities)
		{
			if (GetEntityId(Entity) == InEntityId)
			{
				return CellIndex;
			}
		}
	}
	return INDEX_NONE;
}

static bool CompileTree(FAutomationTestBase& InTest, const FTestEntityTree& InTree, const TArray<FGraphCompiler::IProcessor*>& InProcessors, FIGT& OutIGT)
{
	const bool bResult = FGraphCompilerTestAccess::Compile(InTree.Descs, InProcessors, OutIGT);
	InTest.TestTrue(TEXT("Compile succeeds"), bResult);
	return bResult;
}

/** Index of the inner entity with the given id in the cell, INDEX_NONE if none. */
static int32 FindInnerEntity(const FCellNode& InCell, const FString& InEntityId)
{
	return InCell.InnerEntities.IndexOfByPredicate([&InEntityId](const FCellNode::FEntity& Entity) { return GetEntityId(Entity) == InEntityId; });
}

/**
 * One line per cell with everything the compiler outputs for it. Cells are referred to by name, not by index, so the
 * lines of two graphs can be compared whatever the order of their cells.
 */
static TArray<FString> DescribeGraph(const FIGT& InIGT)
{
	TArray<FString> Lines;
	for (int32 CellIndex = 0; CellIndex < InIGT.Num(); CellIndex++)
	{
		const FCellNode& Cell = InIGT[CellIndex];
		Lines.Add(FString::Printf(TEXT("%s | inner: %s | guid: %s | spatial: %d | distance: %.1f | bounds: %s | assets: %s | prerequisites: %s | dependents: %s"),
			*GetCellName(InIGT, CellIndex),
			*GetEntityIds(Cell.InnerEntities),
			*Cell.Guid.ToString(),
			Cell.bIsSpatial ? 1 : 0,
			Cell.StreamingDistance,
			*Cell.Bounds.ToString(),
			*GetAssetNames(Cell.Assets),
			*GetCellNames(InIGT, Cell.Prerequisites),
			*GetCellNames(InIGT, Cell.Dependents)));
	}
	return Lines;
}

/**
 * Properties every compiled graph must have, whatever the hierarchy. FGraphCompiler only asserts the graph structure;
 * it does not check that no entity was lost or duplicated, which is what a wrong traversal or packing would cause.
 *  - Every input entity is in exactly one cell, as a root or an inner entity.
 *  - Every cell has at least one root entity and a valid Guid, and no two cells share a Guid.
 *  - Dependents and Prerequisites mirror each other, and a cell's bounds contain the bounds of its dependents.
 */
static void TestGraphInvariants(FAutomationTestBase& InTest, const FTestEntityTree& InTree, const FIGT& InIGT)
{
	TMap<FString, int32> EntityCounts;
	TSet<FGuid> Guids;
	for (int32 CellIndex = 0; CellIndex < InIGT.Num(); CellIndex++)
	{
		const FCellNode& Cell = InIGT[CellIndex];
		const FString CellName = GetCellName(InIGT, CellIndex);

		for (const TArray<FCellNode::FEntity>* Entities : { &Cell.Entities, &Cell.InnerEntities })
		{
			for (const FCellNode::FEntity& Entity : *Entities)
			{
				EntityCounts.FindOrAdd(GetEntityId(Entity))++;
			}
		}

		InTest.TestTrue(FString::Printf(TEXT("Cell %d has a root entity"), CellIndex), Cell.Entities.Num() > 0);
		InTest.TestTrue(FString::Printf(TEXT("Cell %s has a valid Guid"), *CellName), Cell.Guid.IsValid());

		bool bGuidAlreadyUsed = false;
		Guids.Add(Cell.Guid, &bGuidAlreadyUsed);
		InTest.TestFalse(FString::Printf(TEXT("Cell %s shares its Guid with another cell"), *CellName), bGuidAlreadyUsed);

		for (int32 DependentIndex : Cell.Dependents)
		{
			if (InTest.TestTrue(FString::Printf(TEXT("Cell %s dependent index is valid"), *CellName), InIGT.IsValidIndex(DependentIndex)))
			{
				InTest.TestTrue(FString::Printf(TEXT("Cell %s is a prerequisite of its dependent %s"), *CellName, *GetCellName(InIGT, DependentIndex)), InIGT[DependentIndex].Prerequisites.Contains(CellIndex));
				InTest.TestTrue(FString::Printf(TEXT("Cell %s bounds contain the bounds of its dependent %s"), *CellName, *GetCellName(InIGT, DependentIndex)), Cell.Bounds.IsInsideOrOn(InIGT[DependentIndex].Bounds));
			}
		}

		for (int32 PrerequisiteIndex : Cell.Prerequisites)
		{
			if (InTest.TestTrue(FString::Printf(TEXT("Cell %s prerequisite index is valid"), *CellName), InIGT.IsValidIndex(PrerequisiteIndex)))
			{
				InTest.TestTrue(FString::Printf(TEXT("Cell %s is a dependent of its prerequisite %s"), *CellName, *GetCellName(InIGT, PrerequisiteIndex)), InIGT[PrerequisiteIndex].Dependents.Contains(CellIndex));
			}
		}
	}

	for (const FEntityDesc& Desc : InTree.Descs)
	{
		const FString EntityId = GetEntityId(Desc.EntityPath);
		InTest.TestEqual(FString::Printf(TEXT("Number of cells holding %s"), *EntityId), EntityCounts.FindRef(EntityId), 1);
	}
	InTest.TestEqual(TEXT("No cell holds an entity that is not in the input"), EntityCounts.Num(), InTree.Descs.Num());
}

/**
 * Front end, Discrete children: under a Discrete parent, every Spatial child gets its own node that depends on the
 * parent's node and inherits its streaming distance. The container itself is a non-spatial root node holding only
 * the container entity, and every node's bounds include the bounds of its dependents.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerDiscreteSpatialChildrenGetOwnNodesTest, TEST_NAME_ROOT ".Compiler.Hierarchy.DiscreteSpatialChildrenGetOwnNodes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerDiscreteSpatialChildrenGetOwnNodesTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	Tree.Policy(Root, EEntityStreamingPolicy::Spatial).Children(Root, EChildrenStreamingPolicy::Discrete).Distance(Root, 3200.0);
	Tree.AddEntity(Root, TEXT("A"), FVector(0.0, 0.0, 0.0));
	Tree.AddEntity(Root, TEXT("B"), FVector(1000000.0, 0.0, 0.0));	// 10 km
	Tree.AddEntity(Root, TEXT("C"), FVector(2000000.0, 0.0, 0.0));	// 20 km

	FIGT IGT;
	if (!CompileTree(*this, Tree, {}, IGT))
	{
		return false;
	}

	if (!TestEqual(TEXT("One node for the container and one per spatial child"), IGT.Num(), 4))
	{
		return false;
	}

	const FCellNode& RootNode = IGT[0];
	TestEqual(TEXT("Node 0 holds only the container entity"), GetEntityIds(RootNode.Entities), FString(TEXT("Root")));
	TestFalse(TEXT("The container node is never spatial"), RootNode.bIsSpatial);
	TestTrue(TEXT("The container node has no prerequisites"), RootNode.Prerequisites.IsEmpty());
	TestEqual(TEXT("The container node streaming distance"), RootNode.StreamingDistance, 3200.0);
	TestEqual(TEXT("The container node dependents"), GetCellNames(IGT, RootNode.Dependents), FString(TEXT("Root.A,Root.B,Root.C")));

	for (const TCHAR* Child : { TEXT("Root.A"), TEXT("Root.B"), TEXT("Root.C") })
	{
		const int32 ChildIndex = FindCell(IGT, Child);
		if (!TestNotEqual(FString::Printf(TEXT("%s has its own node"), Child), ChildIndex, (int32)INDEX_NONE))
		{
			continue;
		}

		const FCellNode& ChildNode = IGT[ChildIndex];
		TestTrue(FString::Printf(TEXT("%s node is spatial"), Child), ChildNode.bIsSpatial);
		TestEqual(FString::Printf(TEXT("%s node depends on the container"), Child), GetCellNames(IGT, ChildNode.Prerequisites), FString(TEXT("Root")));
		TestEqual(FString::Printf(TEXT("%s inherits the streaming distance"), Child), ChildNode.StreamingDistance, 3200.0);
		TestTrue(FString::Printf(TEXT("%s has no inner entities"), Child), ChildNode.InnerEntities.IsEmpty());
		TestTrue(FString::Printf(TEXT("Container bounds contain %s bounds"), Child), RootNode.Bounds.IsInsideOrOn(ChildNode.Bounds));
	}

	const int32 CIndex = FindCell(IGT, TEXT("Root.C"));
	if (TestNotEqual(TEXT("C has a node"), CIndex, (int32)INDEX_NONE))
	{
		TestTrue(TEXT("Node bounds are in level space: C is 20 km away"), IGT[CIndex].Bounds.Equals(FBox(FVector(2000000.0 - 50.0, -50.0, -50.0), FVector(2000000.0 + 50.0, 50.0, 50.0))));
	}

	return true;
}

/**
 * Grid packing of Discrete children: FProcLHGrid places each spatial node in a grid cell whose size is the next power
 * of two of its streaming distance (3200 -> 4096), so far apart children land in different cells, each one a
 * prerequisite-of-the-container cell with StreamingDistance 4096. Children in the same grid cell are merged into one
 * cell that has them all as root entities. The container cell keeps StreamingDistance 0.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerGridPacksSpatialSiblingsTest, TEST_NAME_ROOT ".Compiler.Grid.SpatialSiblingsArePackedByGridCell", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerGridPacksSpatialSiblingsTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	Tree.Policy(Root, EEntityStreamingPolicy::Spatial).Children(Root, EChildrenStreamingPolicy::Discrete).Distance(Root, 3200.0);
	Tree.AddEntity(Root, TEXT("A"), FVector(0.0, 0.0, 0.0));
	Tree.AddEntity(Root, TEXT("ANear"), FVector(1000.0, 0.0, 0.0));		// same 4096 cm grid cell as A
	Tree.AddEntity(Root, TEXT("B"), FVector(1000000.0, 0.0, 0.0));		// 10 km
	Tree.AddEntity(Root, TEXT("C"), FVector(2000000.0, 0.0, 0.0));		// 20 km

	FProcLHGrid ProcLHGrid;
	FIGT IGT;
	if (!CompileTree(*this, Tree, { &ProcLHGrid }, IGT))
	{
		return false;
	}

	if (!TestEqual(TEXT("One container cell and three spatial cells"), IGT.Num(), 4))
	{
		return false;
	}

	const int32 RootCell = FindCell(IGT, TEXT("Root"));
	TestEqual(TEXT("The container cell stays cell 0"), RootCell, 0);
	TestEqual(TEXT("The container cell holds only the container"), GetEntityIds(IGT[0].Entities), FString(TEXT("Root")));
	TestFalse(TEXT("The container cell is not spatial"), IGT[0].bIsSpatial);
	TestEqual(TEXT("The container cell streaming distance is 0"), IGT[0].StreamingDistance, 0.0);
	TestEqual(TEXT("The container cell dependents"), GetCellNames(IGT, IGT[0].Dependents), FString(TEXT("Root.A+Root.ANear,Root.B,Root.C")));

	const int32 ACell = FindCell(IGT, TEXT("Root.A"));
	TestEqual(TEXT("A and ANear share a cell"), ACell, FindCell(IGT, TEXT("Root.ANear")));
	TestNotEqual(TEXT("B is in another cell than A"), FindCell(IGT, TEXT("Root.B")), ACell);

	for (const TCHAR* Child : { TEXT("Root.A"), TEXT("Root.B"), TEXT("Root.C") })
	{
		const int32 CellIndex = FindCell(IGT, Child);
		if (CellIndex == INDEX_NONE)
		{
			AddError(FString::Printf(TEXT("%s has no cell"), Child));
			continue;
		}

		const FCellNode& Cell = IGT[CellIndex];
		TestTrue(FString::Printf(TEXT("%s cell is spatial"), Child), Cell.bIsSpatial);
		TestEqual(FString::Printf(TEXT("%s cell streaming distance is the grid cell size"), Child), Cell.StreamingDistance, 4096.0);
		TestEqual(FString::Printf(TEXT("%s cell depends on the container cell"), Child), GetCellNames(IGT, Cell.Prerequisites), FString(TEXT("Root")));
		TestTrue(FString::Printf(TEXT("Container cell bounds contain %s cell bounds"), Child), IGT[0].Bounds.IsInsideOrOn(Cell.Bounds));
	}

	if (TestNotEqual(TEXT("A has a cell"), ACell, (int32)INDEX_NONE))
	{
		const FGuid ExpectedGuid = GetCombinedEntityGuids({ TEXT("Root.A"), TEXT("Root.ANear") });
		TestEqual(TEXT("A merged cell Guid combines the sorted Guids of its root entities"), IGT[ACell].Guid, ExpectedGuid);
	}

	return true;
}

/**
 * Spatial parent with spatial children, after grid packing:
 *  - A child close to its parent falls in the parent's grid cell and is packed into the parent's cell as an inner entity.
 *  - A parent whose bounds grew over far away children lands on a coarser grid level, so it gets its own cell and that
 *    cell is the prerequisite of the cells of its far children. Its bounds contain theirs.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerSpatialParentCellTest, TEST_NAME_ROOT ".Compiler.Grid.SpatialParentCellIsPrerequisiteOfChildCells", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerSpatialParentCellTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	const int32 Near = Tree.AddEntity(Root, TEXT("NearParent"), FVector(0.0, 500000.0, 0.0));
	Tree.Children(Near, EChildrenStreamingPolicy::Discrete);
	Tree.AddEntity(Near, TEXT("Child"), FVector(100.0, 0.0, 0.0));
	const int32 Far = Tree.AddEntity(Root, TEXT("FarParent"), FVector(0.0, 0.0, 0.0));
	Tree.Children(Far, EChildrenStreamingPolicy::Discrete);
	Tree.AddEntity(Far, TEXT("Child1"), FVector(100.0, 0.0, 0.0));
	Tree.AddEntity(Far, TEXT("Child2"), FVector(10000000.0, 0.0, 0.0));		// 100 km

	FProcLHGrid ProcLHGrid;
	FIGT IGT;
	if (!CompileTree(*this, Tree, { &ProcLHGrid }, IGT))
	{
		return false;
	}

	const int32 NearCell = FindCell(IGT, TEXT("Root.NearParent"));
	if (TestNotEqual(TEXT("NearParent has a cell"), NearCell, (int32)INDEX_NONE))
	{
		TestEqual(TEXT("A near child is an inner entity of its parent's cell"), GetEntityIds(IGT[NearCell].InnerEntities), FString(TEXT("Root.NearParent.Child")));
		TestEqual(TEXT("A near child has no cell of its own"), FindCell(IGT, TEXT("Root.NearParent.Child")), (int32)INDEX_NONE);
		TestTrue(TEXT("NearParent cell is spatial"), IGT[NearCell].bIsSpatial);
	}

	const int32 FarCell = FindCell(IGT, TEXT("Root.FarParent"));
	const int32 Child1Cell = FindCell(IGT, TEXT("Root.FarParent.Child1"));
	const int32 Child2Cell = FindCell(IGT, TEXT("Root.FarParent.Child2"));
	if (TestNotEqual(TEXT("FarParent has a cell"), FarCell, (int32)INDEX_NONE) &&
		TestNotEqual(TEXT("Child1 has a cell"), Child1Cell, (int32)INDEX_NONE) &&
		TestNotEqual(TEXT("Child2 has a cell"), Child2Cell, (int32)INDEX_NONE))
	{
		TestTrue(TEXT("FarParent cell holds only FarParent"), IGT[FarCell].InnerEntities.IsEmpty() && IGT[FarCell].Entities.Num() == 1);
		TestNotEqual(TEXT("Child1 is not packed with its big parent"), Child1Cell, FarCell);
		TestEqual(TEXT("FarParent cell depends on the container cell"), GetCellNames(IGT, IGT[FarCell].Prerequisites), FString(TEXT("Root")));
		TestEqual(TEXT("FarParent cell dependents are its children cells"), GetCellNames(IGT, IGT[FarCell].Dependents), FString(TEXT("Root.FarParent.Child1,Root.FarParent.Child2")));
		TestEqual(TEXT("Child1 cell depends on FarParent cell"), GetCellNames(IGT, IGT[Child1Cell].Prerequisites), FString(TEXT("Root.FarParent")));
		TestEqual(TEXT("Child2 cell depends on FarParent cell"), GetCellNames(IGT, IGT[Child2Cell].Prerequisites), FString(TEXT("Root.FarParent")));
		TestTrue(TEXT("FarParent cell bounds contain Child2 cell bounds"), IGT[FarCell].Bounds.IsInsideOrOn(IGT[Child2Cell].Bounds));
		TestTrue(TEXT("All three cells are spatial"), IGT[FarCell].bIsSpatial && IGT[Child1Cell].bIsSpatial && IGT[Child2Cell].bIsSpatial);
	}

	return true;
}

/**
 * Atomic children: below an entity whose children policy is Atomic, the whole subtree is loaded with that entity: its
 * descendants are inner entities of its node and add their bounds to it, however far away they are. A descendant
 * that sets Discrete again starts new nodes for its spatial children, which depend on the atomic entity's node.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerAtomicChildrenAreInnerEntitiesTest, TEST_NAME_ROOT ".Compiler.Hierarchy.AtomicChildrenAreInnerEntities", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerAtomicChildrenAreInnerEntitiesTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	const int32 Atomic = Tree.AddEntity(Root, TEXT("Atomic"), FVector(0.0, 0.0, 0.0));
	Tree.Children(Atomic, EChildrenStreamingPolicy::Atomic);
	const int32 G1 = Tree.AddEntity(Atomic, TEXT("G1"), FVector(1000000.0, 0.0, 0.0));
	Tree.AddEntity(G1, TEXT("GG"), FVector(100.0, 0.0, 0.0));
	const int32 G2 = Tree.AddEntity(Atomic, TEXT("G2"), FVector(-1000000.0, 0.0, 0.0));
	Tree.Children(G2, EChildrenStreamingPolicy::Discrete);
	Tree.AddEntity(G2, TEXT("H"), FVector(0.0, 1000000.0, 0.0));

	FIGT IGT;
	if (!CompileTree(*this, Tree, {}, IGT))
	{
		return false;
	}

	if (!TestEqual(TEXT("Node count"), IGT.Num(), 3))
	{
		return false;
	}
	TestEqual(TEXT("Nodes: container, Atomic, H"), GetCellNames(IGT, { 0, 1, 2 }), FString(TEXT("Root,Root.Atomic,Root.Atomic.G2.H")));

	const int32 AtomicNode = FindCell(IGT, TEXT("Root.Atomic"));
	const int32 HNode = FindCell(IGT, TEXT("Root.Atomic.G2.H"));
	if (AtomicNode == INDEX_NONE || HNode == INDEX_NONE)
	{
		AddError(TEXT("Missing node"));
		return false;
	}

	TestEqual(TEXT("The atomic subtree is made of inner entities, grandchildren included"), GetEntityIds(IGT[AtomicNode].InnerEntities), FString(TEXT("Root.Atomic.G1,Root.Atomic.G1.GG,Root.Atomic.G2")));
	TestTrue(TEXT("The atomic node stays spatial"), IGT[AtomicNode].bIsSpatial);
	TestTrue(TEXT("The atomic node bounds include G1 (10 km east)"), IGT[AtomicNode].Bounds.Max.X >= 1000000.0);
	TestTrue(TEXT("The atomic node bounds include G2 (10 km west)"), IGT[AtomicNode].Bounds.Min.X <= -1000000.0);
	TestTrue(TEXT("The atomic node bounds include H, child of an inner entity"), IGT[AtomicNode].Bounds.IsInsideOrOn(IGT[HNode].Bounds));
	TestTrue(TEXT("H, below a Discrete inner entity, gets its own spatial node"), IGT[HNode].bIsSpatial);
	TestEqual(TEXT("H depends on the atomic node, not on G2"), GetCellNames(IGT, IGT[HNode].Prerequisites), FString(TEXT("Root.Atomic")));

	return true;
}

/**
 * Atomic container: the Atomic rule does not apply to the container's own node. Each child of an Atomic container gets
 * a node of its own, which is non-spatial even if the child is Spatial. After grid packing, all non-spatial nodes of a
 * container end up in a single non-spatial cell that depends on the container cell. Non-spatial cells are always
 * wanted by the runtime container (FEntityStreamingContainerSpatialIndex::GatherIntersectingCells).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerAtomicContainerTest, TEST_NAME_ROOT ".Compiler.Hierarchy.AtomicContainerChildrenAreNonSpatialCells", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerAtomicContainerTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	Tree.Children(Root, EChildrenStreamingPolicy::Atomic);
	Tree.AddEntity(Root, TEXT("A"), FVector(0.0, 0.0, 0.0));
	Tree.AddEntity(Root, TEXT("B"), FVector(1000000.0, 0.0, 0.0));

	{
		FIGT IGT;
		if (!CompileTree(*this, Tree, {}, IGT))
		{
			return false;
		}

		TestEqual(TEXT("Front end: one node per child of the atomic container"), IGT.Num(), 3);
		for (const TCHAR* Child : { TEXT("Root.A"), TEXT("Root.B") })
		{
			const int32 ChildNode = FindCell(IGT, Child);
			if (TestNotEqual(FString::Printf(TEXT("%s has a node"), Child), ChildNode, (int32)INDEX_NONE))
			{
				TestFalse(FString::Printf(TEXT("%s node is non-spatial"), Child), IGT[ChildNode].bIsSpatial);
			}
		}
	}

	{
		FProcLHGrid ProcLHGrid;
		FIGT IGT;
		if (!CompileTree(*this, Tree, { &ProcLHGrid }, IGT))
		{
			return false;
		}

		if (!TestEqual(TEXT("Grid: the container cell and one non-spatial cell"), IGT.Num(), 2))
		{
			return false;
		}

		const int32 NonSpatialCell = FindCell(IGT, TEXT("Root.A"));
		if (TestNotEqual(TEXT("A has a cell"), NonSpatialCell, (int32)INDEX_NONE))
		{
			TestEqual(TEXT("A and B are both root entities of the non-spatial cell"), GetEntityIds(IGT[NonSpatialCell].Entities), FString(TEXT("Root.A,Root.B")));
			TestFalse(TEXT("The cell is non-spatial"), IGT[NonSpatialCell].bIsSpatial);
			TestEqual(TEXT("The non-spatial cell streaming distance is 0"), IGT[NonSpatialCell].StreamingDistance, 0.0);
			TestEqual(TEXT("The non-spatial cell depends on the container cell"), GetCellNames(IGT, IGT[NonSpatialCell].Prerequisites), FString(TEXT("Root")));
		}
	}

	return true;
}

/**
 * Persistent: a Persistent entity always gets its own non-spatial node, even below an Atomic parent, and makes every
 * ancestor node non-spatial up to the container (a spatial node can't be the prerequisite of a non-spatial one).
 * After grid packing, those nodes all go to the container's non-spatial cell; the persistent entities are inner
 * entities there because their parent node is in the same cell.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerPersistentTest, TEST_NAME_ROOT ".Compiler.Hierarchy.PersistentMakesAncestorsNonSpatial", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerPersistentTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	const int32 S = Tree.AddEntity(Root, TEXT("S"), FVector(0.0, 0.0, 0.0));
	Tree.Children(S, EChildrenStreamingPolicy::Discrete);
	const int32 Mid = Tree.AddEntity(S, TEXT("Mid"), FVector(1000000.0, 0.0, 0.0));
	Tree.Children(Mid, EChildrenStreamingPolicy::Discrete);
	const int32 P = Tree.AddEntity(Mid, TEXT("P"), FVector(100.0, 0.0, 0.0));
	Tree.Policy(P, EEntityStreamingPolicy::Persistent);
	const int32 T = Tree.AddEntity(Root, TEXT("T"), FVector(0.0, 1000000.0, 0.0));
	Tree.Children(T, EChildrenStreamingPolicy::Atomic);
	const int32 Q = Tree.AddEntity(T, TEXT("Q"), FVector(100.0, 0.0, 0.0));
	Tree.Policy(Q, EEntityStreamingPolicy::Persistent);
	Tree.AddEntity(Root, TEXT("Other"), FVector(0.0, 0.0, 1000000.0));

	{
		FIGT IGT;
		if (!CompileTree(*this, Tree, {}, IGT))
		{
			return false;
		}

		for (const TCHAR* NonSpatial : { TEXT("Root.S"), TEXT("Root.S.Mid"), TEXT("Root.S.Mid.P"), TEXT("Root.T"), TEXT("Root.T.Q") })
		{
			const int32 Node = FindCell(IGT, NonSpatial);
			if (TestNotEqual(FString::Printf(TEXT("%s has its own node"), NonSpatial), Node, (int32)INDEX_NONE))
			{
				TestFalse(FString::Printf(TEXT("%s node is non-spatial"), NonSpatial), IGT[Node].bIsSpatial);
			}
		}

		const int32 QNode = FindCell(IGT, TEXT("Root.T.Q"));
		if (TestNotEqual(TEXT("Q has a node"), QNode, (int32)INDEX_NONE))
		{
			TestEqual(TEXT("A persistent child of an atomic entity depends on that entity's node"), GetCellNames(IGT, IGT[QNode].Prerequisites), FString(TEXT("Root.T")));
		}

		const int32 OtherNode = FindCell(IGT, TEXT("Root.Other"));
		if (TestNotEqual(TEXT("Other has a node"), OtherNode, (int32)INDEX_NONE))
		{
			TestTrue(TEXT("A sibling branch without persistent entities stays spatial"), IGT[OtherNode].bIsSpatial);
		}
	}

	{
		FProcLHGrid ProcLHGrid;
		FIGT IGT;
		if (!CompileTree(*this, Tree, { &ProcLHGrid }, IGT))
		{
			return false;
		}

		const int32 NonSpatialCell = FindCell(IGT, TEXT("Root.S"));
		if (TestNotEqual(TEXT("S has a cell"), NonSpatialCell, (int32)INDEX_NONE))
		{
			TestFalse(TEXT("The cell is non-spatial"), IGT[NonSpatialCell].bIsSpatial);
			TestEqual(TEXT("Root entities of the non-spatial cell"), GetEntityIds(IGT[NonSpatialCell].Entities), FString(TEXT("Root.S,Root.T")));
			TestEqual(TEXT("Inner entities of the non-spatial cell"), GetEntityIds(IGT[NonSpatialCell].InnerEntities), FString(TEXT("Root.S.Mid,Root.S.Mid.P,Root.T.Q")));
			TestEqual(TEXT("The non-spatial cell depends on the container cell"), GetCellNames(IGT, IGT[NonSpatialCell].Prerequisites), FString(TEXT("Root")));
		}

		const int32 OtherCell = FindCell(IGT, TEXT("Root.Other"));
		if (TestNotEqual(TEXT("Other has a cell"), OtherCell, (int32)INDEX_NONE))
		{
			TestTrue(TEXT("Other cell is spatial"), IGT[OtherCell].bIsSpatial);
		}
	}

	return true;
}

/**
 * NonSpatial: only a NonSpatial child of the container gets a node of its own (non-spatial, always loaded once packed).
 * A NonSpatial entity deeper in the hierarchy does not: it is an inner entity of its parent's node, streams with it,
 * and adds its bounds to it, so a spatial parent stays spatial.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerNonSpatialTest, TEST_NAME_ROOT ".Compiler.Hierarchy.NonSpatialBelowTopLevelIsInnerEntity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerNonSpatialTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	const int32 S = Tree.AddEntity(Root, TEXT("S"), FVector(0.0, 0.0, 0.0));
	const int32 N = Tree.AddEntity(S, TEXT("N"), FVector(500.0, 0.0, 0.0));
	Tree.Policy(N, EEntityStreamingPolicy::NonSpatial);
	const int32 M = Tree.AddEntity(Root, TEXT("M"), FVector(0.0, 1000000.0, 0.0));
	Tree.Policy(M, EEntityStreamingPolicy::NonSpatial);

	FIGT IGT;
	if (!CompileTree(*this, Tree, {}, IGT))
	{
		return false;
	}

	if (!TestEqual(TEXT("Nodes: container, S, M"), IGT.Num(), 3))
	{
		return false;
	}

	TestEqual(TEXT("A deep NonSpatial entity has no node of its own"), FindCell(IGT, TEXT("Root.S.N")), (int32)INDEX_NONE);

	const int32 SNode = FindCell(IGT, TEXT("Root.S"));
	if (TestNotEqual(TEXT("S has a node"), SNode, (int32)INDEX_NONE))
	{
		TestEqual(TEXT("A deep NonSpatial entity is an inner entity of its parent's node"), GetEntityIds(IGT[SNode].InnerEntities), FString(TEXT("Root.S.N")));
		TestTrue(TEXT("The spatial parent stays spatial"), IGT[SNode].bIsSpatial);
		TestTrue(TEXT("The parent node bounds include the NonSpatial entity"), IGT[SNode].Bounds.Max.X >= 550.0);
	}

	const int32 MNode = FindCell(IGT, TEXT("Root.M"));
	if (TestNotEqual(TEXT("A top-level NonSpatial entity has its own node"), MNode, (int32)INDEX_NONE))
	{
		TestFalse(TEXT("The top-level NonSpatial node is non-spatial"), IGT[MNode].bIsSpatial);
		TestEqual(TEXT("The top-level NonSpatial node depends on the container"), GetCellNames(IGT, IGT[MNode].Prerequisites), FString(TEXT("Root")));
	}

	return true;
}

/**
 * Streaming distance and transforms: a container without a streaming component uses Spatial / Discrete / 3200.
 * The streaming distance is inherited down the hierarchy until an entity overrides it, and FProcLHGrid rounds it up to
 * a power of two grid cell size. Node bounds are the entity local bounds transformed to level space through the
 * parent chain. (The front end leaves the container transform out when it parses loaded entities; ParseEntity is not
 * covered by these tests.)
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerStreamingDistanceTest, TEST_NAME_ROOT ".Compiler.Hierarchy.StreamingDistanceAndBoundsPropagation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerStreamingDistanceTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	Tree.AddEntity(Root, TEXT("A"), FVector(0.0, 0.0, 0.0));
	const int32 B = Tree.AddEntity(Root, TEXT("B"), FVector(0.0, 1000000.0, 0.0));
	Tree.Children(B, EChildrenStreamingPolicy::Discrete).Distance(B, 10000.0);
	Tree.AddEntity(B, TEXT("Child"), FVector(1000000.0, 0.0, 0.0));

	{
		FIGT IGT;
		if (!CompileTree(*this, Tree, {}, IGT))
		{
			return false;
		}

		if (!TestEqual(TEXT("Nodes: container, A, B, B.Child"), IGT.Num(), 4))
		{
			return false;
		}

		TestEqual(TEXT("Default container streaming distance"), IGT[0].StreamingDistance, 3200.0);
		const int32 ANode = FindCell(IGT, TEXT("Root.A"));
		const int32 BNode = FindCell(IGT, TEXT("Root.B"));
		const int32 ChildNode = FindCell(IGT, TEXT("Root.B.Child"));
		if (ANode == INDEX_NONE || BNode == INDEX_NONE || ChildNode == INDEX_NONE)
		{
			AddError(TEXT("Missing node"));
			return false;
		}

		TestTrue(TEXT("Default policies make A a spatial node"), IGT[ANode].bIsSpatial);
		TestEqual(TEXT("A inherits the default distance"), IGT[ANode].StreamingDistance, 3200.0);
		TestEqual(TEXT("B overrides the distance"), IGT[BNode].StreamingDistance, 10000.0);
		TestEqual(TEXT("B.Child inherits B's distance"), IGT[ChildNode].StreamingDistance, 10000.0);
		TestEqual(TEXT("The entity record carries the resolved distance"), IGT[ChildNode].Entities[0].StreamingDistance, 10000.0);
		TestTrue(TEXT("B.Child bounds are in level space (parent transform applied)"), IGT[ChildNode].Bounds.Equals(FBox(FVector(1000000.0 - 50.0, 1000000.0 - 50.0, -50.0), FVector(1000000.0 + 50.0, 1000000.0 + 50.0, 50.0))));
		TestTrue(TEXT("B bounds include its child node bounds"), IGT[BNode].Bounds.IsInsideOrOn(IGT[ChildNode].Bounds));
		TestTrue(TEXT("Container bounds include B bounds"), IGT[0].Bounds.IsInsideOrOn(IGT[BNode].Bounds));
	}

	{
		FProcLHGrid ProcLHGrid;
		FIGT IGT;
		if (!CompileTree(*this, Tree, { &ProcLHGrid }, IGT))
		{
			return false;
		}

		const int32 ACell = FindCell(IGT, TEXT("Root.A"));
		const int32 BCell = FindCell(IGT, TEXT("Root.B"));
		const int32 ChildCell = FindCell(IGT, TEXT("Root.B.Child"));
		if (ACell == INDEX_NONE || BCell == INDEX_NONE || ChildCell == INDEX_NONE)
		{
			AddError(TEXT("Missing cell"));
			return false;
		}

		TestEqual(TEXT("3200 rounds up to a 4096 grid"), IGT[ACell].StreamingDistance, 4096.0);
		TestEqual(TEXT("10000 rounds up to a 16384 grid"), IGT[BCell].StreamingDistance, 16384.0);
		TestEqual(TEXT("B.Child uses B's grid"), IGT[ChildCell].StreamingDistance, 16384.0);
		TestEqual(TEXT("B.Child cell depends on B cell"), GetCellNames(IGT, IGT[ChildCell].Prerequisites), FString(TEXT("Root.B")));
	}

	return true;
}

/**
 * Asset merging: FProcMergeAssets hoists an asset referenced by every dependent of a cell into that cell, so it is
 * loaded once before any of them, and removes it from the dependents. An asset that only some dependents use stays
 * on them.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerMergeAssetsTest, TEST_NAME_ROOT ".Compiler.MergeAssets.AssetSharedByAllDependentsIsHoisted", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerMergeAssetsTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	const int32 A = Tree.AddEntity(Root, TEXT("A"), FVector(0.0, 0.0, 0.0));
	const int32 B = Tree.AddEntity(Root, TEXT("B"), FVector(1000000.0, 0.0, 0.0));
	const int32 C = Tree.AddEntity(Root, TEXT("C"), FVector(2000000.0, 0.0, 0.0));
	Tree.Asset(A, TEXT("Shared")).Asset(A, TEXT("Partial"));
	Tree.Asset(B, TEXT("Shared")).Asset(B, TEXT("Partial"));
	Tree.Asset(C, TEXT("Shared")).Asset(C, TEXT("OnlyC"));

	FProcLHGrid ProcLHGrid;
	FProcMergeAssets ProcMergeAssets;
	FIGT IGT;
	if (!CompileTree(*this, Tree, { &ProcLHGrid, &ProcMergeAssets }, IGT))
	{
		return false;
	}

	TestTrue(TEXT("The shared asset is hoisted into the container cell"), IGT[0].Assets.Contains(TestAsset(TEXT("Shared"))));
	TestFalse(TEXT("A partially shared asset is not hoisted"), IGT[0].Assets.Contains(TestAsset(TEXT("Partial"))));

	for (const TCHAR* Child : { TEXT("Root.A"), TEXT("Root.B"), TEXT("Root.C") })
	{
		const int32 CellIndex = FindCell(IGT, Child);
		if (TestNotEqual(FString::Printf(TEXT("%s has a cell"), Child), CellIndex, (int32)INDEX_NONE))
		{
			TestFalse(FString::Printf(TEXT("The hoisted asset is removed from %s cell"), Child), IGT[CellIndex].Assets.Contains(TestAsset(TEXT("Shared"))));
		}
	}

	const int32 ACell = FindCell(IGT, TEXT("Root.A"));
	const int32 CCell = FindCell(IGT, TEXT("Root.C"));
	if (TestNotEqual(TEXT("A has a cell"), ACell, (int32)INDEX_NONE) && TestNotEqual(TEXT("C has a cell"), CCell, (int32)INDEX_NONE))
	{
		TestTrue(TEXT("A keeps the partially shared asset"), IGT[ACell].Assets.Contains(TestAsset(TEXT("Partial"))));
		TestTrue(TEXT("C keeps its own asset"), IGT[CCell].Assets.Contains(TestAsset(TEXT("OnlyC"))));
	}

	return true;
}

/**
 * Several entity containers in one level (several actors implementing IEntityContainerInterface): each container is
 * a root node without prerequisites and its subtree is packed independently. No cell mixes entities of two containers
 * even when their entities share a grid cell, every container gets its own root cell and its own non-spatial cell,
 * and bounds and asset merging are applied below every root, not only below node 0.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerMultipleContainersTest, TEST_NAME_ROOT ".Compiler.Grid.MultipleContainersArePackedIndependently", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerMultipleContainersTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	for (const TCHAR* Container : { TEXT("RootA"), TEXT("RootB") })
	{
		const int32 Root = Tree.AddContainer(Container);
		const int32 Spatial = Tree.AddEntity(Root, TEXT("Spatial"), FVector(100.0, 0.0, 0.0));	// same grid cell for both containers
		const int32 Spatial2 = Tree.AddEntity(Root, TEXT("Spatial2"), FVector(1000.0, 0.0, 0.0));	// same grid cell as Spatial
		const int32 Far = Tree.AddEntity(Root, TEXT("Far"), FVector(1000000.0, 0.0, 0.0));
		const int32 NonSpatial = Tree.AddEntity(Root, TEXT("NonSpatial"), FVector(0.0, 0.0, 0.0));
		Tree.Policy(NonSpatial, EEntityStreamingPolicy::NonSpatial);
		Tree.Asset(Spatial, TEXT("Shared")).Asset(Spatial2, TEXT("Shared")).Asset(Far, TEXT("Shared")).Asset(NonSpatial, TEXT("Shared"));
	}

	FProcLHGrid ProcLHGrid;
	FProcMergeAssets ProcMergeAssets;
	FIGT IGT;
	if (!CompileTree(*this, Tree, { &ProcLHGrid, &ProcMergeAssets }, IGT))
	{
		return false;
	}

	TestEqual(TEXT("Per container: root cell, two spatial cells (Spatial+Spatial2, Far), one non-spatial cell"), IGT.Num(), 8);

	const TArray<int32> RootCells = FGraphCompiler::GetRootNodeIndices(IGT);
	TestEqual(TEXT("One root cell per container"), GetCellNames(IGT, RootCells), FString(TEXT("RootA,RootB")));

	for (int32 CellIndex = 0; CellIndex < IGT.Num(); CellIndex++)
	{
		const FCellNode& Cell = IGT[CellIndex];
		TSet<FString> Containers;
		for (const TArray<FCellNode::FEntity>* Entities : { &Cell.Entities, &Cell.InnerEntities })
		{
			for (const FCellNode::FEntity& Entity : *Entities)
			{
				FString Container;
				GetEntityId(Entity).Split(TEXT("."), &Container, nullptr);
				Containers.Add(Container.IsEmpty() ? GetEntityId(Entity) : Container);
			}
		}
		TestEqual(FString::Printf(TEXT("Cell %s holds entities of a single container"), *GetCellName(IGT, CellIndex)), Containers.Num(), 1);
	}

	for (const TCHAR* Container : { TEXT("RootA"), TEXT("RootB") })
	{
		const int32 RootCell = FindCell(IGT, Container);
		if (!TestNotEqual(FString::Printf(TEXT("%s has a cell"), Container), RootCell, (int32)INDEX_NONE))
		{
			continue;
		}

		TestEqual(FString::Printf(TEXT("%s cell holds only the container"), Container), IGT[RootCell].Entities.Num() + IGT[RootCell].InnerEntities.Num(), 1);
		TestTrue(FString::Printf(TEXT("%s cell has no prerequisites"), Container), IGT[RootCell].Prerequisites.IsEmpty());
		TestTrue(FString::Printf(TEXT("%s shared asset is hoisted into its root cell"), Container), IGT[RootCell].Assets.Contains(TestAsset(TEXT("Shared"))));

		const FString Expected = FString::Printf(TEXT("%s.Far,%s.NonSpatial,%s.Spatial+%s.Spatial2"), Container, Container, Container, Container);
		TestEqual(FString::Printf(TEXT("%s cell dependents"), Container), GetCellNames(IGT, IGT[RootCell].Dependents), Expected);

		const int32 SpatialCell = FindCell(IGT, FString::Printf(TEXT("%s.Spatial"), Container));
		TestEqual(FString::Printf(TEXT("%s: nearby spatial siblings are packed into one grid cell"), Container), SpatialCell, FindCell(IGT, FString::Printf(TEXT("%s.Spatial2"), Container)));

		for (const TCHAR* Child : { TEXT("Spatial"), TEXT("Far") })
		{
			const int32 ChildCell = FindCell(IGT, FString::Printf(TEXT("%s.%s"), Container, Child));
			if (TestNotEqual(FString::Printf(TEXT("%s.%s has a cell"), Container, Child), ChildCell, (int32)INDEX_NONE))
			{
				TestTrue(FString::Printf(TEXT("%s.%s cell is spatial"), Container, Child), IGT[ChildCell].bIsSpatial);
				TestEqual(FString::Printf(TEXT("%s.%s cell streaming distance is the 4096 grid cell size"), Container, Child), IGT[ChildCell].StreamingDistance, 4096.0);
			}
		}

		for (const TCHAR* Child : { TEXT("Spatial"), TEXT("Far"), TEXT("NonSpatial") })
		{
			const FString ChildId = FString::Printf(TEXT("%s.%s"), Container, Child);
			const int32 ChildCell = FindCell(IGT, ChildId);
			if (TestNotEqual(FString::Printf(TEXT("%s has a cell"), *ChildId), ChildCell, (int32)INDEX_NONE))
			{
				TestEqual(FString::Printf(TEXT("%s cell depends on its own container only"), *ChildId), GetCellNames(IGT, IGT[ChildCell].Prerequisites), FString(Container));
				TestTrue(FString::Printf(TEXT("%s root cell bounds contain %s cell bounds"), Container, *ChildId), IGT[RootCell].Bounds.IsInsideOrOn(IGT[ChildCell].Bounds));
				TestFalse(FString::Printf(TEXT("%s shared asset is removed from %s"), Container, *ChildId), IGT[ChildCell].Assets.Contains(TestAsset(TEXT("Shared"))));
			}
		}
	}

	return true;
}

/**
 * Determinism: cell Guids are derived from the paths of the cell's root entities (FGuid::NewDeterministicGuid of the
 * path below the level), so compiling the same hierarchy twice gives the same cells in the same order. Renaming an
 * entity that is the root entity of its cell changes that cell's Guid only; renaming an inner entity changes no Guid.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerDeterminismTest, TEST_NAME_ROOT ".Compiler.Determinism.CellGuidsDependOnRootEntityPathsOnly", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerDeterminismTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	const int32 Parent = Tree.AddEntity(Root, TEXT("Parent"), FVector(0.0, 0.0, 0.0));
	const int32 Inner = Tree.AddEntity(Parent, TEXT("Inner"), FVector(100.0, 0.0, 0.0));
	const int32 Leaf = Tree.AddEntity(Root, TEXT("Leaf"), FVector(1000000.0, 0.0, 0.0));
	Tree.AddEntity(Root, TEXT("Other"), FVector(2000000.0, 0.0, 0.0));
	const int32 Persistent = Tree.AddEntity(Root, TEXT("Persistent"), FVector(0.0, 0.0, 0.0));
	Tree.Policy(Persistent, EEntityStreamingPolicy::Persistent);

	auto CompileGuids = [this](const FTestEntityTree& InTree, TArray<FGuid>& OutGuids, FIGT& OutIGT)
	{
		FProcLHGrid ProcLHGrid;
		FProcMergeAssets ProcMergeAssets;
		if (!CompileTree(*this, InTree, { &ProcLHGrid, &ProcMergeAssets }, OutIGT))
		{
			return false;
		}
		OutGuids.Reset();
		for (const FCellNode& Cell : OutIGT)
		{
			OutGuids.Add(Cell.Guid);
		}
		return true;
	};

	TArray<FGuid> Guids1, Guids2;
	FIGT IGT1, IGT2;
	if (!CompileGuids(Tree, Guids1, IGT1) || !CompileGuids(Tree, Guids2, IGT2))
	{
		return false;
	}

	TestEqual(TEXT("Same input, same cell count"), Guids1.Num(), Guids2.Num());
	TestTrue(TEXT("Same input, same cell Guids in the same order"), Guids1 == Guids2);
	for (int32 CellIndex = 0; CellIndex < FMath::Min(IGT1.Num(), IGT2.Num()); CellIndex++)
	{
		TestEqual(TEXT("Same input, same cell contents"), GetCellName(IGT1, CellIndex) + TEXT("|") + GetEntityIds(IGT1[CellIndex].InnerEntities), GetCellName(IGT2, CellIndex) + TEXT("|") + GetEntityIds(IGT2[CellIndex].InnerEntities));
		TestTrue(TEXT("Same input, same cell bounds"), IGT1[CellIndex].Bounds.Equals(IGT2[CellIndex].Bounds));
		TestEqual(TEXT("Same input, same prerequisites"), GetCellNames(IGT1, IGT1[CellIndex].Prerequisites), GetCellNames(IGT2, IGT2[CellIndex].Prerequisites));
	}

	const int32 InnerCell = FindCell(IGT1, TEXT("Root.Parent"));
	if (TestNotEqual(TEXT("Parent has a cell"), InnerCell, (int32)INDEX_NONE))
	{
		TestEqual(TEXT("Inner is an inner entity of Parent's cell"), GetEntityIds(IGT1[InnerCell].InnerEntities), FString(TEXT("Root.Parent.Inner")));
	}

	// Rename a leaf that is the root entity of its cell
	{
		FTestEntityTree RenamedTree = Tree;
		RenamedTree.Rename(Leaf, TEXT("LeafRenamed"));

		TArray<FGuid> RenamedGuids;
		FIGT RenamedIGT;
		if (CompileGuids(RenamedTree, RenamedGuids, RenamedIGT) && TestEqual(TEXT("Renaming a leaf keeps the cell count"), RenamedGuids.Num(), Guids1.Num()))
		{
			const int32 LeafCell = FindCell(IGT1, TEXT("Root.Leaf"));
			int32 NumChanged = 0;
			for (int32 CellIndex = 0; CellIndex < Guids1.Num(); CellIndex++)
			{
				if (RenamedGuids[CellIndex] != Guids1[CellIndex])
				{
					NumChanged++;
					TestEqual(TEXT("The changed Guid is the renamed leaf's cell"), CellIndex, LeafCell);
				}
			}
			TestEqual(TEXT("Renaming a leaf changes exactly one cell Guid"), NumChanged, 1);
		}
	}

	// Rename an inner entity
	{
		FTestEntityTree RenamedTree = Tree;
		RenamedTree.Rename(Inner, TEXT("InnerRenamed"));

		TArray<FGuid> RenamedGuids;
		FIGT RenamedIGT;
		if (CompileGuids(RenamedTree, RenamedGuids, RenamedIGT))
		{
			TestTrue(TEXT("Renaming an inner entity changes no cell Guid"), RenamedGuids == Guids1);
		}
	}

	return true;
}

/**
 * Degenerate inputs: a level without entity container compiles to an empty graph and the processors are not run, a
 * container without children is a single non-spatial cell, and an entity without self bounds counts as a point at
 * its pivot.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerEmptyInputTest, TEST_NAME_ROOT ".Compiler.Hierarchy.EmptyInputAndChildlessContainer", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerEmptyInputTest::RunTest(const FString& Parameters)
{
	FProcLHGrid ProcLHGrid;
	FProcMergeAssets ProcMergeAssets;

	// No entity container
	{
		FTestEntityTree Tree;
		FIGT IGT;
		if (CompileTree(*this, Tree, { &ProcLHGrid, &ProcMergeAssets }, IGT))
		{
			TestEqual(TEXT("No container gives no cell"), IGT.Num(), 0);
		}
	}

	// A container without children
	{
		FTestEntityTree Tree;
		const int32 Root = Tree.AddContainer(TEXT("Root"));
		Tree.Asset(Root, TEXT("RootAsset"));

		FIGT Nodes;
		if (CompileTree(*this, Tree, {}, Nodes) && TestEqual(TEXT("Front end: a single node"), Nodes.Num(), 1))
		{
			TestFalse(TEXT("The container node is not spatial"), Nodes[0].bIsSpatial);
			TestEqual(TEXT("The container node has the default streaming distance"), Nodes[0].StreamingDistance, 3200.0);
			TestTrue(TEXT("The container node has no edges"), Nodes[0].Prerequisites.IsEmpty() && Nodes[0].Dependents.IsEmpty());
		}

		FIGT IGT;
		if (CompileTree(*this, Tree, { &ProcLHGrid, &ProcMergeAssets }, IGT) && TestEqual(TEXT("Grid: a single cell"), IGT.Num(), 1))
		{
			TestEqual(TEXT("The cell holds the container"), GetEntityIds(IGT[0].Entities), FString(TEXT("Root")));
			TestTrue(TEXT("The cell has no inner entities"), IGT[0].InnerEntities.IsEmpty());
			TestFalse(TEXT("The cell is not spatial"), IGT[0].bIsSpatial);
			TestEqual(TEXT("The cell streaming distance is 0"), IGT[0].StreamingDistance, 0.0);
			TestTrue(TEXT("The cell has no edges"), IGT[0].Prerequisites.IsEmpty() && IGT[0].Dependents.IsEmpty());
			TestTrue(TEXT("The cell bounds are the container bounds"), IGT[0].Bounds.Equals(FBox(FVector(-50.0), FVector(50.0))));
			TestEqual(TEXT("The cell keeps the container assets"), GetAssetNames(IGT[0].Assets), FString(TEXT("RootAsset")));
			TestEqual(TEXT("The cell Guid is the container entity Guid"), IGT[0].Guid, GetEntityGuid(TEXT("Root")));
			TestGraphInvariants(*this, Tree, IGT);
		}
	}

	// Entities without self bounds
	{
		FTestEntityTree Tree;
		const int32 Root = Tree.AddContainer(TEXT("Root"));
		Tree.NoBounds(Root);
		const int32 A = Tree.AddEntity(Root, TEXT("A"), FVector(1000.0, 0.0, 0.0));
		Tree.NoBounds(A);

		FIGT IGT;
		if (CompileTree(*this, Tree, { &ProcLHGrid }, IGT) && TestEqual(TEXT("Without bounds: the container cell and A's cell"), IGT.Num(), 2))
		{
			const int32 ACell = FindCell(IGT, TEXT("Root.A"));
			if (TestNotEqual(TEXT("A has a cell"), ACell, (int32)INDEX_NONE))
			{
				const FBox& ABounds = IGT[ACell].Bounds;
				TestTrue(TEXT("An entity without bounds is a point at its pivot"), ABounds.IsValid != 0 && ABounds.Min.Equals(FVector(1000.0, 0.0, 0.0)) && ABounds.Max.Equals(FVector(1000.0, 0.0, 0.0)));
				TestTrue(TEXT("An entity without bounds is still spatial"), IGT[ACell].bIsSpatial);
			}

			TestTrue(TEXT("The container bounds go from its pivot to its child's"), IGT[0].Bounds.Min.Equals(FVector::ZeroVector) && IGT[0].Bounds.Max.Equals(FVector(1000.0, 0.0, 0.0)));
			TestGraphInvariants(*this, Tree, IGT);
		}
	}

	return true;
}

/**
 * Deep nesting. Discrete: every level of a chain of Spatial entities gets its own node, which depends on the node of
 * the level above, inherits the streaming distance set at the top of the chain, and whose bounds reach down to the
 * deepest entity. Atomic: the whole chain below an Atomic entity is made of inner entities of that entity's node.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerDeepNestingTest, TEST_NAME_ROOT ".Compiler.Hierarchy.DeepNesting", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerDeepNestingTest::RunTest(const FString& Parameters)
{
	const int32 Depth = 8;
	FProcLHGrid ProcLHGrid;
	FProcMergeAssets ProcMergeAssets;

	// Discrete chain: Root.E1.E2...E8, each entity 10 km east of its parent
	{
		FTestEntityTree Tree;
		TArray<FString> Ids;
		Ids.Add(TEXT("Root"));
		int32 Parent = Tree.AddContainer(TEXT("Root"));
		for (int32 Level = 1; Level <= Depth; Level++)
		{
			const FString Name = FString::Printf(TEXT("E%d"), Level);
			const FString Id = Ids.Last() + TEXT(".") + Name;
			Ids.Add(Id);
			Parent = Tree.AddEntity(Parent, *Name, FVector(1000000.0, 0.0, 0.0));
			Tree.Children(Parent, EChildrenStreamingPolicy::Discrete);
			if (Level == 1)
			{
				Tree.Distance(Parent, 5000.0);
			}
		}

		FIGT Nodes;
		if (CompileTree(*this, Tree, {}, Nodes) && TestEqual(TEXT("Front end: one node per entity"), Nodes.Num(), Depth + 1))
		{
			for (int32 Level = 1; Level <= Depth; Level++)
			{
				const int32 Node = FindCell(Nodes, Ids[Level]);
				if (!TestNotEqual(FString::Printf(TEXT("%s has its own node"), *Ids[Level]), Node, (int32)INDEX_NONE))
				{
					continue;
				}

				TestTrue(FString::Printf(TEXT("%s node is spatial"), *Ids[Level]), Nodes[Node].bIsSpatial);
				TestEqual(FString::Printf(TEXT("%s node depends on the node of its parent only"), *Ids[Level]), GetCellNames(Nodes, Nodes[Node].Prerequisites), Ids[Level - 1]);
				TestEqual(FString::Printf(TEXT("%s inherits the distance set on E1"), *Ids[Level]), Nodes[Node].StreamingDistance, 5000.0);
				TestEqual(FString::Printf(TEXT("%s bounds start at its own position"), *Ids[Level]), Nodes[Node].Bounds.Min.X, Level * 1000000.0 - 50.0);
				TestEqual(FString::Printf(TEXT("%s bounds reach the deepest entity"), *Ids[Level]), Nodes[Node].Bounds.Max.X, Depth * 1000000.0 + 50.0);
			}

			TestEqual(TEXT("The container keeps its own streaming distance"), Nodes[0].StreamingDistance, 3200.0);
			TestGraphInvariants(*this, Tree, Nodes);
		}

		FIGT IGT;
		if (CompileTree(*this, Tree, { &ProcLHGrid, &ProcMergeAssets }, IGT))
		{
			TestGraphInvariants(*this, Tree, IGT);
			TestEqual(TEXT("Grid: the container cell is the only root cell"), FGraphCompiler::GetRootNodeIndices(IGT).Num(), 1);
			for (int32 CellIndex = 0; CellIndex < IGT.Num(); CellIndex++)
			{
				TestTrue(FString::Printf(TEXT("Grid: every cell but the container's is spatial (%s)"), *GetCellName(IGT, CellIndex)), IGT[CellIndex].bIsSpatial == (CellIndex != 0));
			}
		}
	}

	// Atomic chain: Root.T.I1.I2...I8
	{
		FTestEntityTree Tree;
		const int32 Root = Tree.AddContainer(TEXT("Root"));
		int32 Parent = Tree.AddEntity(Root, TEXT("T"), FVector::ZeroVector);
		Tree.Children(Parent, EChildrenStreamingPolicy::Atomic);
		for (int32 Level = 1; Level <= Depth; Level++)
		{
			Parent = Tree.AddEntity(Parent, *FString::Printf(TEXT("I%d"), Level), FVector(1000000.0, 0.0, 0.0));
		}

		FIGT Nodes;
		if (CompileTree(*this, Tree, {}, Nodes) && TestEqual(TEXT("Atomic chain: the container node and T's node"), Nodes.Num(), 2))
		{
			const int32 TNode = FindCell(Nodes, TEXT("Root.T"));
			if (TestNotEqual(TEXT("T has a node"), TNode, (int32)INDEX_NONE))
			{
				TestEqual(TEXT("Every level of the chain is an inner entity of T's node"), Nodes[TNode].InnerEntities.Num(), Depth);
				TestTrue(TEXT("T's node is spatial"), Nodes[TNode].bIsSpatial);
				TestEqual(TEXT("T's node bounds reach the deepest inner entity"), Nodes[TNode].Bounds.Max.X, Depth * 1000000.0 + 50.0);
			}
		}

		FIGT IGT;
		if (CompileTree(*this, Tree, { &ProcLHGrid, &ProcMergeAssets }, IGT))
		{
			TestEqual(TEXT("Atomic chain, grid: the container cell and T's cell"), IGT.Num(), 2);
			TestGraphInvariants(*this, Tree, IGT);
		}
	}

	return true;
}

/**
 * The policies of the container are inherited by its descendants, although the container node itself is always
 * non-spatial:
 *  - NonSpatial container: its children get non-spatial nodes and their descendants are inner entities, unless an
 *    entity sets Spatial again, which gives it a spatial node depending on the non-spatial one.
 *  - Persistent container: every descendant gets its own non-spatial node, and the grid packs them all in the
 *    container's non-spatial cell.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerContainerPoliciesTest, TEST_NAME_ROOT ".Compiler.Hierarchy.ContainerPoliciesAreInheritedByChildren", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerContainerPoliciesTest::RunTest(const FString& Parameters)
{
	FProcLHGrid ProcLHGrid;

	// NonSpatial container
	{
		FTestEntityTree Tree;
		const int32 Root = Tree.AddContainer(TEXT("Root"));
		Tree.Policy(Root, EEntityStreamingPolicy::NonSpatial);
		const int32 A = Tree.AddEntity(Root, TEXT("A"), FVector(0.0, 0.0, 0.0));
		Tree.Children(A, EChildrenStreamingPolicy::Discrete);
		Tree.AddEntity(A, TEXT("G"), FVector(100.0, 0.0, 0.0));
		const int32 S = Tree.AddEntity(A, TEXT("S"), FVector(1000000.0, 0.0, 0.0));
		Tree.Policy(S, EEntityStreamingPolicy::Spatial);
		const int32 B = Tree.AddEntity(Root, TEXT("B"), FVector(0.0, 1000000.0, 0.0));
		Tree.Policy(B, EEntityStreamingPolicy::Spatial);

		for (const bool bWithGrid : { false, true })
		{
			const TCHAR* Stage = bWithGrid ? TEXT("Grid") : TEXT("Front end");
			FIGT IGT;
			if (!CompileTree(*this, Tree, bWithGrid ? TArray<FGraphCompiler::IProcessor*>({ &ProcLHGrid }) : TArray<FGraphCompiler::IProcessor*>(), IGT))
			{
				return false;
			}

			if (!TestEqual(FString::Printf(TEXT("NonSpatial container, %s: container, A, A.S, B"), Stage), IGT.Num(), 4))
			{
				continue;
			}

			const int32 ACell = FindCell(IGT, TEXT("Root.A"));
			const int32 SCell = FindCell(IGT, TEXT("Root.A.S"));
			const int32 BCell = FindCell(IGT, TEXT("Root.B"));
			if (ACell == INDEX_NONE || SCell == INDEX_NONE || BCell == INDEX_NONE)
			{
				AddError(FString::Printf(TEXT("NonSpatial container, %s: missing A, A.S or B"), Stage));
				continue;
			}

			TestFalse(FString::Printf(TEXT("%s: the container is not spatial"), Stage), IGT[0].bIsSpatial);
			TestFalse(FString::Printf(TEXT("%s: A inherits NonSpatial from the container"), Stage), IGT[ACell].bIsSpatial);
			TestEqual(FString::Printf(TEXT("%s: A's child inherits NonSpatial and is an inner entity of A"), Stage), GetEntityIds(IGT[ACell].InnerEntities), FString(TEXT("Root.A.G")));
			TestEqual(FString::Printf(TEXT("%s: A depends on the container"), Stage), GetCellNames(IGT, IGT[ACell].Prerequisites), FString(TEXT("Root")));
			TestTrue(FString::Printf(TEXT("%s: a Spatial entity below a NonSpatial one is spatial"), Stage), IGT[SCell].bIsSpatial);
			TestEqual(FString::Printf(TEXT("%s: it depends on the NonSpatial entity"), Stage), GetCellNames(IGT, IGT[SCell].Prerequisites), FString(TEXT("Root.A")));
			TestTrue(FString::Printf(TEXT("%s: a Spatial child of a NonSpatial container is spatial"), Stage), IGT[BCell].bIsSpatial);
			TestEqual(FString::Printf(TEXT("%s: B depends on the container"), Stage), GetCellNames(IGT, IGT[BCell].Prerequisites), FString(TEXT("Root")));
			TestGraphInvariants(*this, Tree, IGT);
		}
	}

	// Persistent container
	{
		FTestEntityTree Tree;
		const int32 Root = Tree.AddContainer(TEXT("Root"));
		Tree.Policy(Root, EEntityStreamingPolicy::Persistent);
		const int32 A = Tree.AddEntity(Root, TEXT("A"), FVector(0.0, 0.0, 0.0));
		Tree.AddEntity(A, TEXT("G"), FVector(1000000.0, 0.0, 0.0));
		Tree.AddEntity(Root, TEXT("B"), FVector(0.0, 1000000.0, 0.0));

		FIGT Nodes;
		if (CompileTree(*this, Tree, {}, Nodes) && TestEqual(TEXT("Persistent container, front end: one node per entity"), Nodes.Num(), 4))
		{
			for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); NodeIndex++)
			{
				TestFalse(FString::Printf(TEXT("Persistent container: node %s is not spatial"), *GetCellName(Nodes, NodeIndex)), Nodes[NodeIndex].bIsSpatial);
			}

			const int32 GNode = FindCell(Nodes, TEXT("Root.A.G"));
			if (TestNotEqual(TEXT("Persistent container: A.G has its own node"), GNode, (int32)INDEX_NONE))
			{
				TestEqual(TEXT("Persistent container: A.G depends on A"), GetCellNames(Nodes, Nodes[GNode].Prerequisites), FString(TEXT("Root.A")));
			}
		}

		FIGT IGT;
		if (CompileTree(*this, Tree, { &ProcLHGrid }, IGT) && TestEqual(TEXT("Persistent container, grid: the container cell and one non-spatial cell"), IGT.Num(), 2))
		{
			const int32 NonSpatialCell = FindCell(IGT, TEXT("Root.A"));
			if (TestNotEqual(TEXT("Persistent container: A has a cell"), NonSpatialCell, (int32)INDEX_NONE))
			{
				TestFalse(TEXT("Persistent container: the cell is not spatial"), IGT[NonSpatialCell].bIsSpatial);
				TestEqual(TEXT("Persistent container: the children of the container are the root entities"), GetEntityIds(IGT[NonSpatialCell].Entities), FString(TEXT("Root.A,Root.B")));
				TestEqual(TEXT("Persistent container: deeper entities are inner entities"), GetEntityIds(IGT[NonSpatialCell].InnerEntities), FString(TEXT("Root.A.G")));
			}
			TestGraphInvariants(*this, Tree, IGT);
		}
	}

	return true;
}

/**
 * Root
 *   S                          Spatial (default)
 *     N        NonSpatial      inner entity of S
 *       X      Spatial         own spatial node, depends on S: the children policy is still Discrete
 *       Y                      inherits NonSpatial: inner entity of S
 *     A        Atomic children own node, depends on S
 *       I      Spatial         inner entity of A: Atomic wins over an explicit Spatial
 *       N      NonSpatial      inner entity of A
 *       P      Persistent      own non-spatial node, depends on A: Persistent wins over Atomic
 */
static void BuildMixedPolicyTree(FTestEntityTree& OutTree)
{
	const int32 Root = OutTree.AddContainer(TEXT("Root"));
	const int32 S = OutTree.AddEntity(Root, TEXT("S"), FVector(0.0, 0.0, 0.0));
	OutTree.Children(S, EChildrenStreamingPolicy::Discrete);
	const int32 N = OutTree.AddEntity(S, TEXT("N"), FVector(100.0, 0.0, 0.0));
	OutTree.Policy(N, EEntityStreamingPolicy::NonSpatial).Children(N, EChildrenStreamingPolicy::Discrete);
	const int32 X = OutTree.AddEntity(N, TEXT("X"), FVector(1000000.0, 0.0, 0.0));
	OutTree.Policy(X, EEntityStreamingPolicy::Spatial);
	const int32 Y = OutTree.AddEntity(N, TEXT("Y"), FVector(0.0, 100.0, 0.0));
	const int32 A = OutTree.AddEntity(S, TEXT("A"), FVector(0.0, 1000000.0, 0.0));
	OutTree.Children(A, EChildrenStreamingPolicy::Atomic);
	const int32 I = OutTree.AddEntity(A, TEXT("I"), FVector(1000000.0, 0.0, 0.0));
	OutTree.Policy(I, EEntityStreamingPolicy::Spatial);
	const int32 AN = OutTree.AddEntity(A, TEXT("N"), FVector(100.0, 0.0, 0.0));
	OutTree.Policy(AN, EEntityStreamingPolicy::NonSpatial);
	const int32 P = OutTree.AddEntity(A, TEXT("P"), FVector(0.0, 100.0, 0.0));
	OutTree.Policy(P, EEntityStreamingPolicy::Persistent);

	OutTree.Asset(S, TEXT("Shared")).Asset(X, TEXT("Shared")).Asset(Y, TEXT("OnlyY")).Asset(I, TEXT("Shared")).Asset(P, TEXT("OnlyP"));
}

/**
 * Policies mixed in one subtree (see BuildMixedPolicyTree): which rule wins when several apply to an entity, and how
 * a Persistent entity deep in the tree turns its whole chain of ancestor nodes non-spatial while a spatial node
 * created before it stays spatial.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerMixedPoliciesTest, TEST_NAME_ROOT ".Compiler.Hierarchy.MixedPoliciesInOneSubtree", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerMixedPoliciesTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	BuildMixedPolicyTree(Tree);

	{
		FIGT Nodes;
		if (!CompileTree(*this, Tree, {}, Nodes))
		{
			return false;
		}

		if (TestEqual(TEXT("Front end nodes: container, S, S.N.X, S.A, S.A.P"), Nodes.Num(), 5))
		{
			const int32 SNode = FindCell(Nodes, TEXT("Root.S"));
			const int32 XNode = FindCell(Nodes, TEXT("Root.S.N.X"));
			const int32 ANode = FindCell(Nodes, TEXT("Root.S.A"));
			const int32 PNode = FindCell(Nodes, TEXT("Root.S.A.P"));
			if (SNode == INDEX_NONE || XNode == INDEX_NONE || ANode == INDEX_NONE || PNode == INDEX_NONE)
			{
				AddError(TEXT("Front end: missing S, S.N.X, S.A or S.A.P node"));
			}
			else
			{
				TestEqual(TEXT("NonSpatial entities below S are inner entities of S"), GetEntityIds(Nodes[SNode].InnerEntities), FString(TEXT("Root.S.N,Root.S.N.Y")));
				TestFalse(TEXT("S is not spatial: it has a Persistent descendant"), Nodes[SNode].bIsSpatial);

				TestTrue(TEXT("A Spatial child of a NonSpatial inner entity is spatial"), Nodes[XNode].bIsSpatial);
				TestEqual(TEXT("It depends on the node its parent is an inner entity of"), GetCellNames(Nodes, Nodes[XNode].Prerequisites), FString(TEXT("Root.S")));

				TestEqual(TEXT("Below Atomic, Spatial and NonSpatial children are inner entities"), GetEntityIds(Nodes[ANode].InnerEntities), FString(TEXT("Root.S.A.I,Root.S.A.N")));
				TestFalse(TEXT("A is not spatial: it has a Persistent child"), Nodes[ANode].bIsSpatial);
				TestEqual(TEXT("A depends on S"), GetCellNames(Nodes, Nodes[ANode].Prerequisites), FString(TEXT("Root.S")));
				TestTrue(TEXT("A's bounds include its far inner entity"), Nodes[ANode].Bounds.Max.X >= 1000000.0);

				TestFalse(TEXT("A Persistent child of an Atomic entity is not spatial"), Nodes[PNode].bIsSpatial);
				TestEqual(TEXT("It has its own node, which depends on A"), GetCellNames(Nodes, Nodes[PNode].Prerequisites), FString(TEXT("Root.S.A")));
			}

			TestGraphInvariants(*this, Tree, Nodes);
		}
	}

	{
		FProcLHGrid ProcLHGrid;
		FIGT IGT;
		if (!CompileTree(*this, Tree, { &ProcLHGrid }, IGT))
		{
			return false;
		}

		if (TestEqual(TEXT("Grid cells: container, non-spatial, S.N.X"), IGT.Num(), 3))
		{
			const int32 NonSpatialCell = FindCell(IGT, TEXT("Root.S"));
			const int32 XCell = FindCell(IGT, TEXT("Root.S.N.X"));
			if (NonSpatialCell == INDEX_NONE || XCell == INDEX_NONE)
			{
				AddError(TEXT("Grid: missing S or S.N.X cell"));
			}
			else
			{
				TestFalse(TEXT("S's cell is not spatial"), IGT[NonSpatialCell].bIsSpatial);
				TestEqual(TEXT("S is the only root entity of the non-spatial cell"), GetEntityIds(IGT[NonSpatialCell].Entities), FString(TEXT("Root.S")));
				TestEqual(TEXT("Everything else below S but X is an inner entity of the non-spatial cell"), GetEntityIds(IGT[NonSpatialCell].InnerEntities), FString(TEXT("Root.S.A,Root.S.A.I,Root.S.A.N,Root.S.A.P,Root.S.N,Root.S.N.Y")));
				TestTrue(TEXT("X's cell is spatial"), IGT[XCell].bIsSpatial);
				TestEqual(TEXT("X's cell depends on the non-spatial cell"), GetCellNames(IGT, IGT[XCell].Prerequisites), FString(TEXT("Root.S")));
			}

			TestGraphInvariants(*this, Tree, IGT);
		}
	}

	return true;
}

/**
 * Streaming distance overrides at several levels: a distance set on the container is the default of the whole
 * hierarchy, and each override applies to the entity and its descendants until the next one. The distance of a node
 * is the distance of its root entity: an override on an inner entity is recorded on the entity but does not change
 * the node, and it is inherited by the nodes created below that inner entity.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerDistanceOverridesTest, TEST_NAME_ROOT ".Compiler.Hierarchy.StreamingDistanceOverridesAtSeveralLevels", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerDistanceOverridesTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	Tree.Distance(Root, 5000.0);
	const int32 A = Tree.AddEntity(Root, TEXT("A"), FVector(0.0, 0.0, 0.0));
	Tree.Children(A, EChildrenStreamingPolicy::Discrete);
	const int32 B = Tree.AddEntity(A, TEXT("B"), FVector(1000000.0, 0.0, 0.0));
	Tree.Children(B, EChildrenStreamingPolicy::Discrete).Distance(B, 1000.0);
	const int32 C = Tree.AddEntity(B, TEXT("C"), FVector(1000000.0, 0.0, 0.0));
	Tree.Children(C, EChildrenStreamingPolicy::Discrete);
	const int32 D = Tree.AddEntity(C, TEXT("D"), FVector(1000000.0, 0.0, 0.0));
	Tree.Distance(D, 20000.0);
	const int32 T = Tree.AddEntity(Root, TEXT("T"), FVector(0.0, 1000000.0, 0.0));
	Tree.Children(T, EChildrenStreamingPolicy::Atomic);
	const int32 I = Tree.AddEntity(T, TEXT("I"), FVector(100.0, 0.0, 0.0));
	Tree.Distance(I, 9000.0);
	Tree.AddEntity(I, TEXT("J"), FVector(100.0, 0.0, 0.0));
	const int32 K = Tree.AddEntity(T, TEXT("K"), FVector(0.0, 100.0, 0.0));
	Tree.Children(K, EChildrenStreamingPolicy::Discrete).Distance(K, 7000.0);
	Tree.AddEntity(K, TEXT("L"), FVector(0.0, 0.0, 1000000.0));

	struct FExpected
	{
		const TCHAR* EntityId;
		double NodeDistance;
		double CellDistance;
	};

	const FExpected ExpectedNodes[] =
	{
		{ TEXT("Root.A"), 5000.0, 8192.0 },			// inherits the container's
		{ TEXT("Root.A.B"), 1000.0, 1024.0 },		// overrides
		{ TEXT("Root.A.B.C"), 1000.0, 1024.0 },		// inherits B's
		{ TEXT("Root.A.B.C.D"), 20000.0, 32768.0 },	// overrides again
		{ TEXT("Root.T"), 5000.0, 8192.0 },			// not changed by its inner entities
		{ TEXT("Root.T.K.L"), 7000.0, 8192.0 },		// inherits the distance of the inner entity K
	};

	{
		FIGT Nodes;
		if (!CompileTree(*this, Tree, {}, Nodes))
		{
			return false;
		}

		TestEqual(TEXT("Front end node count"), Nodes.Num(), 1 + (int32)UE_ARRAY_COUNT(ExpectedNodes));
		TestEqual(TEXT("The container node uses its own distance"), Nodes[0].StreamingDistance, 5000.0);

		for (const FExpected& Expected : ExpectedNodes)
		{
			const int32 Node = FindCell(Nodes, Expected.EntityId);
			if (TestNotEqual(FString::Printf(TEXT("%s has a node"), Expected.EntityId), Node, (int32)INDEX_NONE))
			{
				TestEqual(FString::Printf(TEXT("%s node streaming distance"), Expected.EntityId), Nodes[Node].StreamingDistance, Expected.NodeDistance);
				TestEqual(FString::Printf(TEXT("%s entity streaming distance"), Expected.EntityId), Nodes[Node].Entities[0].StreamingDistance, Expected.NodeDistance);
			}
		}

		const int32 TNode = FindCell(Nodes, TEXT("Root.T"));
		if (TestNotEqual(TEXT("T has a node"), TNode, (int32)INDEX_NONE))
		{
			// CellDistance is not used for inner entities
			const FExpected ExpectedInnerEntities[] = { { TEXT("Root.T.I"), 9000.0, 0.0 }, { TEXT("Root.T.I.J"), 9000.0, 0.0 }, { TEXT("Root.T.K"), 7000.0, 0.0 } };
			for (const FExpected& Expected : ExpectedInnerEntities)
			{
				const int32 InnerIndex = FindInnerEntity(Nodes[TNode], Expected.EntityId);
				if (TestNotEqual(FString::Printf(TEXT("%s is an inner entity of T"), Expected.EntityId), InnerIndex, (int32)INDEX_NONE))
				{
					TestEqual(FString::Printf(TEXT("%s inner entity streaming distance"), Expected.EntityId), Nodes[TNode].InnerEntities[InnerIndex].StreamingDistance, Expected.NodeDistance);
				}
			}
		}
	}

	{
		FProcLHGrid ProcLHGrid;
		FIGT IGT;
		if (!CompileTree(*this, Tree, { &ProcLHGrid }, IGT))
		{
			return false;
		}

		for (const FExpected& Expected : ExpectedNodes)
		{
			const int32 Cell = FindCell(IGT, Expected.EntityId);
			if (TestNotEqual(FString::Printf(TEXT("%s has a cell"), Expected.EntityId), Cell, (int32)INDEX_NONE))
			{
				TestEqual(FString::Printf(TEXT("%s cell streaming distance"), Expected.EntityId), IGT[Cell].StreamingDistance, Expected.CellDistance);
			}
		}

		TestGraphInvariants(*this, Tree, IGT);
	}

	return true;
}

/**
 * Bounds through rotated and scaled parents: node bounds are the axis aligned box of the entity's local bounds once
 * transformed to level space by the whole parent chain.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerBoundsTransformTest, TEST_NAME_ROOT ".Compiler.Hierarchy.BoundsFollowParentRotationAndScale", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerBoundsTransformTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	const int32 P = Tree.AddEntity(Root, TEXT("P"), FVector::ZeroVector);
	Tree.Children(P, EChildrenStreamingPolicy::Discrete).Transform(P, FTransform(FRotator(0.0, 90.0, 0.0), FVector(1000.0, 0.0, 0.0), FVector(2.0)));	// yaw 90: +X becomes +Y
	Tree.AddEntity(P, TEXT("C"), FVector(100.0, 0.0, 0.0));

	FIGT Nodes;
	if (!CompileTree(*this, Tree, {}, Nodes))
	{
		return false;
	}

	const int32 PNode = FindCell(Nodes, TEXT("Root.P"));
	const int32 CNode = FindCell(Nodes, TEXT("Root.P.C"));
	if (PNode == INDEX_NONE || CNode == INDEX_NONE)
	{
		AddError(TEXT("Missing P or C node"));
		return false;
	}

	const double Tolerance = 0.01;
	TestTrue(TEXT("C is 100 cm along P's X axis: scaled to 200 cm and rotated to +Y, with a box twice as big"), Nodes[CNode].Bounds.Equals(FBox(FVector(900.0, 100.0, -100.0), FVector(1100.0, 300.0, 100.0)), Tolerance));
	TestTrue(TEXT("P's bounds are its own scaled box plus C's"), Nodes[PNode].Bounds.Equals(FBox(FVector(900.0, -100.0, -100.0), FVector(1100.0, 300.0, 100.0)), Tolerance));

	return true;
}

/**
 * Grid cell size: the streaming distance of a node is rounded up to a power of two between 1 and 2^30, and that size
 * becomes the streaming distance of the cell. A power of two is kept as is; 0 and negative distances give a cell of 1.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerGridCellSizeTest, TEST_NAME_ROOT ".Compiler.Grid.StreamingDistanceIsRoundedUpToAPowerOfTwo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerGridCellSizeTest::RunTest(const FString& Parameters)
{
	struct FCase
	{
		const TCHAR* Name;
		double StreamingDistance;
		double ExpectedCellSize;
	};

	const FCase Cases[] =
	{
		{ TEXT("Zero"), 0.0, 1.0 },
		{ TEXT("Negative"), -5.0, 1.0 },
		{ TEXT("Half"), 0.5, 1.0 },
		{ TEXT("One"), 1.0, 1.0 },
		{ TEXT("PowerOfTwo"), 4096.0, 4096.0 },
		{ TEXT("AbovePowerOfTwo"), 4097.0, 8192.0 },
		{ TEXT("Huge"), 1.0e12, 1073741824.0 },
	};

	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	for (int32 CaseIndex = 0; CaseIndex < (int32)UE_ARRAY_COUNT(Cases); CaseIndex++)
	{
		const int32 Entity = Tree.AddEntity(Root, Cases[CaseIndex].Name, FVector(CaseIndex * 10000000.0, 0.0, 0.0));	// 100 km apart
		Tree.Distance(Entity, Cases[CaseIndex].StreamingDistance);
	}

	FProcLHGrid ProcLHGrid;
	FIGT IGT;
	if (!CompileTree(*this, Tree, { &ProcLHGrid }, IGT))
	{
		return false;
	}

	TestEqual(TEXT("The container cell and one cell per entity"), IGT.Num(), 1 + (int32)UE_ARRAY_COUNT(Cases));
	for (const FCase& Case : Cases)
	{
		const int32 Cell = FindCell(IGT, FString(TEXT("Root.")) + Case.Name);
		if (TestNotEqual(FString::Printf(TEXT("%s has a cell"), Case.Name), Cell, (int32)INDEX_NONE))
		{
			TestTrue(FString::Printf(TEXT("%s cell is spatial"), Case.Name), IGT[Cell].bIsSpatial);
			TestEqual(FString::Printf(TEXT("%s (distance %.1f) cell streaming distance"), Case.Name, Case.StreamingDistance), IGT[Cell].StreamingDistance, Case.ExpectedCellSize);
		}
	}

	TestGraphInvariants(*this, Tree, IGT);

	return true;
}

/**
 * Which grid cell an entity falls in. The cell is picked from the center of the bounds, on a grid level that depends
 * on their size:
 *  - Bounds up to one cell wide (4096 for the default distance) are on level 0, wider ones on a coarser level, and
 *    entities on different levels are never packed together even at the same place.
 *  - Coordinates are floored, so the cell boundaries are at multiples of the cell size on both sides of the origin:
 *    two entities 1 m apart on each side of a boundary are in different cells.
 *  - An entity without bounds is placed by its pivot.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerGridBoundsTest, TEST_NAME_ROOT ".Compiler.Grid.BoundsDecideGridLevelAndCell", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerGridBoundsTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));

	// Level 0, cell (0, 0, 0)
	Tree.AddEntity(Root, TEXT("A"), FVector(1000.0, 1000.0, 1000.0));
	const int32 B = Tree.AddEntity(Root, TEXT("B"), FVector(2048.0, 2048.0, 2048.0));
	Tree.Bounds(B, FBox(FVector(-2048.0), FVector(2048.0)));	// exactly one cell wide
	const int32 G = Tree.AddEntity(Root, TEXT("G"), FVector(1000.0, 1000.0, 1000.0));
	Tree.NoBounds(G);

	// Level 1 (8192 cells), cell (0, 0, 0)
	const int32 C = Tree.AddEntity(Root, TEXT("C"), FVector(2048.0, 2048.0, 2048.0));
	Tree.Bounds(C, FBox(FVector(-2049.0), FVector(2049.0)));	// 2 cm wider than a cell
	const int32 D = Tree.AddEntity(Root, TEXT("D"), FVector(6000.0, 6000.0, 6000.0));
	Tree.Bounds(D, FBox(FVector(-2500.0), FVector(2500.0)));

	// Level 0, cell (-1, 0, 0)
	Tree.AddEntity(Root, TEXT("E"), FVector(-100.0, 1000.0, 1000.0));
	Tree.AddEntity(Root, TEXT("F"), FVector(-10.0, 1000.0, 1000.0));	// its box crosses X = 0, its center does not

	FProcLHGrid ProcLHGrid;
	FIGT IGT;
	if (!CompileTree(*this, Tree, { &ProcLHGrid }, IGT))
	{
		return false;
	}

	if (!TestEqual(TEXT("The container cell and three spatial cells"), IGT.Num(), 4))
	{
		return false;
	}

	TestEqual(TEXT("Cells"), GetCellNames(IGT, IGT[0].Dependents), FString(TEXT("Root.A+Root.B+Root.G,Root.C+Root.D,Root.E+Root.F")));

	const int32 ACell = FindCell(IGT, TEXT("Root.A"));
	const int32 CCell = FindCell(IGT, TEXT("Root.C"));
	const int32 ECell = FindCell(IGT, TEXT("Root.E"));
	if (ACell == INDEX_NONE || CCell == INDEX_NONE || ECell == INDEX_NONE)
	{
		AddError(TEXT("Missing A, C or E cell"));
		return false;
	}

	TestTrue(TEXT("Cell bounds are the union of the entity bounds (A, B, G)"), IGT[ACell].Bounds.Equals(FBox(FVector(0.0), FVector(4096.0))));
	TestTrue(TEXT("Cell bounds are the union of the entity bounds (C, D)"), IGT[CCell].Bounds.Equals(FBox(FVector(-1.0), FVector(8500.0))));
	TestTrue(TEXT("Cell bounds are the union of the entity bounds (E, F)"), IGT[ECell].Bounds.Equals(FBox(FVector(-150.0, 950.0, 950.0), FVector(40.0, 1050.0, 1050.0))));
	TestEqual(TEXT("A coarser grid level keeps the cell size as streaming distance"), IGT[CCell].StreamingDistance, 4096.0);

	TestGraphInvariants(*this, Tree, IGT);

	return true;
}

/**
 * A spatial parent is only packed with the children that share its grid coordinates when all its dependents do. As
 * soon as one dependent is elsewhere (here on another grid, because of a different streaming distance), the parent
 * gets a cell of its own, so that a cell is never both before and after another one:
 *  - P with a near child and a child on another grid: three cells, P's cell is the prerequisite of both.
 *  - N and its grandchild E on the same coordinates, with D between them on another grid: N and E are not merged,
 *    which would make a cycle with D's cell, and the cells form the chain N -> D -> E.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerGridCellIndexTest, TEST_NAME_ROOT ".Compiler.Grid.ParentWithDependentsElsewhereGetsItsOwnCell", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerGridCellIndexTest::RunTest(const FString& Parameters)
{
	FProcLHGrid ProcLHGrid;

	{
		FTestEntityTree Tree;
		const int32 Root = Tree.AddContainer(TEXT("Root"));
		const int32 P = Tree.AddEntity(Root, TEXT("P"), FVector(500.0, 500.0, 500.0));
		Tree.Children(P, EChildrenStreamingPolicy::Discrete);
		Tree.AddEntity(P, TEXT("Near"), FVector(100.0, 0.0, 0.0));
		const int32 Other = Tree.AddEntity(P, TEXT("Other"), FVector(0.0, 0.0, 0.0));
		Tree.Distance(Other, 10000.0);

		FIGT IGT;
		if (!CompileTree(*this, Tree, { &ProcLHGrid }, IGT))
		{
			return false;
		}

		if (TestEqual(TEXT("Cells: container, P, P.Near, P.Other"), IGT.Num(), 4))
		{
			const int32 PCell = FindCell(IGT, TEXT("Root.P"));
			const int32 NearCell = FindCell(IGT, TEXT("Root.P.Near"));
			if (TestNotEqual(TEXT("P has a cell"), PCell, (int32)INDEX_NONE) && TestNotEqual(TEXT("The near child is not an inner entity of P's cell"), NearCell, (int32)INDEX_NONE))
			{
				TestTrue(TEXT("P's cell holds only P"), IGT[PCell].Entities.Num() == 1 && IGT[PCell].InnerEntities.IsEmpty());
				TestEqual(TEXT("P's cell dependents"), GetCellNames(IGT, IGT[PCell].Dependents), FString(TEXT("Root.P.Near,Root.P.Other")));
				TestEqual(TEXT("The near child's cell depends on P's cell"), GetCellNames(IGT, IGT[NearCell].Prerequisites), FString(TEXT("Root.P")));
				TestEqual(TEXT("P's cell is on the 4096 grid"), IGT[PCell].StreamingDistance, 4096.0);
				TestEqual(TEXT("The near child's cell is on the 4096 grid"), IGT[NearCell].StreamingDistance, 4096.0);
			}
			TestGraphInvariants(*this, Tree, IGT);
		}
	}

	{
		FTestEntityTree Tree;
		const int32 Root = Tree.AddContainer(TEXT("Root"));
		const int32 N = Tree.AddEntity(Root, TEXT("N"), FVector(500.0, 500.0, 500.0));
		Tree.Children(N, EChildrenStreamingPolicy::Discrete);
		const int32 D = Tree.AddEntity(N, TEXT("D"), FVector(0.0, 0.0, 0.0));
		Tree.Children(D, EChildrenStreamingPolicy::Discrete).Distance(D, 10000.0);
		const int32 E = Tree.AddEntity(D, TEXT("E"), FVector(0.0, 0.0, 0.0));
		Tree.Distance(E, 3200.0);

		FIGT IGT;
		if (!CompileTree(*this, Tree, { &ProcLHGrid }, IGT))
		{
			return false;
		}

		if (TestEqual(TEXT("Cells: container, N, N.D, N.D.E"), IGT.Num(), 4))
		{
			const int32 NCell = FindCell(IGT, TEXT("Root.N"));
			const int32 DCell = FindCell(IGT, TEXT("Root.N.D"));
			const int32 ECell = FindCell(IGT, TEXT("Root.N.D.E"));
			if (NCell == INDEX_NONE || DCell == INDEX_NONE || ECell == INDEX_NONE)
			{
				AddError(TEXT("Missing N, N.D or N.D.E cell"));
			}
			else
			{
				TestEqual(TEXT("N's cell depends on the container cell"), GetCellNames(IGT, IGT[NCell].Prerequisites), FString(TEXT("Root")));
				TestEqual(TEXT("D's cell depends on N's cell"), GetCellNames(IGT, IGT[DCell].Prerequisites), FString(TEXT("Root.N")));
				TestEqual(TEXT("E's cell depends on D's cell"), GetCellNames(IGT, IGT[ECell].Prerequisites), FString(TEXT("Root.N.D")));
				TestEqual(TEXT("N and E are on the same grid"), IGT[NCell].StreamingDistance, IGT[ECell].StreamingDistance);
				TestEqual(TEXT("D is on another grid"), IGT[DCell].StreamingDistance, 16384.0);
			}
			TestGraphInvariants(*this, Tree, IGT);
		}
	}

	return true;
}

/**
 * Entities of different branches that share grid coordinates are packed in one cell, which then has several
 * prerequisites: here X, a child of the container, and Near, a child of P, where P has its own cell. The shared cell
 * loads after both the container cell and P's cell, and P's cell bounds grow over X although P does not own it. This
 * is also the only way the graph stops being a tree, so it covers the cycle detection on a diamond.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerGridCousinsTest, TEST_NAME_ROOT ".Compiler.Grid.CousinsOnTheSameCoordinatesShareACellWithTwoPrerequisites", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerGridCousinsTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	Tree.AddEntity(Root, TEXT("X"), FVector(700.0, 500.0, 500.0));
	const int32 P = Tree.AddEntity(Root, TEXT("P"), FVector(500.0, 500.0, 500.0));
	Tree.Children(P, EChildrenStreamingPolicy::Discrete);
	Tree.AddEntity(P, TEXT("Near"), FVector(100.0, 0.0, 0.0));
	const int32 Other = Tree.AddEntity(P, TEXT("Other"), FVector(0.0, 0.0, 0.0));
	Tree.Distance(Other, 10000.0);	// on another grid, which gives P its own cell

	FProcLHGrid ProcLHGrid;
	FProcMergeAssets ProcMergeAssets;
	FIGT IGT;
	if (!CompileTree(*this, Tree, { &ProcLHGrid, &ProcMergeAssets }, IGT))
	{
		return false;
	}

	if (!TestEqual(TEXT("Cells: container, X + P.Near, P, P.Other"), IGT.Num(), 4))
	{
		return false;
	}

	const int32 SharedCell = FindCell(IGT, TEXT("Root.X"));
	const int32 PCell = FindCell(IGT, TEXT("Root.P"));
	if (SharedCell == INDEX_NONE || PCell == INDEX_NONE)
	{
		AddError(TEXT("Missing X or P cell"));
		return false;
	}

	TestEqual(TEXT("X and P.Near are the root entities of one cell"), GetEntityIds(IGT[SharedCell].Entities), FString(TEXT("Root.P.Near,Root.X")));
	TestTrue(TEXT("The shared cell has no inner entities"), IGT[SharedCell].InnerEntities.IsEmpty());
	TestEqual(TEXT("The shared cell has two prerequisites"), GetCellNames(IGT, IGT[SharedCell].Prerequisites), FString(TEXT("Root,Root.P")));
	TestEqual(TEXT("The shared cell Guid combines its root entities in sorted order"), IGT[SharedCell].Guid, GetCombinedEntityGuids({ TEXT("Root.X"), TEXT("Root.P.Near") }));
	TestEqual(TEXT("The container cell dependents"), GetCellNames(IGT, IGT[0].Dependents), FString(TEXT("Root.P,Root.P.Near+Root.X")));
	TestEqual(TEXT("P's cell dependents"), GetCellNames(IGT, IGT[PCell].Dependents), FString(TEXT("Root.P.Near+Root.X,Root.P.Other")));
	TestEqual(TEXT("P's cell bounds grow over X, an entity of another branch"), IGT[PCell].Bounds.Max.X, 750.0);

	TestGraphInvariants(*this, Tree, IGT);

	return true;
}

/**
 * More than two containers, of different kinds, in one level: a regular one, one without children, one whose only
 * entity is on the same grid coordinates as an entity of the first, and an Atomic one. Each keeps its own cells, the
 * root cells are wherever the hierarchy order puts them (not only at index 0), and the order of the containers in the
 * level changes the order of the cells but nothing else.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerSeveralContainersTest, TEST_NAME_ROOT ".Compiler.Grid.SeveralContainersOfDifferentKinds", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerSeveralContainersTest::RunTest(const FString& Parameters)
{
	auto AddContainer = [](FTestEntityTree& InOutTree, int32 InContainer)
	{
		switch (InContainer)
		{
		case 1:
		{
			const int32 Container = InOutTree.AddContainer(TEXT("C1"));
			InOutTree.AddEntity(Container, TEXT("A"), FVector(100.0, 0.0, 0.0));
			InOutTree.AddEntity(Container, TEXT("B"), FVector(1000.0, 0.0, 0.0));
			break;
		}
		case 2:
			InOutTree.AddContainer(TEXT("C2"));
			break;
		case 3:
		{
			const int32 Container = InOutTree.AddContainer(TEXT("C3"));
			InOutTree.AddEntity(Container, TEXT("A"), FVector(100.0, 0.0, 0.0));
			break;
		}
		case 4:
		{
			const int32 Container = InOutTree.AddContainer(TEXT("C4"));
			InOutTree.Children(Container, EChildrenStreamingPolicy::Atomic);
			InOutTree.AddEntity(Container, TEXT("A"), FVector(100.0, 0.0, 0.0));
			InOutTree.AddEntity(Container, TEXT("B"), FVector(1000000.0, 0.0, 0.0));
			break;
		}
		}
	};

	FTestEntityTree Tree;
	FTestEntityTree ReversedTree;
	for (int32 Container = 1; Container <= 4; Container++)
	{
		AddContainer(Tree, Container);
		AddContainer(ReversedTree, 5 - Container);
	}

	FProcLHGrid ProcLHGrid;
	FProcMergeAssets ProcMergeAssets;
	FIGT IGT;
	FIGT ReversedIGT;
	if (!CompileTree(*this, Tree, { &ProcLHGrid, &ProcMergeAssets }, IGT) || !CompileTree(*this, ReversedTree, { &ProcLHGrid, &ProcMergeAssets }, ReversedIGT))
	{
		return false;
	}

	if (!TestEqual(TEXT("Cells: C1, C1.A + C1.B, C2, C3, C3.A, C4, C4.A + C4.B"), IGT.Num(), 7))
	{
		return false;
	}

	const TArray<int32> RootCells = FGraphCompiler::GetRootNodeIndices(IGT);
	TestEqual(TEXT("One root cell per container"), GetCellNames(IGT, RootCells), FString(TEXT("C1,C2,C3,C4")));
	TestTrue(TEXT("Root cells follow the hierarchy order: 0, 2, 3, 5"), RootCells == TArray<int32>({ 0, 2, 3, 5 }));

	const int32 C1ACell = FindCell(IGT, TEXT("C1.A"));
	const int32 C2Cell = FindCell(IGT, TEXT("C2"));
	const int32 C3ACell = FindCell(IGT, TEXT("C3.A"));
	const int32 C4ACell = FindCell(IGT, TEXT("C4.A"));
	if (C1ACell == INDEX_NONE || C2Cell == INDEX_NONE || C3ACell == INDEX_NONE || C4ACell == INDEX_NONE)
	{
		AddError(TEXT("Missing C1.A, C2, C3.A or C4.A cell"));
		return false;
	}

	TestEqual(TEXT("C1: nearby siblings share a cell"), GetEntityIds(IGT[C1ACell].Entities), FString(TEXT("C1.A,C1.B")));
	TestTrue(TEXT("C2: a container without children is a cell without edges"), IGT[C2Cell].Dependents.IsEmpty() && IGT[C2Cell].Prerequisites.IsEmpty());
	TestEqual(TEXT("C3: its entity is not packed with C1's entities on the same coordinates"), GetEntityIds(IGT[C3ACell].Entities), FString(TEXT("C3.A")));
	TestEqual(TEXT("C3: its cell depends on its own container"), GetCellNames(IGT, IGT[C3ACell].Prerequisites), FString(TEXT("C3")));
	TestEqual(TEXT("C4: the children of an Atomic container share its non-spatial cell"), GetEntityIds(IGT[C4ACell].Entities), FString(TEXT("C4.A,C4.B")));
	TestFalse(TEXT("C4: that cell is not spatial"), IGT[C4ACell].bIsSpatial);
	TestEqual(TEXT("C4: that cell depends on its own container"), GetCellNames(IGT, IGT[C4ACell].Prerequisites), FString(TEXT("C4")));

	TestGraphInvariants(*this, Tree, IGT);
	TestGraphInvariants(*this, ReversedTree, ReversedIGT);

	// The order of the containers
	TArray<FString> Cells = DescribeGraph(IGT);
	TArray<FString> ReversedCells = DescribeGraph(ReversedIGT);
	TestTrue(TEXT("Reversing the containers changes the order of the cells"), Cells != ReversedCells);
	Cells.Sort();
	ReversedCells.Sort();
	if (TestEqual(TEXT("Reversing the containers keeps the cell count"), ReversedCells.Num(), Cells.Num()))
	{
		for (int32 CellIndex = 0; CellIndex < Cells.Num(); CellIndex++)
		{
			TestEqual(TEXT("Reversing the containers keeps every cell: entities, Guid, bounds, assets, edges"), ReversedCells[CellIndex], Cells[CellIndex]);
		}
	}

	return true;
}

/**
 * Assets per node and per entity: a node lists the assets of its root entity and of all its inner entities, once per
 * entity that uses them, and each entity record keeps its own list. The grid makes the list of a cell unique.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerAssetsGatheringTest, TEST_NAME_ROOT ".Compiler.Hierarchy.AssetsAreGatheredPerNodeAndPerEntity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerAssetsGatheringTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	Tree.Asset(Root, TEXT("OfRoot"));
	const int32 T = Tree.AddEntity(Root, TEXT("T"), FVector(0.0, 0.0, 0.0));
	Tree.Children(T, EChildrenStreamingPolicy::Atomic).Asset(T, TEXT("OfT"));
	const int32 I = Tree.AddEntity(T, TEXT("I"), FVector(100.0, 0.0, 0.0));
	Tree.Asset(I, TEXT("OfInner"));
	const int32 J = Tree.AddEntity(T, TEXT("J"), FVector(200.0, 0.0, 0.0));
	Tree.Asset(J, TEXT("OfInner")).Asset(J, TEXT("OfT"));

	{
		FIGT Nodes;
		if (!CompileTree(*this, Tree, {}, Nodes))
		{
			return false;
		}

		const int32 TNode = FindCell(Nodes, TEXT("Root.T"));
		if (TestNotEqual(TEXT("T has a node"), TNode, (int32)INDEX_NONE))
		{
			TestEqual(TEXT("Front end: the container node lists the container assets"), GetAssetNames(Nodes[0].Assets), FString(TEXT("OfRoot")));
			TestEqual(TEXT("Front end: a node lists the assets of its entities, duplicates included"), GetAssetNames(Nodes[TNode].Assets), FString(TEXT("OfInner,OfInner,OfT,OfT")));
			TestEqual(TEXT("The root entity record lists its own assets"), GetAssetNames(Nodes[TNode].Entities[0].Assets), FString(TEXT("OfT")));

			const int32 JIndex = FindInnerEntity(Nodes[TNode], TEXT("Root.T.J"));
			if (TestNotEqual(TEXT("J is an inner entity of T"), JIndex, (int32)INDEX_NONE))
			{
				TestEqual(TEXT("An inner entity record lists its own assets"), GetAssetNames(Nodes[TNode].InnerEntities[JIndex].Assets), FString(TEXT("OfInner,OfT")));
			}
		}
	}

	{
		FProcLHGrid ProcLHGrid;
		FIGT IGT;
		if (!CompileTree(*this, Tree, { &ProcLHGrid }, IGT))
		{
			return false;
		}

		const int32 TCell = FindCell(IGT, TEXT("Root.T"));
		if (TestNotEqual(TEXT("T has a cell"), TCell, (int32)INDEX_NONE))
		{
			TestEqual(TEXT("Grid: a cell lists each asset once"), GetAssetNames(IGT[TCell].Assets), FString(TEXT("OfInner,OfT")));
			TestEqual(TEXT("Grid: the container cell keeps the container assets"), GetAssetNames(IGT[0].Assets), FString(TEXT("OfRoot")));
		}
	}

	return true;
}

/**
 * Asset merging over several levels: hoisting goes bottom-up, so an asset used by every cell below a branch climbs
 * as high as every dependent has it: Shared reaches the container cell, Branch stops on A's cell because B does not
 * use it.
 * The removal only looks one level down: Shared is removed from A's and B's cells, but A's cell no longer lists it
 * when its own dependents are visited, so A1 and A2 keep it. This is redundant, not wrong: the test records it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerMergeAssetsLevelsTest, TEST_NAME_ROOT ".Compiler.MergeAssets.HoistingOverSeveralLevels", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerMergeAssetsLevelsTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	const int32 A = Tree.AddEntity(Root, TEXT("A"), FVector(0.0, 0.0, 0.0));
	Tree.Children(A, EChildrenStreamingPolicy::Discrete);
	const int32 A1 = Tree.AddEntity(A, TEXT("A1"), FVector(1000000.0, 0.0, 0.0));
	const int32 A2 = Tree.AddEntity(A, TEXT("A2"), FVector(-1000000.0, 0.0, 0.0));
	const int32 B = Tree.AddEntity(Root, TEXT("B"), FVector(0.0, 1000000.0, 0.0));
	Tree.Asset(A1, TEXT("Shared")).Asset(A1, TEXT("Branch"));
	Tree.Asset(A2, TEXT("Shared")).Asset(A2, TEXT("Branch"));
	Tree.Asset(B, TEXT("Shared"));

	FProcLHGrid ProcLHGrid;
	FProcMergeAssets ProcMergeAssets;
	FIGT IGT;
	if (!CompileTree(*this, Tree, { &ProcLHGrid, &ProcMergeAssets }, IGT))
	{
		return false;
	}

	const int32 ACell = FindCell(IGT, TEXT("Root.A"));
	const int32 A1Cell = FindCell(IGT, TEXT("Root.A.A1"));
	const int32 A2Cell = FindCell(IGT, TEXT("Root.A.A2"));
	const int32 BCell = FindCell(IGT, TEXT("Root.B"));
	if (!TestEqual(TEXT("Cells: container, A, A1, A2, B"), IGT.Num(), 5) || ACell == INDEX_NONE || A1Cell == INDEX_NONE || A2Cell == INDEX_NONE || BCell == INDEX_NONE)
	{
		AddError(TEXT("Expected one cell per entity"));
		return false;
	}

	TestEqual(TEXT("The asset used by every branch reaches the container cell"), GetAssetNames(IGT[0].Assets), FString(TEXT("Shared")));
	TestEqual(TEXT("The asset used by A's children only stops on A's cell"), GetAssetNames(IGT[ACell].Assets), FString(TEXT("Branch")));
	TestEqual(TEXT("B's cell has nothing left"), GetAssetNames(IGT[BCell].Assets), FString());
	TestEqual(TEXT("A1 loses Branch but keeps Shared, hoisted two levels up"), GetAssetNames(IGT[A1Cell].Assets), FString(TEXT("Shared")));
	TestEqual(TEXT("A2 loses Branch but keeps Shared, hoisted two levels up"), GetAssetNames(IGT[A2Cell].Assets), FString(TEXT("Shared")));

	return true;
}

/**
 * Asset merging corner cases, recorded as they are today:
 *  - A cell with a single dependent takes all the assets of that dependent, since they are trivially "used by every
 *    dependent". Along a chain, everything climbs to the container cell.
 *  - An asset a cell already lists is not added again when all its dependents use it too: the cell lists it once.
 *  - The hoisting test counts dependents, not list entries: with a sibling that does not use the asset, it stays on
 *    the cell and is not hoisted into the container cell.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerMergeAssetsCornerCasesTest, TEST_NAME_ROOT ".Compiler.MergeAssets.SingleDependentAndDuplicates", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerMergeAssetsCornerCasesTest::RunTest(const FString& Parameters)
{
	FProcLHGrid ProcLHGrid;
	FProcMergeAssets ProcMergeAssets;

	// Single dependent, along a chain
	{
		FTestEntityTree Tree;
		const int32 Root = Tree.AddContainer(TEXT("Root"));
		const int32 A = Tree.AddEntity(Root, TEXT("A"), FVector(0.0, 0.0, 0.0));
		Tree.Children(A, EChildrenStreamingPolicy::Discrete);
		const int32 C = Tree.AddEntity(A, TEXT("C"), FVector(1000000.0, 0.0, 0.0));
		Tree.Asset(A, TEXT("OnlyA")).Asset(C, TEXT("OnlyC"));

		FIGT IGT;
		if (!CompileTree(*this, Tree, { &ProcLHGrid, &ProcMergeAssets }, IGT))
		{
			return false;
		}

		const int32 ACell = FindCell(IGT, TEXT("Root.A"));
		const int32 CCell = FindCell(IGT, TEXT("Root.A.C"));
		if (TestEqual(TEXT("Chain cells: container, A, A.C"), IGT.Num(), 3)
			&& TestNotEqual(TEXT("Chain: A has a cell"), ACell, (int32)INDEX_NONE)
			&& TestNotEqual(TEXT("Chain: C has a cell"), CCell, (int32)INDEX_NONE))
		{
			TestEqual(TEXT("Chain: the container cell takes the assets of the whole chain"), GetAssetNames(IGT[0].Assets), FString(TEXT("OnlyA,OnlyC")));
			TestEqual(TEXT("Chain: A's cell has nothing left"), GetAssetNames(IGT[ACell].Assets), FString());
			TestEqual(TEXT("Chain: C keeps its asset, hoisted two levels up"), GetAssetNames(IGT[CCell].Assets), FString(TEXT("OnlyC")));
		}
	}

	// An asset used by a cell and by all its dependents
	for (const bool bWithSibling : { false, true })
	{
		FTestEntityTree Tree;
		const int32 Root = Tree.AddContainer(TEXT("Root"));
		const int32 P = Tree.AddEntity(Root, TEXT("P"), FVector(0.0, 0.0, 0.0));
		Tree.Children(P, EChildrenStreamingPolicy::Discrete);
		const int32 C1 = Tree.AddEntity(P, TEXT("C1"), FVector(1000000.0, 0.0, 0.0));
		const int32 C2 = Tree.AddEntity(P, TEXT("C2"), FVector(-1000000.0, 0.0, 0.0));
		Tree.Asset(P, TEXT("Shared")).Asset(C1, TEXT("Shared")).Asset(C2, TEXT("Shared"));
		if (bWithSibling)
		{
			Tree.AddEntity(Root, TEXT("Q"), FVector(0.0, 1000000.0, 0.0));	// does not use the asset
		}

		FIGT IGT;
		if (!CompileTree(*this, Tree, { &ProcLHGrid, &ProcMergeAssets }, IGT))
		{
			return false;
		}

		const int32 PCell = FindCell(IGT, TEXT("Root.P"));
		const int32 C1Cell = FindCell(IGT, TEXT("Root.P.C1"));
		if (!TestEqual(TEXT("Duplicate cells: container, P, C1, C2 and Q if any"), IGT.Num(), bWithSibling ? 5 : 4)
			|| !TestNotEqual(TEXT("Duplicate: P has a cell"), PCell, (int32)INDEX_NONE)
			|| !TestNotEqual(TEXT("Duplicate: C1 has a cell"), C1Cell, (int32)INDEX_NONE))
		{
			continue;
		}

		if (!bWithSibling)
		{
			TestEqual(TEXT("Alone: P is the only dependent of the container cell and lists the asset once, so it is hoisted there"), GetAssetNames(IGT[0].Assets), FString(TEXT("Shared")));
			TestEqual(TEXT("Alone: P's cell has nothing left"), GetAssetNames(IGT[PCell].Assets), FString());
			TestEqual(TEXT("Alone: C1 keeps the asset, hoisted two levels up"), GetAssetNames(IGT[C1Cell].Assets), FString(TEXT("Shared")));
		}
		else
		{
			TestEqual(TEXT("With a sibling: Q does not use the asset, so it is not hoisted into the container cell"), GetAssetNames(IGT[0].Assets), FString());
			TestEqual(TEXT("With a sibling: P's cell lists the asset once"), GetAssetNames(IGT[PCell].Assets), FString(TEXT("Shared")));
			TestEqual(TEXT("With a sibling: the asset is removed from P's dependents"), GetAssetNames(IGT[C1Cell].Assets), FString());
		}
	}

	return true;
}

/**
 * Determinism under input reordering, storage order: the order in which the entity descriptors are stored does not
 * matter, only the hierarchy and the order of the children of each entity do. The same hierarchy stored backwards
 * compiles to the same cells, in the same order, with the same content.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerDescriptorOrderTest, TEST_NAME_ROOT ".Compiler.Determinism.DescriptorStorageOrderDoesNotMatter", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerDescriptorOrderTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	BuildMixedPolicyTree(Tree);
	const int32 Far = Tree.AddEntity(0, TEXT("Far"), FVector(0.0, 0.0, 1000000.0));
	Tree.AddEntity(Far, TEXT("Near"), FVector(100.0, 0.0, 0.0));
	Tree.Asset(Far, TEXT("Shared"));

	const FTestEntityTree ReversedTree = Tree.ReversedStorage();

	FProcLHGrid ProcLHGrid;
	FProcMergeAssets ProcMergeAssets;
	FIGT IGT;
	FIGT ReversedIGT;
	if (!CompileTree(*this, Tree, { &ProcLHGrid, &ProcMergeAssets }, IGT) || !CompileTree(*this, ReversedTree, { &ProcLHGrid, &ProcMergeAssets }, ReversedIGT))
	{
		return false;
	}

	const TArray<FString> Cells = DescribeGraph(IGT);
	const TArray<FString> ReversedCells = DescribeGraph(ReversedIGT);
	if (TestEqual(TEXT("Same cell count"), ReversedCells.Num(), Cells.Num()))
	{
		for (int32 CellIndex = 0; CellIndex < Cells.Num(); CellIndex++)
		{
			TestEqual(FString::Printf(TEXT("Cell %d is identical"), CellIndex), ReversedCells[CellIndex], Cells[CellIndex]);
		}
	}

	TestTrue(TEXT("The graph is not trivial"), IGT.Num() >= 4);
	TestGraphInvariants(*this, ReversedTree, ReversedIGT);

	return true;
}

/**
 * Determinism under input reordering, order of the children: the same entities enumerated in another order are
 * partitioned into the same cells, with the same bounds and edges, but
 *  - the cells come out in another order, since cell indices follow the hierarchy order, and
 *  - the Guid of a cell with several root entities changes, since FGuid::Combine depends on the order of its arguments.
 * A cell Guid names the cooked cell package, so it is only stable as long as the front end enumerates the children of
 * an entity in a stable order. The test records this, it does not endorse it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCompilerChildrenOrderTest, TEST_NAME_ROOT ".Compiler.Determinism.ChildrenOrderChangesCellOrderAndMergedCellGuids", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCompilerChildrenOrderTest::RunTest(const FString& Parameters)
{
	FTestEntityTree Tree;
	const int32 Root = Tree.AddContainer(TEXT("Root"));
	Tree.AddEntity(Root, TEXT("A"), FVector(0.0, 0.0, 0.0));
	Tree.AddEntity(Root, TEXT("ANear"), FVector(1000.0, 0.0, 0.0));	// same grid cell as A
	Tree.AddEntity(Root, TEXT("B"), FVector(1000000.0, 0.0, 0.0));

	FTestEntityTree ReorderedTree = Tree;
	ReorderedTree.ReverseChildren(Root);

	FProcLHGrid ProcLHGrid;
	FProcMergeAssets ProcMergeAssets;
	FIGT IGT;
	FIGT ReorderedIGT;
	if (!CompileTree(*this, Tree, { &ProcLHGrid, &ProcMergeAssets }, IGT) || !CompileTree(*this, ReorderedTree, { &ProcLHGrid, &ProcMergeAssets }, ReorderedIGT))
	{
		return false;
	}

	if (!TestEqual(TEXT("Cells: container, A + ANear, B"), IGT.Num(), 3) || !TestEqual(TEXT("Reordered: same cell count"), ReorderedIGT.Num(), 3))
	{
		return false;
	}

	TArray<int32> AllCells = { 0, 1, 2 };
	TestEqual(TEXT("Same partition into cells"), GetCellNames(ReorderedIGT, AllCells), GetCellNames(IGT, AllCells));

	const int32 MergedCell = FindCell(IGT, TEXT("Root.A"));
	const int32 BCell = FindCell(IGT, TEXT("Root.B"));
	const int32 ReorderedMergedCell = FindCell(ReorderedIGT, TEXT("Root.A"));
	const int32 ReorderedBCell = FindCell(ReorderedIGT, TEXT("Root.B"));
	if (MergedCell == INDEX_NONE || BCell == INDEX_NONE || ReorderedMergedCell == INDEX_NONE || ReorderedBCell == INDEX_NONE)
	{
		AddError(TEXT("Missing A or B cell"));
		return false;
	}

	TestTrue(TEXT("Cell indices follow the order of the children"), MergedCell == 1 && BCell == 2 && ReorderedBCell == 1 && ReorderedMergedCell == 2);
	TestEqual(TEXT("A single entity cell keeps its Guid"), ReorderedIGT[ReorderedBCell].Guid, IGT[BCell].Guid);
	TestTrue(TEXT("The merged cell keeps its bounds"), ReorderedIGT[ReorderedMergedCell].Bounds.Equals(IGT[MergedCell].Bounds));
	TestEqual(TEXT("The merged cell keeps its prerequisites"), GetCellNames(ReorderedIGT, ReorderedIGT[ReorderedMergedCell].Prerequisites), GetCellNames(IGT, IGT[MergedCell].Prerequisites));

	TestEqual(TEXT("The merged cell Guid combines its sorted root entity Guids"), IGT[MergedCell].Guid, GetCombinedEntityGuids({ TEXT("Root.A"), TEXT("Root.ANear") }));
	TestEqual(TEXT("The merged cell Guid does not depend on the order of its root entities"), ReorderedIGT[ReorderedMergedCell].Guid, IGT[MergedCell].Guid);

	return true;
}

} // namespace EntityStreamingCompilerTests

#undef TEST_NAME_ROOT

#endif // WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS
