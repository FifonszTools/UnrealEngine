// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestHarness.h"

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "IVerseAssetUsageGraph.h"
#include "uLang/Common/Common.h"
#include "UObject/SoftObjectPath.h"

#include <cstdlib>
#include <initializer_list>
#include "VerseAssetUsageIndex.h"
#include "VerseCollapsedReferences.h"

namespace UE::Verse::IoStore
{

using namespace UE::VersePackage;

namespace
{

using FAssets = TArray<FSoftObjectPathIndex>;
using FImports = TArray<FAssetUsageImportIndex>;
using FNodes = TArray<FAssetUsageNodeIndex>;

/**
 * An asset-usage graph put together by hand.  Its imports have no names and its definitions only those SetPath gives
 * them, because the collapse reads nothing of them but their indices.
 */
class FTestUsageGraph final : public IAssetUsageGraph
{
public:
	/** Paths must be added in lexical order, which is the order of the compiler's table. */
	FSoftObjectPathIndex AddPath(const FString& Path)
	{
		return Paths.Add(FSoftObjectPath(Path));
	}

	FAssetUsageImportIndex AddImportedDefinition()
	{
		return FAssetUsageImportIndex(NumImportedDefinitions++);
	}

	FAssetUsageNodeIndex AddPublicNode()
	{
		return Nodes.Add(FNode());
	}

	FAssetUsageNodeIndex AddPrivateNode()
	{
		const FAssetUsageNodeIndex Node = Nodes.Add(FNode());
		Nodes[Node].bPackagePrivate = true;
		return Node;
	}

	/** Names the node and its nearest enclosing class, which for a class is itself and for a module-level node "". */
	void SetPath(FAssetUsageNodeIndex Node, const char* VersePath, const char* ParentClass)
	{
		Nodes[Node].VersePath = VersePath;
		Nodes[Node].ParentClass = ParentClass;
	}

	void AddAsset(FAssetUsageNodeIndex Node, FSoftObjectPathIndex Asset)
	{
		AddDistinctAscending(Nodes[Node].Assets, Asset);
	}

	void AddCall(FAssetUsageNodeIndex Caller, FAssetUsageNodeIndex Callee)
	{
		AddDistinctAscending(Nodes[Caller].Calls, Callee);
	}

	void AddImport(FAssetUsageNodeIndex Node, FAssetUsageImportIndex Import)
	{
		AddDistinctAscending(Nodes[Node].Imports, Import);
	}

	/** How many times GetCalls was asked for the node's calls: what a walk of the graph costs. */
	int32 GetNumReadsOfCalls(FAssetUsageNodeIndex Node) const
	{
		return Nodes[Node].NumReadsOfCalls;
	}

	virtual const FSoftObjectPath& GetSoftObjectPath(FSoftObjectPathIndex Path) const override
	{
		return Paths[Path];
	}

	virtual int32 NumSoftObjectPaths() const override
	{
		return Paths.Num();
	}

	virtual int32 NumImports() const override
	{
		return NumImportedDefinitions;
	}

	virtual const FAssetUsageNodeKey& GetImport(FAssetUsageImportIndex Import) const override
	{
		static const FAssetUsageNodeKey Unnamed;
		return Unnamed;
	}

	virtual int32 NumNodes() const override
	{
		return Nodes.Num();
	}

	virtual FAssetUsageNodeIndex FindNode(const uLang::CUTF8String& VersePath) const override
	{
		for (const FAssetUsageNodeIndex Node : GetNodeIndices())
		{
			if (Nodes[Node].VersePath == VersePath)
			{
				return Node;
			}
		}
		return FAssetUsageNodeIndex();
	}

	virtual const uLang::CUTF8String& GetVersePath(FAssetUsageNodeIndex Node) const override
	{
		return Nodes[Node].VersePath;
	}

	virtual const uLang::CUTF8String& GetParentClass(FAssetUsageNodeIndex Node) const override
	{
		return Nodes[Node].ParentClass;
	}

	virtual TConstArrayView<FSoftObjectPathIndex> GetAssets(FAssetUsageNodeIndex Node) const override
	{
		return Nodes[Node].Assets;
	}

	virtual TConstArrayView<FAssetUsageNodeIndex> GetCalls(FAssetUsageNodeIndex Node) const override
	{
		++Nodes[Node].NumReadsOfCalls;
		return Nodes[Node].Calls;
	}

	virtual TConstArrayView<FAssetUsageImportIndex> GetImports(FAssetUsageNodeIndex Node) const override
	{
		return Nodes[Node].Imports;
	}

	virtual bool IsPackagePrivate(FAssetUsageNodeIndex Node) const override
	{
		return Nodes[Node].bPackagePrivate;
	}

private:
	struct FNode
	{
		bool bPackagePrivate = false;
		uLang::CUTF8String VersePath;
		uLang::CUTF8String ParentClass;
		FAssets Assets;
		FNodes Calls;
		FImports Imports;
		mutable int32 NumReadsOfCalls = 0;
	};

	/** The interface promises each of a node's edge lists distinct and ascending. */
	template <typename IndexType>
	static void AddDistinctAscending(TArray<IndexType>& InOutEdges, IndexType Edge)
	{
		InOutEdges.AddUnique(Edge);
		InOutEdges.Sort();
	}

	TIndexedArray<FSoftObjectPathIndex, FSoftObjectPath> Paths;
	TIndexedArray<FAssetUsageNodeIndex, FNode> Nodes;
	int32 NumImportedDefinitions = 0;
};

/** The references of each kept node, in ascending order of node. */
using FCollapsed = TMap<FAssetUsageNodeIndex, FUsageReferences>;

FCollapsed Collapse(const IAssetUsageGraph& UsageGraph)
{
	FCollapsed Collapsed;
	FCollapsedReferences CollapsedReferences(UsageGraph);
	for (const FAssetUsageNodeIndex Node : CollapsedReferences.GetKeptNodes().GetSetIndices())
	{
		Collapsed.Add(Node, CollapsedReferences.GetReferences(Node));
	}
	return Collapsed;
}

FNodes GetKeptNodes(const FCollapsed& Collapsed)
{
	FNodes KeptNodes;
	Collapsed.GenerateKeyArray(KeptNodes);
	return KeptNodes;
}

/** Gives each node an asset of its own, named after it, and returns the assets in the same order as Nodes. */
FAssets AddAnAssetEach(FTestUsageGraph& Graph, std::initializer_list<FAssetUsageNodeIndex> Nodes)
{
	FAssets Assets;
	for (const FAssetUsageNodeIndex Node : Nodes)
	{
		// Zero-padded, so that paths are added in lexical order.
		const FSoftObjectPathIndex Asset = Graph.AddPath(FString::Printf(TEXT("/Game/Node%03d.Asset"), Node.AsInteger()));
		Graph.AddAsset(Node, Asset);
		Assets.Add(Asset);
	}
	return Assets;
}

uLang::EErrorAction BreakOnULangAssert(uLang::EAssertSeverity, const char*, const char*, int32_t, const char*, ...)
{
	return uLang::EErrorAction::Break;
}

void DiscardULangLogMessage(uLang::ELogVerbosity, const char*, ...)
{
}

/** uLang strings allocate through hooks that uLang's host installs, which this test program otherwise never does. */
void EnsureULangCanAllocate()
{
	if (!uLang::IsInitialized())
	{
		uLang::Initialize(
			{ ULANG_API_VERSION, &malloc, &realloc, &free, &BreakOnULangAssert, &DiscardULangLogMessage });
	}
}

} // namespace
} // namespace UE::Verse::IoStore

TEST_CASE_NAMED(
	FCollapsedReferencesTest,
	"Verse::IoStore::CollapsedReferences",
	"[VerseIoStoreGraph]")
{
	using namespace UE::Verse::IoStore;

	SECTION("CullableNodesAreCollapsedOutOfCalls")
	{
		// A<keep> -> B<cull> -> C<keep> -> D<cull>
		FTestUsageGraph Graph;
		const FAssetUsageNodeIndex A = Graph.AddPublicNode();
		const FAssetUsageNodeIndex B = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex C = Graph.AddPublicNode();
		const FAssetUsageNodeIndex D = Graph.AddPrivateNode();
		Graph.AddCall(A, B);
		Graph.AddCall(B, C);
		Graph.AddCall(C, D);

		const FCollapsed Collapsed = Collapse(Graph);
		REQUIRE(GetKeptNodes(Collapsed) == FNodes{ A, C });
		CHECK(Collapsed[A].Calls == FNodes{ C });
		CHECK(Collapsed[C].Calls.IsEmpty());
	}

	SECTION("KeptNodeTakesOnWhatCullableNodesReferenceButNotWhatKeptNodesDo")
	{
		// A<keep> -> B<cull> -> C<cull> -> D<keep>, each with an asset and an import of its own.
		FTestUsageGraph Graph;
		const FAssetUsageNodeIndex A = Graph.AddPublicNode();
		const FAssetUsageNodeIndex B = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex C = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex D = Graph.AddPublicNode();
		Graph.AddCall(A, B);
		Graph.AddCall(B, C);
		Graph.AddCall(C, D);

		const FSoftObjectPathIndex AssetOfA = Graph.AddPath(TEXT("/Game/A.A"));
		const FSoftObjectPathIndex AssetOfB = Graph.AddPath(TEXT("/Game/B.B"));
		const FSoftObjectPathIndex AssetOfC = Graph.AddPath(TEXT("/Game/C.C"));
		const FSoftObjectPathIndex AssetOfD = Graph.AddPath(TEXT("/Game/D.D"));
		Graph.AddAsset(A, AssetOfA);
		Graph.AddAsset(B, AssetOfB);
		Graph.AddAsset(C, AssetOfC);
		Graph.AddAsset(D, AssetOfD);

		const FAssetUsageImportIndex ImportOfA = Graph.AddImportedDefinition();
		const FAssetUsageImportIndex ImportOfB = Graph.AddImportedDefinition();
		const FAssetUsageImportIndex ImportOfC = Graph.AddImportedDefinition();
		const FAssetUsageImportIndex ImportOfD = Graph.AddImportedDefinition();
		Graph.AddImport(A, ImportOfA);
		Graph.AddImport(B, ImportOfB);
		Graph.AddImport(C, ImportOfC);
		Graph.AddImport(D, ImportOfD);

		const FCollapsed Collapsed = Collapse(Graph);
		REQUIRE(GetKeptNodes(Collapsed) == FNodes{ A, D });
		CHECK(Collapsed[A].Assets == FAssets{ AssetOfA, AssetOfB, AssetOfC });
		CHECK(Collapsed[A].Imports == FImports{ ImportOfA, ImportOfB, ImportOfC });
		CHECK(Collapsed[A].Calls == FNodes{ D });
		CHECK(Collapsed[D].Assets == FAssets{ AssetOfD });
		CHECK(Collapsed[D].Imports == FImports{ ImportOfD });
	}

	SECTION("CullableNodesInACycleContributeTheSame")
	{
		// A<keep> -> B<cull> <-> C<cull> <- D<keep>, where B -> E<keep> and C -> F<keep>
		FTestUsageGraph Graph;
		const FAssetUsageNodeIndex A = Graph.AddPublicNode();
		const FAssetUsageNodeIndex B = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex C = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex D = Graph.AddPublicNode();
		const FAssetUsageNodeIndex E = Graph.AddPublicNode();
		const FAssetUsageNodeIndex F = Graph.AddPublicNode();
		Graph.AddCall(A, B);
		Graph.AddCall(B, C);
		Graph.AddCall(C, B);
		Graph.AddCall(D, C);
		Graph.AddCall(B, E);
		Graph.AddCall(C, F);

		const FCollapsed Collapsed = Collapse(Graph);
		REQUIRE(GetKeptNodes(Collapsed) == FNodes{ A, D, E, F });
		CHECK(Collapsed[A].Calls == FNodes{ E, F });
		CHECK(Collapsed[D].Calls == FNodes{ E, F });
	}

	SECTION("KeptNodeDoesNotReferenceItself")
	{
		// A<keep> -> A, and A -> B<cull> -> A
		FTestUsageGraph Graph;
		const FAssetUsageNodeIndex A = Graph.AddPublicNode();
		const FAssetUsageNodeIndex B = Graph.AddPrivateNode();
		Graph.AddCall(A, A);
		Graph.AddCall(A, B);
		Graph.AddCall(B, A);

		const FCollapsed Collapsed = Collapse(Graph);
		REQUIRE(GetKeptNodes(Collapsed) == FNodes{ A });
		CHECK(Collapsed[A].Calls.IsEmpty());
	}

	SECTION("PrivateNodeIsInlinedUpToTheLimit")
	{
		FTestUsageGraph Graph;
		const FAssetUsageNodeIndex Caller = Graph.AddPublicNode();
		const FAssetUsageNodeIndex AtLimit = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex OverLimit = Graph.AddPrivateNode();
		Graph.AddCall(Caller, AtLimit);
		Graph.AddCall(Caller, OverLimit);

		// Half the limit in asset packages, with two paths apiece because it is packages that count...
		const int32 NumAssetPackages = MaxInlinedReferences / 2;
		for (int32 AssetPackage = 0; AssetPackage < NumAssetPackages; ++AssetPackage)
		{
			for (const TCHAR* Object : { TEXT("A"), TEXT("B") })
			{
				const FSoftObjectPathIndex Asset =
					Graph.AddPath(FString::Printf(TEXT("/Game/Package%02d.%s"), AssetPackage, Object));
				Graph.AddAsset(AtLimit, Asset);
				Graph.AddAsset(OverLimit, Asset);
			}
		}

		// ...and the rest in imports.
		const int32 NumImports = MaxInlinedReferences - NumAssetPackages;
		for (int32 Index = 0; Index < NumImports; ++Index)
		{
			const FAssetUsageImportIndex Import = Graph.AddImportedDefinition();
			Graph.AddImport(AtLimit, Import);
			Graph.AddImport(OverLimit, Import);
		}
		Graph.AddImport(OverLimit, Graph.AddImportedDefinition());

		const FCollapsed Collapsed = Collapse(Graph);
		REQUIRE(GetKeptNodes(Collapsed) == FNodes{ Caller, OverLimit });
		CHECK(Collapsed[Caller].Calls == FNodes{ OverLimit });
		CHECK(Collapsed[Caller].Assets.Num() == 2 * NumAssetPackages);
		CHECK(Collapsed[Caller].Imports.Num() == NumImports);
	}

	SECTION("CullableNodeThatNoKeptNodeCallsIsDropped")
	{
		// A<keep>, and B<cull> -> C<keep> with nothing calling B.  B's asset goes with it.
		FTestUsageGraph Graph;
		const FAssetUsageNodeIndex A = Graph.AddPublicNode();
		const FAssetUsageNodeIndex B = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex C = Graph.AddPublicNode();
		Graph.AddCall(B, C);
		Graph.AddAsset(B, Graph.AddPath(TEXT("/Game/B.B")));

		const FCollapsed Collapsed = Collapse(Graph);
		REQUIRE(GetKeptNodes(Collapsed) == FNodes{ A, C });
		CHECK(Collapsed[A].Assets.IsEmpty());
		CHECK(Collapsed[C].Assets.IsEmpty());
	}

	SECTION("CullableChainIsWalkedOnceHoweverManyNodesCallIt")
	{
		// Callers<keep> -> Chain[0]<cull> -> ... -> Chain[ChainLength - 1]<cull> -> End<keep>
		auto CountReadsOfChainCalls = [](int32 NumCallers)
		{
			constexpr int32 ChainLength = 1000;

			FTestUsageGraph Graph;
			FNodes Chain;
			for (int32 Index = 0; Index < ChainLength; ++Index)
			{
				Chain.Add(Graph.AddPrivateNode());
				if (Index > 0)
				{
					Graph.AddCall(Chain[Index - 1], Chain[Index]);
				}
			}
			const FAssetUsageNodeIndex End = Graph.AddPublicNode();
			Graph.AddCall(Chain.Last(), End);
			for (int32 Index = 0; Index < NumCallers; ++Index)
			{
				Graph.AddCall(Graph.AddPublicNode(), Chain[0]);
			}

			const FCollapsed Collapsed = Collapse(Graph);
			CHECK(Collapsed.Num() == NumCallers + 1);
			for (const TPair<FAssetUsageNodeIndex, FUsageReferences>& Kept : Collapsed)
			{
				CHECK(Kept.Value.Calls == (Kept.Key == End ? FNodes() : FNodes{ End }));
			}

			int32 NumReads = 0;
			for (const FAssetUsageNodeIndex Node : Chain)
			{
				NumReads += Graph.GetNumReadsOfCalls(Node);
			}
			return NumReads;
		};

		CHECK(CountReadsOfChainCalls(100) == CountReadsOfChainCalls(1));
	}

	SECTION("CycleCallingIntoAnotherCycleTakesOnItsContribution")
	{
		// Before:
		//   A<keep> -> B<cull> -> C<cull> -> D<cull> -> B
		//              D -> E<cull> <-> F<cull> -> G<keep>
		//   H<keep> -> E
		// After:
		//   A -> G, with the assets of B, C, D, E and F
		//   H -> G, with the assets of E and F
		// A's search finds both cycles; H, searched later, reuses the E-F cycle's contribution.  The B-C-D cycle is three
		// long so that D's link back to B has to pass through C to reach the cycle's first member.
		FTestUsageGraph Graph;
		const FAssetUsageNodeIndex A = Graph.AddPublicNode();
		const FAssetUsageNodeIndex B = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex C = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex D = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex E = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex F = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex G = Graph.AddPublicNode();
		const FAssetUsageNodeIndex H = Graph.AddPublicNode();
		Graph.AddCall(A, B);
		Graph.AddCall(B, C);
		Graph.AddCall(C, D);
		Graph.AddCall(D, B);
		Graph.AddCall(D, E);
		Graph.AddCall(E, F);
		Graph.AddCall(F, E);
		Graph.AddCall(F, G);
		Graph.AddCall(H, E);
		const FAssets Assets = AddAnAssetEach(Graph, { B, C, D, E, F });

		const FCollapsed Collapsed = Collapse(Graph);
		REQUIRE(GetKeptNodes(Collapsed) == FNodes{ A, G, H });
		CHECK(Collapsed[A].Calls == FNodes{ G });
		CHECK(Collapsed[A].Assets == Assets);
		CHECK(Collapsed[H].Calls == FNodes{ G });
		CHECK(Collapsed[H].Assets == FAssets{ Assets[3], Assets[4] });
		CHECK(Collapsed[G].Calls.IsEmpty());
		CHECK(Collapsed[G].Assets.IsEmpty());
	}

	SECTION("CullableNodeReachedTwiceIsInlinedOnce")
	{
		// Before:
		//   A<keep> -> B<cull> -> D<cull> -> E<keep>
		//   A -> C<cull> -> D
		// After:
		//   A -> E, with the assets of B, C and D, each once
		FTestUsageGraph Graph;
		const FAssetUsageNodeIndex A = Graph.AddPublicNode();
		const FAssetUsageNodeIndex B = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex C = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex D = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex E = Graph.AddPublicNode();
		Graph.AddCall(A, B);
		Graph.AddCall(A, C);
		Graph.AddCall(B, D);
		Graph.AddCall(C, D);
		Graph.AddCall(D, E);
		const FAssets Assets = AddAnAssetEach(Graph, { B, C, D });

		const FCollapsed Collapsed = Collapse(Graph);
		REQUIRE(GetKeptNodes(Collapsed) == FNodes{ A, E });
		CHECK(Collapsed[A].Calls == FNodes{ E });
		CHECK(Collapsed[A].Assets == Assets);
	}

	SECTION("CycleThroughAKeptNode")
	{
		// Before:
		//   A<keep> -> B<cull> -> C<keep> -> B
		//   B -> B
		// After:
		//   A -> C, with B's asset
		//   C, with B's asset and no call to itself
		FTestUsageGraph Graph;
		const FAssetUsageNodeIndex A = Graph.AddPublicNode();
		const FAssetUsageNodeIndex B = Graph.AddPrivateNode();
		const FAssetUsageNodeIndex C = Graph.AddPublicNode();
		Graph.AddCall(A, B);
		Graph.AddCall(B, B);
		Graph.AddCall(B, C);
		Graph.AddCall(C, B);
		const FAssets Assets = AddAnAssetEach(Graph, { B });

		const FCollapsed Collapsed = Collapse(Graph);
		REQUIRE(GetKeptNodes(Collapsed) == FNodes{ A, C });
		CHECK(Collapsed[A].Calls == FNodes{ C });
		CHECK(Collapsed[A].Assets == Assets);
		CHECK(Collapsed[C].Calls.IsEmpty());
		CHECK(Collapsed[C].Assets == Assets);
	}
}

TEST_CASE_NAMED(
	FUnlinkedClassMembersTest,
	"Verse::IoStore::UnlinkedClassMembers",
	"[VerseIoStoreGraph]")
{
	using namespace UE::Verse::IoStore;

	EnsureULangCanAllocate();

	FTestUsageGraph Graph;
	auto AddNode =[&Graph](bool bPackagePrivate, const char* VersePath, const char* ParentClass)
	{
		const FAssetUsageNodeIndex Node = bPackagePrivate ? Graph.AddPrivateNode() : Graph.AddPublicNode();
		Graph.SetPath(Node, VersePath, ParentClass);
		return Node;
	};

	// The compiler links a class to its data members and to its overriding member functions, and to nothing else in it.
	const FAssetUsageNodeIndex Class = AddNode(false, "Module.device", "Module.device");
	const FAssetUsageNodeIndex DataMember = AddNode(false, "Module.device.Mesh", "Module.device");
	const FAssetUsageNodeIndex Override = AddNode(false, "Module.device.OnBegin", "Module.device");
	const FAssetUsageNodeIndex Method = AddNode(false, "Module.device.Explode", "Module.device");
	// Culled, so there is no IO node to reference.
	AddNode(true, "Module.device.Helper", "Module.device");
	const FAssetUsageNodeIndex LargePrivateMethod = AddNode(true, "Module.device.Setup", "Module.device");
	Graph.AddCall(Class, DataMember);
	Graph.AddCall(Class, Override);
	for (int32 Index = 0; Index <= MaxInlinedReferences; ++Index)
	{
		Graph.AddImport(LargePrivateMethod, Graph.AddImportedDefinition());
	}

	// Like the class's unlinked members in every way but their class.
	const FAssetUsageNodeIndex OtherClass = AddNode(false, "Module.other_device", "Module.other_device");
	const FAssetUsageNodeIndex OtherClassMethod = AddNode(false, "Module.other_device.Explode", "Module.other_device");
	AddNode(false, "Module.Explode", "");

	using FMembersByClass = TMap<FAssetUsageNodeIndex, FNodes>;

	SECTION("MembersTheClassDoesNotLinkAreFound")
	{
		FMembersByClass Members{ { Class, {} } };
		FindUnlinkedClassMembers(Graph, Members);
		CHECK(Members[Class] == FNodes{ Method, LargePrivateMethod });
		CHECK(Members.Num() == 1);
	}

	SECTION("MemberLinkedThroughAnotherMemberIsStillFound")
	{
		// Only the class's own links count.
		Graph.AddCall(Override, Method);
		FMembersByClass Members{ { Class, {} } };
		FindUnlinkedClassMembers(Graph, Members);
		CHECK(Members[Class] == FNodes{ Method, LargePrivateMethod });
	}

	SECTION("EachClassGetsItsOwnMembers")
	{
		FMembersByClass Members{ { Class, {} }, { OtherClass, {} } };
		FindUnlinkedClassMembers(Graph, Members);
		CHECK(Members[Class] == FNodes{ Method, LargePrivateMethod });
		CHECK(Members[OtherClass] == FNodes{ OtherClassMethod });
	}

	SECTION("ClassThatLinksEveryMemberHasNone")
	{
		Graph.AddCall(OtherClass, OtherClassMethod);
		FMembersByClass Members{ { OtherClass, {} } };
		FindUnlinkedClassMembers(Graph, Members);
		CHECK(Members[OtherClass].IsEmpty());
	}
}
