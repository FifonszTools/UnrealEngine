// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Math/RandomStream.h"
#include "Misc/AutomationTest.h"
#include "Model/DiagnosticsPrivate.h"
#include "Tests/ObjectProviderTestSession.h"
#include "Tests/TraceServicesTestNames.h"
#include "TraceServices/Model/ObjectContentRule.h"
#include "TraceServices/Model/ObjectProvider.h"
#include "TraceServices/Model/ObjectReferenceGraph.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace TraceServices
{

namespace ObjectReferenceTestHelpers
{
	using namespace ObjectProviderTestHelpers;

	// The classes and the script package Validate expects (ids 0-5) are the permanent pool.
	constexpr uint32 NumPermanentObjects = ScriptPackageId + 1;

	FObjectGCInfo MakeRootSet(uint32 ObjectId)
	{
		return FObjectGCInfo{ ObjectId, EObjectGCInfoFlags::Root | EObjectGCInfoFlags::RootSet, 0, uint32(-1) };
	}

	FObjectGCInfo MakeClusterMember(uint32 ObjectId, uint32 ClusterRootId)
	{
		const EObjectGCInfoFlags Flags = ObjectId == ClusterRootId ? EObjectGCInfoFlags::ClusterRoot : EObjectGCInfoFlags::None;
		return FObjectGCInfo{ ObjectId, Flags, 0, ClusterRootId };
	}

	TBitArray<> ToBits(TConstArrayView<uint32> Ids, uint32 Num)
	{
		TBitArray<> Bits(false, Num);
		for (uint32 Id : Ids)
		{
			Bits[Id] = true;
		}
		return Bits;
	}

	void TestLiveness(FAutomationTestBase& Test, const TCHAR* What, EObjectLiveness Actual, EObjectLiveness Expected)
	{
		Test.TestEqual(What, FString(LexToString(Actual)), FString(LexToString(Expected)));
	}

	/** The bytes that become unreachable when Excluded is removed from the graph, the excluded objects included. */
	uint64 ComputeFreedBytes(const FObjectReferenceGraph& Graph, const TBitArray<>& ReachableBefore, const TBitArray<>& Excluded)
	{
		TBitArray<> ReachableAfter;
		Graph.ComputeReachable(ReachableAfter, &Excluded);
		uint64 Freed = 0;
		for (uint32 Node = 0; Node < Graph.GetNumObjectNodes(); ++Node)
		{
			if (ReachableBefore[Node] && !ReachableAfter[Node])
			{
				Freed += Graph.GetSystemMemoryBytes(Node) + Graph.GetVideoMemoryBytes(Node);
			}
		}
		return Freed;
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Reachability, root chains, referencers and the edges the graph adds itself, on a small hand-made graph:
// - 21 is in the root set: 21 -> 22 -> 23 -> 31, and 21 -> 51;
// - 30, 31 and 32 form a cluster rooted at 30, reached through 31;
// - 24 <-> 25 is a cycle nothing reaches (pending GC);
// - the FGCObject 0 holds 40; 41 has a refcount; 43 is borrowed (remote object handles);
// - 51 is an instance of 50, a class in package 20, so it keeps its class alive;
// - every object is in package 20, which its inners keep alive.
////////////////////////////////////////////////////////////////////////////////////////////////////

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectReferenceGraphTest,
	TRACESERVICES_TEST_NAME("ObjectReferences.Graph"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FObjectReferenceGraphTest::RunTest(const FString& Parameters)
{
	using namespace ObjectReferenceTestHelpers;

	constexpr uint16 RefLabel = 1;
	const FTestObject TestObjects[] =
	{
		{ .Id = 20, .SystemMemoryBytes = 1, .bIsPackage = true, .Name = TEXT("/Game/Package") },
		{ .Id = 21, .OuterId = 20, .SystemMemoryBytes = 10 },
		{ .Id = 22, .OuterId = 20, .SystemMemoryBytes = 20 },
		{ .Id = 23, .OuterId = 20, .SystemMemoryBytes = 30 },
		{ .Id = 24, .OuterId = 20, .SystemMemoryBytes = 40 },
		{ .Id = 25, .OuterId = 20, .SystemMemoryBytes = 50 },
		{ .Id = 30, .OuterId = 20, .SystemMemoryBytes = 100 },
		{ .Id = 31, .OuterId = 20, .SystemMemoryBytes = 200 },
		{ .Id = 32, .OuterId = 20, .SystemMemoryBytes = 300 },
		{ .Id = 40, .OuterId = 20, .SystemMemoryBytes = 7 },
		{ .Id = 41, .OuterId = 20, .SystemMemoryBytes = 8 },
		{ .Id = 43, .OuterId = 20, .SystemMemoryBytes = 6 },
		{ .Id = 50, .OuterId = 20, .ClassId = 0, .bIsClass = true, .Name = TEXT("MyClass") },
		{ .Id = 51, .OuterId = 20, .ClassId = 50, .SystemMemoryBytes = 9 },
	};

	FObjectProviderTestSession TestSession;
	TestSession.BeginSnapshot(TestObjects);
	TestSession.SetNumPermanentObjects(NumPermanentObjects);
	TestSession.AddLabel(RefLabel, TEXT("Ref"));
	TestSession.AddExternalReferencer(0, TEXT("TestGCObject"));
	TestSession.AddReferences(21, { 22, 51 }, { RefLabel, RefLabel });
	TestSession.AddReferences(22, { 23 }, { RefLabel });
	TestSession.AddReferences(23, { 31 }, { RefLabel });
	TestSession.AddReferences(24, { 25 }, { RefLabel });
	TestSession.AddReferences(25, { 24 }, { RefLabel });
	TestSession.AddReferences(ObjectExternalReferencerIdBit | 0, { 40 }, { RefLabel });
	TestSession.AddGCInfo(MakeRootSet(21));
	TestSession.AddGCInfo(MakeClusterMember(30, 30));
	TestSession.AddGCInfo(MakeClusterMember(31, 30));
	TestSession.AddGCInfo(MakeClusterMember(32, 30));
	TestSession.AddGCInfo(FObjectGCInfo{ 41, EObjectGCInfoFlags::None, 1, uint32(-1) });
	TestSession.AddGCInfo(FObjectGCInfo{ 43, EObjectGCInfoFlags::Root | EObjectGCInfoFlags::Borrowed, 0, uint32(-1) });
	TestSession.SetReferencesSummary(1, 1);
	const IObjectSnapshot* Snapshot = TestSession.EndSnapshot();
	if (!TestNotNull(TEXT("The snapshot ends"), Snapshot))
	{
		return false;
	}

	const FObjectReferenceGraph Graph(*Snapshot);
	const uint32 ExternalNode = Graph.GetNumObjectNodes();
	TestEqual(TEXT("One external referencer node"), int64(Graph.GetNumNodes()), int64(Graph.GetNumObjectNodes()) + 1);
	TestTrue(TEXT("The FGCObject is a root"), Graph.IsRoot(ExternalNode));
	TestTrue(TEXT("The root set object is a root"), Graph.IsRoot(21));
	TestTrue(TEXT("The refcounted object is a root"), Graph.IsRoot(41));
	TestTrue(TEXT("A borrowed object is a root, whatever build analyses the trace"), Graph.IsRoot(43));
	TestFalse(TEXT("Permanent objects are not in the graph"), Graph.IsInGraph(ScriptPackageId));
	TestTrue(TEXT("Permanent objects are objects"), Graph.IsObject(ScriptPackageId));
	TestEqual(TEXT("Cluster member's root"), int64(Graph.GetClusterRoot(32)), int64(30));

	TBitArray<> Reachable;
	Graph.ComputeReachable(Reachable);
	for (uint32 Id : { 20u, 21u, 22u, 23u, 30u, 31u, 32u, 40u, 41u, 43u, 50u, 51u })
	{
		TestTrue(*FString::Printf(TEXT("%u is reachable"), Id), bool(Reachable[Id]));
	}
	TestFalse(TEXT("An unreachable cycle is not reachable"), bool(Reachable[24]) || bool(Reachable[25]));
	TestTrue(TEXT("Permanent objects are reachable"), bool(Reachable[ScriptPackageId]));

	TBitArray<> ReachableWithout22;
	const TBitArray<> Excluded22 = ToBits({ 22 }, Graph.GetNumNodes());
	Graph.ComputeReachable(ReachableWithout22, &Excluded22);
	TestFalse(TEXT("Excluding 22 loses 23"), bool(ReachableWithout22[23]));
	TestFalse(TEXT("Excluding 22 loses the whole cluster"), bool(ReachableWithout22[30]) || bool(ReachableWithout22[31]) || bool(ReachableWithout22[32]));
	TestTrue(TEXT("Excluding 22 keeps 51"), bool(ReachableWithout22[51]));

	TArray<FObjectReferenceGraph::FLink> Chain;
	if (TestTrue(TEXT("32 has a root chain"), Graph.FindRootChain(32, Chain)) && TestEqual(TEXT("Chain length to 32"), Chain.Num(), 6))
	{
		const uint32 ExpectedNodes[] = { 21, 22, 23, 31, 30, 32 };
		const uint16 ExpectedLabels[] = { RefLabel, RefLabel, RefLabel, FObjectReferenceGraph::ClusterLabel, FObjectReferenceGraph::ClusterLabel, 0 };
		for (int32 Index = 0; Index < Chain.Num(); ++Index)
		{
			TestEqual(*FString::Printf(TEXT("Chain node %d"), Index), int64(Chain[Index].NodeId), int64(ExpectedNodes[Index]));
			TestEqual(*FString::Printf(TEXT("Chain label %d"), Index), int64(Chain[Index].LabelId), int64(ExpectedLabels[Index]));
		}
	}
	if (TestTrue(TEXT("40 has a root chain"), Graph.FindRootChain(40, Chain)) && TestEqual(TEXT("Chain length to 40"), Chain.Num(), 2))
	{
		TestEqual(TEXT("40's chain starts at the FGCObject"), int64(Chain[0].NodeId), int64(ExternalNode));
		TestEqual(TEXT("FGCObject id"), int64(Graph.GetExternalReferencerId(ExternalNode)), int64(ObjectExternalReferencerIdBit));
	}
	if (TestTrue(TEXT("50 has a root chain"), Graph.FindRootChain(50, Chain)) && TestEqual(TEXT("Chain length to 50"), Chain.Num(), 3))
	{
		TestEqual(TEXT("An instance keeps its class alive"), int64(Chain[1].LabelId), int64(FObjectReferenceGraph::ClassLabel));
	}
	TestFalse(TEXT("An unreachable object has no root chain"), Graph.FindRootChain(24, Chain));
	TestTrue(TEXT("A root's chain is itself"), Graph.FindRootChain(21, Chain) && Chain.Num() == 1);

	TArray<FObjectReferenceGraph::FLink> Links;
	Graph.GetReferencers(23, Links);
	TestTrue(TEXT("22 references 23"), Links.Num() == 1 && Links[0].NodeId == 22 && Links[0].LabelId == RefLabel);
	Graph.GetReferences(22, Links);
	TestTrue(TEXT("22 references its outer"), Links.ContainsByPredicate([](const FObjectReferenceGraph::FLink& Link) { return Link.NodeId == 20 && Link.LabelId == FObjectReferenceGraph::OuterLabel; }));
	TestFalse(TEXT("No edge to a permanent class"), Links.ContainsByPredicate([](const FObjectReferenceGraph::FLink& Link) { return Link.LabelId == FObjectReferenceGraph::ClassLabel; }));

	TArray<uint64> RetainedSystem;
	TArray<uint64> RetainedVideo;
	TArray<uint32> Dominators;
	Graph.ComputeRetainedSizes(RetainedSystem, RetainedVideo, &Dominators);
	TestEqual(TEXT("22 retains itself, 23 and the cluster"), int64(RetainedSystem[22]), int64(20 + 30 + 100 + 200 + 300));
	TestEqual(TEXT("A cluster's total is on its root"), int64(RetainedSystem[30]), int64(600));
	TestEqual(TEXT("Other cluster members retain nothing"), int64(RetainedSystem[31]), int64(0));
	TestEqual(TEXT("23 is kept alive only by 22"), int64(Dominators[23]), int64(22));
	TestEqual(TEXT("A root has no dominator"), int64(Dominators[21]), int64(FObjectReferenceGraph::InvalidNode));
	TestEqual(TEXT("An unreachable object retains nothing"), int64(RetainedSystem[24]), int64(0));

	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Retained sizes from the dominator tree equal what removing each node frees, on a seeded random graph with clusters.
////////////////////////////////////////////////////////////////////////////////////////////////////

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectReferenceRetainedSizesTest,
	TRACESERVICES_TEST_NAME("ObjectReferences.RetainedSizes"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FObjectReferenceRetainedSizesTest::RunTest(const FString& Parameters)
{
	using namespace ObjectReferenceTestHelpers;

	constexpr uint32 PackageId = 10;
	constexpr uint32 FirstId = 11;
	constexpr uint32 NumRandomObjects = 300;
	constexpr int32 NumClusters = 3;
	constexpr uint32 ClusterSize = 4;
	FRandomStream Random(20261214);

	TArray<FTestObject> TestObjects;
	TestObjects.Add({ .Id = PackageId, .bIsPackage = true, .Name = TEXT("/Game/Random") });
	for (uint32 Index = 0; Index < NumRandomObjects; ++Index)
	{
		TestObjects.Add({ .Id = FirstId + Index, .OuterId = PackageId, .SystemMemoryBytes = uint64(Random.RandRange(1, 1000)), .VideoMemoryBytes = uint64(Random.RandRange(0, 1)) * uint64(Random.RandRange(1, 100)) });
	}

	FObjectProviderTestSession TestSession;
	TestSession.BeginSnapshot(TestObjects);
	TestSession.SetNumPermanentObjects(NumPermanentObjects);
	for (uint32 Index = 0; Index < NumRandomObjects; ++Index)
	{
		// Mostly forward edges with some back edges, so there are shared objects, cycles and unreachable objects.
		TArray<uint32> Targets;
		const int32 NumEdges = Random.RandRange(0, 3);
		for (int32 Edge = 0; Edge < NumEdges; ++Edge)
		{
			const int32 Offset = Random.RandRange(0, 9) < 8 ? Random.RandRange(1, 20) : -Random.RandRange(1, 50);
			const int32 Target = int32(Index) + Offset;
			if (Target >= 0 && Target < int32(NumRandomObjects))
			{
				Targets.AddUnique(FirstId + uint32(Target));
			}
		}
		TestSession.AddReferences(FirstId + Index, Targets);
	}
	TArray<uint32> ClusterOf;
	ClusterOf.Init(uint32(-1), NumRandomObjects);
	for (int32 Cluster = 0; Cluster < NumClusters; ++Cluster)
	{
		const uint32 First = 40 + uint32(Cluster) * 80;
		for (uint32 Member = 0; Member < ClusterSize; ++Member)
		{
			ClusterOf[First + Member * 7] = FirstId + First;
		}
	}
	for (uint32 Index = 0; Index < NumRandomObjects; ++Index)
	{
		const bool bIsRoot = Index % 37 == 0;
		if (ClusterOf[Index] != uint32(-1))
		{
			FObjectGCInfo Info = MakeClusterMember(FirstId + Index, ClusterOf[Index]);
			Info.Flags |= bIsRoot ? EObjectGCInfoFlags::Root | EObjectGCInfoFlags::RootSet : EObjectGCInfoFlags::None;
			TestSession.AddGCInfo(Info);
		}
		else if (bIsRoot)
		{
			TestSession.AddGCInfo(MakeRootSet(FirstId + Index));
		}
	}
	TestSession.SetReferencesSummary(0, 0);
	const IObjectSnapshot* Snapshot = TestSession.EndSnapshot();
	if (!TestNotNull(TEXT("The snapshot ends"), Snapshot))
	{
		return false;
	}

	const FObjectReferenceGraph Graph(*Snapshot);
	TArray<uint64> RetainedSystem;
	TArray<uint64> RetainedVideo;
	Graph.ComputeRetainedSizes(RetainedSystem, RetainedVideo);
	TBitArray<> Reachable;
	Graph.ComputeReachable(Reachable);

	int32 NumMismatches = 0;
	for (uint32 Node = PackageId; Node < FirstId + NumRandomObjects; ++Node)
	{
		const uint32 ClusterRoot = Graph.GetClusterRoot(Node);
		const uint64 Retained = RetainedSystem[Node] + RetainedVideo[Node];
		if (ClusterRoot != FObjectReferenceGraph::InvalidNode && ClusterRoot != Node)
		{
			if (Retained != 0)
			{
				AddError(FString::Printf(TEXT("Cluster member %u retains %llu, expected 0"), Node, Retained));
				++NumMismatches;
			}
			continue;
		}

		// Reaching any member of a cluster reaches all of it, so a cluster goes away only as a whole.
		TBitArray<> Excluded(false, Graph.GetNumNodes());
		Excluded[Node] = true;
		for (uint32 Member : Graph.GetClusterMembers(Node))
		{
			Excluded[Member] = true;
		}
		const uint64 Freed = ComputeFreedBytes(Graph, Reachable, Excluded);
		if (Retained != Freed)
		{
			AddError(FString::Printf(TEXT("Node %u retains %llu, but removing it frees %llu"), Node, Retained, Freed));
			++NumMismatches;
		}
	}
	TestEqual(TEXT("Retained sizes match removal"), NumMismatches, 0);

	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// The content rule and liveness on a snapshot shaped like a small UEFN island (the project's mount is /1234-guid/):
// - 80 is the project's Verse package, with the device class 68 and the Verse class 69;
// - 81 is the island's level package: world 82, level 83, its WorldSettings 84 and level script actor 85, the placed
//   device 86 (_UAID_ name), the placed HLOD actor 87 (no runtime suffix), a guard 88 the device spawned (Owner is 86)
//   with its component 91, and a player pawn 89 with its component 90;
// - 92 is a project asset package with the mesh 93;
// - 94 is a Verse object of the project's class 69, outered to the Fortnite package 95;
// - 97 (in 96) is a Fortnite asset only the device uses; 98 (in 99) is one the player pawn uses too; 100 is garbage.
////////////////////////////////////////////////////////////////////////////////////////////////////

namespace ObjectReferenceTestHelpers
{
	constexpr uint16 OwnerLabel = 1;
	constexpr uint16 ActorsLabel = 2;
	constexpr uint16 LevelLabel = 3;
	constexpr uint16 RefLabel = 4;

	const TCHAR* const ProjectMount = TEXT("/1234-guid/");

	const FTestObject IslandObjects[] =
	{
		// Native classes, in the permanent script package.
		{ .Id = 61, .OuterId = ScriptPackageId, .ClassId = 0, .bIsClass = true, .Name = TEXT("Actor") },
		{ .Id = 62, .OuterId = ScriptPackageId, .ClassId = 0, .bIsClass = true, .Name = TEXT("Level") },
		{ .Id = 63, .OuterId = ScriptPackageId, .ClassId = 0, .bIsClass = true, .Name = TEXT("World") },
		{ .Id = 64, .OuterId = ScriptPackageId, .ClassId = 0, .bIsClass = true, .Name = TEXT("WorldSettings"), .SuperId = 61 },
		{ .Id = 65, .OuterId = ScriptPackageId, .ClassId = 0, .bIsClass = true, .Name = TEXT("LevelScriptActor"), .SuperId = 61 },
		{ .Id = 67, .OuterId = ScriptPackageId, .ClassId = 0, .bIsClass = true, .Name = TEXT("FortGuard"), .SuperId = 61 },
		// The project's Verse package and classes.
		{ .Id = 68, .OuterId = 80, .ClassId = 0, .bIsClass = true, .Name = TEXT("island_device"), .SuperId = 61 },
		{ .Id = 69, .OuterId = 80, .ClassId = 0, .bIsClass = true, .Name = TEXT("pet_system") },
		{ .Id = 80, .SystemMemoryBytes = 1, .bIsPackage = true, .Name = TEXT("/1234-guid/_Verse") },
		// The island's level package.
		{ .Id = 81, .SystemMemoryBytes = 1, .bIsPackage = true, .Name = TEXT("/1234-guid/Maps/Island") },
		{ .Id = 82, .OuterId = 81, .ClassId = 63, .SystemMemoryBytes = 2, .Name = TEXT("Island") },
		{ .Id = 83, .OuterId = 82, .ClassId = 62, .SystemMemoryBytes = 4, .Name = TEXT("PersistentLevel") },
		{ .Id = 84, .OuterId = 83, .ClassId = 64, .SystemMemoryBytes = 8, .Name = TEXT("WorldSettings") },
		{ .Id = 85, .OuterId = 83, .ClassId = 65, .SystemMemoryBytes = 16, .Name = TEXT("Island_C") },
		{ .Id = 86, .OuterId = 83, .ClassId = 68, .SystemMemoryBytes = 32, .Name = TEXT("Device_UAID_0123456789ABCDEF") },
		{ .Id = 87, .OuterId = 83, .ClassId = 61, .SystemMemoryBytes = 64, .Name = TEXT("HLOD0_Instancing") },
		{ .Id = 88, .OuterId = 83, .ClassId = 67, .SystemMemoryBytes = 128, .Name = TEXT("FortGuard_2147480000") },
		{ .Id = 89, .OuterId = 83, .ClassId = 67, .SystemMemoryBytes = 256, .Name = TEXT("FortPlayerPawn_2147481203") },
		{ .Id = 90, .OuterId = 89, .SystemMemoryBytes = 512, .Name = TEXT("PawnComponent") },
		{ .Id = 91, .OuterId = 88, .SystemMemoryBytes = 1024, .Name = TEXT("GuardComponent") },
		// A project asset, a Verse object, and Fortnite assets.
		{ .Id = 92, .SystemMemoryBytes = 1, .bIsPackage = true, .Name = TEXT("/1234-guid/Meshes/SM_Rock") },
		{ .Id = 93, .OuterId = 92, .SystemMemoryBytes = 2048, .Name = TEXT("SM_Rock") },
		{ .Id = 94, .OuterId = 95, .ClassId = 69, .SystemMemoryBytes = 4096, .Name = TEXT("pet_system_0") },
		{ .Id = 95, .SystemMemoryBytes = 1, .bIsPackage = true, .Name = TEXT("/Game/Transient") },
		{ .Id = 96, .SystemMemoryBytes = 1, .bIsPackage = true, .Name = TEXT("/Game/Shared/SM_Tree") },
		{ .Id = 97, .OuterId = 96, .SystemMemoryBytes = 8192, .Name = TEXT("SM_Tree") },
		{ .Id = 98, .OuterId = 99, .SystemMemoryBytes = 16384, .Name = TEXT("SM_Common") },
		{ .Id = 99, .SystemMemoryBytes = 1, .bIsPackage = true, .Name = TEXT("/Game/Shared/SM_Common") },
		{ .Id = 100, .OuterId = 99, .SystemMemoryBytes = 32768, .Name = TEXT("Garbage") },
	};

	void BuildIslandSnapshot(FObjectProviderTestSession& TestSession)
	{
		TestSession.BeginSnapshot(IslandObjects);
		TestSession.SetNumPermanentObjects(NumPermanentObjects);
		TestSession.AddLabel(OwnerLabel, TEXT("Owner"));
		TestSession.AddLabel(ActorsLabel, TEXT("Actors"));
		TestSession.AddLabel(LevelLabel, TEXT("PersistentLevel"));
		TestSession.AddLabel(RefLabel, TEXT("Ref"));
		TestSession.AddReferences(82, { 83 }, { LevelLabel });
		TestSession.AddReferences(83, { 84, 85, 86, 87, 88, 89 }, { ActorsLabel, ActorsLabel, ActorsLabel, ActorsLabel, ActorsLabel, ActorsLabel });
		TestSession.AddReferences(86, { 93, 94, 97, 98 }, { RefLabel, RefLabel, RefLabel, RefLabel });
		TestSession.AddReferences(88, { 86, 91 }, { OwnerLabel, RefLabel });
		TestSession.AddReferences(89, { 90, 98 }, { RefLabel, RefLabel });
		// Classes keep their super class alive.
		TestSession.AddReferences(64, { 61 }, { RefLabel });
		TestSession.AddReferences(67, { 61 }, { RefLabel });
		TestSession.AddGCInfo(MakeRootSet(82));
		TestSession.SetReferencesSummary(4, 0);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectReferenceContentRuleTest,
	TRACESERVICES_TEST_NAME("ObjectReferences.ContentRule"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FObjectReferenceContentRuleTest::RunTest(const FString& Parameters)
{
	using namespace ObjectReferenceTestHelpers;

	FObjectProviderTestSession TestSession;
	BuildIslandSnapshot(TestSession);
	const IObjectSnapshot* Snapshot = TestSession.EndSnapshot();
	if (!TestNotNull(TEXT("The snapshot ends"), Snapshot))
	{
		return false;
	}

	const FString Prefixes[] = { ProjectMount };
	const TBitArray<> Owned = FObjectContentRule::MakeOwnedObjectsFromPackagePrefixes(*Snapshot, Prefixes);
	TestTrue(TEXT("An object in a project package is owned"), bool(Owned[86]));
	TestTrue(TEXT("A project class is owned"), bool(Owned[69]));
	TestFalse(TEXT("A Verse object outered to a Fortnite package is not owned"), bool(Owned[94]));
	TestFalse(TEXT("A native class is not owned"), bool(Owned[61]));

	const FObjectOwnerChains OwnerChains(*Snapshot);
	const FObjectContentRule WithoutOwnerChains(*Snapshot, Owned, nullptr);
	const FObjectContentRule WithOwnerChains(*Snapshot, Owned, &OwnerChains);
	TestTrue(TEXT("The rule resolves"), WithOwnerChains.IsResolved());

	struct FExpectedContent
	{
		uint32 Id;
		bool bWithoutOwnerChains;
		bool bWithOwnerChains;
		const TCHAR* What;
	};
	const FExpectedContent Expected[] =
	{
		{ 80, true, true, TEXT("a project package without a level") },
		{ 68, true, true, TEXT("a project class") },
		{ 81, false, false, TEXT("the island's level package") },
		{ 82, false, false, TEXT("the world") },
		{ 83, false, false, TEXT("the level") },
		{ 84, false, false, TEXT("the level's WorldSettings") },
		{ 85, false, false, TEXT("the level script actor") },
		{ 86, true, true, TEXT("a placed actor with a _UAID_ name") },
		{ 87, true, true, TEXT("a placed actor without a runtime suffix") },
		{ 88, false, true, TEXT("an actor the device spawned") },
		{ 91, false, true, TEXT("a component of that actor") },
		{ 89, false, false, TEXT("an actor the game spawned") },
		{ 90, false, false, TEXT("a component of that actor") },
		{ 93, true, true, TEXT("a project asset") },
		{ 94, true, true, TEXT("an object of a project class in a Fortnite package") },
		{ 95, false, false, TEXT("the Fortnite package that object is in") },
		{ 97, false, false, TEXT("a Fortnite asset the content uses") },
	};
	for (const FExpectedContent& Entry : Expected)
	{
		TestTrue(*FString::Printf(TEXT("Content without owner chains: %s (%u)"), Entry.What, Entry.Id), bool(WithoutOwnerChains.GetContent()[Entry.Id]) == Entry.bWithoutOwnerChains);
		TestTrue(*FString::Printf(TEXT("Content with owner chains: %s (%u)"), Entry.What, Entry.Id), bool(WithOwnerChains.GetContent()[Entry.Id]) == Entry.bWithOwnerChains);
	}
	TestEqual(TEXT("Owner chains add the guard and its component"), int64(WithOwnerChains.GetNumAddedByOwnerChains()), int64(2));

	const FObjectReferenceGraph Graph(*Snapshot);
	FObjectLivenessResult Liveness = FObjectLivenessResult::ComputeReachability(Graph);
	TestFalse(TEXT("No content rule yet"), Liveness.bHasContentRule);
	TestLiveness(*this, TEXT("Reachable before the rule"), Liveness.Liveness[97], EObjectLiveness::Reachable);
	TestLiveness(*this, TEXT("Garbage is pending GC"), Liveness.Liveness[100], EObjectLiveness::PendingGC);
	TestLiveness(*this, TEXT("The script package is permanent"), Liveness.Liveness[ScriptPackageId], EObjectLiveness::Permanent);

	Liveness.ApplyContentRule(Graph, WithOwnerChains);
	TestTrue(TEXT("The content rule applied"), Liveness.bHasContentRule);
	TestLiveness(*this, TEXT("The device is content"), Liveness.Liveness[86], EObjectLiveness::Content);
	TestLiveness(*this, TEXT("The spawned guard is content"), Liveness.Liveness[88], EObjectLiveness::Content);
	TestLiveness(*this, TEXT("A Fortnite asset only content uses goes with it"), Liveness.Liveness[97], EObjectLiveness::HeldOnlyByContent);
	TestLiveness(*this, TEXT("Its package goes with it"), Liveness.Liveness[96], EObjectLiveness::HeldOnlyByContent);
	TestLiveness(*this, TEXT("The package of a content Verse object goes with it"), Liveness.Liveness[95], EObjectLiveness::HeldOnlyByContent);
	TestLiveness(*this, TEXT("A Fortnite asset the game also uses stays"), Liveness.Liveness[98], EObjectLiveness::HeldAnyway);
	TestLiveness(*this, TEXT("The level stays"), Liveness.Liveness[83], EObjectLiveness::HeldAnyway);
	TestLiveness(*this, TEXT("The player pawn stays"), Liveness.Liveness[89], EObjectLiveness::HeldAnyway);
	TestLiveness(*this, TEXT("Garbage is still pending GC"), Liveness.Liveness[100], EObjectLiveness::PendingGC);
	TestLiveness(*this, TEXT("Slots without an object have no liveness"), Liveness.Liveness[70], EObjectLiveness::None);

	const FObjectLivenessResult::FTotal& HeldOnlyByContent = Liveness.GetTotal(EObjectLiveness::HeldOnlyByContent);
	TestEqual(TEXT("Held only by content: 95, 96 and 97"), int64(HeldOnlyByContent.NumObjects), int64(3));
	TestEqual(TEXT("Held only by content, exclusive bytes"), int64(HeldOnlyByContent.SystemMemoryBytes), int64(1 + 1 + 8192));
	TestEqual(TEXT("Pending GC, exclusive bytes"), int64(Liveness.GetTotal(EObjectLiveness::PendingGC).SystemMemoryBytes), int64(32768));

	FObjectLivenessResult LivenessWithoutOwnerChains = FObjectLivenessResult::ComputeReachability(Graph);
	LivenessWithoutOwnerChains.ApplyContentRule(Graph, WithoutOwnerChains);
	TestLiveness(*this, TEXT("Without owner chains, the spawned guard stays"), LivenessWithoutOwnerChains.Liveness[88], EObjectLiveness::HeldAnyway);

	const FObjectContentRule Unresolved(*Snapshot, TBitArray<>(false, Owned.Num()), &OwnerChains);
	TestFalse(TEXT("Without owned objects the rule doesn't resolve"), Unresolved.IsResolved());
	FObjectLivenessResult Unchanged = FObjectLivenessResult::ComputeReachability(Graph);
	Unchanged.ApplyContentRule(Graph, Unresolved);
	TestFalse(TEXT("An unresolved rule leaves reachability as it is"), Unchanged.bHasContentRule);
	TestLiveness(*this, TEXT("An unresolved rule leaves objects reachable"), Unchanged.Liveness[97], EObjectLiveness::Reachable);

	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Owner chains expand an arbitrary selection, as what-if does: selecting the device adds the guard it spawned.
////////////////////////////////////////////////////////////////////////////////////////////////////

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectReferenceOwnerChainsTest,
	TRACESERVICES_TEST_NAME("ObjectReferences.OwnerChains"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FObjectReferenceOwnerChainsTest::RunTest(const FString& Parameters)
{
	using namespace ObjectReferenceTestHelpers;

	FObjectProviderTestSession TestSession;
	BuildIslandSnapshot(TestSession);
	const IObjectSnapshot* Snapshot = TestSession.EndSnapshot();
	if (!TestNotNull(TEXT("The snapshot ends"), Snapshot))
	{
		return false;
	}

	const FObjectOwnerChains OwnerChains(*Snapshot);
	TestTrue(TEXT("The guard is an actor"), OwnerChains.IsActor(88));
	TestFalse(TEXT("Its component is not"), OwnerChains.IsActor(91));

	TBitArray<> Selection = ToBits({ 86 }, Snapshot->GetObjectArrayNum());
	OwnerChains.Expand(Selection);
	TestTrue(TEXT("The device's guard is added"), bool(Selection[88]));
	TestTrue(TEXT("The guard's component is added"), bool(Selection[91]));
	TestFalse(TEXT("The player pawn is not"), bool(Selection[89]));

	TBitArray<> Level = ToBits({ 83 }, Snapshot->GetObjectArrayNum());
	OwnerChains.AddInners(Level);
	TestTrue(TEXT("Inners of inners are added"), bool(Level[90]) && bool(Level[91]));
	TestFalse(TEXT("The level's outer is not"), bool(Level[82]));

	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// What-if: removing the device frees what only it holds, with the guard it spawned when owner chains are included;
// each result equals the brute force of excluding the removed set and comparing reachability.
////////////////////////////////////////////////////////////////////////////////////////////////////

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectReferenceWhatIfTest,
	TRACESERVICES_TEST_NAME("ObjectReferences.WhatIf"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FObjectReferenceWhatIfTest::RunTest(const FString& Parameters)
{
	using namespace ObjectReferenceTestHelpers;

	FObjectProviderTestSession TestSession;
	BuildIslandSnapshot(TestSession);
	const IObjectSnapshot* Snapshot = TestSession.EndSnapshot();
	if (!TestNotNull(TEXT("The snapshot ends"), Snapshot))
	{
		return false;
	}

	const FObjectReferenceGraph Graph(*Snapshot);
	const FObjectOwnerChains OwnerChains(*Snapshot);
	TBitArray<> Reachable;
	Graph.ComputeReachable(Reachable);
	const uint32 Device[] = { 86 };

	const FObjectWhatIfResult WithOwned = ComputeObjectWhatIf(Graph, OwnerChains, Device, EObjectWhatIfFlags::IncludeInners | EObjectWhatIfFlags::IncludeOwned);
	TestEqual(TEXT("One object selected"), int64(WithOwned.NumSelectedObjects), int64(1));
	TestTrue(TEXT("The guard the device spawned is removed with it"), bool(WithOwned.Removed[88]) && bool(WithOwned.Removed[91]));
	TestEqual(TEXT("Freed bytes equal the brute force"), int64(WithOwned.FreedSystemMemoryBytes), int64(ComputeFreedBytes(Graph, Reachable, WithOwned.Removed)));
	for (const uint32 Id : { 86u, 88u, 91u, 93u, 94u, 97u, 68u, 69u })
	{
		TestTrue(*FString::Printf(TEXT("%u is freed"), Id), bool(WithOwned.Freed[Id]));
	}
	TestFalse(TEXT("A mesh the player pawn also uses isn't freed"), bool(WithOwned.Freed[98]));

	const FObjectWhatIfResult WithoutOwned = ComputeObjectWhatIf(Graph, OwnerChains, Device, EObjectWhatIfFlags::IncludeInners);
	TestFalse(TEXT("Without owner chains, the guard stays"), bool(WithoutOwned.Removed[88]) || bool(WithoutOwned.Freed[88]));
	TestEqual(TEXT("Without owner chains, freed bytes equal the brute force"), int64(WithoutOwned.FreedSystemMemoryBytes), int64(ComputeFreedBytes(Graph, Reachable, WithoutOwned.Removed)));

	const uint32 Guard[] = { 88 };
	const FObjectWhatIfResult WithoutInners = ComputeObjectWhatIf(Graph, OwnerChains, Guard, EObjectWhatIfFlags::IncludeOwned);
	TestFalse(TEXT("Without inners, the guard's component isn't removed"), bool(WithoutInners.Removed[91]));

	TestTrue(TEXT("The shared mesh stays loaded, kept by the player pawn"), WithOwned.StillHeld.ContainsByPredicate([](const TPair<uint32, uint32>& Entry)
		{
			return Entry.Key == 98 && Entry.Value == 89;
		}));
	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Excluding objects that are in a cluster, as the content rule and what-if do:
// - 30, 31 and 32 form a cluster rooted at 30; 21 is in the root set and references 31; only 32 references 33;
// - 40, 41 and 42 form a cluster rooted at 40; 21 references 41.
////////////////////////////////////////////////////////////////////////////////////////////////////

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectReferenceClusterExclusionTest,
	TRACESERVICES_TEST_NAME("ObjectReferences.ClusterExclusion"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FObjectReferenceClusterExclusionTest::RunTest(const FString& Parameters)
{
	using namespace ObjectReferenceTestHelpers;

	const FTestObject TestObjects[] =
	{
		{ .Id = 20, .bIsPackage = true, .Name = TEXT("/Game/Package") },
		{ .Id = 21, .OuterId = 20 },
		{ .Id = 30, .OuterId = 20 },
		{ .Id = 31, .OuterId = 20 },
		{ .Id = 32, .OuterId = 20, .SystemMemoryBytes = 10 },
		{ .Id = 33, .OuterId = 20, .SystemMemoryBytes = 20 },
		{ .Id = 40, .OuterId = 20 },
		{ .Id = 41, .OuterId = 20 },
		{ .Id = 42, .OuterId = 20 },
	};

	FObjectProviderTestSession TestSession;
	TestSession.BeginSnapshot(TestObjects);
	TestSession.SetNumPermanentObjects(NumPermanentObjects);
	TestSession.AddReferences(21, { 31, 41 });
	TestSession.AddReferences(32, { 33 });
	TestSession.AddGCInfo(MakeRootSet(21));
	for (const uint32 Id : { 30u, 31u, 32u })
	{
		TestSession.AddGCInfo(MakeClusterMember(Id, 30));
	}
	for (const uint32 Id : { 40u, 41u, 42u })
	{
		TestSession.AddGCInfo(MakeClusterMember(Id, 40));
	}
	TestSession.SetReferencesSummary(0, 0);
	const IObjectSnapshot* Snapshot = TestSession.EndSnapshot();
	if (!TestNotNull(TEXT("The snapshot ends"), Snapshot))
	{
		return false;
	}

	const FObjectReferenceGraph Graph(*Snapshot);
	TBitArray<> Reachable;
	Graph.ComputeReachable(Reachable);
	for (const uint32 Id : { 30u, 32u, 33u, 40u, 42u })
	{
		TestTrue(*FString::Printf(TEXT("%u is reachable through its cluster"), Id), bool(Reachable[Id]));
	}

	TBitArray<> ReachableWithout32;
	const TBitArray<> Excluded32 = ToBits({ 32 }, Graph.GetNumNodes());
	Graph.ComputeReachable(ReachableWithout32, &Excluded32);
	TestTrue(TEXT("The rest of the cluster still holds together"), bool(ReachableWithout32[30]) && bool(ReachableWithout32[31]));
	TestFalse(TEXT("An excluded member isn't reached through its cluster"), bool(ReachableWithout32[32]));
	TestFalse(TEXT("Nor is what only the excluded member references"), bool(ReachableWithout32[33]));

	TBitArray<> ReachableWithout40;
	const TBitArray<> Excluded40 = ToBits({ 40 }, Graph.GetNumNodes());
	Graph.ComputeReachable(ReachableWithout40, &Excluded40);
	TestTrue(TEXT("A member with its own referencer stays"), bool(ReachableWithout40[41]));
	TestFalse(TEXT("A cluster whose root is excluded doesn't hold together"), bool(ReachableWithout40[40]) || bool(ReachableWithout40[42]));

	const FObjectOwnerChains OwnerChains(*Snapshot);
	const uint32 Member[] = { 32 };
	const FObjectWhatIfResult WhatIf = ComputeObjectWhatIf(Graph, OwnerChains, Member, EObjectWhatIfFlags::None);
	TestTrue(TEXT("What-if frees the member and what only it references"), bool(WhatIf.Freed[32]) && bool(WhatIf.Freed[33]));
	TestEqual(TEXT("What-if freed bytes"), int64(WhatIf.FreedSystemMemoryBytes), int64(30));

	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// A member that names a cluster root with no cluster info of its own (a skipped or malformed root) isn't clustered:
// 21 is in the root set and references 31, whose info names 30 as its cluster root.
////////////////////////////////////////////////////////////////////////////////////////////////////

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectReferenceClusterWithoutRootInfoTest,
	TRACESERVICES_TEST_NAME("ObjectReferences.ClusterWithoutRootInfo"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FObjectReferenceClusterWithoutRootInfoTest::RunTest(const FString& Parameters)
{
	using namespace ObjectReferenceTestHelpers;

	const FTestObject TestObjects[] =
	{
		{ .Id = 20, .bIsPackage = true, .Name = TEXT("/Game/Package") },
		{ .Id = 21, .OuterId = 20, .SystemMemoryBytes = 1 },
		{ .Id = 30, .OuterId = 20, .SystemMemoryBytes = 10 },
		{ .Id = 31, .OuterId = 20, .SystemMemoryBytes = 20 },
	};

	FObjectProviderTestSession TestSession;
	TestSession.BeginSnapshot(TestObjects);
	TestSession.SetNumPermanentObjects(NumPermanentObjects);
	TestSession.AddReferences(21, { 31 });
	TestSession.AddGCInfo(MakeRootSet(21));
	TestSession.AddGCInfo(MakeClusterMember(31, 30));
	TestSession.SetReferencesSummary(0, 0);
	const IObjectSnapshot* Snapshot = TestSession.EndSnapshot();
	if (!TestNotNull(TEXT("The snapshot ends"), Snapshot))
	{
		return false;
	}

	const FObjectReferenceGraph Graph(*Snapshot);
	TestEqual(TEXT("The member isn't clustered"), int64(Graph.GetClusterRoot(31)), int64(FObjectReferenceGraph::InvalidNode));

	TBitArray<> Reachable;
	Graph.ComputeReachable(Reachable);
	TestTrue(TEXT("The member is reached through its own referencer"), bool(Reachable[31]));
	TestFalse(TEXT("The named root isn't reached through it"), bool(Reachable[30]));

	TArray<uint64> RetainedSystem;
	TArray<uint64> RetainedVideo;
	Graph.ComputeRetainedSizes(RetainedSystem, RetainedVideo);
	TestEqual(TEXT("The member retains itself"), int64(RetainedSystem[31]), int64(20));

	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Package prefixes match a package's source name where it has one, as Object Insights does, else its runtime name.
////////////////////////////////////////////////////////////////////////////////////////////////////

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectReferenceOwnedPrefixesTest,
	TRACESERVICES_TEST_NAME("ObjectReferences.OwnedPrefixes"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FObjectReferenceOwnedPrefixesTest::RunTest(const FString& Parameters)
{
	using namespace ObjectReferenceTestHelpers;

	const FTestObject TestObjects[] =
	{
		{ .Id = 20, .bIsPackage = true, .Name = TEXT("/Memory/UEDPIE_0_Island"), .SourcePackageName = TEXT("/1234-guid/Maps/Island") },
		{ .Id = 21, .OuterId = 20 },
		{ .Id = 22, .bIsPackage = true, .Name = TEXT("/1234-guid/Meshes/SM_Rock") },
		{ .Id = 23, .OuterId = 22 },
		{ .Id = 24, .bIsPackage = true, .Name = TEXT("/Game/Shared") },
		{ .Id = 25, .OuterId = 24 },
	};

	FObjectProviderTestSession TestSession;
	TestSession.BeginSnapshot(TestObjects);
	const IObjectSnapshot* Snapshot = TestSession.EndSnapshot();
	if (!TestNotNull(TEXT("The snapshot ends"), Snapshot))
	{
		return false;
	}

	const FString Prefixes[] = { TEXT("/1234-guid/") };
	const TBitArray<> Owned = FObjectContentRule::MakeOwnedObjectsFromPackagePrefixes(*Snapshot, Prefixes);
	TestTrue(TEXT("A package is matched by its source name"), bool(Owned[20]) && bool(Owned[21]));
	TestTrue(TEXT("A package without one is matched by its runtime name"), bool(Owned[22]) && bool(Owned[23]));
	TestFalse(TEXT("Other packages are not owned"), bool(Owned[24]) || bool(Owned[25]));

	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Liveness applies to a game's snapshots, and to sessions that don't say what built them, but not to an editor's.
////////////////////////////////////////////////////////////////////////////////////////////////////

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectReferenceLivenessSupportTest,
	TRACESERVICES_TEST_NAME("ObjectReferences.LivenessSupport"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FObjectReferenceLivenessSupportTest::RunTest(const FString& Parameters)
{
	FAnalysisSession Session(0, TEXT("LivenessSupportTest"), TUniquePtr<UE::Trace::IInDataStream>());
	TestTrue(TEXT("Supported without a diagnostics provider"), IsLivenessSupported(Session));

	TSharedPtr<FDiagnosticsProvider> DiagnosticsProvider = MakeShared<FDiagnosticsProvider>(Session);
	{
		FAnalysisSessionEditScope _(Session);
		Session.AddProvider(GetDiagnosticsProviderName(), DiagnosticsProvider);
	}
	TestTrue(TEXT("Supported before the session info arrives"), IsLivenessSupported(Session));

	struct FCase
	{
		EBuildTargetType TargetType;
		const TCHAR* Name;
		bool bExpectSupported;
	};
	const FCase Cases[] =
	{
		{ EBuildTargetType::Game, TEXT("game"), true },
		{ EBuildTargetType::Client, TEXT("client"), true },
		{ EBuildTargetType::Editor, TEXT("editor"), false },
	};
	for (const FCase& Case : Cases)
	{
		FSessionInfo SessionInfo;
		SessionInfo.TargetType = Case.TargetType;
		{
			FAnalysisSessionEditScope _(Session);
			DiagnosticsProvider->SetSessionInfo(SessionInfo);
		}
		TestEqual(*FString::Printf(TEXT("Supported for a %s capture"), Case.Name), IsLivenessSupported(Session), Case.bExpectSupported);
	}

	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// References to or from objects the snapshot didn't trace are dropped and counted, and external referencers that
// don't come in order are dropped.
////////////////////////////////////////////////////////////////////////////////////////////////////

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectReferenceUntracedTest,
	TRACESERVICES_TEST_NAME("ObjectReferences.Untraced"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FObjectReferenceUntracedTest::RunTest(const FString& Parameters)
{
	using namespace ObjectReferenceTestHelpers;

	const FTestObject TestObjects[] =
	{
		{ .Id = 20, .bIsPackage = true, .Name = TEXT("/Game/Package") },
		{ .Id = 21, .OuterId = 20 },
		{ .Id = 22, .OuterId = 20 },
	};

	FObjectProviderTestSession TestSession;
	TestSession.BeginSnapshot(TestObjects);
	TestSession.AddReferences(21, { 22, 77 });
	TestSession.AddReferences(78, { 21, 22 });
	TestFalse(TEXT("An external referencer past the next id is dropped"), TestSession.AddExternalReferencer(1, TEXT("Skipped")));
	TestTrue(TEXT("The next external referencer is kept"), TestSession.AddExternalReferencer(0, TEXT("First")));
	TestTrue(TEXT("Then the one after it"), TestSession.AddExternalReferencer(1, TEXT("Second")));
	TestSession.SetReferencesSummary(0, 0);
	const IObjectSnapshot* Snapshot = TestSession.EndSnapshot();
	if (!TestNotNull(TEXT("The snapshot ends"), Snapshot))
	{
		return false;
	}

	TestTrue(TEXT("The snapshot has references"), Snapshot->HasReferences());
	TestEqual(TEXT("Only the reference between traced objects is kept"), Snapshot->GetReferencesArray().Num(), 1);
	TestEqual(TEXT("Dropped references are counted"), int64(Snapshot->GetReferencesSummary().NumReferencesToUntracedObjects), int64(3));
	TestEqual(TEXT("Only the external referencers in order are kept"), int64(Snapshot->GetNumExternalReferencers()), int64(2));

	return true;
}

} // namespace TraceServices

#endif // WITH_DEV_AUTOMATION_TESTS
