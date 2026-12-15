// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimBlueprintDslTestKit.h"
#include "AnimBlueprintReadCheckTestKit.h"

#include "AnimationStateMachineGraph.h"
#include "K2Node_CallFunction.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_MacroInstance.h"
#include "K2Node_Tunnel.h"
#include "K2Node_VariableGet.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Misc/AutomationTest.h"
#include "UObject/StrongObjectPtr.h"

// UE-417392: a read leaves no node in the asset. The reads of both dialects make throwaway nodes to learn the pin defaults of a
// node type; these must not stay in the Animation Blueprint, also before the next garbage collection.
namespace AnimBlueprintReadOrphansTestScope
{
	using namespace AnimBlueprintDslTestKit;

	constexpr EAutomationTestFlags SpecFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	// What the reads changed in the asset, one line each.
	FString AssetChanges(UAnimBlueprint& Blueprint)
	{
		Blueprint.GetOutermost()->SetDirtyFlag(false);
		return AnimBlueprintReadCheckTestKit::ReadAndCheck(Blueprint).Changes;
	}
}

BEGIN_DEFINE_SPEC(FAnimBlueprintReadOrphansSpec, "GraphDsl.AnimBlueprint.ReadLeavesNoOrphans", AnimBlueprintReadOrphansTestScope::SpecFlags)
	TUniquePtr<AnimBlueprintReadOrphansTestScope::FAnimBlueprintFixture> Fixture;
END_DEFINE_SPEC(FAnimBlueprintReadOrphansSpec)

void FAnimBlueprintReadOrphansSpec::Define()
{
	using namespace AnimBlueprintReadOrphansTestScope;

	AfterEach([this]()
	{
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		Fixture->Asset->ClearFlags(RF_Standalone);
		Fixture.Reset();
	});

	It("leaves no node after a read of rules that read variables", [this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintReadOrphansTest")));
		if (WriteOk(*this, Fixture->Path, LocomotionDoc))
		{
			TestEqual(TEXT("the read does not change the asset"), AssetChanges(*Fixture->Asset), FString());
		}
	});

	It("leaves no node after a read of an event that calls a function", [this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintReadOrphansTest")));
		UAnimBlueprint& Blueprint = *Fixture->Asset;
		if (!TestFalse(TEXT("the Animation Blueprint has an event graph"), Blueprint.UbergraphPages.IsEmpty()))
		{
			return;
		}
		UEdGraph& Page = *Blueprint.UbergraphPages[0];
		UK2Node_CustomEvent* Event = SpawnNode<UK2Node_CustomEvent>(Page);
		Event->CustomFunctionName = TEXT("ReadOrphansTestEvent");
		FGraphNodeCreator<UK2Node_CallFunction> Creator(Page);
		UK2Node_CallFunction* Print = Creator.CreateNode();
		Print->SetFromFunction(UKismetSystemLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, PrintString)));
		Creator.Finalize();
		UEdGraphPin* Then = Event->FindPin(UEdGraphSchema_K2::PN_Then);
		if (!TestNotNull(TEXT("the event's exec output"), Then))
		{
			return;
		}
		Then->MakeLinkTo(Print->GetExecPin());
		FKismetEditorUtilities::CompileBlueprint(&Blueprint);
		TestEqual(TEXT("the read does not change the asset"), AssetChanges(Blueprint), FString());
	});

	// Something holds a node that the graph outers but does not list. The node was there before the read.
	// The probe scope records this node, so the read must leave it in the graph.
	It("keeps a held node that the graph outers but does not list", [this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintReadOrphansTest")));
		UAnimBlueprint& Blueprint = *Fixture->Asset;
		if (!TestFalse(TEXT("the Animation Blueprint has an event graph"), Blueprint.UbergraphPages.IsEmpty()))
		{
			return;
		}
		UEdGraph& Page = *Blueprint.UbergraphPages[0];
		UK2Node_CustomEvent* Event = SpawnNode<UK2Node_CustomEvent>(Page);
		Event->CustomFunctionName = TEXT("ReadOrphansTestHeldEvent");
		FGraphNodeCreator<UK2Node_CallFunction> Creator(Page);
		UK2Node_CallFunction* Print = Creator.CreateNode();
		Print->SetFromFunction(UKismetSystemLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, PrintString)));
		Creator.Finalize();
		UEdGraphPin* Then = Event->FindPin(UEdGraphSchema_K2::PN_Then);
		if (!TestNotNull(TEXT("the event's exec output"), Then))
		{
			return;
		}
		Then->MakeLinkTo(Print->GetExecPin());
		FKismetEditorUtilities::CompileBlueprint(&Blueprint);
		// The read probes the call, so a probe scope runs over this graph.
		const TStrongObjectPtr<UK2Node_VariableGet> Held(NewObject<UK2Node_VariableGet>(&Page));
		TestFalse(TEXT("the graph does not list the held node"), Page.Nodes.Contains(Held.Get()));
		TestEqual(TEXT("the read does not change the asset"), AssetChanges(Blueprint), FString());
		TestTrue(TEXT("the held node is still in the graph"), Held->GetOuter() == &Page);
	});

	It("leaves no node after a read of a getter whose machine and state name another machine shares", [this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintReadOrphansTest")));
		const TCHAR* Doc = TEXT(
			"(animgraph `AnimGraph`\n"
			"\t(bind Locomotion (`StateMachine` :`Machine` `Locomotion`))\n"
			"\t(bind Root_0 (`Root` :`Result` Locomotion)))\n"
			"(statemachine `Locomotion`\n"
			"\t(entry `Idle`)\n"
			"\t(state `Idle`\n"
			"\t\t(bind Inner (`StateMachine` :`Machine` `Inner`))\n"
			"\t\t(bind StateResult_0 (`StateResult` :`Result` Inner)))\n"
			"\t(state `Walk`\n"
			"\t\t(bind Pose (`IdentityPose`))\n"
			"\t\t(bind StateResult_0 (`StateResult` :`Result` Pose)))\n"
			"\t(transition `Idle` `Walk` (rule (> 6.0 5.0))))\n"
			"(statemachine `Locomotion/Idle/Inner`\n"
			"\t(entry `Walk`)\n"
			"\t(state `Walk`\n"
			"\t\t(bind Pose (`IdentityPose`))\n"
			"\t\t(bind StateResult_0 (`StateResult` :`Result` Pose)))\n"
			"\t(state `Run`\n"
			"\t\t(bind Pose (`IdentityPose`))\n"
			"\t\t(bind StateResult_0 (`StateResult` :`Result` Pose)))\n"
			"\t(transition `Walk` `Run` (rule (> (`AnimGetter|GetInstanceStateWeight@Inner/Walk`) 0.5))))\n");
		if (!WriteOk(*this, Fixture->Path, Doc))
		{
			return;
		}
		TArray<UEdGraph*> Graphs;
		Fixture->Asset->GetAllGraphs(Graphs);
		UEdGraph* const* Inner = Graphs.FindByPredicate([](const UEdGraph* Graph) { return Graph->IsA<UAnimationStateMachineGraph>() && Graph->GetName() == TEXT("Inner"); });
		if (!TestNotNull(TEXT("the inner machine's graph"), Inner))
		{
			return;
		}
		// Two machines named Locomotion, each with a state Walk: the getter's spelled target finds no single node, so the read's
		// probe of the getter fails after its spawn.
		// A plain rename: the editor's rename broadcast reaches the throwaway getters of the write, which ensure that they have a Blueprint.
		(*Inner)->Rename(TEXT("Locomotion"), nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
		TestEqual(TEXT("the read does not change the asset"), AssetChanges(*Fixture->Asset), FString());
	});

	// The probe of a macro instance clones the macro graph into the Blueprint to infer wildcard types (UK2Node_MacroInstance::InferWildcards).
	It("leaves no graph after a read of an event that runs a macro of the asset", [this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintReadOrphansTest")));
		UAnimBlueprint& Blueprint = *Fixture->Asset;
		if (!TestFalse(TEXT("the Animation Blueprint has an event graph"), Blueprint.UbergraphPages.IsEmpty()))
		{
			return;
		}
		UEdGraph* Macro = FBlueprintEditorUtils::CreateNewGraph(&Blueprint, TEXT("ReadOrphansTestMacro"), UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
		FBlueprintEditorUtils::AddMacroGraph(&Blueprint, Macro, /*bIsUserCreated*/ true, nullptr);
		// The macro runs: an exec pin in through its entry tunnel and out through its exit tunnel, linked.
		FEdGraphPinType ExecType;
		ExecType.PinCategory = UEdGraphSchema_K2::PC_Exec;
		UEdGraphPin* MacroIn = nullptr;
		UEdGraphPin* MacroOut = nullptr;
		for (UEdGraphNode* Node : Macro->Nodes)
		{
			if (UK2Node_Tunnel* Tunnel = Cast<UK2Node_Tunnel>(Node))
			{
				if (Tunnel->bCanHaveOutputs)
				{
					MacroIn = Tunnel->CreateUserDefinedPin(UEdGraphSchema_K2::PN_Execute, ExecType, EGPD_Output);
				}
				else
				{
					MacroOut = Tunnel->CreateUserDefinedPin(UEdGraphSchema_K2::PN_Then, ExecType, EGPD_Input);
				}
			}
		}
		if (!TestTrue(TEXT("the macro has an entry and an exit"), MacroIn != nullptr && MacroOut != nullptr))
		{
			return;
		}
		MacroIn->MakeLinkTo(MacroOut);
		UEdGraph& Page = *Blueprint.UbergraphPages[0];
		UK2Node_CustomEvent* Event = SpawnNode<UK2Node_CustomEvent>(Page);
		Event->CustomFunctionName = TEXT("ReadOrphansTestMacroEvent");
		FGraphNodeCreator<UK2Node_MacroInstance> Creator(Page);
		UK2Node_MacroInstance* Instance = Creator.CreateNode();
		Instance->SetMacroGraph(Macro);
		Creator.Finalize();
		UEdGraphPin* Then = Event->FindPin(UEdGraphSchema_K2::PN_Then);
		UEdGraphPin* Execute = Instance->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
		if (!TestNotNull(TEXT("the event's exec output"), Then) || !TestNotNull(TEXT("the macro's exec input"), Execute))
		{
			return;
		}
		Then->MakeLinkTo(Execute);
		FKismetEditorUtilities::CompileBlueprint(&Blueprint);
		TestEqual(TEXT("the read does not change the asset"), AssetChanges(Blueprint), FString());
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
