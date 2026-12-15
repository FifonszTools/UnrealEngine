// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimBlueprintDslTestKit.h"

#include "BlueprintActionDatabase.h"
#include "BlueprintNodeSpawner.h"
#include "K2Node_FunctionEntry.h"
#include "Misc/AutomationTest.h"

// A Call Function anim node shows the arguments of its function as pins that no property of the node holds. The Read spells a literal
// on such a pin, and the Write puts the literal back; before, the Read left the literal out and the Write refused it as an unknown property.
// The Read also names the function that the node calls. A Write keeps that function and refuses to set or change it.
namespace AnimBlueprintCallFunctionArgumentTestScope
{
	using namespace AnimBlueprintDslTestKit;

	constexpr EAutomationTestFlags SpecFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	constexpr const TCHAR* FunctionName = TEXT("CallFunctionArgumentTestFunction");

	// A thread-safe function of the Animation Blueprint with a text and a vector argument, which an anim graph can call.
	void AddArgumentFunction(UAnimBlueprint& Blueprint)
	{
		UEdGraph* Graph = FBlueprintEditorUtils::CreateNewGraph(&Blueprint, FunctionName, UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
		FBlueprintEditorUtils::AddFunctionGraph<UClass>(&Blueprint, Graph, /*bIsUserCreated*/ true, nullptr);
		TArray<UK2Node_FunctionEntry*> Entries;
		Graph->GetNodesOfClass(Entries);
		if (Entries.Num() == 1)
		{
			FEdGraphPinType StringType;
			StringType.PinCategory = UEdGraphSchema_K2::PC_String;
			Entries[0]->CreateUserDefinedPin(TEXT("InString"), StringType, EGPD_Output);
			FEdGraphPinType VectorType;
			VectorType.PinCategory = UEdGraphSchema_K2::PC_Struct;
			VectorType.PinSubCategoryObject = TBaseStructure<FVector>::Get();
			Entries[0]->CreateUserDefinedPin(TEXT("InVector"), VectorType, EGPD_Output);
			Entries[0]->MetaData.bThreadSafe = true;
		}
		FKismetEditorUtilities::CompileBlueprint(&Blueprint);
	}

	// A Call Function anim node for the function, made the way the editor's menu makes it, that feeds the root of the AnimGraph.
	UAnimGraphNode_Base* AddCallFunctionNode(UAnimBlueprint& Blueprint)
	{
		UEdGraph* AnimGraph = FindAnimNode(&Blueprint, TEXT("Root_0")) ? FindAnimNode(&Blueprint, TEXT("Root_0"))->GetGraph() : nullptr;
		const UClass* NodeClass = FindObject<UClass>(nullptr, TEXT("/Script/AnimGraph.AnimGraphNode_CallFunction"));
		if (AnimGraph == nullptr || NodeClass == nullptr)
		{
			return nullptr;
		}
		FBlueprintActionDatabase::Get().RefreshAssetActions(&Blueprint);
		const FBlueprintActionDatabase::FActionList* Actions = FBlueprintActionDatabase::Get().GetAllActions().Find(&Blueprint);
		for (UBlueprintNodeSpawner* Spawner : Actions ? *Actions : FBlueprintActionDatabase::FActionList())
		{
			if (Spawner != nullptr && Spawner->NodeClass == NodeClass && Spawner->DefaultMenuSignature.MenuName.ToString().Contains(FunctionName))
			{
				return Cast<UAnimGraphNode_Base>(Spawner->Invoke(AnimGraph, IBlueprintNodeBinder::FBindingSet(), FVector2D::ZeroVector));
			}
		}
		return nullptr;
	}
}

BEGIN_DEFINE_SPEC(FAnimBlueprintCallFunctionArgumentSpec, "GraphDsl.AnimBlueprint.CallFunctionArgument", AnimBlueprintCallFunctionArgumentTestScope::SpecFlags)
	TUniquePtr<AnimBlueprintCallFunctionArgumentTestScope::FAnimBlueprintFixture> Fixture;
	UEdGraphPin* Argument = nullptr;

	// The argument pin as the graph holds it now; a write can make the pins again.
	FString ArgumentValue()
	{
		const UAnimGraphNode_Base* Root = AnimBlueprintDslTestKit::FindAnimNode(Fixture->Asset, TEXT("Root_0"));
		for (UEdGraphNode* Node : Root != nullptr ? Root->GetGraph()->Nodes : TArray<TObjectPtr<UEdGraphNode>>())
		{
			if (Node->GetClass()->GetName() == TEXT("AnimGraphNode_CallFunction"))
			{
				const UEdGraphPin* Pin = Node->FindPin(TEXT("InString"), EGPD_Input);
				return Pin != nullptr && Pin->LinkedTo.IsEmpty() ? Pin->GetDefaultAsString() : TEXT("<no unwired pin>");
			}
		}
		return TEXT("<no node>");
	}

	// Splits the vector argument pin, as the editor's Split Struct Pin does, and gives its X sub-pin a literal.
	bool SplitVectorWithX()
	{
		UEdGraphNode* Call = Argument != nullptr ? Argument->GetOwningNode() : nullptr;
		UEdGraphPin* Vector = Call != nullptr ? Call->FindPin(TEXT("InVector"), EGPD_Input) : nullptr;
		if (Vector == nullptr)
		{
			return false;
		}
		GetDefault<UEdGraphSchema_K2>()->SplitPin(Vector, /*bNotify*/ true);
		UEdGraphPin* X = Call->FindPin(TEXT("InVector_X"), EGPD_Input);
		if (X == nullptr)
		{
			return false;
		}
		GetDefault<UEdGraphSchema_K2>()->TrySetDefaultValue(*X, TEXT("1.5"));
		AnimBlueprintCallFunctionArgumentTestScope::FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		return true;
	}
END_DEFINE_SPEC(FAnimBlueprintCallFunctionArgumentSpec)

void FAnimBlueprintCallFunctionArgumentSpec::Define()
{
	using namespace AnimBlueprintCallFunctionArgumentTestScope;

	BeforeEach([this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintCallFunctionArgumentTest")));
		WriteOk(*this, Fixture->Path, TEXT("(animgraph `AnimGraph`\n\t(bind A (`IdentityPose`))\n\t(bind Root_0 (`Root` :`Result` A)))\n"));
		AddArgumentFunction(*Fixture->Asset);
		UAnimGraphNode_Base* Call = AddCallFunctionNode(*Fixture->Asset);
		Argument = Call != nullptr ? Call->FindPin(TEXT("InString"), EGPD_Input) : nullptr;
		if (TestNotNull(TEXT("the Call Function node has the argument pin"), Argument))
		{
			GetDefault<UEdGraphSchema_K2>()->TrySetDefaultValue(*Argument, TEXT("finalpose"));
			FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		}
	});
	AfterEach([this]()
	{
		Argument = nullptr;
		Fixture.Reset();
	});

	It("reads the literal of an argument pin", [this]()
	{
		TestTrue(TEXT("the text spells the argument"), Argument != nullptr && RaisedText(*this, Fixture->Path).Contains(TEXT(":`InString` \"finalpose\"")));
	});

	It("writes the text it reads back unchanged", [this]()
	{
		const FString Text = RaisedText(*this, Fixture->Path);
		if (Argument != nullptr && WriteOk(*this, Fixture->Path, Text))
		{
			TestEqual(TEXT("the argument keeps its value"), ArgumentValue(), FString(TEXT("finalpose")));
			TestEqual(TEXT("a second read gives the same text"), RaisedText(*this, Fixture->Path), Text);
		}
	});

	It("writes a new literal into the argument pin", [this]()
	{
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(":`InString` \"finalpose\""), TEXT(":`InString` \"basepose\""), ESearchCase::CaseSensitive);
		if (Argument != nullptr && WriteOk(*this, Fixture->Path, Text))
		{
			TestEqual(TEXT("the argument takes the new value"), ArgumentValue(), FString(TEXT("basepose")));
		}
	});

	It("reads the function that the node calls", [this]()
	{
		const FString Text = RaisedText(*this, Fixture->Path);
		TestTrue(*FString::Printf(TEXT("the text names the function (got: %s)"), *Text),
			Argument != nullptr && Text.Contains(FString::Printf(TEXT(":`Function` `self.%s`"), FunctionName)));
	});

	It("refuses a write that changes the function, and leaves the asset as it was", [this]()
	{
		FString Text = RaisedText(*this, Fixture->Path);
		const FString Current = FString::Printf(TEXT(":`Function` `self.%s`"), FunctionName);
		if (Argument != nullptr && TestTrue(TEXT("the text names the function"), Text.Contains(Current)))
		{
			Text.ReplaceInline(*Current, TEXT(":`Function` `self.NoSuchFunction`"), ESearchCase::CaseSensitive);
			ExpectRefusedUnchanged(*this, Fixture->Path, Text, Codes::UnsupportedNode, TEXT("a write of another function"));
		}
	});

	It("keeps the function when the text leaves :Function out", [this]()
	{
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(*FString::Printf(TEXT(" :`Function` `self.%s`"), FunctionName), TEXT(""), ESearchCase::CaseSensitive);
		if (Argument != nullptr && TestFalse(TEXT("the text leaves the function out"), Text.Contains(TEXT(":`Function`"))) && WriteOk(*this, Fixture->Path, Text))
		{
			TestTrue(TEXT("the node still calls the function"), RaisedText(*this, Fixture->Path).Contains(FString::Printf(TEXT(":`Function` `self.%s`"), FunctionName)));
		}
	});

	It("refuses a new Call Function node that names a function", [this]()
	{
		const FString Doc = FString::Printf(TEXT("(animgraph `AnimGraph`\n\t(bind A (`IdentityPose`))\n\t(bind Call (`CallFunction` :`Source` A :`Function` `self.%s`))\n\t(bind Root_0 (`Root` :`Result` Call)))\n"), FunctionName);
		ExpectRefusedUnchanged(*this, Fixture->Path, Doc, Codes::UnsupportedNode, TEXT("a new Call Function node"));
	});

	It("puts the argument back to its default when the text leaves it out", [this]()
	{
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(" :`InString` \"finalpose\""), TEXT(""), ESearchCase::CaseSensitive);
		if (Argument != nullptr && TestFalse(TEXT("the text leaves the argument out"), Text.Contains(TEXT("InString"))) && WriteOk(*this, Fixture->Path, Text))
		{
			TestEqual(TEXT("the argument is back at its default"), ArgumentValue(), FString());
			TestFalse(TEXT("a second read does not spell it"), RaisedText(*this, Fixture->Path).Contains(TEXT("InString")));
		}
	});

	It("writes the text of a split argument back unchanged", [this]()
	{
		if (!TestTrue(TEXT("the vector argument is split"), SplitVectorWithX()))
		{
			return;
		}
		const FString Text = RaisedText(*this, Fixture->Path);
		TestTrue(*FString::Printf(TEXT("the text spells the literal of the sub-pin (got: %s)"), *Text), Text.Contains(TEXT(":`InVector_X` 1.5")));
		if (WriteOk(*this, Fixture->Path, Text))
		{
			TestEqual(TEXT("a second read gives the same text"), RaisedText(*this, Fixture->Path), Text);
		}
	});

	It("puts the sub-pin of a split argument back to its default when the text leaves it out", [this]()
	{
		if (!TestTrue(TEXT("the vector argument is split"), SplitVectorWithX()))
		{
			return;
		}
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(" :`InVector_X` 1.5"), TEXT(""), ESearchCase::CaseSensitive);
		if (TestFalse(TEXT("the text leaves the sub-pin out"), Text.Contains(TEXT("InVector_X"))) && WriteOk(*this, Fixture->Path, Text))
		{
			const FString Second = RaisedText(*this, Fixture->Path);
			TestFalse(*FString::Printf(TEXT("a second read does not spell it (got: %s)"), *Second), Second.Contains(TEXT("InVector_X")));
		}
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
