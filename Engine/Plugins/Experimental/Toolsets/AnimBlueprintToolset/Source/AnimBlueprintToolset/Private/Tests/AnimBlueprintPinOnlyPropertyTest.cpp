// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimBlueprintDslNodeClassTestFixtures.h"
#include "AnimBlueprintDslTestKit.h"

#include "Misc/AutomationTest.h"

// A property that is Blueprint visible but not editable, such as the data asset of a Remap Curves node, shows as a pin.
// Only the pin holds its value, so the text spells and writes it as a pin literal.
// So does an editable property that the dialect leaves out, such as a transient one.
// A literal on such a pin would otherwise be in no part of the text.
namespace AnimBlueprintPinOnlyPropertyTestScope
{
	using namespace AnimBlueprintDslTestKit;

	constexpr EAutomationTestFlags SpecFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	constexpr const TCHAR* Doc = TEXT("(animgraph `AnimGraph`\n\t(bind A (`IdentityPose`))\n\t(bind P (`DslTestPinOnly`))\n\t(bind Root_0 (`Root` :`Result` A)))\n");
}

BEGIN_DEFINE_SPEC(FAnimBlueprintPinOnlyPropertySpec, "GraphDsl.AnimBlueprint.PinOnlyProperty", AnimBlueprintPinOnlyPropertyTestScope::SpecFlags)
	TUniquePtr<AnimBlueprintPinOnlyPropertyTestScope::FAnimBlueprintFixture> Fixture;

	// The Gain pin as the graph holds it now; a write can make the pins again.
	UEdGraphPin* GainPin()
	{
		UAnimGraphNode_Base* Node = AnimBlueprintDslTestKit::FindAnimNode(Fixture->Asset, TEXT("P"));
		return Node != nullptr ? Node->FindPin(TEXT("Gain"), EGPD_Input) : nullptr;
	}
END_DEFINE_SPEC(FAnimBlueprintPinOnlyPropertySpec)

void FAnimBlueprintPinOnlyPropertySpec::Define()
{
	using namespace AnimBlueprintPinOnlyPropertyTestScope;

	BeforeEach([this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintPinOnlyPropertyTest")));
		WriteOk(*this, Fixture->Path, Doc);
		if (UEdGraphPin* Pin = GainPin(); TestNotNull(TEXT("the node shows the Gain pin"), Pin))
		{
			// As the editor does when a value is typed into the pin.
			GetDefault<UEdGraphSchema_K2>()->TrySetDefaultValue(*Pin, TEXT("0.5"));
		}
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
	});
	AfterEach([this]()
	{
		Fixture.Reset();
	});

	It("reads the literal of the pin and writes the text back unchanged", [this]()
	{
		const FString Text = RaisedText(*this, Fixture->Path);
		TestTrue(*FString::Printf(TEXT("the text spells the literal (got: %s)"), *Text), Text.Contains(TEXT(":`Gain` 0.5")));
		if (WriteOk(*this, Fixture->Path, Text))
		{
			const UEdGraphPin* Pin = GainPin();
			TestTrue(TEXT("the pin keeps the literal"), Pin != nullptr && FCString::Atod(*Pin->GetDefaultAsString()) == 0.5);
			TestEqual(TEXT("a second read gives the same text"), RaisedText(*this, Fixture->Path), Text);
		}
	});

	It("writes a new literal into the pin", [this]()
	{
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(":`Gain` 0.5"), TEXT(":`Gain` 0.25"), ESearchCase::CaseSensitive);
		if (TestTrue(TEXT("the text has the new literal"), Text.Contains(TEXT(":`Gain` 0.25"))) && WriteOk(*this, Fixture->Path, Text))
		{
			const UEdGraphPin* Pin = GainPin();
			TestTrue(*FString::Printf(TEXT("the pin has the new literal (got: %s)"), Pin != nullptr ? *Pin->GetDefaultAsString() : TEXT("<no pin>")),
				Pin != nullptr && FCString::Atod(*Pin->GetDefaultAsString()) == 0.25);
		}
	});

	It("writes a literal into a pin that a property of the same text shows", [this]()
	{
		UAnimGraphNode_DslTestPinOnly* Node = Cast<UAnimGraphNode_DslTestPinOnly>(AnimBlueprintDslTestKit::FindAnimNode(Fixture->Asset, TEXT("P")));
		if (!TestNotNull(TEXT("the node"), Node))
		{
			return;
		}
		Node->Node.bUseGain = false;
		Node->ReconstructNode();
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(":`bUseGain` false"), TEXT(":`bUseGain` true :`Gain` 0.25"), ESearchCase::CaseSensitive);
		if (TestTrue(*FString::Printf(TEXT("the text shows the pin and gives it a literal (got: %s)"), *Text), Text.Contains(TEXT(":`Gain` 0.25")))
			&& WriteOk(*this, Fixture->Path, Text))
		{
			const UEdGraphPin* Pin = GainPin();
			TestTrue(*FString::Printf(TEXT("the pin is shown with the literal (got: %s)"), Pin != nullptr ? *Pin->GetDefaultAsString() : TEXT("<no pin>")),
				Pin != nullptr && !Pin->bHidden && FCString::Atod(*Pin->GetDefaultAsString()) == 0.25);
		}
	});

	It("reads and writes the literal of a pin whose transient property the details panel edits", [this]()
	{
		UAnimGraphNode_Base* Node = AnimBlueprintDslTestKit::FindAnimNode(Fixture->Asset, TEXT("P"));
		UEdGraphPin* Pin = Node != nullptr ? Node->FindPin(TEXT("Weight"), EGPD_Input) : nullptr;
		if (!TestNotNull(TEXT("the node shows the Weight pin"), Pin))
		{
			return;
		}
		GetDefault<UEdGraphSchema_K2>()->TrySetDefaultValue(*Pin, TEXT("0.75"));
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		FString Text = RaisedText(*this, Fixture->Path);
		TestTrue(*FString::Printf(TEXT("the text spells the literal (got: %s)"), *Text), Text.Contains(TEXT(":`Weight` 0.75")));
		Text.ReplaceInline(TEXT(":`Weight` 0.75"), TEXT(":`Weight` 0.25"), ESearchCase::CaseSensitive);
		if (TestTrue(TEXT("the text has the new literal"), Text.Contains(TEXT(":`Weight` 0.25"))) && WriteOk(*this, Fixture->Path, Text))
		{
			Node = AnimBlueprintDslTestKit::FindAnimNode(Fixture->Asset, TEXT("P"));
			Pin = Node != nullptr ? Node->FindPin(TEXT("Weight"), EGPD_Input) : nullptr;
			TestTrue(*FString::Printf(TEXT("the pin has the new literal (got: %s)"), Pin != nullptr ? *Pin->GetDefaultAsString() : TEXT("<no pin>")),
				Pin != nullptr && FCString::Atod(*Pin->GetDefaultAsString()) == 0.25);
			TestEqual(TEXT("a second read gives the same text"), RaisedText(*this, Fixture->Path), Text);
		}
		Text.ReplaceInline(TEXT(" :`Weight` 0.25"), TEXT(""), ESearchCase::CaseSensitive);
		if (TestFalse(TEXT("the text leaves the literal out"), Text.Contains(TEXT(":`Weight`"))) && WriteOk(*this, Fixture->Path, Text))
		{
			Node = AnimBlueprintDslTestKit::FindAnimNode(Fixture->Asset, TEXT("P"));
			Pin = Node != nullptr ? Node->FindPin(TEXT("Weight"), EGPD_Input) : nullptr;
			TestTrue(*FString::Printf(TEXT("the pin is back at its default (got: %s)"), Pin != nullptr ? *Pin->GetDefaultAsString() : TEXT("<no pin>")),
				Pin != nullptr && Pin->DoesDefaultValueMatchAutogenerated());
		}
	});

	It("puts the pin back to its default when the text leaves it out", [this]()
	{
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(" :`Gain` 0.5"), TEXT(""), ESearchCase::CaseSensitive);
		if (TestFalse(TEXT("the text leaves the literal out"), Text.Contains(TEXT(":`Gain`"))) && WriteOk(*this, Fixture->Path, Text))
		{
			const UEdGraphPin* Pin = GainPin();
			TestTrue(*FString::Printf(TEXT("the pin is back at its default (got: %s)"), Pin != nullptr ? *Pin->GetDefaultAsString() : TEXT("<no pin>")),
				Pin != nullptr && Pin->DoesDefaultValueMatchAutogenerated());
		}
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
