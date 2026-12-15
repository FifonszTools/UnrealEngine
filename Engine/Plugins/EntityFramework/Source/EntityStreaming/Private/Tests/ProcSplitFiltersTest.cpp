// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Compiler/GraphCompiler.h"
#include "Compiler/ProcMergeAssets.h"
#include "Compiler/ProcSplitFilters.h"
#include "Misc/Paths.h"
#include "Streaming/EntityStreamingFilters.h"

#define TEST_NAME_ROOT "System.Engine.EntityStreaming"

namespace EntityStreamingTests
{

/** A group of filters, as an entity lists them. */
static FEntityStreamingFilterGroup MakeGroup(TArray<TObjectPtr<UClass>> InFilters)
{
	FEntityStreamingFilterGroup Group;
	Group.Filters = MoveTemp(InFilters);
	return Group;
}

static FGraphCompiler::FCellNode::FEntity MakeEntity(const TCHAR* InSubPath, TArray<FEntityStreamingFilterGroup> InFilters = {})
{
	return
	{
		.Package = FName(TEXT("/Game/Map")),
		.Path = FSoftObjectPath(FTopLevelAssetPath(TEXT("/Game/Map"), TEXT("Map")), FString(TEXT("PersistentLevel.LevelEntity.")) + InSubPath),
		.StreamingDistance = 3200.0,
		.Filters = MoveTemp(InFilters)
	};
}

/** The guid FGraphCompiler::ComputeCellGuid gives a single root entity: from its full path. */
static FGuid MakeEntityGuid(const TCHAR* InSubPath)
{
	return FGuid::NewDeterministicGuid(FString(TEXT("PersistentLevel.LevelEntity.")) + InSubPath);
}

static FGuid CombineSortedEntityGuids(std::initializer_list<const TCHAR*> InSubPaths)
{
	TArray<FGuid> Guids;
	Guids.Reserve(InSubPaths.size());
	for (const TCHAR* SubPath : InSubPaths)
	{
		Guids.Add(MakeEntityGuid(SubPath));
	}
	Guids.Sort();

	FGuid Combined;
	for (const FGuid& Guid : Guids)
	{
		Combined = FGuid::CombineValid(Combined, Guid);
	}
	return Combined;
}

static const FGraphCompiler::FCellNode* FindCellOfEntity(const FGraphCompiler::FIntermediateGraphTree& InIGT, const TCHAR* InName, bool bInRootEntity)
{
	for (const FGraphCompiler::FCellNode& Cell : InIGT)
	{
		for (const FGraphCompiler::FCellNode::FEntity& Entity : bInRootEntity ? Cell.Entities : Cell.InnerEntities)
		{
			if (FPaths::GetExtension(Entity.Path.GetSubPathString()) == InName)
			{
				return &Cell;
			}
		}
	}
	return nullptr;
}

/**
 * Cell 1 of the graph mixes entities without a filter (A and its atomic child D) and entities with filter L, here the class UObject (B, and C,
 * a child of A that the grid put in the cell of A). It must become two cells. Cell 2 holds a child of C that lists filter M (the class UClass),
 * cell 3 a child of A.
 */
static FGraphCompiler::FIntermediateGraphTree MakeMixedGraph()
{
	const FBox Bounds(FVector(0.0), FVector(100.0));

	FGraphCompiler::FIntermediateGraphTree IGT;
	IGT.Add({ .Bounds = Bounds, .bIsSpatial = false, .StreamingDistance = 3200.0, .Entities = { MakeEntity(TEXT("Root")) }, .Dependents = { 1 } });
	IGT.Add({ .Bounds = Bounds, .bIsSpatial = true, .StreamingDistance = 3200.0,
		.Entities = { MakeEntity(TEXT("Root.A")), MakeEntity(TEXT("Root.B"), { MakeGroup({ UObject::StaticClass() }) }) },
		.InnerEntities = { MakeEntity(TEXT("Root.A.C"), { MakeGroup({ UObject::StaticClass() }) }), MakeEntity(TEXT("Root.A.D")) },
		.Dependents = { 2, 3 }, .Prerequisites = { 0 } });
	IGT.Add({ .Bounds = Bounds, .bIsSpatial = true, .StreamingDistance = 3200.0, .Entities = { MakeEntity(TEXT("Root.A.C.E"), { MakeGroup({ UClass::StaticClass() }), MakeGroup({ UObject::StaticClass() }) }) }, .Prerequisites = { 1 } });
	IGT.Add({ .Bounds = Bounds, .bIsSpatial = true, .StreamingDistance = 3200.0, .Entities = { MakeEntity(TEXT("Root.A.F")) }, .Prerequisites = { 1 } });
	return IGT;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcSplitFiltersTest, TEST_NAME_ROOT ".Compiler.SplitFilters", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProcSplitFiltersTest::RunTest(const FString& Parameters)
{
	FGraphCompiler Compiler{ FTopLevelAssetPath(), FGraphCompiler::FParams() };
	FProcSplitFilters ProcSplitFilters;

	// A graph without a mixed cell is left alone
	{
		FGraphCompiler::FIntermediateGraphTree IGT = MakeMixedGraph();
		for (FGraphCompiler::FCellNode& Cell : IGT)
		{
			for (TArray<FGraphCompiler::FCellNode::FEntity>* Entities : { &Cell.Entities, &Cell.InnerEntities })
			{
				for (FGraphCompiler::FCellNode::FEntity& Entity : *Entities)
				{
					Entity.Filters = { MakeGroup({ UObject::StaticClass() }) };
				}
			}
		}

		ProcSplitFilters.Execute(Compiler, IGT);

		TestEqual(TEXT("Cells of a graph without a mixed cell"), IGT.Num(), 4);
		TestTrue(TEXT("Guid of cell 1 of a graph without a mixed cell"), FGraphCompiler::ComputeCellGuid(IGT[1]) == CombineSortedEntityGuids({ TEXT("Root.A"), TEXT("Root.B") }));
		TestTrue(TEXT("Dependents of cell 1 of a graph without a mixed cell"), IGT[1].Dependents == TArray<int32>({ 2, 3 }));
		TestTrue(TEXT("Filters of cell 1 of a graph without a mixed cell"), IGT[1].Filters == TArray<FEntityStreamingFilterGroup>({ MakeGroup({ UObject::StaticClass() }) }));
	}

	FGraphCompiler::FIntermediateGraphTree IGT = MakeMixedGraph();
	ProcSplitFilters.Execute(Compiler, IGT);

	if (!TestEqual(TEXT("Cells"), IGT.Num(), 5))
	{
		return false;
	}

	// 0: Root, 1: A and D (no layer), 2: B and C (layer L), 3: E, 4: F
	const FGraphCompiler::FCellNode* CellA = FindCellOfEntity(IGT, TEXT("A"), true);
	const FGraphCompiler::FCellNode* CellB = FindCellOfEntity(IGT, TEXT("B"), true);
	TestTrue(TEXT("The container cell is first"), FindCellOfEntity(IGT, TEXT("Root"), true) == &IGT[0]);
	TestTrue(TEXT("A is a root entity of cell 1"), CellA == &IGT[1]);
	TestTrue(TEXT("D is an inner entity of the cell of A"), FindCellOfEntity(IGT, TEXT("D"), false) == CellA);
	TestTrue(TEXT("B is a root entity of cell 2"), CellB == &IGT[2]);
	TestTrue(TEXT("C is a root entity of the cell of B"), FindCellOfEntity(IGT, TEXT("C"), true) == CellB);

	TestEqual(TEXT("Entities of the cell of A"), IGT[1].Entities.Num() + IGT[1].InnerEntities.Num(), 2);
	TestEqual(TEXT("Entities of the cell of B"), IGT[2].Entities.Num() + IGT[2].InnerEntities.Num(), 2);

	TestTrue(TEXT("Guid of the cell of A"), FGraphCompiler::ComputeCellGuid(IGT[1]) == MakeEntityGuid(TEXT("Root.A")));
	TestTrue(TEXT("Guid of the cell of B"), FGraphCompiler::ComputeCellGuid(IGT[2]) == CombineSortedEntityGuids({ TEXT("Root.B"), TEXT("Root.A.C") }));

	TestTrue(TEXT("Nothing filters the container cell"), IGT[0].Filters.IsEmpty());
	TestTrue(TEXT("Nothing filters the cell of A"), IGT[1].Filters.IsEmpty());
	TestTrue(TEXT("Filters of the cell of B"), IGT[2].Filters == TArray<FEntityStreamingFilterGroup>({ MakeGroup({ UObject::StaticClass() }) }));
	TestTrue(TEXT("Filters of the cell of E"), IGT[3].Filters == TArray<FEntityStreamingFilterGroup>({ MakeGroup({ UClass::StaticClass() }), MakeGroup({ UObject::StaticClass() }) }));
	TestTrue(TEXT("The cell of B is spatial"), IGT[2].bIsSpatial);

	TestTrue(TEXT("Prerequisites of the container cell"), IGT[0].Prerequisites == TArray<int32>());
	TestTrue(TEXT("Dependents of the container cell"), IGT[0].Dependents == TArray<int32>({ 1, 2 }));
	TestTrue(TEXT("Prerequisites of the cell of A"), IGT[1].Prerequisites == TArray<int32>({ 0 }));
	TestTrue(TEXT("Dependents of the cell of A"), IGT[1].Dependents == TArray<int32>({ 2, 4 }));
	TestTrue(TEXT("Prerequisites of the cell of B"), IGT[2].Prerequisites == TArray<int32>({ 0, 1 }));
	TestTrue(TEXT("Dependents of the cell of B"), IGT[2].Dependents == TArray<int32>({ 3 }));
	TestTrue(TEXT("Prerequisites of the cell of E"), IGT[3].Prerequisites == TArray<int32>({ 2 }));
	TestTrue(TEXT("Prerequisites of the cell of F"), IGT[4].Prerequisites == TArray<int32>({ 1 }));

	// Two entities with the same classes grouped differently are not filtered the same way: (L or M) is not (L) and (M)
	{
		FGraphCompiler::FIntermediateGraphTree GroupedIGT;
		GroupedIGT.Add({ .Bounds = FBox(FVector(0.0), FVector(100.0)), .bIsSpatial = true, .StreamingDistance = 3200.0,
			.Entities = { MakeEntity(TEXT("G"), { MakeGroup({ UClass::StaticClass(), UObject::StaticClass() }) }), MakeEntity(TEXT("H"), { MakeGroup({ UClass::StaticClass() }), MakeGroup({ UObject::StaticClass() }) }) } });
		ProcSplitFilters.Execute(Compiler, GroupedIGT);
		TestEqual(TEXT("Cells of two entities with the same classes grouped differently"), GroupedIGT.Num(), 2);
	}

	return true;
}

/** A grid cell that mixes A and B, which list filter L (the class UObject), with C, which lists none. A and B come in the given order. */
static FGraphCompiler::FIntermediateGraphTree MakeTwoRootEntitiesGraph(bool bInAFirst)
{
	const FBox Bounds(FVector(0.0), FVector(100.0));
	const TArray<FEntityStreamingFilterGroup> FilterL = { MakeGroup({ UObject::StaticClass() }) };

	FGraphCompiler::FIntermediateGraphTree IGT;
	IGT.Add({ .Bounds = Bounds, .bIsSpatial = false, .StreamingDistance = 3200.0, .Entities = { MakeEntity(TEXT("Root")) }, .Dependents = { 1 } });
	IGT.Add({ .Bounds = Bounds, .bIsSpatial = true, .StreamingDistance = 3200.0,
		.Entities = { MakeEntity(bInAFirst ? TEXT("Root.A") : TEXT("Root.B"), FilterL), MakeEntity(bInAFirst ? TEXT("Root.B") : TEXT("Root.A"), FilterL), MakeEntity(TEXT("Root.C")) },
		.Prerequisites = { 0 } });
	return IGT;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcSplitFiltersCellGuidOrderTest, TEST_NAME_ROOT ".Compiler.Determinism.SplitFiltersCellGuidIgnoresRootEntityOrder", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProcSplitFiltersCellGuidOrderTest::RunTest(const FString& Parameters)
{
	FGraphCompiler Compiler{ FTopLevelAssetPath(), FGraphCompiler::FParams() };
	FProcSplitFilters ProcSplitFilters;

	FGraphCompiler::FIntermediateGraphTree CellsAB = MakeTwoRootEntitiesGraph(/*bInAFirst=*/true);
	FGraphCompiler::FIntermediateGraphTree CellsBA = MakeTwoRootEntitiesGraph(/*bInAFirst=*/false);
	ProcSplitFilters.Execute(Compiler, CellsAB);
	ProcSplitFilters.Execute(Compiler, CellsBA);

	const FGraphCompiler::FCellNode* CellAB = FindCellOfEntity(CellsAB, TEXT("A"), /*bInRootEntity=*/true);
	const FGraphCompiler::FCellNode* CellBA = FindCellOfEntity(CellsBA, TEXT("A"), /*bInRootEntity=*/true);
	if (!TestNotNull(TEXT("Cell of A, order A then B"), CellAB) || !TestNotNull(TEXT("Cell of A, order B then A"), CellBA))
	{
		return false;
	}

	TestTrue(TEXT("A and B are the root entities of one cell, order A then B"), CellAB == FindCellOfEntity(CellsAB, TEXT("B"), /*bInRootEntity=*/true) && CellAB->Entities.Num() == 2);
	TestTrue(TEXT("A and B are the root entities of one cell, order B then A"), CellBA == FindCellOfEntity(CellsBA, TEXT("B"), /*bInRootEntity=*/true) && CellBA->Entities.Num() == 2);
	if (CellAB->Entities.Num() == 2 && CellBA->Entities.Num() == 2)
	{
		TestNotEqual(TEXT("The two splits see the root entities in opposite orders"), CellAB->Entities[0].Path, CellBA->Entities[0].Path);
	}
	TestEqual(TEXT("The split cell Guid does not depend on the order of its root entities"), FGraphCompiler::ComputeCellGuid(*CellBA), FGraphCompiler::ComputeCellGuid(*CellAB));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcMergeAssetsFiltersTest, TEST_NAME_ROOT ".Compiler.MergeAssetsFilters", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProcMergeAssetsFiltersTest::RunTest(const FString& Parameters)
{
	FGraphCompiler Compiler{ FTopLevelAssetPath(), FGraphCompiler::FParams() };
	FProcMergeAssets ProcMergeAssets;

	const FTopLevelAssetPath MeshA(TEXT("/Game/Meshes"), TEXT("MeshA"));
	const FTopLevelAssetPath MeshB(TEXT("/Game/Meshes"), TEXT("MeshB"));
	const TArray<FEntityStreamingFilterGroup> FilterL = { MakeGroup({ UObject::StaticClass() }) };

	// An unfiltered cell with two dependents, whose assets and filters are given
	auto MakeGraph = [](TArray<FTopLevelAssetPath> InAssets1, TArray<FEntityStreamingFilterGroup> InFilters1, TArray<FTopLevelAssetPath> InAssets2, TArray<FEntityStreamingFilterGroup> InFilters2)
	{
		FGraphCompiler::FIntermediateGraphTree IGT;
		IGT.Add({ .Entities = { MakeEntity(TEXT("Root")) }, .Dependents = { 1, 2 } });
		IGT.Add({ .Entities = { MakeEntity(TEXT("Root.A"), InFilters1) }, .Assets = MoveTemp(InAssets1), .Filters = InFilters1, .Prerequisites = { 0 } });
		IGT.Add({ .Entities = { MakeEntity(TEXT("Root.B"), InFilters2) }, .Assets = MoveTemp(InAssets2), .Filters = InFilters2, .Prerequisites = { 0 } });
		return IGT;
	};

	// Without filters: an asset of every dependent moves to their prerequisite
	{
		FGraphCompiler::FIntermediateGraphTree IGT = MakeGraph({ MeshA, MeshB }, {}, { MeshA }, {});
		ProcMergeAssets.Execute(Compiler, IGT);
		TestTrue(TEXT("An asset of every dependent moves up"), IGT[0].Assets == TArray<FTopLevelAssetPath>({ MeshA }));
		TestTrue(TEXT("The asset left its dependents"), IGT[1].Assets == TArray<FTopLevelAssetPath>({ MeshB }) && IGT[2].Assets.IsEmpty());
	}

	// A dependent with other filters stops the merge, and gives nothing: its assets stay filtered with it, and the
	// assets of the other dependent stay in its cell, as they would if the filtered one had no filter
	{
		FGraphCompiler::FIntermediateGraphTree IGT = MakeGraph({ MeshA }, {}, { MeshA, MeshB }, FilterL);
		ProcMergeAssets.Execute(Compiler, IGT);
		TestTrue(TEXT("Nothing moves up from dependents with different filters"), IGT[0].Assets.IsEmpty());
		TestTrue(TEXT("The unfiltered dependent keeps its assets"), IGT[1].Assets == TArray<FTopLevelAssetPath>({ MeshA }));
		TestTrue(TEXT("The filtered dependent keeps its assets"), IGT[2].Assets == TArray<FTopLevelAssetPath>({ MeshA, MeshB }));
	}

	// An asset a dependent lists twice does not stand for the dependent that does not have it
	{
		FGraphCompiler::FIntermediateGraphTree IGT = MakeGraph({ MeshA, MeshA }, {}, { MeshB }, {});
		ProcMergeAssets.Execute(Compiler, IGT);
		TestTrue(TEXT("An asset listed twice by one dependent does not move up"), IGT[0].Assets.IsEmpty());

		IGT = MakeGraph({ MeshA, MeshA }, {}, { MeshB }, FilterL);
		ProcMergeAssets.Execute(Compiler, IGT);
		TestTrue(TEXT("An asset listed twice does not move up past a dependent with other filters"), IGT[0].Assets.IsEmpty());
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFilterGroupsTest, TEST_NAME_ROOT ".Compiler.FilterGroups", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFilterGroupsTest::RunTest(const FString& Parameters)
{
	// Sorted by class path: C < F < O
	UClass* C = UClass::StaticClass();
	UClass* F = UField::StaticClass();
	UClass* O = UObject::StaticClass();

	// Canonical form of the groups an entity gets from its own list and from the entities above it
	{
		TArray<FEntityStreamingFilterGroup> Groups;
		FGraphCompiler::AddFilterGroup(Groups, {});
		TestTrue(TEXT("An empty list adds no group"), Groups.IsEmpty());

		FGraphCompiler::AddFilterGroup(Groups, { O, C, O, nullptr });
		TestTrue(TEXT("A group is sorted, without duplicates"), Groups == TArray<FEntityStreamingFilterGroup>({ MakeGroup({ C, O }) }));

		FGraphCompiler::AddFilterGroup(Groups, { O, C });
		TestTrue(TEXT("The same group again adds nothing"), Groups.Num() == 1);

		FGraphCompiler::AddFilterGroup(Groups, { C, F, O });
		TestTrue(TEXT("A group that contains a group above adds nothing"), Groups == TArray<FEntityStreamingFilterGroup>({ MakeGroup({ C, O }) }));

		FGraphCompiler::AddFilterGroup(Groups, { F });
		TestTrue(TEXT("An unrelated group is added, groups are sorted"), Groups == TArray<FEntityStreamingFilterGroup>({ MakeGroup({ C, O }), MakeGroup({ F }) }));

		FGraphCompiler::AddFilterGroup(Groups, { O });
		TestTrue(TEXT("A group contained in a group above replaces it"), Groups == TArray<FEntityStreamingFilterGroup>({ MakeGroup({ F }), MakeGroup({ O }) }));
	}

	// State of the groups of a cell: every group must allow, a group allows what any of its filters allows
	{
		using enum EEntityStreamingFilterState;

		FEntityStreamingFilterStates States;
		const int32 IndexC = States.FindOrAddFilter(C);
		const int32 IndexF = States.FindOrAddFilter(F);
		const int32 IndexO = States.FindOrAddFilter(O);

		// (C or F) and (O)
		const TArray<int32> Indices = { IndexC, IndexF, IndexO };
		const TArray<int32> GroupEnds = { 2, 3 };

		TestTrue(TEXT("No group: included"), States.GetGroupsState({}, {}) == Included);
		TestTrue(TEXT("Filters nobody set: excluded"), States.GetGroupsState(Indices, GroupEnds) == Excluded);

		States.SetState(O, Included);
		TestTrue(TEXT("A group with no filter that allows: excluded"), States.GetGroupsState(Indices, GroupEnds) == Excluded);

		States.SetState(F, LoadOnly);
		TestTrue(TEXT("A group takes the least restrictive state of its filters"), States.GetGroupsState(Indices, GroupEnds) == LoadOnly);

		States.SetState(C, Included);
		TestTrue(TEXT("Every group allows: included"), States.GetGroupsState(Indices, GroupEnds) == Included);

		States.SetState(O, LoadOnly);
		TestTrue(TEXT("The most restrictive group wins"), States.GetGroupsState(Indices, GroupEnds) == LoadOnly);

		States.SetState(O, Excluded);
		TestTrue(TEXT("An excluded group excludes"), States.GetGroupsState(Indices, GroupEnds) == Excluded);
	}

	return true;
}

} // namespace EntityStreamingTests

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
