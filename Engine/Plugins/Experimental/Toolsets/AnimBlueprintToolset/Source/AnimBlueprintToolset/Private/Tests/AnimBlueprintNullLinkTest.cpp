// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimBlueprintDslTestKit.h"
#include "AnimBlueprintReadCheckTestKit.h"

#include "AnimStateEntryNode.h"
#include "Animation/AnimBlueprint.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_MacroInstance.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"

// UEdGraphPin::SerializePin loads a link to a node that failed to load as a null entry of LinkedTo.
// The Read skips such a link, as it skips a pin with no link.
namespace AnimBlueprintNullLinkTestScope
{
	using namespace AnimBlueprintDslTestKit;

	constexpr EAutomationTestFlags SpecFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	UAnimStateEntryNode* FindEntryNode(UAnimBlueprint& Blueprint)
	{
		TArray<UEdGraph*> Graphs;
		Blueprint.GetAllGraphs(Graphs);
		for (const UEdGraph* Graph : Graphs)
		{
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				if (UAnimStateEntryNode* Entry = Cast<UAnimStateEntryNode>(Node))
				{
					return Entry;
				}
			}
		}
		return nullptr;
	}
}

BEGIN_DEFINE_SPEC(FAnimBlueprintNullLinkSpec, "GraphDsl.AnimBlueprint.NullLink", AnimBlueprintNullLinkTestScope::SpecFlags)
	TUniquePtr<AnimBlueprintNullLinkTestScope::FAnimBlueprintFixture> Fixture;
END_DEFINE_SPEC(FAnimBlueprintNullLinkSpec)

void FAnimBlueprintNullLinkSpec::Define()
{
	using namespace AnimBlueprintNullLinkTestScope;

	AfterEach([this]()
	{
		Fixture.Reset();
	});

	It("reads a state machine whose entry links only to a state that did not load, with no entry", [this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintNullLinkTest")));
		if (!WriteOk(*this, Fixture->Path, LocomotionDoc))
		{
			return;
		}
		UAnimStateEntryNode* Entry = FindEntryNode(*Fixture->Asset);
		UEdGraphPin* Output = Entry != nullptr ? Entry->GetOutputPin() : nullptr;
		if (!TestNotNull(TEXT("the entry's output"), Output) || !TestEqual(TEXT("the entry has one link"), Output->LinkedTo.Num(), 1))
		{
			return;
		}
		UEdGraphPin* const Linked = Output->LinkedTo[0];
		Output->LinkedTo[0] = nullptr;
		const FString Text = RaisedText(*this, Fixture->Path);
		Output->LinkedTo[0] = Linked;
		TestTrue(*FString::Printf(TEXT("the text has the state machine (got: %s)"), *Text), Text.Contains(TEXT("(statemachine `Locomotion`")));
		TestFalse(*FString::Printf(TEXT("the text has no entry (got: %s)"), *Text), Text.Contains(TEXT("(entry ")));
	});

	// A parent class that did not load leaves ParentClass null. The read probes a node type to learn its pin defaults, and the
	// create of a macro instance asserts on a null parent class (UK2Node_MacroInstance::CanPasteHere), so the probe must not run.
	It("reads an event graph that runs a macro when the parent class did not load", [this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintNullLinkTest")));
		UAnimBlueprint& Blueprint = *Fixture->Asset;
		const UBlueprint* Macros = LoadObject<UBlueprint>(nullptr, TEXT("/Engine/EditorBlueprintResources/StandardMacros.StandardMacros"));
		const TObjectPtr<UEdGraph>* Gate = Macros ? Macros->MacroGraphs.FindByPredicate([](const TObjectPtr<UEdGraph>& Graph) { return Graph->GetName() == TEXT("Gate"); }) : nullptr;
		if (!TestNotNull(TEXT("the Gate macro"), Gate) || !TestFalse(TEXT("the Animation Blueprint has an event graph"), Blueprint.UbergraphPages.IsEmpty()))
		{
			return;
		}
		UEdGraph& Page = *Blueprint.UbergraphPages[0];
		UK2Node_CustomEvent* Event = SpawnNode<UK2Node_CustomEvent>(Page);
		Event->CustomFunctionName = TEXT("NullParentTestEvent");
		FGraphNodeCreator<UK2Node_MacroInstance> Creator(Page);
		UK2Node_MacroInstance* Instance = Creator.CreateNode();
		Instance->SetMacroGraph(*Gate);
		Creator.Finalize();
		UEdGraphPin* Then = Event->FindPin(UEdGraphSchema_K2::PN_Then);
		UEdGraphPin* Enter = Instance->FindPin(TEXT("Enter"), EGPD_Input);
		if (!TestNotNull(TEXT("the event's exec output"), Then) || !TestNotNull(TEXT("the gate's Enter input"), Enter))
		{
			return;
		}
		Then->MakeLinkTo(Enter);
		FKismetEditorUtilities::CompileBlueprint(&Blueprint);
		UClass* const Parent = Blueprint.ParentClass;
		Blueprint.ParentClass = nullptr;
		const FString BlueprintText = AnimBlueprintReadCheckTestKit::ReadWithBlueprintToolset(Blueprint.GetPathName()).Dsl;
		Blueprint.ParentClass = Parent;
		TestTrue(*FString::Printf(TEXT("the Blueprint text has the gate (got: %s)"), *BlueprintText), BlueprintText.Contains(TEXT("Gate")));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
