// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimBlueprintDslTestKit.h"

#include "Misc/AutomationTest.h"

// The elements of an array property show as pins named <Property>_<Index> (BlendTime_0 of a blend list, ConstraintWeights_0 of a
// constraint). The pin's default is the value: Read spells it in the array, and Write puts the array's values into the pins.
namespace AnimBlueprintArrayPinLiteralTestScope
{
	using namespace AnimBlueprintDslTestKit;

	constexpr EAutomationTestFlags SpecFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	FString BlendListDoc(const TCHAR* Arguments)
	{
		return FString::Printf(TEXT(
			"(animgraph `AnimGraph`\n"
			"\t(bind A (`IdentityPose`))\n"
			"\t(bind B (`IdentityPose`))\n"
			"\t(bind Blend (`BlendListByBool` :`BlendPose_0` A :`BlendPose_1` B%s))\n"
			"\t(bind Root_0 (`Root` :`Result` Blend)))\n"), Arguments);
	}
}

BEGIN_DEFINE_SPEC(FAnimBlueprintArrayPinLiteralSpec, "GraphDsl.AnimBlueprint.ArrayPinLiteral", AnimBlueprintArrayPinLiteralTestScope::SpecFlags)
	TUniquePtr<AnimBlueprintArrayPinLiteralTestScope::FAnimBlueprintFixture> Fixture;
END_DEFINE_SPEC(FAnimBlueprintArrayPinLiteralSpec)

void FAnimBlueprintArrayPinLiteralSpec::Define()
{
	using namespace AnimBlueprintArrayPinLiteralTestScope;

	AfterEach([this]()
	{
		Fixture.Reset();
	});

	It("reads the literal on the pin of an array element", [this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintArrayPinLiteralTest")));
		if (!WriteOk(*this, Fixture->Path, BlendListDoc(TEXT(""))))
		{
			return;
		}
		UAnimGraphNode_Base* Blend = FindAnimNode(Fixture->Asset, TEXT("Blend"));
		UEdGraphPin* BlendTime = Blend ? Blend->FindPin(TEXT("BlendTime_1"), EGPD_Input) : nullptr;
		if (!TestNotNull(TEXT("the pin of the second blend time"), BlendTime))
		{
			return;
		}
		BlendTime->DefaultValue = TEXT("0.35");
		TestTrue(TEXT("the text spells the literal"), RaisedText(*this, Fixture->Path).Contains(TEXT("0.35")));
	});

	It("writes the values of an array into the pins of its elements", [this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintArrayPinLiteralTest")));
		if (!WriteOk(*this, Fixture->Path, BlendListDoc(TEXT(" :`BlendTime` [0.4 0.45]"))))
		{
			return;
		}
		UAnimGraphNode_Base* Blend = FindAnimNode(Fixture->Asset, TEXT("Blend"));
		for (const TCHAR* Pin : { TEXT("BlendTime_0"), TEXT("BlendTime_1") })
		{
			const UEdGraphPin* BlendTime = Blend ? Blend->FindPin(Pin, EGPD_Input) : nullptr;
			if (TestNotNull(*FString::Printf(TEXT("the pin %s"), Pin), BlendTime))
			{
				TestEqual(*FString::Printf(TEXT("the value of %s"), Pin), FCString::Atof(*BlendTime->GetDefaultAsString()),
					FCString::Strcmp(Pin, TEXT("BlendTime_0")) == 0 ? 0.4f : 0.45f, 1.e-4f);
			}
		}
		const FString Text = RaisedText(*this, Fixture->Path);
		TestTrue(*FString::Printf(TEXT("the text spells the value of each pin (got: %s)"), *Text), Text.Contains(TEXT("[0.4 0.45]")));
	});

	It("gives a wired element pin the value of the array when the text no longer feeds it", [this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintArrayPinLiteralTest")));
		if (!WriteOk(*this, Fixture->Path, BlendListDoc(TEXT(" :`BlendTime_1` (* (`self.Speed`) 0.1)")))
			|| !WriteOk(*this, Fixture->Path, BlendListDoc(TEXT(" :`BlendTime` [0.4 0.45]"))))
		{
			return;
		}
		UAnimGraphNode_Base* Blend = FindAnimNode(Fixture->Asset, TEXT("Blend"));
		const UEdGraphPin* BlendTime = Blend ? Blend->FindPin(TEXT("BlendTime_1"), EGPD_Input) : nullptr;
		if (TestNotNull(TEXT("the pin of the second blend time"), BlendTime))
		{
			TestTrue(TEXT("the pin is no longer wired"), BlendTime->LinkedTo.IsEmpty());
			TestEqual(TEXT("the value of BlendTime_1"), FCString::Atof(*BlendTime->GetDefaultAsString()), 0.45f, 1.e-4f);
		}
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
