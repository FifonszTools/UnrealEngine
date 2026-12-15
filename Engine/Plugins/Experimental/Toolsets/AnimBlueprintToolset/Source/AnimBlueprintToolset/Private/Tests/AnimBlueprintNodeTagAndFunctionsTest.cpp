// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimBlueprintDslTestKit.h"

#include "AnimBlueprintExtension.h"
#include "AnimGraphNode_Slot.h"
#include "Animation/AnimExecutionContext.h"
#include "Animation/AnimNodeReference.h"
#include "K2Node_FunctionEntry.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Misc/AutomationTest.h"

// UE-417428: the editor node of an anim node keeps a reference tag and the functions it calls as it updates (UpdateFunction and the
// others its details panel sets). The Read spells them, the Write sets them, and a Write that leaves one out clears it. Before, the Read
// left them out and the Write refused them as unknown properties.
namespace AnimBlueprintNodeTagAndFunctionsTestScope
{
	// Compiles with no log output, so a compile error that a case expects does not fail it.
	EBlueprintStatus SilentCompile(UAnimBlueprint& Blueprint)
	{
		FCompilerResultsLog Results;
		Results.bSilentMode = true;
		FKismetEditorUtilities::CompileBlueprint(&Blueprint, EBlueprintCompileOptions::SkipGarbageCollection, &Results);
		return Blueprint.Status;
	}

	using namespace AnimBlueprintDslTestKit;

	constexpr EAutomationTestFlags SpecFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	// The guid the editor stores with a reference to a function of the Blueprint.
	const FGuid UpdateGuid(0x1234, 0x5678, 0x9abc, 0xdef0);
}

BEGIN_DEFINE_SPEC(FAnimBlueprintNodeTagAndFunctionsSpec, "GraphDsl.AnimBlueprint.NodeTagAndFunctions", AnimBlueprintNodeTagAndFunctionsTestScope::SpecFlags)
	TUniquePtr<AnimBlueprintNodeTagAndFunctionsTestScope::FAnimBlueprintFixture> Fixture;

	UAnimGraphNode_Base* Blend()
	{
		return AnimBlueprintDslTestKit::FindAnimNode(Fixture->Asset, TEXT("Blend"));
	}
END_DEFINE_SPEC(FAnimBlueprintNodeTagAndFunctionsSpec)

void FAnimBlueprintNodeTagAndFunctionsSpec::Define()
{
	using namespace AnimBlueprintNodeTagAndFunctionsTestScope;

	BeforeEach([this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintNodeTagAndFunctionsTest")));
		WriteOk(*this, Fixture->Path, BlendDoc);
		if (UAnimGraphNode_Base* Node = Blend(); TestNotNull(TEXT("the blend node"), Node))
		{
			// As the details panel sets them.
			Node->SetTag(TEXT("MyBlend"));
			Node->UpdateFunction.SetSelfMember(TEXT("OnBlendUpdate"), UpdateGuid);
			FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		}
	});
	AfterEach([this]()
	{
		Fixture.Reset();
	});

	It("reads the tag and the update function of a node", [this]()
	{
		const FString Text = RaisedText(*this, Fixture->Path);
		TestTrue(*FString::Printf(TEXT("the text spells the tag (got: %s)"), *Text), Text.Contains(TEXT(":`Tag` \"MyBlend\"")));
		TestTrue(TEXT("the text spells the update function"), Text.Contains(TEXT(":`UpdateFunction` `OnBlendUpdate`")));
		TestFalse(TEXT("the text spells no function that is not set"), Text.Contains(TEXT("InitialUpdateFunction")));
	});

	It("keeps the tag and the function when the text is written back", [this]()
	{
		const FString Text = RaisedText(*this, Fixture->Path);
		// With no session to diff against, the write rebuilds the entry instead of skipping it as unchanged.
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		if (WriteOk(*this, Fixture->Path, Text) && TestNotNull(TEXT("the blend node"), Blend()))
		{
			TestEqual(TEXT("the tag"), Blend()->GetTag(), FName(TEXT("MyBlend")));
			TestEqual(TEXT("the update function"), Blend()->UpdateFunction.GetMemberName(), FName(TEXT("OnBlendUpdate")));
			TestEqual(TEXT("the update function keeps its guid"), Blend()->UpdateFunction.GetMemberGuid(), UpdateGuid);
			TestEqual(TEXT("a second read gives the same text"), RaisedText(*this, Fixture->Path), Text);
		}
	});

	It("sets a tag and a library function that the text gives", [this]()
	{
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(":`Tag` \"MyBlend\""), TEXT(":`Tag` \"OtherBlend\" :`BecomeRelevantFunction` `AnimExecutionContextLibrary.Prototype_ThreadSafeAnimUpdateCall`"), ESearchCase::CaseSensitive);
		// The fixture's update function does not exist, so the compile below would refuse it.
		Text.ReplaceInline(TEXT(" :`UpdateFunction` `OnBlendUpdate`"), TEXT(""), ESearchCase::CaseSensitive);
		if (WriteOk(*this, Fixture->Path, Text) && TestNotNull(TEXT("the blend node"), Blend()))
		{
			TestEqual(TEXT("the new tag"), Blend()->GetTag(), FName(TEXT("OtherBlend")));
			TestEqual(TEXT("the library function"), Blend()->BecomeRelevantFunction.GetMemberName(), FName(TEXT("Prototype_ThreadSafeAnimUpdateCall")));
			TestTrue(TEXT("the library function reads back"), RaisedText(*this, Fixture->Path).Contains(TEXT(":`BecomeRelevantFunction` `AnimExecutionContextLibrary.Prototype_ThreadSafeAnimUpdateCall`")));
		}
	});

	It("adds the extension that calls a become-relevant function that the text adds", [this]()
	{
		const auto HasRelevancy = [this]()
		{
			return UAnimBlueprintExtension::GetExtensions(Fixture->Asset).ContainsByPredicate(
				[](const UAnimBlueprintExtension* Extension) { return Extension != nullptr && Extension->GetClass()->GetName() == TEXT("AnimBlueprintExtension_NodeRelevancy"); });
		};
		// The fixture's update function does not exist, so the compile would refuse it: the first write clears it, and the second changes one function only.
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(" :`UpdateFunction` `OnBlendUpdate`"), TEXT(""), ESearchCase::CaseSensitive);
		if (!WriteOk(*this, Fixture->Path, Text))
		{
			return;
		}
		FKismetEditorUtilities::CompileBlueprint(Fixture->Asset);
		TestFalse(TEXT("no node relevancy extension before"), HasRelevancy());
		Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(":`Tag` \"MyBlend\""), TEXT(":`Tag` \"MyBlend\" :`BecomeRelevantFunction` `AnimExecutionContextLibrary.Prototype_ThreadSafeAnimUpdateCall`"), ESearchCase::CaseSensitive);
		if (WriteOk(*this, Fixture->Path, Text))
		{
			// As after the details panel sets it, the compile adds the extension.
			FKismetEditorUtilities::CompileBlueprint(Fixture->Asset);
			TestTrue(TEXT("the compile adds the node relevancy extension"), HasRelevancy());
		}
	});

	It("sets a function of the Animation Blueprint with the guid of its graph", [this]()
	{
		UEdGraph* Graph = FBlueprintEditorUtils::CreateNewGraph(Fixture->Asset, TEXT("OnBlendBecomesRelevant"), UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
		FBlueprintEditorUtils::AddFunctionGraph<UClass>(Fixture->Asset, Graph, /*bIsUserCreated*/ true, nullptr);
		// The signature of an anim node function: thread safe, with the update context and the node reference.
		TArray<UK2Node_FunctionEntry*> Entries;
		Graph->GetNodesOfClass(Entries);
		if (TestEqual(TEXT("the new function has one entry node"), Entries.Num(), 1))
		{
			for (const TPair<const TCHAR*, UScriptStruct*>& Parameter : { TPair<const TCHAR*, UScriptStruct*>(TEXT("Context"), FAnimUpdateContext::StaticStruct()),
				TPair<const TCHAR*, UScriptStruct*>(TEXT("Node"), FAnimNodeReference::StaticStruct()) })
			{
				FEdGraphPinType StructType;
				StructType.PinCategory = UEdGraphSchema_K2::PC_Struct;
				StructType.PinSubCategoryObject = Parameter.Value;
				StructType.bIsReference = true;
				StructType.bIsConst = true;
				Entries[0]->CreateUserDefinedPin(Parameter.Key, StructType, EGPD_Output);
			}
			Entries[0]->MetaData.bThreadSafe = true;
		}
		// The fixture's update function does not exist, so the compile would refuse it.
		if (UAnimGraphNode_Base* Node = Blend())
		{
			Node->UpdateFunction = FMemberReference();
		}
		FKismetEditorUtilities::CompileBlueprint(Fixture->Asset);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(":`Tag` \"MyBlend\""), TEXT(":`Tag` \"MyBlend\" :`UpdateFunction` `OnBlendBecomesRelevant`"), ESearchCase::CaseSensitive);
		if (WriteOk(*this, Fixture->Path, Text) && TestNotNull(TEXT("the blend node"), Blend()))
		{
			FGuid GraphGuid;
			FBlueprintEditorUtils::GetFunctionGuidFromClassByFieldName(Fixture->Asset->SkeletonGeneratedClass, TEXT("OnBlendBecomesRelevant"), GraphGuid);
			TestEqual(TEXT("the update function"), Blend()->UpdateFunction.GetMemberName(), FName(TEXT("OnBlendBecomesRelevant")));
			TestTrue(TEXT("the graph has a guid"), GraphGuid.IsValid());
			TestEqual(TEXT("the reference keeps the guid of the function graph"), Blend()->UpdateFunction.GetMemberGuid(), GraphGuid);
		}
	});

	It("clears the tag and the function that the text leaves out", [this]()
	{
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(" :`Tag` \"MyBlend\""), TEXT(""), ESearchCase::CaseSensitive);
		Text.ReplaceInline(TEXT(" :`UpdateFunction` `OnBlendUpdate`"), TEXT(""), ESearchCase::CaseSensitive);
		if (TestFalse(TEXT("the text leaves them out"), Text.Contains(TEXT("MyBlend")) || Text.Contains(TEXT("OnBlendUpdate")))
			&& WriteOk(*this, Fixture->Path, Text) && TestNotNull(TEXT("the blend node"), Blend()))
		{
			TestTrue(TEXT("no tag"), Blend()->GetTag().IsNone());
			TestTrue(TEXT("no update function"), Blend()->UpdateFunction.GetMemberName().IsNone());
		}
	});

	It("refuses a tag that another node has", [this]()
	{
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT("(bind A (`IdentityPose`))"), TEXT("(bind A (`IdentityPose` :`Tag` \"MyBlend\"))"), ESearchCase::CaseSensitive);
		ExpectRefusedUnchanged(*this, Fixture->Path, Text, Codes::DuplicateBindName, TEXT("a second node with the tag"));
	});

	It("moves a tag from one node to another in one write", [this]()
	{
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(" :`Tag` \"MyBlend\""), TEXT(""), ESearchCase::CaseSensitive);
		Text.ReplaceInline(TEXT("(bind A (`IdentityPose`))"), TEXT("(bind A (`IdentityPose` :`Tag` \"MyBlend\"))"), ESearchCase::CaseSensitive);
		if (WriteOk(*this, Fixture->Path, Text) && TestNotNull(TEXT("the blend node"), Blend()))
		{
			TestTrue(TEXT("the blend node has no tag"), Blend()->GetTag().IsNone());
			TestTrue(TEXT("the tag reads back on A"), RaisedText(*this, Fixture->Path).Contains(TEXT("(bind A (`IdentityPose` :`Tag` \"MyBlend\"))")));
		}
	});

	It("refuses a tag that does not fit in a name, and a function name that starts or ends with a dot", [this]()
	{
		const FString Text = RaisedText(*this, Fixture->Path);
		ExpectRefusedUnchanged(*this, Fixture->Path, Text.Replace(TEXT(":`Tag` \"MyBlend\""), *FString::Printf(TEXT(":`Tag` \"%s\""), *FString::ChrN(NAME_SIZE + 10, TEXT('x')))),
			Codes::NameTooLong, TEXT("a tag longer than a name"));
		ExpectRefusedUnchanged(*this, Fixture->Path, Text.Replace(TEXT(":`UpdateFunction` `OnBlendUpdate`"), TEXT(":`UpdateFunction` `.OnBlendUpdate`")),
			Codes::MalformedArguments, TEXT("a function name that starts with a dot"));
		ExpectRefusedUnchanged(*this, Fixture->Path, Text.Replace(TEXT(":`UpdateFunction` `OnBlendUpdate`"), TEXT(":`UpdateFunction` `AnimExecutionContextLibrary.`")),
			Codes::MalformedArguments, TEXT("a library function name that ends with a dot"));
	});

	It("sets a tag that differs only in case", [this]()
	{
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(":`Tag` \"MyBlend\""), TEXT(":`Tag` \"myblend\""), ESearchCase::CaseSensitive);
		if (WriteOk(*this, Fixture->Path, Text) && TestNotNull(TEXT("the blend node"), Blend()))
		{
			// FString compares ignore case unless told otherwise.
			TestTrue(*FString::Printf(TEXT("the tag has the case of the text (got: %s)"), *Blend()->GetTag().ToString()), Blend()->GetTag().ToString().Equals(TEXT("myblend"), ESearchCase::CaseSensitive));
			TestTrue(TEXT("the tag reads back with that case"), RaisedText(*this, Fixture->Path).Contains(TEXT(":`Tag` \"myblend\""), ESearchCase::CaseSensitive));
		}
	});

	It("sets a tag that starts or ends with a dot", [this]()
	{
		const FString Text = RaisedText(*this, Fixture->Path);
		for (const TCHAR* Tag : { TEXT(".x"), TEXT("x.") })
		{
			if (WriteOk(*this, Fixture->Path, Text.Replace(TEXT(":`Tag` \"MyBlend\""), *FString::Printf(TEXT(":`Tag` \"%s\""), Tag))) && TestNotNull(TEXT("the blend node"), Blend()))
			{
				TestTrue(TEXT("the tag"), Blend()->GetTag().ToString().Equals(Tag, ESearchCase::CaseSensitive));
			}
		}
	});

	It("refuses a function of the Animation Blueprint that does not exist", [this]()
	{
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(":`UpdateFunction` `OnBlendUpdate`"), TEXT(":`UpdateFunction` `NoSuchFunction`"), ESearchCase::CaseSensitive);
		if (ExpectRefusedUnchanged(*this, Fixture->Path, Text, Codes::MalformedArguments, TEXT("a function that the Animation Blueprint does not have")))
		{
			const TValueOrError<FGraphDslResult, FGraphDslError> Write = FGraphDslService::Get().Write(Domain(), Fixture->Path, Text, FString());
			TestTrue(TEXT("the refusal names the function"), ErrorText(Write).Contains(TEXT("`NoSuchFunction`"), ESearchCase::CaseSensitive));
		}
	});

	It("refuses a library function of a class that does not exist", [this]()
	{
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(":`UpdateFunction` `OnBlendUpdate`"), TEXT(":`UpdateFunction` `NoSuchLibraryClass.Fn`"), ESearchCase::CaseSensitive);
		ExpectRefusedUnchanged(*this, Fixture->Path, Text, Codes::MalformedArguments, TEXT("a function of a missing class"));
	});

	It("refuses a function that the compile refuses, and leaves the asset as it was", [this]()
	{
		// The fixture's update function does not exist; clear it, so the asset starts with no compile error.
		if (UAnimGraphNode_Base* Node = Blend())
		{
			Node->UpdateFunction = FMemberReference();
		}
		// A function of the Animation Blueprint with the signature of an update function, but not thread safe.
		UEdGraph* Graph = FBlueprintEditorUtils::CreateNewGraph(Fixture->Asset, TEXT("OnBlendNotThreadSafe"), UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
		FBlueprintEditorUtils::AddFunctionGraph<UClass>(Fixture->Asset, Graph, /*bIsUserCreated*/ true, nullptr);
		TArray<UK2Node_FunctionEntry*> Entries;
		Graph->GetNodesOfClass(Entries);
		if (TestEqual(TEXT("the new function has one entry node"), Entries.Num(), 1))
		{
			for (const TPair<const TCHAR*, UScriptStruct*>& Parameter : { TPair<const TCHAR*, UScriptStruct*>(TEXT("Context"), FAnimUpdateContext::StaticStruct()),
				TPair<const TCHAR*, UScriptStruct*>(TEXT("Node"), FAnimNodeReference::StaticStruct()) })
			{
				FEdGraphPinType StructType;
				StructType.PinCategory = UEdGraphSchema_K2::PC_Struct;
				StructType.PinSubCategoryObject = Parameter.Value;
				StructType.bIsReference = true;
				StructType.bIsConst = true;
				Entries[0]->CreateUserDefinedPin(Parameter.Key, StructType, EGPD_Output);
			}
			Entries[0]->MetaData.bThreadSafe = false;
		}
		FKismetEditorUtilities::CompileBlueprint(Fixture->Asset);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const FString Text = RaisedText(*this, Fixture->Path);
		if (!TestTrue(*FString::Printf(TEXT("the text binds no update function (got: %s)"), *Text), Text.Contains(TEXT("(`TwoWayBlend` :`Tag` \"MyBlend\" :`A`"))))
		{
			return;
		}
		// Add_IntInt is thread safe (its library class says so) but does not have the signature of an update function.
		ExpectRefusedUnchanged(*this, Fixture->Path, Text.Replace(TEXT(":`Tag` \"MyBlend\""), TEXT(":`Tag` \"MyBlend\" :`UpdateFunction` `KismetMathLibrary.Add_IntInt`")),
			Codes::CompileErrors, TEXT("a library function with another signature"));
		const FString NotThreadSafe = Text.Replace(TEXT(":`Tag` \"MyBlend\""), TEXT(":`Tag` \"MyBlend\" :`UpdateFunction` `OnBlendNotThreadSafe`"));
		if (ExpectRefusedUnchanged(*this, Fixture->Path, NotThreadSafe, Codes::CompileErrors, TEXT("a function that is not thread safe")))
		{
			const FString Error = ErrorText(FGraphDslService::Get().Write(Domain(), Fixture->Path, NotThreadSafe, FString()));
			TestTrue(*FString::Printf(TEXT("the refusal says the function is not thread safe (got: %s)"), *Error), Error.Contains(TEXT("is not thread safe")));
			TestFalse(*FString::Printf(TEXT("the refusal has no signature error (got: %s)"), *Error), Error.Contains(TEXT("signature is not compatible")));
		}
		// The same function, made thread safe, binds: only its thread safety made the compile refuse it.
		if (Entries.Num() == 1)
		{
			Entries[0]->MetaData.bThreadSafe = true;
			FKismetEditorUtilities::CompileBlueprint(Fixture->Asset);
			FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
			TestTrue(TEXT("the thread safe function binds"), WriteOk(*this, Fixture->Path, NotThreadSafe));
		}
	});

	It("refuses a write that replaces a compile error of the asset with another one, and leaves the asset as it was", [this]()
	{
		// The fixture's update function does not exist, so the asset starts with one compile error.
		// Add_IntInt exists but does not have the signature of an update function: the compile gives another error in its place.
		if (!TestEqual(TEXT("the asset starts with a compile error"), SilentCompile(*Fixture->Asset), BS_Error))
		{
			return;
		}
		const FString Text = RaisedText(*this, Fixture->Path);
		ExpectRefusedUnchanged(*this, Fixture->Path, Text.Replace(TEXT(":`UpdateFunction` `OnBlendUpdate`"), TEXT(":`UpdateFunction` `KismetMathLibrary.Add_IntInt`")),
			Codes::CompileErrors, TEXT("a write that swaps one compile error for another"));
	});

	It("keeps a write that changes the title of a node with an old compile error", [this]()
	{
		// A Slot node's title names its slot, and the compile error of its missing update function names the node by its title.
		if (!WriteOk(*this, Fixture->Path, TEXT("(animgraph `AnimGraph`\n\t(bind A (`IdentityPose`))\n\t(bind S (`Slot` :`Source` A))\n\t(bind Root_0 (`Root` :`Result` S)))\n")))
		{
			return;
		}
		UAnimGraphNode_Base* Slot = AnimBlueprintDslTestKit::FindAnimNode(Fixture->Asset, TEXT("S"));
		if (!TestNotNull(TEXT("the slot node"), Slot))
		{
			return;
		}
		CastChecked<UAnimGraphNode_Slot>(Slot)->Node.SlotName = TEXT("FirstSlot");
		Slot->UpdateFunction.SetSelfMember(TEXT("OnSlotUpdate"), FGuid::NewGuid());
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const FString Text = RaisedText(*this, Fixture->Path);
		if (!TestEqual(TEXT("the asset starts with a compile error"), SilentCompile(*Fixture->Asset), BS_Error)
			|| !TestTrue(*FString::Printf(TEXT("the text names the slot (got: %s)"), *Text), Text.Contains(TEXT("FirstSlot"))))
		{
			return;
		}
		TestTrue(TEXT("a write of another slot name keeps the old error and is kept"), WriteOk(*this, Fixture->Path, Text.Replace(TEXT("FirstSlot"), TEXT("OtherSlot"))));
		TestTrue(TEXT("the slot is the new one"), RaisedText(*this, Fixture->Path).Contains(TEXT("OtherSlot")));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
