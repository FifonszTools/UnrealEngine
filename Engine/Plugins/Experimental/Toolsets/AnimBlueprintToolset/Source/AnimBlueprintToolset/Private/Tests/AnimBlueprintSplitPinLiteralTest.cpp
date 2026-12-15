// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimBlueprintDslTestKit.h"

#include "AnimGraphNode_ApplyLimits.h"
#include "AnimGraphNode_ModifyBone.h"
#include "Misc/AutomationTest.h"

// The Read spells the literal of each sub-pin of a split pin by the sub-pin's name, also when a node property holds the split pin, and the
// compile makes the sub-pin values into the value of that pin. So a Write that leaves such a literal out puts the sub-pin back to its default.
// Before, the sub-pin kept its value and the next Read spelled it again.
// The split pin itself does not read, since its default is the value from before the split, and a Write that gives it a value is refused.
namespace AnimBlueprintSplitPinLiteralTestScope
{
	using namespace AnimBlueprintDslTestKit;

	constexpr EAutomationTestFlags SpecFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	// An Apply Limits node next to the Modify Bone node, with its two angular offsets shown as the pins AngularOffsets_0 and AngularOffsets_1.
	// The pin default of the second offset is (2.5, 2.5, 2.5).
	UEdGraphPin* AddApplyLimitsWithOffsets(UAnimBlueprint* Blueprint)
	{
		const UAnimGraphNode_Base* Root = FindAnimNode(Blueprint, TEXT("Root_0"));
		UEdGraph* AnimGraph = Root != nullptr ? Root->GetGraph() : nullptr;
		if (AnimGraph == nullptr)
		{
			return nullptr;
		}
		UAnimGraphNode_ApplyLimits* Limits = NewObject<UAnimGraphNode_ApplyLimits>(AnimGraph);
		AnimGraph->AddNode(Limits, false, false);
		Limits->CreateNewGuid();
		Limits->PostPlacedNewNode();
		Limits->Node.AngularOffsets = { FVector::ZeroVector, FVector::ZeroVector };
		Limits->AllocateDefaultPins();
		const int32 OffsetsIndex = Limits->ShowPinForProperties.IndexOfByPredicate([](const FOptionalPinFromProperty& Optional)
		{
			return Optional.PropertyName == GET_MEMBER_NAME_CHECKED(FAnimNode_ApplyLimits, AngularOffsets);
		});
		if (OffsetsIndex == INDEX_NONE)
		{
			return nullptr;
		}
		Limits->SetPinVisibility(true, OffsetsIndex);
		UEdGraphPin* Offset = Limits->FindPin(TEXT("AngularOffsets_1"), EGPD_Input);
		if (Offset != nullptr)
		{
			GetDefault<UEdGraphSchema_K2>()->TrySetDefaultValue(*Offset, TEXT("2.500000,2.500000,2.500000"));
		}
		return Offset;
	}
}

BEGIN_DEFINE_SPEC(FAnimBlueprintSplitPinLiteralSpec, "GraphDsl.AnimBlueprint.SplitPinLiteral", AnimBlueprintSplitPinLiteralTestScope::SpecFlags)
	TUniquePtr<AnimBlueprintSplitPinLiteralTestScope::FAnimBlueprintFixture> Fixture;
END_DEFINE_SPEC(FAnimBlueprintSplitPinLiteralSpec)

void FAnimBlueprintSplitPinLiteralSpec::Define()
{
	using namespace AnimBlueprintSplitPinLiteralTestScope;

	BeforeEach([this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintSplitPinLiteralTest")));
		WriteOk(*this, Fixture->Path, TEXT("(animgraph `AnimGraph`\n\t(bind A (`IdentityPose`))\n\t(bind Root_0 (`Root` :`Result` A)))\n"));
		// A Modify Bone node shows its Translation property as a pin; the editor's Split Struct Pin splits it, and the sub-pin X gets a literal.
		const UAnimGraphNode_Base* Root = FindAnimNode(Fixture->Asset, TEXT("Root_0"));
		UEdGraph* AnimGraph = Root != nullptr ? Root->GetGraph() : nullptr;
		if (!TestNotNull(TEXT("the AnimGraph"), AnimGraph))
		{
			return;
		}
		UAnimGraphNode_ModifyBone* Modify = NewObject<UAnimGraphNode_ModifyBone>(AnimGraph);
		AnimGraph->AddNode(Modify, false, false);
		Modify->CreateNewGuid();
		Modify->PostPlacedNewNode();
		Modify->AllocateDefaultPins();
		UEdGraphPin* Translation = Modify->FindPin(TEXT("Translation"), EGPD_Input);
		if (TestNotNull(TEXT("the Translation pin"), Translation))
		{
			GetDefault<UEdGraphSchema_K2>()->SplitPin(Translation, /*bNotify*/ true);
			UEdGraphPin* X = Modify->FindPin(TEXT("Translation_X"), EGPD_Input);
			if (TestNotNull(TEXT("the Translation_X sub-pin"), X))
			{
				GetDefault<UEdGraphSchema_K2>()->TrySetDefaultValue(*X, TEXT("5.0"));
			}
		}
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
	});
	AfterEach([this]()
	{
		Fixture.Reset();
	});

	It("writes the text of a split property pin back unchanged", [this]()
	{
		const FString Text = RaisedText(*this, Fixture->Path);
		TestTrue(*FString::Printf(TEXT("the text spells the sub-pin (got: %s)"), *Text), Text.Contains(TEXT(":`Translation_X` 5.0")));
		// With no session to diff against, the write rebuilds the entry instead of skipping it as unchanged.
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		if (WriteOk(*this, Fixture->Path, Text))
		{
			TestEqual(TEXT("a second read gives the same text"), RaisedText(*this, Fixture->Path), Text);
		}
	});

	It("puts the sub-pin of a split property pin back to its default when the text leaves it out", [this]()
	{
		FString Text = RaisedText(*this, Fixture->Path);
		Text.ReplaceInline(TEXT(" :`Translation_X` 5.0"), TEXT(""), ESearchCase::CaseSensitive);
		if (TestFalse(TEXT("the text leaves the sub-pin out"), Text.Contains(TEXT("Translation_X"))) && WriteOk(*this, Fixture->Path, Text))
		{
			const FString Second = RaisedText(*this, Fixture->Path);
			TestFalse(*FString::Printf(TEXT("a second read does not spell it (got: %s)"), *Second), Second.Contains(TEXT("Translation_X")));
		}
	});

	It("puts a left-out sub-pin of a split Scale pin back to the default of its type, as the editor's Reset to Default does", [this]()
	{
		// Scale starts at (1, 1, 1), so each sub-pin starts at 1.0, but the default of a sub-pin is the default of its type, 0.0.
		UAnimGraphNode_Base* Modify = FindAnimNode(Fixture->Asset, TEXT("ModifyBone_0"));
		UEdGraphPin* Scale = Modify != nullptr ? Modify->FindPin(TEXT("Scale"), EGPD_Input) : nullptr;
		if (!TestNotNull(TEXT("the Scale pin"), Scale))
		{
			return;
		}
		GetDefault<UEdGraphSchema_K2>()->SplitPin(Scale, /*bNotify*/ true);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		FString Text = RaisedText(*this, Fixture->Path);
		TestTrue(*FString::Printf(TEXT("the text spells the sub-pins at 1.0 (got: %s)"), *Text), Text.Contains(TEXT(":`Scale_X` 1.0")));
		for (const TCHAR* Axis : { TEXT(" :`Scale_X` 1.0"), TEXT(" :`Scale_Y` 1.0"), TEXT(" :`Scale_Z` 1.0") })
		{
			Text.ReplaceInline(Axis, TEXT(""), ESearchCase::CaseSensitive);
		}
		if (WriteOk(*this, Fixture->Path, Text))
		{
			const UAnimGraphNode_Base* Written = FindAnimNode(Fixture->Asset, TEXT("ModifyBone_0"));
			const UEdGraphPin* X = Written != nullptr ? Written->FindPin(TEXT("Scale_X"), EGPD_Input) : nullptr;
			TestTrue(TEXT("the sub-pin is at the default of its type"), X != nullptr && X->DoesDefaultValueMatchAutogenerated());
			TestFalse(TEXT("a second read does not spell it"), RaisedText(*this, Fixture->Path).Contains(TEXT("Scale_X")));
		}
	});

	// A split pin keeps the default it had before the split, but the compile takes only the sub-pins, so the property must not read as well.
	It("spells a split property pin by its sub-pins only", [this]()
	{
		UAnimGraphNode_Base* Modify = FindAnimNode(Fixture->Asset, TEXT("ModifyBone_0"));
		UEdGraphPin* Scale = Modify != nullptr ? Modify->FindPin(TEXT("Scale"), EGPD_Input) : nullptr;
		if (!TestNotNull(TEXT("the Scale pin"), Scale))
		{
			return;
		}
		const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
		Schema->TrySetDefaultValue(*Scale, TEXT("2.000000,2.000000,2.000000"));
		Schema->SplitPin(Scale, /*bNotify*/ true);
		UEdGraphPin* X = Modify->FindPin(TEXT("Scale_X"), EGPD_Input);
		if (!TestNotNull(TEXT("the Scale_X sub-pin"), X))
		{
			return;
		}
		Schema->TrySetDefaultValue(*X, TEXT("3.0"));
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const FString Text = RaisedText(*this, Fixture->Path);
		TestFalse(*FString::Printf(TEXT("the text does not spell the split property (got: %s)"), *Text), Text.Contains(TEXT(":`Scale` ")));
		TestTrue(*FString::Printf(TEXT("the text spells the sub-pin (got: %s)"), *Text), Text.Contains(TEXT(":`Scale_X` 3.0")));
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		if (WriteOk(*this, Fixture->Path, Text))
		{
			TestEqual(TEXT("a second read gives the same text"), RaisedText(*this, Fixture->Path), Text);
		}
	});

	// The compile takes the sub-pins, so a value written to the property of a split pin would not run.
	It("refuses a value for the property of a split pin", [this]()
	{
		UAnimGraphNode_Base* Modify = FindAnimNode(Fixture->Asset, TEXT("ModifyBone_0"));
		UEdGraphPin* Scale = Modify != nullptr ? Modify->FindPin(TEXT("Scale"), EGPD_Input) : nullptr;
		if (!TestNotNull(TEXT("the Scale pin"), Scale))
		{
			return;
		}
		GetDefault<UEdGraphSchema_K2>()->TrySetDefaultValue(*Scale, TEXT("2.000000,2.000000,2.000000"));
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const FString Unsplit = RaisedText(*this, Fixture->Path);
		if (!TestTrue(*FString::Printf(TEXT("the text spells Scale (got: %s)"), *Unsplit), Unsplit.Contains(TEXT(":`Scale` "))))
		{
			return;
		}
		GetDefault<UEdGraphSchema_K2>()->SplitPin(Scale, /*bNotify*/ true);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const FString Before = RaisedText(*this, Fixture->Path);
		const TValueOrError<FGraphDslResult, FGraphDslError> Write = FGraphDslService::Get().Write(Domain(), Fixture->Path, Unsplit, FString());
		if (ExpectCode(*this, Write, UE::GraphDsl::ErrorCodes::PinValueRejected, TEXT("a write of the split Scale property")))
		{
			TestTrue(*FString::Printf(TEXT("the error names the split pin (got: %s)"), *ErrorText(Write)), ErrorText(Write).Contains(TEXT(":`Scale` of 'ModifyBone_0' is a split pin")));
		}
		TestEqual(TEXT("the refused write leaves the asset text unchanged"), RaisedText(*this, Fixture->Path), Before);
	});

	// The node's struct keeps the value an array element had before its pin was split, but the compile takes the sub-pins.
	It("spells a split element pin of an array by its sub-pins only", [this]()
	{
		UEdGraphPin* Offset = AddApplyLimitsWithOffsets(Fixture->Asset);
		if (!TestNotNull(TEXT("the AngularOffsets_1 pin"), Offset))
		{
			return;
		}
		UEdGraphNode* Limits = Offset->GetOwningNode();
		const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
		Schema->SplitPin(Offset, /*bNotify*/ true);
		for (const TPair<const TCHAR*, const TCHAR*>& Axis : { TPair<const TCHAR*, const TCHAR*>(TEXT("AngularOffsets_1_X"), TEXT("3.0")),
			TPair<const TCHAR*, const TCHAR*>(TEXT("AngularOffsets_1_Y"), TEXT("4.0")), TPair<const TCHAR*, const TCHAR*>(TEXT("AngularOffsets_1_Z"), TEXT("6.0")) })
		{
			UEdGraphPin* SubPin = Limits->FindPin(Axis.Key, EGPD_Input);
			if (!TestNotNull(*FString::Printf(TEXT("the sub-pin %s"), Axis.Key), SubPin))
			{
				return;
			}
			Schema->TrySetDefaultValue(*SubPin, Axis.Value);
		}
		// A compile copies the default that the split pin kept into the node's struct.
		CastChecked<UAnimGraphNode_ApplyLimits>(Limits)->Node.AngularOffsets[1] = FVector(2.5);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const FString Text = RaisedText(*this, Fixture->Path);
		TestFalse(*FString::Printf(TEXT("the text does not spell the value from before the split (got: %s)"), *Text), Text.Contains(TEXT("2.5")));
		TestTrue(*FString::Printf(TEXT("the text spells the sub-pin (got: %s)"), *Text), Text.Contains(TEXT(":`AngularOffsets_1_Z` 6.0")));
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		if (WriteOk(*this, Fixture->Path, Text))
		{
			TestEqual(TEXT("a second read gives the same text"), RaisedText(*this, Fixture->Path), Text);
		}
	});

	// The compile takes the sub-pins, so a value that the array gives to a split element would not run.
	It("refuses a value of an array for its split element pin", [this]()
	{
		UEdGraphPin* Offset = AddApplyLimitsWithOffsets(Fixture->Asset);
		if (!TestNotNull(TEXT("the AngularOffsets_1 pin"), Offset))
		{
			return;
		}
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const FString Unsplit = RaisedText(*this, Fixture->Path);
		if (!TestTrue(*FString::Printf(TEXT("the text spells the offset (got: %s)"), *Unsplit), Unsplit.Contains(TEXT("2.5"))))
		{
			return;
		}
		GetDefault<UEdGraphSchema_K2>()->SplitPin(Offset, /*bNotify*/ true);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const FString Before = RaisedText(*this, Fixture->Path);
		const TValueOrError<FGraphDslResult, FGraphDslError> Write = FGraphDslService::Get().Write(Domain(), Fixture->Path, Unsplit, FString());
		if (ExpectCode(*this, Write, UE::GraphDsl::ErrorCodes::PinValueRejected, TEXT("a write of the split offset in the array")))
		{
			TestTrue(*FString::Printf(TEXT("the error names the split pin (got: %s)"), *ErrorText(Write)), ErrorText(Write).Contains(TEXT("AngularOffsets_1")));
		}
		TestEqual(TEXT("the refused write leaves the asset text unchanged"), RaisedText(*this, Fixture->Path), Before);
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
