// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelOptionValueTestsPrivate
{

const TCHAR* OptionSnippet = TEXT(R"(
	opt_item<public> := class<concrete>:
	    N<public>:int = 1

	opt_holder<public> := class<concrete>:
	    M<public>:?int = option{3}

	opt_subject<public> := class:
	    Set<public>:?int = option{5}
	    Unset<public>:?int = false
	    Nested<public>:??int = option{option{1}}
	    NestedUnset<public>:??int = option{false}
	    Many<public>:[]?int = array{option{1}, false}
	    var Mutable<public>:?int = false
	    Item<public>:?opt_item = option{opt_item{N := 2}}
	    Missing<public>:?int
	    Word<public>:?string = option{"x"}
	    Holder<public>:opt_holder = opt_holder{M := false}
	    Plain<public>:opt_holder = opt_holder{}
)");

TSharedPtr<FVerseCodeModelOptionValue> GetOption(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(FieldName).Pin();
	return Field.IsValid() ? CastNode<FVerseCodeModelOptionValue>(Field->GetMutableValue().Pin()) : nullptr;
}

TSharedPtr<FVerseCodeModelOptionValue> GetMemberOption(const FVerseCodeModelClass& Class, const TCHAR* FieldName, const TCHAR* MemberName)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(FieldName).Pin();
	const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = Field.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Field->GetMutableValue().Pin()) : nullptr;
	return Archetype.IsValid() ? CastNode<FVerseCodeModelOptionValue>(Archetype->GetMutableElementValueByName(MemberName).Pin()) : nullptr;
}

int64 GetHeldInt(const FVerseCodeModelOptionValue& Option)
{
	const TSharedPtr<const FVerseCodeModelIntValue> Int = CastNode<FVerseCodeModelIntValue>(Option.GetHeldValue().Pin());
	return Int.IsValid() ? Int->GetValue() : INDEX_NONE;
}

} // namespace VerseCodeModelOptionValueTestsPrivate

// -----------------------------------------------------------------------------------------------------
// `option{x}` reads as a set option holding x, `false` as an unset one, at any depth: in an array, in an
// archetype member, in another option, on a var field, and for a field that writes no initializer.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOptionReadTest, "System.VerseCodeModel.Option.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOptionReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelOptionValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(OptionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("opt_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const FVerseCodeModelType OptionOfInt = FVerseCodeModelType::OptionOf(FVerseCodeModelType::Int());

	if (const TSharedPtr<FVerseCodeModelOptionValue> Set = GetOption(*Class, TEXT("Set")); TestNotNull(TEXT("Set is an option"), Set.Get()))
	{
		TestTrue(TEXT("Set is set"), Set->IsSet());
		TestEqual(TEXT("Holding 5"), GetHeldInt(*Set), int64(5));
		TestTrue(TEXT("Declared as ?int"), Set->GetDeclaredType() == OptionOfInt);
		TestTrue(TEXT("The held value is declared as the value type"), Set->GetHeldValue().Pin()->GetDeclaredType() == FVerseCodeModelType::Int());
		TestTrue(TEXT("The default value is an int"), Set->GetDefaultValue().IsA<FVerseCodeModelIntValue>());
		TestEqual(TEXT("One element"), Set->GetElementNum(), 1);
		TestEqual(TEXT("Named Value"), Set->GetElementName(0), FName(TEXT("Value")));
		TestEqual(TEXT("Found by its name"), Set->GetElementIndex(TEXT("Value")), 0);
		TestEqual(TEXT("Displayed as Verse spells it"), Set->ToDisplayString(), FString(TEXT("option{5}")));
		TestFalse(TEXT("Not modified"), Set->IsModified());
		TestTrue(TEXT("Writable"), Set->CanInstantiate());

		const TOptional<FVerseCodeModelNodePath> HeldPath = Set->GetHeldValue().Pin()->GetNodePath();
		TestTrue(TEXT("The held value is reached as Set.Value"), HeldPath.IsSet() && HeldPath->ToString() == TEXT("Set.Value"));
		if (HeldPath.IsSet())
		{
			TestTrue(TEXT("And the path resolves back to it"), Class->FindDescendant(*HeldPath) == Set->GetHeldValue().Pin().Get());
		}
	}

	if (const TSharedPtr<FVerseCodeModelOptionValue> Unset = GetOption(*Class, TEXT("Unset")); TestNotNull(TEXT("Unset is an option"), Unset.Get()))
	{
		TestFalse(TEXT("Unset is unset"), Unset->IsSet());
		TestFalse(TEXT("Holding nothing"), Unset->GetHeldValue().IsValid());
		TestEqual(TEXT("No element"), Unset->GetElementNum(), 0);
		TestEqual(TEXT("No element named Value"), Unset->GetElementIndex(TEXT("Value")), int32(INDEX_NONE));
		TestEqual(TEXT("Displayed as false"), Unset->ToDisplayString(), FString(TEXT("false")));
	}

	if (const TSharedPtr<FVerseCodeModelOptionValue> Nested = GetOption(*Class, TEXT("Nested")); TestNotNull(TEXT("Nested is an option"), Nested.Get()))
	{
		const TSharedPtr<const FVerseCodeModelOptionValue> Inner = CastNode<FVerseCodeModelOptionValue>(Nested->GetHeldValue().Pin());
		TestTrue(TEXT("Nested holds an option"), Inner.IsValid() && Inner->IsSet() && GetHeldInt(*Inner) == 1);
		TestTrue(TEXT("Declared as ?int inside"), Inner.IsValid() && Inner->GetDeclaredType() == OptionOfInt);
		TestEqual(TEXT("Displayed nested"), Nested->ToDisplayString(), FString(TEXT("option{option{1}}")));
	}

	if (const TSharedPtr<FVerseCodeModelOptionValue> NestedUnset = GetOption(*Class, TEXT("NestedUnset")); TestNotNull(TEXT("NestedUnset is an option"), NestedUnset.Get()))
	{
		const TSharedPtr<const FVerseCodeModelOptionValue> Inner = CastNode<FVerseCodeModelOptionValue>(NestedUnset->GetHeldValue().Pin());
		TestTrue(TEXT("NestedUnset holds an unset option"), Inner.IsValid() && !Inner->IsSet());
	}

	if (const TSharedPtr<const FVerseCodeModelField> Many = Class->GetField(TEXT("Many")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelArrayValue> Array = CastNode<FVerseCodeModelArrayValue>(Many->GetValue().Pin());
		if (TestNotNull(TEXT("Many is an array"), Array.Get()) && TestEqual(TEXT("Of two"), Array->GetElementNum(), 2))
		{
			const TSharedPtr<const FVerseCodeModelOptionValue> First = CastNode<FVerseCodeModelOptionValue>(Array->GetElementValue(0).Pin());
			const TSharedPtr<const FVerseCodeModelOptionValue> Second = CastNode<FVerseCodeModelOptionValue>(Array->GetElementValue(1).Pin());
			TestTrue(TEXT("The first element is set"), First.IsValid() && First->IsSet() && GetHeldInt(*First) == 1);
			TestTrue(TEXT("The second is unset"), Second.IsValid() && !Second->IsSet());
			TestTrue(TEXT("The default element is an unset option"), Array->GetDefaultElement().IsA<FVerseCodeModelOptionValue>());
			TestTrue(TEXT("The array is writable"), Array->CanInstantiate());
		}
	}

	if (const TSharedPtr<FVerseCodeModelOptionValue> Mutable = GetOption(*Class, TEXT("Mutable")); TestNotNull(TEXT("A var field holds an option"), Mutable.Get()))
	{
		TestFalse(TEXT("Unset"), Mutable->IsSet());
		TestTrue(TEXT("Declared as the value type, not the pointer"), Mutable->GetDeclaredType() == OptionOfInt);
	}

	if (const TSharedPtr<FVerseCodeModelOptionValue> Item = GetOption(*Class, TEXT("Item")); TestNotNull(TEXT("Item is an option"), Item.Get()))
	{
		const TSharedPtr<const FVerseCodeModelArchetypeValue> Archetype = CastNode<FVerseCodeModelArchetypeValue>(Item->GetHeldValue().Pin());
		TestTrue(TEXT("Holding an archetype"), Archetype.IsValid() && Archetype->GetTypeVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("opt_item")));
		TestTrue(TEXT("The default value is an archetype of the class"), Item->GetDefaultValue().IsA<FVerseCodeModelArchetypeValue>());
	}

	if (const TSharedPtr<const FVerseCodeModelField> Missing = Class->GetField(TEXT("Missing")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelOptionValue> Option = CastNode<FVerseCodeModelOptionValue>(Missing->GetValue().Pin());
		TestTrue(TEXT("A field with no initializer holds an unset option"), Option.IsValid() && !Option->IsSet());
		TestTrue(TEXT("And still writes none"), Missing->GetInitializer() == EVerseCodeModelFieldInitializer::Missing);
	}

	if (const TSharedPtr<FVerseCodeModelOptionValue> Word = GetOption(*Class, TEXT("Word")); TestNotNull(TEXT("Word is an option"), Word.Get()))
	{
		const TSharedPtr<const FVerseCodeModelStringValue> String = CastNode<FVerseCodeModelStringValue>(Word->GetHeldValue().Pin());
		TestTrue(TEXT("Holding a string"), String.IsValid() && String->GetValue() == TEXT("x"));
	}

	const TSharedPtr<FVerseCodeModelOptionValue> HolderMember = GetMemberOption(*Class, TEXT("Holder"), TEXT("M"));
	TestTrue(TEXT("An archetype member written false is an unset option"), HolderMember.IsValid() && !HolderMember->IsSet());

	const TSharedPtr<FVerseCodeModelOptionValue> PlainMember = GetMemberOption(*Class, TEXT("Plain"), TEXT("M"));
	TestTrue(TEXT("An archetype member left to its default is the default's option"), PlainMember.IsValid() && PlainMember->IsSet() && GetHeldInt(*PlainMember) == 3);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Set, Unset and an edit of the held value, as the nodes show them before any save.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOptionEditTest, "System.VerseCodeModel.Option.Edit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOptionEditTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelOptionValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(OptionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("opt_subject"));
	const TSharedPtr<FVerseCodeModelOptionValue> Set = Class.IsValid() ? GetOption(*Class, TEXT("Set")) : nullptr;
	const TSharedPtr<FVerseCodeModelOptionValue> Unset = Class.IsValid() ? GetOption(*Class, TEXT("Unset")) : nullptr;
	if (!TestNotNull(TEXT("Set"), Set.Get()) || !TestNotNull(TEXT("Unset"), Unset.Get()))
	{
		return false;
	}

	// Setting a set option changes nothing and hands back what it holds.
	const TSharedPtr<FVerseCodeModelValue> AlreadyHeld = Set->Set().Pin();
	TestTrue(TEXT("Set on a set option hands back its value"), AlreadyHeld.IsValid() && AlreadyHeld == Set->GetMutableHeldValue().Pin());
	TestFalse(TEXT("And is no edit"), Set->IsModified());
	TestTrue(TEXT("Unset on an unset option is accepted"), Unset->Unset().bOk);
	TestFalse(TEXT("And is no edit either"), Unset->IsModified());

	// The held value is edited through its own mutators.
	TestTrue(TEXT("The held int is set"), CastNode<FVerseCodeModelIntValue>(Set->GetMutableHeldValue().Pin())->SetValue(7).bOk);
	TestTrue(TEXT("Which modifies the option"), Set->IsModified());
	TestEqual(TEXT("Holding 7"), GetHeldInt(*Set), int64(7));
	TestTrue(TEXT("Edited back"), CastNode<FVerseCodeModelIntValue>(Set->GetMutableHeldValue().Pin())->SetValue(5).bOk);
	TestFalse(TEXT("Not modified once it holds what the source does"), Set->IsModified());

	// Unset lets go of the value it held.
	const TSharedPtr<FVerseCodeModelValue> Released = Set->GetMutableHeldValue().Pin();
	TestTrue(TEXT("Unset"), Set->Unset().bOk);
	TestFalse(TEXT("Not set"), Set->IsSet());
	TestTrue(TEXT("The value let go of is detached"), Released->GetParentNode() == nullptr);
	TestTrue(TEXT("Modified"), Set->IsModified());
	TestTrue(TEXT("The original remembers what the source holds"), Set->GetOriginal().IsValid() && Set->GetOriginal()->ToDisplayString() == TEXT("option{5}"));

	// Set makes a value from the default.
	const TSharedPtr<FVerseCodeModelValue> Added = Unset->Set().Pin();
	TestTrue(TEXT("Set holds a value"), Added.IsValid() && Unset->IsSet());
	TestTrue(TEXT("A copy of the default"), Added.IsValid() && Added->IsA<FVerseCodeModelIntValue>() && GetHeldInt(*Unset) == 0);
	TestTrue(TEXT("Held as its child"), Added.IsValid() && Added->GetParentNode() == Unset.Get());
	TestTrue(TEXT("Declared as the value type"), Added.IsValid() && Added->GetDeclaredType() == FVerseCodeModelType::Int());
	TestTrue(TEXT("Setting an unset option is an edit"), Unset->IsModified());
	TestTrue(TEXT("Unset again"), Unset->Unset().bOk);
	TestFalse(TEXT("Not modified once unset again, as the source is"), Unset->IsModified());

	// Equality is by content.
	TestTrue(TEXT("Two unset options are equal"), Set->Equals(*Unset));
	TestFalse(TEXT("A set and an unset option differ"), Set->Equals(*GetOption(*Class, TEXT("Nested"))));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Every edit all the way round: regenerated, compiled, read back into the same nodes with the edited values.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOptionRoundTripTest, "System.VerseCodeModel.Option.RoundTrip", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOptionRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelOptionValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(OptionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("opt_subject"));
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("opt_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelOptionValue> Set = GetOption(*Class, TEXT("Set"));
	const TSharedPtr<FVerseCodeModelOptionValue> Unset = GetOption(*Class, TEXT("Unset"));
	const TSharedPtr<FVerseCodeModelOptionValue> Nested = GetOption(*Class, TEXT("Nested"));
	const TSharedPtr<FVerseCodeModelOptionValue> Mutable = GetOption(*Class, TEXT("Mutable"));
	const TSharedPtr<FVerseCodeModelOptionValue> Item = GetOption(*Class, TEXT("Item"));
	const TSharedPtr<FVerseCodeModelOptionValue> Missing = GetOption(*Class, TEXT("Missing"));
	const TSharedPtr<FVerseCodeModelOptionValue> HolderMember = GetMemberOption(*Class, TEXT("Holder"), TEXT("M"));
	const TSharedPtr<FVerseCodeModelField> ManyField = Class->GetMutableField(TEXT("Many")).Pin();
	const TSharedPtr<FVerseCodeModelArrayValue> Many = ManyField.IsValid() ? CastNode<FVerseCodeModelArrayValue>(ManyField->GetMutableValue().Pin()) : nullptr;
	if (!Set || !Unset || !Nested || !Mutable || !Item || !Missing || !HolderMember || !Many)
	{
		AddError(TEXT("A field of the snippet is missing or of another kind."));
		return false;
	}

	// A held value the source spells, patched in place.
	CastNode<FVerseCodeModelIntValue>(Set->GetMutableHeldValue().Pin())->SetValue(7);
	// false to option{...}, then the new value edited.
	CastNode<FVerseCodeModelIntValue>(Unset->Set().Pin())->SetValue(3);
	// The inner option of option{option{1}} unset.
	CastNode<FVerseCodeModelOptionValue>(Nested->GetMutableHeldValue().Pin())->Unset();
	// A var field.
	CastNode<FVerseCodeModelIntValue>(Mutable->Set().Pin())->SetValue(9);
	// option{archetype} to false.
	Item->Unset();
	// A field with no initializer is given one.
	CastNode<FVerseCodeModelIntValue>(Missing->Set().Pin())->SetValue(11);
	// An archetype member.
	CastNode<FVerseCodeModelIntValue>(HolderMember->Set().Pin())->SetValue(4);
	// Array elements: the first unset, a new one set.
	CastNode<FVerseCodeModelOptionValue>(Many->GetMutableElementValue(0).Pin())->Unset();
	const TSharedPtr<FVerseCodeModelOptionValue> AddedElement = CastNode<FVerseCodeModelOptionValue>(Many->AddElement().Pin());
	if (TestNotNull(TEXT("An option element is added"), AddedElement.Get()))
	{
		CastNode<FVerseCodeModelIntValue>(AddedElement->Set().Pin())->SetValue(6);
	}

	TestEqual(TEXT("The value exports as Verse"), StripWhitespace(Unset->ExportVerseText().Get(FString())), FString(TEXT("option{3}")));

	FString Source;
	if (!Scope.RegenerateSource(*this, TEXT("opt_subject"), Source))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(Source);
	TestTrue(*FString::Printf(TEXT("The held value is patched: %s"), *Source), Stripped.Contains(TEXT("Set<public>:?int=option{7}")));
	TestTrue(TEXT("false becomes option{...}"), Stripped.Contains(TEXT("Unset<public>:?int=option{3}")));
	TestTrue(TEXT("The inner option is unset"), Stripped.Contains(TEXT("Nested<public>:??int=option{false}")));
	TestTrue(TEXT("The var field is set"), Stripped.Contains(TEXT("varMutable<public>:?int=option{9}")));
	TestTrue(TEXT("option{...} becomes false"), Stripped.Contains(TEXT("Item<public>:?opt_item=false")));
	TestTrue(TEXT("A field with no initializer is given one"), Stripped.Contains(TEXT("Missing<public>:?int=option{11}")));
	TestTrue(TEXT("The archetype member is set"), Stripped.Contains(TEXT("Holder<public>:opt_holder=opt_holder{M:=option{4}}")));
	TestTrue(TEXT("The array elements"), Stripped.Contains(TEXT("Many<public>:[]?int=array{false,false,option{6}}")));
	TestTrue(TEXT("Untouched declarations stay as they were"), Stripped.Contains(TEXT("NestedUnset<public>:??int=option{false}")) && Stripped.Contains(TEXT("Word<public>:?string=option{\"x\"}")) && Stripped.Contains(TEXT("Plain<public>:opt_holder=opt_holder{}")));

	if (!TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
	{
		return false;
	}

	// The fields are the nodes handed out before the build; the values they hold are read again from it.
	TestTrue(TEXT("The class survives the build"), CodeModel.FindClass(SubjectPath).Pin() == Class);
	TestTrue(TEXT("The field survives the build"), Class->GetMutableField(TEXT("Many")).Pin() == ManyField);
	TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
	const TSharedPtr<FVerseCodeModelOptionValue> RereadSet = GetOption(*Class, TEXT("Set"));
	const TSharedPtr<FVerseCodeModelOptionValue> RereadUnset = GetOption(*Class, TEXT("Unset"));
	const TSharedPtr<FVerseCodeModelOptionValue> RereadNested = GetOption(*Class, TEXT("Nested"));
	const TSharedPtr<FVerseCodeModelOptionValue> RereadMutable = GetOption(*Class, TEXT("Mutable"));
	const TSharedPtr<FVerseCodeModelOptionValue> RereadItem = GetOption(*Class, TEXT("Item"));
	const TSharedPtr<FVerseCodeModelOptionValue> RereadMissing = GetOption(*Class, TEXT("Missing"));
	const TSharedPtr<FVerseCodeModelOptionValue> RereadMember = GetMemberOption(*Class, TEXT("Holder"), TEXT("M"));
	TestTrue(TEXT("Set holds 7"), RereadSet.IsValid() && GetHeldInt(*RereadSet) == 7);
	TestTrue(TEXT("Unset holds 3"), RereadUnset.IsValid() && GetHeldInt(*RereadUnset) == 3);
	const TSharedPtr<const FVerseCodeModelOptionValue> Inner = RereadNested.IsValid() ? CastNode<FVerseCodeModelOptionValue>(RereadNested->GetHeldValue().Pin()) : nullptr;
	TestTrue(TEXT("Nested holds an unset option"), Inner.IsValid() && !Inner->IsSet());
	TestTrue(TEXT("Mutable holds 9"), RereadMutable.IsValid() && GetHeldInt(*RereadMutable) == 9);
	TestTrue(TEXT("Item is unset"), RereadItem.IsValid() && !RereadItem->IsSet());
	TestTrue(TEXT("Missing holds 11"), RereadMissing.IsValid() && GetHeldInt(*RereadMissing) == 11);
	TestTrue(TEXT("The member holds 4"), RereadMember.IsValid() && GetHeldInt(*RereadMember) == 4);
	const TSharedPtr<const FVerseCodeModelArrayValue> RereadMany = CastNode<FVerseCodeModelArrayValue>(ManyField->GetValue().Pin());
	TestTrue(TEXT("Many has three elements"), RereadMany.IsValid() && RereadMany->GetElementNum() == 3);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A declaration nobody edited is written back exactly as it was, and survives a build of the unchanged sources.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOptionNoEditTest, "System.VerseCodeModel.Option.NoEdit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOptionNoEditTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelOptionValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(OptionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("opt_subject"));
	const TSharedPtr<FVerseCodeModelOptionValue> Set = Class.IsValid() ? GetOption(*Class, TEXT("Set")) : nullptr;
	if (!TestNotNull(TEXT("Set"), Set.Get()))
	{
		return false;
	}

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("opt_subject"), Source))
	{
		TestEqual(TEXT("The source is written back as it was"), StripWhitespace(Source), StripWhitespace(Scope.GetCodeModel().Source().GetSourceText(Class->GetVersePath())));
	}

	// An edit a build of the unsaved sources discards.
	CastNode<FVerseCodeModelIntValue>(Set->GetMutableHeldValue().Pin())->SetValue(8);
	GetOption(*Class, TEXT("Unset"))->Set();
	if (TestTrue(TEXT("The unchanged sources compile"), Scope.Recompile()))
	{
		const TSharedPtr<FVerseCodeModelOptionValue> Reread = GetOption(*Class, TEXT("Set"));
		TestTrue(TEXT("Holding what the source does"), Reread.IsValid() && GetHeldInt(*Reread) == 5);
		TestFalse(TEXT("The unset option is unset again"), GetOption(*Class, TEXT("Unset"))->IsSet());
		TestFalse(TEXT("Nothing is modified"), Class->IsModified());
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An option built from its type alone, the type's text form, and the value's text import.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOptionUnauthoredTest, "System.VerseCodeModel.Option.UnauthoredAndText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOptionUnauthoredTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelOptionValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(OptionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("opt_subject"));
	const FVerseCodeModelType Item = FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("opt_item")));

	const TSharedPtr<FVerseCodeModelOptionValue> Unauthored = CastNode<FVerseCodeModelOptionValue>(CodeModel.MakeUnauthoredValue(FVerseCodeModelType::OptionOf(FVerseCodeModelType::Int())));
	if (TestNotNull(TEXT("An unauthored ?int is an option"), Unauthored.Get()))
	{
		TestFalse(TEXT("Unset"), Unauthored->IsSet());
		TestTrue(TEXT("Of int"), Unauthored->GetDefaultValue().IsA<FVerseCodeModelIntValue>());
		TestTrue(TEXT("Declared as ?int"), Unauthored->GetDeclaredType() == FVerseCodeModelType::OptionOf(FVerseCodeModelType::Int()));
	}

	const TSharedPtr<FVerseCodeModelArrayValue> UnauthoredArray = CastNode<FVerseCodeModelArrayValue>(CodeModel.MakeUnauthoredValue(FVerseCodeModelType::ArrayOf(FVerseCodeModelType::OptionOf(Item))));
	if (TestNotNull(TEXT("An unauthored []?opt_item is an array"), UnauthoredArray.Get()))
	{
		const FVerseCodeModelOptionValue* Element = CastNode<FVerseCodeModelOptionValue>(&UnauthoredArray->GetDefaultElement());
		TestTrue(TEXT("Of unset options of an archetype"), Element != nullptr && !Element->IsSet() && Element->GetDefaultValue().IsA<FVerseCodeModelArchetypeValue>());
	}

	const TSharedPtr<FVerseCodeModelValue> OfAny = CodeModel.MakeUnauthoredValue(FVerseCodeModelType::OptionOf(FVerseCodeModelType::Unsupported(TEXT("any"))));
	TestTrue(TEXT("An option of what the model has no value for is unsupported"), OfAny.IsValid() && OfAny->IsA<FVerseCodeModelUnsupportedValue>());

	// The type's text form.
	const TOptional<FVerseCodeModelType> Parsed = CodeModel.Text().ParseType(TEXT("??opt_item"), SubjectPath);
	TestTrue(TEXT("??opt_item parses"), Parsed.IsSet() && *Parsed == FVerseCodeModelType::OptionOf(FVerseCodeModelType::OptionOf(Item)));
	TestEqual(TEXT("And displays as it is spelled"), FVerseCodeModelType::OptionOf(FVerseCodeModelType::OptionOf(Item)).ToDisplayText(), FString(TEXT("??opt_item")));

	// The value's text import.
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("opt_subject"));
	const TSharedPtr<FVerseCodeModelOptionValue> Unset = Class.IsValid() ? GetOption(*Class, TEXT("Unset")) : nullptr;
	const TSharedPtr<FVerseCodeModelOptionValue> Item2 = Class.IsValid() ? GetOption(*Class, TEXT("Item")) : nullptr;
	if (TestNotNull(TEXT("Unset"), Unset.Get()) && TestNotNull(TEXT("Item"), Item2.Get()))
	{
		TestFalse(TEXT("A string is no value for ?int"), Unset->CanImportVerseText(TEXT("option{\"x\"}")).bOk);
		TestFalse(TEXT("Nor is a bare int"), Unset->CanImportVerseText(TEXT("4")).bOk);
		TestTrue(TEXT("option{4} imports"), Unset->ImportVerseText(TEXT("option{4}")).bOk);
		TestEqual(TEXT("Into a set option holding 4"), GetHeldInt(*Unset), int64(4));
		TestTrue(TEXT("false imports"), Unset->ImportVerseText(TEXT("false")).bOk);
		TestFalse(TEXT("Into an unset option"), Unset->IsSet());
		TestTrue(TEXT("An archetype in an option imports"), Item2->ImportVerseText(TEXT("option{opt_item{N := 5}}")).bOk);
		TestEqual(TEXT("As the archetype's member"), Item2->ToDisplayString(), FString(TEXT("option{opt_item{N := 5}}")));
	}

	// A declaration imported as text.
	const TSharedPtr<FVerseCodeModelField> Extra = Class->ImportFieldVerseText(TEXT("Extra<public>:?int = option{2}")).Pin();
	if (TestNotNull(TEXT("A field of ?int imports"), Extra.Get()))
	{
		const TSharedPtr<const FVerseCodeModelOptionValue> Option = Extra.IsValid() ? CastNode<FVerseCodeModelOptionValue>(Extra->GetValue().Pin()) : nullptr;
		TestTrue(TEXT("Holding an option of 2"), Option.IsValid() && GetHeldInt(*Option) == 2);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Renaming the class an option names respells the declared type and the archetype it holds.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOptionRenameClassTest, "System.VerseCodeModel.Option.RenameClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOptionRenameClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelOptionValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(OptionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath OldPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("opt_item"));
	const UE::Core::FVersePath NewPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("opt_thing"));
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("opt_subject"));
	const TSharedPtr<FVerseCodeModelOptionValue> Item = Class.IsValid() ? GetOption(*Class, TEXT("Item")) : nullptr;
	if (!TestNotNull(TEXT("Item"), Item.Get()))
	{
		return false;
	}

	TestEqual(TEXT("Renamed"), CodeModel.RenameClass(OldPath, TEXT("opt_thing")), NewPath);
	TestTrue(TEXT("The declared type follows"), Item->GetDeclaredType() == FVerseCodeModelType::OptionOf(FVerseCodeModelType::Named(NewPath)));
	const TSharedPtr<const FVerseCodeModelArchetypeValue> Held = CastNode<FVerseCodeModelArchetypeValue>(Item->GetHeldValue().Pin());
	TestTrue(TEXT("The held archetype follows"), Held.IsValid() && Held->GetTypeVersePath() == NewPath);
	TestTrue(TEXT("So does the value Set starts from"), Item->GetDefaultValue().GetDeclaredType() == FVerseCodeModelType::Named(NewPath));
	TestFalse(TEXT("Without counting as an edit of the value"), Item->IsModified());

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("opt_subject"), Source))
	{
		const FString Stripped = StripWhitespace(Source);
		TestTrue(*FString::Printf(TEXT("The option is respelled: %s"), *Source), Stripped.Contains(TEXT("Item<public>:?opt_thing=option{opt_thing{N:=2}}")));
		TestFalse(TEXT("Nothing spells the old name"), Stripped.Contains(TEXT("opt_item")));
		if (TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
		{
			TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
			const TSharedPtr<FVerseCodeModelOptionValue> Reread = GetOption(*Class, TEXT("Item"));
			const TSharedPtr<const FVerseCodeModelArchetypeValue> RereadHeld = Reread.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Reread->GetHeldValue().Pin()) : nullptr;
			TestTrue(TEXT("The option the build reads holds the renamed class"), RereadHeld.IsValid() && RereadHeld->GetTypeVersePath() == NewPath);
		}
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
