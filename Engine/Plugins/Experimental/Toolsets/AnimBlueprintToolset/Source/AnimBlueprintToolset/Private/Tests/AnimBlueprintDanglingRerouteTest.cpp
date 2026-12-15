// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimBlueprintDslTestKit.h"

#include "Algo/Count.h"
#include "EdGraph/EdGraph.h"
#include "K2Node_Knot.h"
#include "Misc/AutomationTest.h"

// A pose input wired to a reroute node that nothing feeds reads as an unconnected pose input, as the compiler sees it.
// Before, the read failed with [unsupported-connection].
namespace AnimBlueprintDanglingRerouteTestScope
{
	using namespace AnimBlueprintDslTestKit;

	constexpr EAutomationTestFlags SpecFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	// Adds a reroute node of the input's type, feeds the input from it, and returns it.
	UK2Node_Knot* AddReroute(UEdGraphPin& Input)
	{
		UEdGraph* Graph = Input.GetOwningNode()->GetGraph();
		FGraphNodeCreator<UK2Node_Knot> Creator(*Graph);
		UK2Node_Knot* Knot = Creator.CreateNode();
		Creator.Finalize();
		Knot->GetInputPin()->PinType = Input.PinType;
		Knot->GetOutputPin()->PinType = Input.PinType;
		Input.BreakAllPinLinks();
		Knot->GetOutputPin()->MakeLinkTo(&Input);
		return Knot;
	}

	// The count of reroute nodes in the graphs of the ABP.
	int32 CountReroutes(const UBlueprint& Blueprint)
	{
		TArray<UEdGraph*> Graphs;
		Blueprint.GetAllGraphs(Graphs);
		int32 Count = 0;
		for (const UEdGraph* Graph : Graphs)
		{
			Count += Algo::CountIf(Graph->Nodes, [](const UEdGraphNode* Node) { return Node->IsA<UK2Node_Knot>(); });
		}
		return Count;
	}
}

BEGIN_DEFINE_SPEC(FAnimBlueprintDanglingRerouteSpec, "GraphDsl.AnimBlueprint.DanglingReroute", AnimBlueprintDanglingRerouteTestScope::SpecFlags)
	TUniquePtr<AnimBlueprintDanglingRerouteTestScope::FAnimBlueprintFixture> Fixture;
	UEdGraphPin* BlendA = nullptr;
END_DEFINE_SPEC(FAnimBlueprintDanglingRerouteSpec)

void FAnimBlueprintDanglingRerouteSpec::Define()
{
	using namespace AnimBlueprintDanglingRerouteTestScope;

	BeforeEach([this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintDanglingRerouteTest")));
		BlendA = nullptr;
		if (WriteOk(*this, Fixture->Path, BlendDoc))
		{
			UAnimGraphNode_Base* Blend = FindAnimNode(Fixture->Asset, TEXT("Blend"));
			BlendA = Blend ? Blend->FindPin(TEXT("A"), EGPD_Input) : nullptr;
			TestNotNull(TEXT("the blend has pose input A"), BlendA);
		}
	});
	AfterEach([this]()
	{
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		Fixture->Asset->ClearFlags(RF_Standalone);
		Fixture.Reset();
		BlendA = nullptr;
	});

	It("reads a pose input fed by a reroute node that nothing feeds as unconnected", [this]()
	{
		if (BlendA == nullptr)
		{
			return;
		}
		AddReroute(*BlendA);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const FString Text = RaisedText(*this, Fixture->Path);
		TestTrue(*FString::Printf(TEXT("the blend reads with pose input B only (got: %s)"), *Text),
			Text.Contains(TEXT("(bind Blend (`TwoWayBlend` :`B` B")));
	});

	It("writes the text of such a read back with no change", [this]()
	{
		if (BlendA == nullptr)
		{
			return;
		}
		AddReroute(*BlendA);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const FString Text = RaisedText(*this, Fixture->Path);
		if (Text.IsEmpty() || !WriteOk(*this, Fixture->Path, Text))
		{
			return;
		}
		TestEqual(TEXT("the write keeps the reroute node"), CountReroutes(*Fixture->Asset), 1);
		TestEqual(TEXT("the reroute node still feeds pose input A"), BlendA->LinkedTo.Num(), 1);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		TestEqual(TEXT("the next read gives the same text"), RaisedText(*this, Fixture->Path), Text);
	});

	It("reads a pose input fed by a chain of reroute nodes that nothing feeds as unconnected", [this]()
	{
		if (BlendA == nullptr)
		{
			return;
		}
		UK2Node_Knot* Last = AddReroute(*BlendA);
		AddReroute(*Last->GetInputPin());
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const FString Text = RaisedText(*this, Fixture->Path);
		TestTrue(*FString::Printf(TEXT("the blend reads with pose input B only (got: %s)"), *Text),
			Text.Contains(TEXT("(bind Blend (`TwoWayBlend` :`B` B")));
	});

	It("drops a chain of reroute nodes that nothing feeds when a write changes the graph", [this]()
	{
		if (BlendA == nullptr)
		{
			return;
		}
		UK2Node_Knot* Last = AddReroute(*BlendA);
		AddReroute(*Last->GetInputPin());
		// The knot next to the blend goes last in the node list, so one pass of the cleanup would keep the knot that feeds it.
		UEdGraph* Graph = Last->GetGraph();
		Graph->Nodes.Remove(Last);
		Graph->Nodes.Add(Last);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		// A write of unchanged text keeps the graph as it is, so the write changes the blend's alpha to make the graph be written again.
		const FString Text = RaisedText(*this, Fixture->Path).Replace(TEXT("0.1)"), TEXT("0.2)"));
		if (!TestTrue(*FString::Printf(TEXT("the text has the new alpha (got: %s)"), *Text), Text.Contains(TEXT("0.2)"))) || !WriteOk(*this, Fixture->Path, Text))
		{
			return;
		}
		TestEqual(TEXT("no reroute node is left"), CountReroutes(*Fixture->Asset), 0);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		TestEqual(TEXT("the next read gives the written text"), RaisedText(*this, Fixture->Path), Text);
	});

	// The text spells no reroute node. A write that changes the graph lowers each data input again, so the input is
	// fed straight from a node made for its source expression, and the reroute node goes with the old expression nodes.
	It("feeds a data input straight from its source expression with no reroute node when a write changes the graph", [this]()
	{
		if (BlendA == nullptr)
		{
			return;
		}
		UAnimGraphNode_Base* Blend = CastChecked<UAnimGraphNode_Base>(BlendA->GetOwningNode());
		UEdGraphPin* Alpha = Blend->FindPin(TEXT("Alpha"), EGPD_Input);
		if (!TestTrue(TEXT("the blend's alpha is fed by one pin"), Alpha != nullptr && Alpha->LinkedTo.Num() == 1))
		{
			return;
		}
		CA_ASSUME(Alpha);
		UEdGraphPin* Source = Alpha->LinkedTo[0];
		const UClass* SourceClass = Source->GetOwningNode()->GetClass();
		UK2Node_Knot* Knot = AddReroute(*Alpha);
		Knot->GetInputPin()->MakeLinkTo(Source);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const FString Read = RaisedText(*this, Fixture->Path);
		TestTrue(*FString::Printf(TEXT("the read spells the alpha through the reroute node (got: %s)"), *Read), Read.Contains(TEXT(":`Alpha` (* (`self.Speed`) 0.1)")));
		const FString Text = Read.Replace(TEXT("0.1)"), TEXT("0.2)"));
		if (!TestTrue(*FString::Printf(TEXT("the text has the new factor (got: %s)"), *Text), Text.Contains(TEXT("0.2)"))) || !WriteOk(*this, Fixture->Path, Text))
		{
			return;
		}
		TestEqual(TEXT("no reroute node is left"), CountReroutes(*Fixture->Asset), 0);
		Blend = FindAnimNode(Fixture->Asset, TEXT("Blend"));
		Alpha = Blend ? Blend->FindPin(TEXT("Alpha"), EGPD_Input) : nullptr;
		TestTrue(TEXT("the alpha is fed straight from a node of the source's class"), Alpha != nullptr && Alpha->LinkedTo.Num() == 1
			&& Alpha->LinkedTo[0]->GetOwningNode()->GetClass() == SourceClass);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		TestEqual(TEXT("the next read gives the written text"), RaisedText(*this, Fixture->Path), Text);
	});

	It("still reads a pose input fed through a reroute node by its source", [this]()
	{
		if (BlendA == nullptr)
		{
			return;
		}
		const UAnimGraphNode_Base* A = FindAnimNode(Fixture->Asset, TEXT("A"));
		UEdGraphPin* const* AOutFound = A ? A->Pins.FindByPredicate([](const UEdGraphPin* Pin) { return Pin->Direction == EGPD_Output; }) : nullptr;
		UEdGraphPin* AOut = AOutFound ? *AOutFound : nullptr;
		if (!TestNotNull(TEXT("pose A has an output pose pin"), AOut))
		{
			return;
		}
		AddReroute(*BlendA)->GetInputPin()->MakeLinkTo(AOut);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const FString Text = RaisedText(*this, Fixture->Path);
		TestTrue(*FString::Printf(TEXT("the blend reads pose input A as A (got: %s)"), *Text), Text.Contains(TEXT("(bind Blend (`TwoWayBlend` :`A` A :`B` B")));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
