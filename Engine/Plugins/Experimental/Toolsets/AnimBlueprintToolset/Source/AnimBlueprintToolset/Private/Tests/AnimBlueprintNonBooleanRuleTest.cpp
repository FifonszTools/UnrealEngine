// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimBlueprintDslTestKit.h"

#include "Misc/AutomationTest.h"

// UE-417390: a transition rule is a boolean. A write of a rule that is a number or a text is refused, and the asset stays as it was;
// before, the rule was stored as false with no error.
namespace AnimBlueprintNonBooleanRuleTestScope
{
	using namespace AnimBlueprintDslTestKit;

	constexpr EAutomationTestFlags SpecFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	// LocomotionDoc with the rule from Walk to Idle replaced by Rule.
	FString LocomotionWithBackRule(const TCHAR* Rule)
	{
		FString Doc(LocomotionDoc);
		const TCHAR* BackRule = TEXT("(rule (or (< (`self.Speed`) 1.0) (> (`self.Speed`) 600.0)))");
		Doc.ReplaceInline(BackRule, *FString::Printf(TEXT("(rule %s)"), Rule), ESearchCase::CaseSensitive);
		return Doc;
	}
}

BEGIN_DEFINE_SPEC(FAnimBlueprintNonBooleanRuleSpec, "GraphDsl.AnimBlueprint.NonBooleanRule", AnimBlueprintNonBooleanRuleTestScope::SpecFlags)
	TUniquePtr<AnimBlueprintNonBooleanRuleTestScope::FAnimBlueprintFixture> Fixture;
END_DEFINE_SPEC(FAnimBlueprintNonBooleanRuleSpec)

void FAnimBlueprintNonBooleanRuleSpec::Define()
{
	using namespace AnimBlueprintNonBooleanRuleTestScope;

	BeforeEach([this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintNonBooleanRuleTest")));
		WriteOk(*this, Fixture->Path, LocomotionDoc);
	});
	AfterEach([this]()
	{
		Fixture.Reset();
	});

	const TPair<const TCHAR*, const TCHAR*> Rules[] = { { TEXT("an integer"), TEXT("1") }, { TEXT("a fraction"), TEXT("3.5") }, { TEXT("a text"), TEXT("\"yes\"") }, { TEXT("an array"), TEXT("[1 2]") } };
	for (const TPair<const TCHAR*, const TCHAR*>& Case : Rules)
	{
		const TCHAR* Rule = Case.Value;
		It(FString::Printf(TEXT("refuses a rule that is %s and leaves the asset as it was"), Case.Key), [this, Rule]()
		{
			ExpectRefusedUnchanged(*this, Fixture->Path, LocomotionWithBackRule(Rule), Codes::MalformedForm, *FString::Printf(TEXT("the rule %s"), Rule));
		});
	}

	It("writes the rule false", [this]()
	{
		if (WriteOk(*this, Fixture->Path, LocomotionWithBackRule(TEXT("false"))))
		{
			TestTrue(TEXT("the text reads the rule back"), RaisedText(*this, Fixture->Path).Contains(TEXT("(rule false)")));
		}
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
