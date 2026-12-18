// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelInheritedNameTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/**
 * One name declared by two unrelated supers, with two different types.
 *
 * Both declarations carry a default, so neither obliges the implementing class to redeclare anything and
 * no <override> is involved anywhere. The types differ so that a model keeping only one of them says
 * which one it kept.
 *
 * Shape copied from the case found in verseDetailPanelTests: `adds_one(shape_base,
 * interface_data_composite)`, where both supers declare `Origin`. That compiles - see the
 * `manage qualifier on field name` finding - so this snippet is expected to compile too.
 */
const TCHAR* InheritedNameSnippet = TEXT(R"(
	dup_base<public> := class<concrete>:
	    Shared<public>:int = 1

	dup_contract<public> := interface:
	    Shared<public>:string = "from interface"

	dup_both<public> := class<concrete>(dup_base, dup_contract):
	    Own<public>:logic = true
)");

/**
 * Every field as `name:type@path`, sorted.
 *
 * Name, type and declaring path together, because the whole question here is whether two fields sharing
 * a name survive as two - and if only one does, which declaration it came from.
 */
FString DescribeFields(const FVerseCodeModelClass& Class)
{
	const TArray<TSharedRef<const FVerseCodeModelField>> Members = Class.GetFields(EVerseCodeModelFieldFilter::All);

	TArray<FString> Described;
	Described.Reserve(Members.Num());

	for (const TSharedRef<const FVerseCodeModelField>& Field : Members)
	{
		const TSharedPtr<const FVerseCodeModelValue> Value = Field->GetValue().Pin();

		Described.Add(FString::Printf(TEXT("%s:%s@%s"),
			*Field->GetName().ToString(),
			Value.IsValid() ? *Value->GetDeclaredType().ToDisplayText() : TEXT("<no value>"),
			*Field->GetVersePath()));
	}

	Described.Sort();
	return FString::Join(Described, TEXT("\n"));
}

FString DescribeField(const FString& ClassName, const TCHAR* FieldName, const TCHAR* TypeText)
{
	const UE::Core::FVersePath FieldPath = MakeChildVersePath(FTestScope::MakeTestVersePath(ClassName), FieldName);
	return FString::Printf(TEXT("%s:%s@%s"), FieldName, TypeText, *FieldPath);
}

} // namespace VerseCodeModelInheritedNameTestsPrivate

// -----------------------------------------------------------------------------------------------------
// The two supers in isolation. Passes today: this is here so that a failure of the test below cannot be
// blamed on the snippet meaning something other than what it looks like.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInheritedNameSupersTest, "System.VerseCodeModel.InheritedName.Supers", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInheritedNameSupersTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelInheritedNameTestsPrivate;

	const FTestScope Scope(InheritedNameSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("dup_base"));
	const TSharedPtr<FVerseCodeModelClass> Contract = Scope.FindSubjectClass(*this, TEXT("dup_contract"));
	if (!Base.IsValid() || !Contract.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("dup_base declares one int"), DescribeFields(*Base),
		DescribeField(TEXT("dup_base"), TEXT("Shared"), TEXT("int")));

	TestEqual(TEXT("dup_contract declares one string"), DescribeFields(*Contract),
		DescribeField(TEXT("dup_contract"), TEXT("Shared"), TEXT("string")));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class inheriting the same name from two unrelated supers has two members, and Verse allows it, so
// both reach the model. Keyed on the declaration an override chain bottoms out at rather than on the
// name, which is also how uLang's own archetype member index dedupes.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInheritedNameBothTest, "System.VerseCodeModel.InheritedName.BothInherited", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInheritedNameBothTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelInheritedNameTestsPrivate;

	const FTestScope Scope(InheritedNameSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("dup_both"));
	if (!Class.IsValid())
	{
		return false;
	}

	// Both Shared members, each keeping the type and the declaring class of its own declaration, beside
	// the class's own field. The failure message names whichever one survived.
	const FString Expected = FString::Join(TArray<FString>{
			DescribeField(TEXT("dup_both"), TEXT("Own"), TEXT("logic")),
			DescribeField(TEXT("dup_base"), TEXT("Shared"), TEXT("int")),
			DescribeField(TEXT("dup_contract"), TEXT("Shared"), TEXT("string"))
		}, TEXT("\n"));

	TestEqual(TEXT("Both inherited declarations survive"), DescribeFields(*Class), Expected);

	// Both are flagged, and the class's own field is not: the flag is about the name being shared, not
	// about being inherited.
	for (const TSharedRef<const FVerseCodeModelField>& Member : Class->GetFields(EVerseCodeModelFieldFilter::All))
	{
		const bool bExpectedAmbiguous = Member->GetName() == FName(TEXT("Shared"));

		TestEqual(
			*FString::Printf(TEXT("'%s' ambiguity"), *Member->GetVersePath()),
			Class->IsNameAmbiguous(Member->GetName()),
			bExpectedAmbiguous);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Nothing that writes a member by name will touch an ambiguous one: Verse refuses an unqualified
// reference to the name, and an archetype initializer - which is how a member is written - cannot carry
// the qualifier that would resolve it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInheritedNameReadOnlyTest, "System.VerseCodeModel.InheritedName.ReadOnly", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInheritedNameReadOnlyTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelInheritedNameTestsPrivate;

	const FTestScope Scope(InheritedNameSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("dup_both"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("Refuses to override it"), Class->RequestFieldOverride(TEXT("Shared")).IsValid());
	TestFalse(TEXT("Refuses to rename it"), Class->RenameField(TEXT("Shared"), TEXT("Renamed")).bOk);
	TestFalse(TEXT("Refuses to remove it"), Class->RemoveField(TEXT("Shared")).bOk);

	TestFalse(TEXT("And leaves nothing to save"), Class->IsModified());

	// The class's own field is untouched by any of this.
	TestTrue(TEXT("An unambiguous field is still editable"), Class->RenameField(TEXT("Own"), TEXT("Renamed")).bOk);

	return true;
}

#endif // WITH_AUTOMATION_TESTS
