// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelScopedRegenerateBySplicing.h"
#include "VerseCodeModelTestScope.h"

#include <limits>

namespace UE::VerseCodeModel::Tests
{

/** Asserts the named field holds this int, with any failure already reported. */
static void TestIntField(
	FAutomationTestBase& Test,
	const FVerseCodeModelClass& Class,
	FName FieldName,
	const FString& Label,
	int64 Expected)
{
	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	if (!Test.TestNotNull(*FString::Printf(TEXT("%s %s field"), *Label, *FieldName.ToString()), Field.Get()))
	{
		return;
	}

	const TSharedPtr<const FVerseCodeModelIntValue> Int =
		CastNode<FVerseCodeModelIntValue>(Field->GetValue().Pin());
	if (Test.TestNotNull(*FString::Printf(TEXT("%s %s is an int"), *Label, *FieldName.ToString()), Int.Get()))
	{
		Test.TestEqual(*FString::Printf(TEXT("%s %s"), *Label, *FieldName.ToString()), Int->GetValue(), Expected);
	}
}

/** Asserts the named field holds this float, with any failure already reported. */
static void TestFloatField(
	FAutomationTestBase& Test,
	const FVerseCodeModelClass& Class,
	FName FieldName,
	const FString& Label,
	double Expected)
{
	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	if (!Test.TestNotNull(*FString::Printf(TEXT("%s %s field"), *Label, *FieldName.ToString()), Field.Get()))
	{
		return;
	}

	const TSharedPtr<const FVerseCodeModelFloatValue> Float =
		CastNode<FVerseCodeModelFloatValue>(Field->GetValue().Pin());
	if (Test.TestNotNull(*FString::Printf(TEXT("%s %s is a float"), *Label, *FieldName.ToString()), Float.Get()))
	{
		Test.TestEqual(*FString::Printf(TEXT("%s %s"), *Label, *FieldName.ToString()), Float->GetValue(), Expected);
	}
}

/** Asserts the named field holds this string, with any failure already reported. */
static void TestStringField(
	FAutomationTestBase& Test,
	const FVerseCodeModelClass& Class,
	FName FieldName,
	const FString& Label,
	const FString& Expected)
{
	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	if (!Test.TestNotNull(*FString::Printf(TEXT("%s %s field"), *Label, *FieldName.ToString()), Field.Get()))
	{
		return;
	}

	const TSharedPtr<const FVerseCodeModelStringValue> String =
		CastNode<FVerseCodeModelStringValue>(Field->GetValue().Pin());
	if (Test.TestNotNull(*FString::Printf(TEXT("%s %s is a string"), *Label, *FieldName.ToString()), String.Get()))
	{
		Test.TestEqual(*FString::Printf(TEXT("%s %s"), *Label, *FieldName.ToString()), String->GetValue(), Expected);
	}
}

/** The archetype the named field holds, with any failure already reported. */
static TSharedPtr<FVerseCodeModelArchetypeValue> FindFieldArchetype(
	FAutomationTestBase& Test,
	FVerseCodeModelClass& Class,
	FName FieldName,
	const FString& Label)
{
	const TSharedPtr<FVerseCodeModelField> Field = Class.GetMutableField(FieldName).Pin();
	if (!Test.TestNotNull(*FString::Printf(TEXT("%s %s field"), *Label, *FieldName.ToString()), Field.Get()))
	{
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype =
		CastNode<FVerseCodeModelArchetypeValue>(Field->GetMutableValue().Pin());
	Test.TestNotNull(
		*FString::Printf(TEXT("%s %s is an archetype"), *Label, *FieldName.ToString()), Archetype.Get());
	return Archetype;
}

/** Asserts the archetype's named member holds this value, with any failure already reported. */
template <typename TValueClass>
static void TestMember(
	FAutomationTestBase& Test,
	const FVerseCodeModelArchetypeValue& Archetype,
	FName MemberName,
	const FString& Label,
	typename TValueClass::FValueType Expected)
{
	const TSharedPtr<const FVerseCodeModelValue> Member = Archetype.GetElementValueByName(MemberName).Pin();
	if (!Test.TestNotNull(*FString::Printf(TEXT("%s %s member"), *Label, *MemberName.ToString()), Member.Get()))
	{
		return;
	}

	const TSharedPtr<const TValueClass> Typed = CastNode<TValueClass>(Member);
	if (Test.TestNotNull(
			*FString::Printf(TEXT("%s %s is a %s"), *Label, *MemberName.ToString(), TValueClass::StaticTypeText),
			Typed.Get()))
	{
		Test.TestEqual(
			*FString::Printf(TEXT("%s %s"), *Label, *MemberName.ToString()), Typed->GetValue(), Expected);
	}
}

} // namespace UE::VerseCodeModel::Tests

// -----------------------------------------------------------------------------------------------------
// Adding a field to the model: the handle, the derived type name and the value it was given.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddFieldTest, "System.VerseCodeModel.Class.AddField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		add_field_subject<public> := class:
		    Existing<public>:int = 1
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("add_field_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("An untouched class is not modified"), Class->IsModified());

	const TSharedPtr<FVerseCodeModelField> Added =
		Class->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).Pin();
	if (!TestNotNull(TEXT("Added field"), Added.Get()))
	{
		return false;
	}

	// The added field's value has no original to differ from, so only the class can report this.
	TestTrue(TEXT("Adding a field modifies the class"), Class->IsModified());
	TestEqual(TEXT("Field count"), Class->GetFields().Num(), 2);
	TestEqual(TEXT("Added type name"), Added->GetValue().Pin()->GetDeclaredType().ToDisplayText(), FString(TEXT("int")));
	TestEqual(TEXT("Added Verse path"), Added->GetVersePath().ToString(),
		MakeChildVersePath(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_field_subject")), TEXT("Added")).ToString());
	TestIntField(*this, *Class, TEXT("Added"), TEXT("Model"), 5);
	TestIntField(*this, *Class, TEXT("Existing"), TEXT("Model"), 1);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// What AddField refuses: a name already taken, a name Verse cannot spell, an array with no declared type
// for the writer to put in the declaration or with an element Verse cannot spell, and an archetype that
// names no class to instantiate.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddFieldRefusalsTest, "System.VerseCodeModel.Class.AddFieldRefusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddFieldRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		add_field_refusal_subject<public> := class:
		    Existing<public>:int = 1

		add_field_refusal_contract<public> := interface:
		    Label<public>:string = "contract"
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("add_field_refusal_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("A name already declared is refused"),
		Class->AddField(TEXT("Existing"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid());
	TestFalse(TEXT("A name Verse cannot spell is refused"),
		Class->AddField(TEXT("Not A Name"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid());

	TestFalse(TEXT("An array declared as a type the model cannot write is refused"),
		Class->AddField(
			TEXT("UnspelledCounts"),
			FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
				TArray<TSharedRef<FVerseCodeModelValue>>(),
				FVerseCodeModelDefaultValue(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(0)),
				FVerseCodeModelType::Unsupported(TEXT("[int]int")))).IsValid());
	TestFalse(TEXT("An array with an element Verse cannot spell is refused"),
		Class->AddField(
			TEXT("Unwritable"),
			FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
				TArray<TSharedRef<FVerseCodeModelValue>>{FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(std::numeric_limits<double>::infinity())},
				FVerseCodeModelDefaultValue(FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(0.0)))).IsValid());

	TestNull(TEXT("An interface has no archetype value"), Scope.GetCodeModel().MakeValueForClass(
		FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_field_refusal_contract"))).Get());
	TestNull(TEXT("A path that is no class has no archetype value"), Scope.GetCodeModel().MakeValueForClass(
		FVerseCodeModelTestScope::MakeTestVersePath(TEXT("never_declared"))).Get());

	// Both halves of what the writer spells a `type{...}` node from, so neither can be missing.
	const TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> NoMembers;
	TestFalse(TEXT("An archetype naming no class is refused"),
		Class->AddField(
			TEXT("Nowhere"),
			FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(
				UE::Core::FVersePath(), TArray<FVerseCodeModelType>(), NoMembers,
				FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_field_refusal_subject"))), /*bInCanInstantiate*/ true)).IsValid());
	TestFalse(TEXT("An archetype declared as a type the model cannot write is refused"),
		Class->AddField(
			TEXT("Unspelled"),
			FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_field_refusal_subject")), TArray<FVerseCodeModelType>(), NoMembers,
				FVerseCodeModelType::Unsupported(TEXT("any")), /*bInCanInstantiate*/ true)).IsValid());

	TestEqual(TEXT("Field count"), Class->GetFields().Num(), 1);
	return true;
}

// -----------------------------------------------------------------------------------------------------
// Removing a field from the model, and refusing a name it does not declare.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRemoveFieldTest, "System.VerseCodeModel.Class.RemoveField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRemoveFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		remove_field_subject<public> := class:
		    Kept<public>:int = 1
		    Dropped<public>:int = 2
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("remove_field_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("An untouched class is not modified"), Class->IsModified());

	TestTrue(TEXT("Dropped removed"), Class->RemoveField(TEXT("Dropped")).bOk);
	TestEqual(TEXT("Field count"), Class->GetFields().Num(), 1);
	TestFalse(TEXT("Dropped is gone"), Class->GetField(TEXT("Dropped")).IsValid());
	TestIntField(*this, *Class, TEXT("Kept"), TEXT("Model"), 1);

	// Counted against the extracted field count, since the removed field is no longer there to ask.
	TestTrue(TEXT("Removing a field modifies the class"), Class->IsModified());

	TestFalse(TEXT("A name not declared is refused"), Class->RemoveField(TEXT("NeverThere")).bOk);
	return true;
}

// -----------------------------------------------------------------------------------------------------
// Regenerating source for an added field. The text assertions are the point: a declaration that lands on
// the wrong line still compiles and still reads back, so a round trip alone cannot catch it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateAddedFieldTest, "System.VerseCodeModel.Class.RegenerateAddedField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateAddedFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_added_field_subject<public> := class:
			    Existing<public>:int = 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class =
			Scope.FindSubjectClass(*this, TEXT("regenerate_added_field_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedRef<FVerseCodeModelValue> Value = FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5);
		if (!TestTrue(TEXT("Added"), Class->AddField(TEXT("Added"), Value).IsValid()))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_added_field_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The declaration is added"), UpdatedSourceText.Contains(TEXT("Added<public>:int = 5")));
	TestTrue(TEXT("The member it follows keeps its own line"),
		UpdatedSourceText.Contains(TEXT("Existing<public>:int = 1\n")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class =
			Reparsed.FindSubjectClass(*this, TEXT("regenerate_added_field_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 2);
		TestIntField(*this, *Class, TEXT("Added"), TEXT("Reparsed"), 5);
		TestIntField(*this, *Class, TEXT("Existing"), TEXT("Reparsed"), 1);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateFirstFieldIntoEmptyBodyTest, "System.VerseCodeModel.Class.RegenerateFirstFieldIntoEmptyBody", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateFirstFieldIntoEmptyBodyTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FScopedRegenerateBySplicing Splicing(true);

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT("regenerate_empty_body_subject<public> := class {}\n"));
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("regenerate_empty_body_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedRef<FVerseCodeModelValue> Value = FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(100);
		if (!TestTrue(TEXT("Added"), Class->AddField(TEXT("Health"), Value).IsValid()))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_empty_body_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestEqual(TEXT("The field goes between the braces, on a line of its own"),
		UpdatedSourceText, FString(TEXT("regenerate_empty_body_subject<public> := class {\n    Health<public>:int = 100\n}\n")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("regenerate_empty_body_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 1);
		TestIntField(*this, *Class, TEXT("Health"), TEXT("Reparsed"), 100);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateLastFieldRemovedTest, "System.VerseCodeModel.Class.RegenerateLastFieldRemoved", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateLastFieldRemovedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_last_removed_subject<public> := class:
			    Only<public>:int = 1
		)"));
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("regenerate_last_removed_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("Only removed"), Class->RemoveField(TEXT("Only")).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_last_removed_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The emptied block becomes braces"),
		StripWhitespace(UpdatedSourceText).Contains(TEXT("regenerate_last_removed_subject<public>:=class{}")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("regenerate_last_removed_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 0);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Regenerating source for added array fields, one given elements and one left empty.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateAddedArrayFieldTest, "System.VerseCodeModel.Class.RegenerateAddedArrayField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateAddedArrayFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_added_array_subject<public> := class:
			    Existing<public>:int = 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class =
			Scope.FindSubjectClass(*this, TEXT("regenerate_added_array_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedRef<FVerseCodeModelArrayValue> Counts = FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
			TArray<TSharedRef<FVerseCodeModelValue>>{
				FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(1),
				FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(2)},
			FVerseCodeModelDefaultValue(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(0)));
		if (!TestTrue(TEXT("Counts added"), Class->AddField(TEXT("Counts"), Counts).IsValid()))
		{
			return false;
		}

		TestTrue(TEXT("Element added after the field"), Counts->AddElement().IsValid());
		TestTrue(TEXT("Added element set"), Counts->TrySetElementValue<FVerseCodeModelIntValue>(2, 3).bOk);

		const TSharedRef<FVerseCodeModelValue> Empty = FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
			TArray<TSharedRef<FVerseCodeModelValue>>(),
			FVerseCodeModelDefaultValue(FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString())));
		if (!TestTrue(TEXT("Empty added"), Class->AddField(TEXT("Empty"), Empty).IsValid()))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_added_array_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString StrippedSourceText = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("The populated declaration is added"),
		StrippedSourceText.Contains(TEXT("Counts<public>:[]int=array{1,2,3}")));
	TestTrue(TEXT("The empty declaration is added"),
		StrippedSourceText.Contains(TEXT("Empty<public>:[]string=array{}")));
	TestTrue(TEXT("The member it follows keeps its own line"),
		UpdatedSourceText.Contains(TEXT("Existing<public>:int = 1\n")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class =
			Reparsed.FindSubjectClass(*this, TEXT("regenerate_added_array_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 3);
		TestIntField(*this, *Class, TEXT("Existing"), TEXT("Reparsed"), 1);

		const TSharedPtr<const FVerseCodeModelField> CountsField = Class->GetField(TEXT("Counts")).Pin();
		const TSharedPtr<const FVerseCodeModelArrayValue> Counts =
			CountsField.IsValid() ? CastNode<FVerseCodeModelArrayValue>(CountsField->GetValue().Pin()) : nullptr;
		if (TestNotNull(TEXT("Reparsed Counts is an array"), Counts.Get()))
		{
			TestEqual(TEXT("Reparsed Counts element count"), Counts->GetElementNum(), 3);
			for (int32 Index = 0; Index < Counts->GetElementNum(); ++Index)
			{
				const TSharedPtr<const FVerseCodeModelIntValue> Element =
					CastNode<FVerseCodeModelIntValue>(Counts->GetElementValue(Index).Pin());
				if (TestNotNull(*FString::Printf(TEXT("Reparsed Counts[%d] is an int"), Index), Element.Get()))
				{
					TestEqual(*FString::Printf(TEXT("Reparsed Counts[%d]"), Index), Element->GetValue(), int64(Index + 1));
				}
			}
		}

		const TSharedPtr<const FVerseCodeModelField> EmptyField = Class->GetField(TEXT("Empty")).Pin();
		const TSharedPtr<const FVerseCodeModelArrayValue> Empty =
			EmptyField.IsValid() ? CastNode<FVerseCodeModelArrayValue>(EmptyField->GetValue().Pin()) : nullptr;
		if (TestNotNull(TEXT("Reparsed Empty is an array"), Empty.Get()))
		{
			TestEqual(TEXT("Reparsed Empty element count"), Empty->GetElementNum(), 0);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateAddedClassArrayFieldUsingTest, "System.VerseCodeModel.Class.RegenerateAddedClassArrayFieldUsing", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateAddedClassArrayFieldUsingTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(TEXT(R"(
			regenerate_array_using_subject<public> := class:
			    Existing<public>:int = 1
		)"), { TEXT("/Verse.org/Colors") });

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class =
			Scope.FindSubjectClass(*this, TEXT("regenerate_array_using_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelValue> Color =
			Scope.GetCodeModel().MakeValueForClass(UE::VerseCodeModel::Private::MakeVersePath(TEXT("/Verse.org/Colors/color")));
		if (!TestNotNull(TEXT("color value"), Color.Get()))
		{
			return false;
		}

		const TSharedRef<FVerseCodeModelValue> Tints = FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
			TArray<TSharedRef<FVerseCodeModelValue>>(),
			FVerseCodeModelDefaultValue(Color.ToSharedRef()));
		if (!TestTrue(TEXT("Tints added"), Class->AddField(TEXT("Tints"), Tints).IsValid()))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_array_using_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString StrippedSourceText = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("The element type's module is brought into scope"),
		StrippedSourceText.Contains(TEXT("using{/Verse.org/Colors}"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The declaration is added"), StrippedSourceText.Contains(TEXT("Tints<public>:[]color=array{}")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class =
			Reparsed.FindSubjectClass(*this, TEXT("regenerate_array_using_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 2);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An added field is written even though it was never edited: it has no original to differ from, so it
// never reports modified.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateAddedVarFieldTest, "System.VerseCodeModel.Class.RegenerateAddedVarField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateAddedVarFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_added_var_subject<public> := class:
			    Existing<public>:int = 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("regenerate_added_var_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Count =
			Class->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).Pin();
		if (!TestNotNull(TEXT("Count added"), Count.Get()))
		{
			return false;
		}

		TestTrue(TEXT("An added field can be made a var"), Count->SetStorage(EVerseCodeModelFieldStorage::Var));
		TestTrue(TEXT("Count is a var"), Count->GetStorage() == EVerseCodeModelFieldStorage::Var);

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_added_var_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The var declaration is added"), UpdatedSourceText.Contains(TEXT("var Count<public>:int = 3")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("regenerate_added_var_subject")))
	{
		const TSharedPtr<const FVerseCodeModelField> Count = Class->GetField(TEXT("Count")).Pin();
		if (TestNotNull(TEXT("Reparsed Count"), Count.Get()))
		{
			TestTrue(TEXT("Reparsed Count is a var"), Count->GetStorage() == EVerseCodeModelFieldStorage::Var);
		}

		TestIntField(*this, *Class, TEXT("Count"), TEXT("Reparsed"), 3);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSetFieldStorageRefusalsTest, "System.VerseCodeModel.Class.SetFieldStorageRefusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSetFieldStorageRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		set_storage_refusal_subject<public> := class:
		    Existing<public>:int = 1

		set_storage_refusal_struct<public> := struct<concrete>:
		    Existing<public>:int = 1
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("set_storage_refusal_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Existing = Class->GetMutableField(TEXT("Existing")).Pin();
	if (Existing.IsValid())
	{
		TestTrue(TEXT("A declaration already in source can become a var"), Existing->SetStorage(EVerseCodeModelFieldStorage::Var));
		TestTrue(TEXT("And reports it"), Existing->GetStorage() == EVerseCodeModelFieldStorage::Var);
		TestTrue(TEXT("Becoming a var modifies the field"), Existing->IsModified());
		TestTrue(TEXT("And the class"), Class->IsModified());
		TestTrue(TEXT("The storage it already has is accepted"), Existing->SetStorage(EVerseCodeModelFieldStorage::Var));
		TestTrue(TEXT("And can be set back"), Existing->SetStorage(EVerseCodeModelFieldStorage::Value));
		TestFalse(TEXT("Set back leaves nothing to save"), Existing->IsModified());
	}

	TestFalse(TEXT("Nothing modified"), Class->IsModified());

	if (const TSharedPtr<FVerseCodeModelClass> Struct = Scope.FindSubjectClass(*this, TEXT("set_storage_refusal_struct")))
	{
		const TSharedPtr<FVerseCodeModelField> Added =
			Struct->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).Pin();
		if (TestNotNull(TEXT("A struct takes a plain member"), Added.Get()))
		{
			TestFalse(TEXT("A struct's member cannot be made a var"), Added->SetStorage(EVerseCodeModelFieldStorage::Var));
			TestTrue(TEXT("And stays a value"), Added->GetStorage() == EVerseCodeModelFieldStorage::Value);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateStorageToVarTest, "System.VerseCodeModel.Class.RegenerateStorageToVar", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateStorageToVarTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_storage_to_var_subject<public> := class:
			    Count<public>:int = 1
			    Kept<public>:int = 2
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("regenerate_storage_to_var_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Count = Class->GetMutableField(TEXT("Count")).Pin();
		if (!TestNotNull(TEXT("Count field"), Count.Get())
			|| !TestTrue(TEXT("Count made a var"), Count->SetStorage(EVerseCodeModelFieldStorage::Var)))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_storage_to_var_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The declaration gained var"), UpdatedSourceText.Contains(TEXT("var Count<public>:int = 1")));
	TestFalse(TEXT("The other member did not"), UpdatedSourceText.Contains(TEXT("var Kept")));
	TestTrue(TEXT("The other member is untouched"), UpdatedSourceText.Contains(TEXT("Kept<public>:int = 2")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("regenerate_storage_to_var_subject")))
	{
		const TSharedPtr<const FVerseCodeModelField> Count = Class->GetField(TEXT("Count")).Pin();
		if (TestNotNull(TEXT("Reparsed Count"), Count.Get()))
		{
			TestTrue(TEXT("Reparsed Count is a var"), Count->GetStorage() == EVerseCodeModelFieldStorage::Var);
			TestFalse(TEXT("Reparsed Count is not modified"), Count->IsModified());
		}

		TestIntField(*this, *Class, TEXT("Count"), TEXT("Reparsed"), 1);
		TestIntField(*this, *Class, TEXT("Kept"), TEXT("Reparsed"), 2);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateStorageToValueTest, "System.VerseCodeModel.Class.RegenerateStorageToValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateStorageToValueTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_storage_to_value_subject<public> := class:
			    var Count<public>:int = 1
			    var Kept<public>:int = 2
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("regenerate_storage_to_value_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Count = Class->GetMutableField(TEXT("Count")).Pin();
		if (!TestNotNull(TEXT("Count field"), Count.Get())
			|| !TestTrue(TEXT("Count is a var to begin with"), Count->GetStorage() == EVerseCodeModelFieldStorage::Var)
			|| !TestTrue(TEXT("Count made a value"), Count->SetStorage(EVerseCodeModelFieldStorage::Value)))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_storage_to_value_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestFalse(TEXT("The declaration lost var"), UpdatedSourceText.Contains(TEXT("var Count")));
	TestTrue(TEXT("The declaration is otherwise intact"), UpdatedSourceText.Contains(TEXT("Count<public>:int = 1")));
	TestTrue(TEXT("The other member kept var"), UpdatedSourceText.Contains(TEXT("var Kept<public>:int = 2")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("regenerate_storage_to_value_subject")))
	{
		const TSharedPtr<const FVerseCodeModelField> Count = Class->GetField(TEXT("Count")).Pin();
		if (TestNotNull(TEXT("Reparsed Count"), Count.Get()))
		{
			TestTrue(TEXT("Reparsed Count is a value"), Count->GetStorage() == EVerseCodeModelFieldStorage::Value);
		}

		TestIntField(*this, *Class, TEXT("Count"), TEXT("Reparsed"), 1);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateStorageOfUninitializedVarTest, "System.VerseCodeModel.Class.RegenerateStorageOfUninitializedVar", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateStorageOfUninitializedVarTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_storage_uninitialized_subject<public> := class:
			    var Count<public>:int
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("regenerate_storage_uninitialized_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Count = Class->GetMutableField(TEXT("Count")).Pin();
		if (!TestNotNull(TEXT("Count field"), Count.Get())
			|| !TestTrue(TEXT("Count has no initializer"), Count->GetInitializer() == EVerseCodeModelFieldInitializer::Missing)
			|| !TestTrue(TEXT("Count made a value"), Count->SetStorage(EVerseCodeModelFieldStorage::Value)))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_storage_uninitialized_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestFalse(TEXT("The declaration lost var"), UpdatedSourceText.Contains(TEXT("var Count")));
	TestTrue(TEXT("The declaration is otherwise intact"), UpdatedSourceText.Contains(TEXT("Count<public>:int")));
	TestFalse(TEXT("No initializer was handed to it"), UpdatedSourceText.Contains(TEXT("Count<public>:int =")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("regenerate_storage_uninitialized_subject")))
	{
		const TSharedPtr<const FVerseCodeModelField> Count = Class->GetField(TEXT("Count")).Pin();
		if (TestNotNull(TEXT("Reparsed Count"), Count.Get()))
		{
			TestTrue(TEXT("Reparsed Count is a value"), Count->GetStorage() == EVerseCodeModelFieldStorage::Value);
			TestTrue(TEXT("Reparsed Count still has no initializer"), Count->GetInitializer() == EVerseCodeModelFieldInitializer::Missing);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateStorageWithRenameAndAccessTest, "System.VerseCodeModel.Class.RegenerateStorageWithRenameAndAccess", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateStorageWithRenameAndAccessTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_storage_combined_subject<public> := class:
			    Original<public>:int = 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("regenerate_storage_combined_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("Original renamed"), Class->RenameField(TEXT("Original"), TEXT("Renamed")).bOk))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(TEXT("Renamed")).Pin();
		if (!TestNotNull(TEXT("Renamed field"), Field.Get())
			|| !TestTrue(TEXT("Made private"), Field->SetAccess(EVerseCodeModelAccess::Private))
			|| !TestTrue(TEXT("Made a var"), Field->SetStorage(EVerseCodeModelFieldStorage::Var)))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelIntValue> Int = CastNode<FVerseCodeModelIntValue>(Field->GetMutableValue().Pin());
		if (!TestNotNull(TEXT("Renamed is an int"), Int.Get()))
		{
			return false;
		}

		Int->SetValue(7);

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_storage_combined_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("One declaration carries the var, the new name, the new level and the new value"),
		StripWhitespace(UpdatedSourceText).Contains(TEXT("varRenamed<private>:int=7")));
	TestFalse(TEXT("The old name is gone"), UpdatedSourceText.Contains(TEXT("Original")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("regenerate_storage_combined_subject")))
	{
		const TSharedPtr<const FVerseCodeModelField> Renamed = Class->GetField(TEXT("Renamed")).Pin();
		if (TestNotNull(TEXT("Reparsed Renamed"), Renamed.Get()))
		{
			TestTrue(TEXT("Reparsed Renamed is a var"), Renamed->GetStorage() == EVerseCodeModelFieldStorage::Var);
			TestTrue(TEXT("Reparsed Renamed is private"), Renamed->GetAccess().GetLevel() == EVerseCodeModelAccess::Private);
		}

		TestIntField(*this, *Class, TEXT("Renamed"), TEXT("Reparsed"), 7);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSetFieldStorageDiscardedByBuildTest, "System.VerseCodeModel.Class.SetFieldStorageDiscardedByBuild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSetFieldStorageDiscardedByBuildTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		set_storage_build_subject<public> := class:
		    Count<public>:int = 1
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("set_storage_build_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	FString BaselineSourceText;
	if (!TestTrue(TEXT("Baseline regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(Class->GetVersePath(), BaselineSourceText)))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Count = Class->GetMutableField(TEXT("Count")).Pin();
	if (!TestNotNull(TEXT("Count field"), Count.Get())
		|| !TestTrue(TEXT("Count made a var"), Count->SetStorage(EVerseCodeModelFieldStorage::Var)))
	{
		return false;
	}

	if (!TestTrue(TEXT("Rebuilt"), Scope.Recompile()))
	{
		return false;
	}

	TestTrue(TEXT("The build put the source's storage back"), Count->GetStorage() == EVerseCodeModelFieldStorage::Value);
	TestFalse(TEXT("The field is not modified"), Count->IsModified());
	TestFalse(TEXT("The class is not modified"), Class->IsModified());

	FString SourceText;
	if (TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(Class->GetVersePath(), SourceText)))
	{
		TestEqual(TEXT("The source is unchanged"), SourceText, BaselineSourceText);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateAddedFieldAttributesTest, "System.VerseCodeModel.Class.RegenerateAddedFieldAttributes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateAddedFieldAttributesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath EditablePath = Private::MakeVersePath(TEXT("/Verse.org/Simulation/editable"));
	const UE::Core::FVersePath CategoryPath = Private::MakeVersePath(TEXT("/Verse.org/Simulation/category"));

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_added_attributes_subject<public> := class:
			    Existing<public>:int = 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("regenerate_added_attributes_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Count =
			Class->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).Pin();
		if (!TestNotNull(TEXT("Count added"), Count.Get()))
		{
			return false;
		}

		TestTrue(TEXT("Made a var"), Count->SetStorage(EVerseCodeModelFieldStorage::Var));
		TestTrue(TEXT("editable added"), Count->AddAttribute(EditablePath).bOk);
		TestTrue(TEXT("category added"), Count->AddAttribute(CategoryPath, FString(TEXT("Stats"))).bOk);

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_added_attributes_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const int32 EditableAt = UpdatedSourceText.Find(TEXT("@editable"));
	const int32 CategoryAt = UpdatedSourceText.Find(TEXT("@category(\"Stats\")"));
	const int32 DeclarationAt = UpdatedSourceText.Find(TEXT("var Count<public>:int = 3"));
	TestTrue(TEXT("@editable is written"), EditableAt != INDEX_NONE);
	TestTrue(TEXT("@category is written"), CategoryAt != INDEX_NONE);
	TestTrue(TEXT("The var declaration is written"), DeclarationAt != INDEX_NONE);
	TestTrue(TEXT("In source order"), EditableAt < CategoryAt && CategoryAt < DeclarationAt);
	TestTrue(TEXT("The attributes' module is brought into scope"),
		StripWhitespace(UpdatedSourceText).Contains(TEXT("using{/Verse.org/Simulation}")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("regenerate_added_attributes_subject")))
	{
		const TSharedPtr<const FVerseCodeModelField> Count = Class->GetField(TEXT("Count")).Pin();
		if (TestNotNull(TEXT("Reparsed Count"), Count.Get())
			&& TestEqual(TEXT("Reparsed attribute count"), Count->GetAttributes().Num(), 2))
		{
			TestTrue(TEXT("First is editable"), Count->GetAttributes()[0].VersePath == EditablePath);
			TestFalse(TEXT("editable has no argument"), Count->GetAttributes()[0].Argument.IsSet());
			TestTrue(TEXT("Second is category"), Count->GetAttributes()[1].VersePath == CategoryPath);
			TestEqual(TEXT("category argument"), Count->GetAttributes()[1].Argument.Get(FString()), FString(TEXT("Stats")));
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelReadFieldAttributesTest, "System.VerseCodeModel.Class.ReadFieldAttributes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelReadFieldAttributesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		using { /Verse.org/Simulation }

		read_attributes_subject<public> := class:
		    @editable
		    @category("Stats")
		    Count<public>:int = 1

		    Plain<public>:int = 2
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("read_attributes_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> Count = Class->GetField(TEXT("Count")).Pin();
	if (TestNotNull(TEXT("Count"), Count.Get())
		&& TestEqual(TEXT("Count attribute count"), Count->GetAttributes().Num(), 2))
	{
		TestTrue(TEXT("First is editable"),
			Count->GetAttributes()[0].VersePath == Private::MakeVersePath(TEXT("/Verse.org/Simulation/editable")));
		TestFalse(TEXT("editable has no argument"), Count->GetAttributes()[0].Argument.IsSet());
		TestTrue(TEXT("Second is category"),
			Count->GetAttributes()[1].VersePath == Private::MakeVersePath(TEXT("/Verse.org/Simulation/category")));
		TestEqual(TEXT("category argument"), Count->GetAttributes()[1].Argument.Get(FString()), FString(TEXT("Stats")));
	}

	const TSharedPtr<const FVerseCodeModelField> Plain = Class->GetField(TEXT("Plain")).Pin();
	if (TestNotNull(TEXT("Plain"), Plain.Get()))
	{
		TestEqual(TEXT("Plain has no attributes"), Plain->GetAttributes().Num(), 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateKeptFieldAttributesTest, "System.VerseCodeModel.Class.RegenerateKeptFieldAttributes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateKeptFieldAttributesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath EditablePath = Private::MakeVersePath(TEXT("/Verse.org/Simulation/editable"));
	const UE::Core::FVersePath CategoryPath = Private::MakeVersePath(TEXT("/Verse.org/Simulation/category"));

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			using { /Verse.org/Simulation }

			regenerate_kept_attributes_subject<public> := class:
			    @editable
			    @category("Stats")
			    Count<public>:int = 1

			    Plain<public>:int = 2

			    Bare<public>:int
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("regenerate_kept_attributes_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Count = Class->GetMutableField(TEXT("Count")).Pin();
		const TSharedPtr<FVerseCodeModelField> Plain = Class->GetMutableField(TEXT("Plain")).Pin();
		const TSharedPtr<FVerseCodeModelField> Bare = Class->GetMutableField(TEXT("Bare")).Pin();
		if (!TestNotNull(TEXT("Count"), Count.Get()) || !TestNotNull(TEXT("Plain"), Plain.Get()) || !TestNotNull(TEXT("Bare"), Bare.Get()))
		{
			return false;
		}

		TestTrue(TEXT("category taken out"), Count->RemoveAttribute(CategoryPath).bOk);
		TestTrue(TEXT("The class is modified"), Class->IsModified());
		TestTrue(TEXT("category put back as the source writes it"), Count->AddAttribute(CategoryPath, FString(TEXT("Stats"))).bOk);
		TestFalse(TEXT("Which leaves nothing to write"), Class->IsModified());

		TestTrue(TEXT("category taken out again"), Count->RemoveAttribute(CategoryPath).bOk);
		TestTrue(TEXT("category added with another argument"), Count->AddAttribute(CategoryPath, FString(TEXT("Other"))).bOk);
		TestTrue(TEXT("editable added to a field with none"), Plain->AddAttribute(EditablePath).bOk);
		TestTrue(TEXT("editable added to a field with no initializer"), Bare->AddAttribute(EditablePath).bOk);

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_kept_attributes_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The new argument is written"), UpdatedSourceText.Contains(TEXT("@category(\"Other\")")));
	TestFalse(TEXT("The old argument is gone"), UpdatedSourceText.Contains(TEXT("@category(\"Stats\")")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("regenerate_kept_attributes_subject")))
	{
		const TSharedPtr<const FVerseCodeModelField> Count = Class->GetField(TEXT("Count")).Pin();
		if (TestNotNull(TEXT("Reparsed Count"), Count.Get())
			&& TestEqual(TEXT("Reparsed Count attribute count"), Count->GetAttributes().Num(), 2))
		{
			TestTrue(TEXT("editable is kept"), Count->GetAttributes()[0].VersePath == EditablePath);
			TestTrue(TEXT("category follows"), Count->GetAttributes()[1].VersePath == CategoryPath);
			TestEqual(TEXT("category argument"), Count->GetAttributes()[1].Argument.Get(FString()), FString(TEXT("Other")));
		}

		for (const TCHAR* FieldName : { TEXT("Plain"), TEXT("Bare") })
		{
			const TSharedPtr<const FVerseCodeModelField> Field = Class->GetField(FieldName).Pin();
			if (TestNotNull(FieldName, Field.Get()) && TestEqual(FieldName, Field->GetAttributes().Num(), 1))
			{
				TestTrue(FieldName, Field->GetAttributes()[0].VersePath == EditablePath);
			}
		}

		TestFalse(TEXT("Nothing left to write"), Class->IsModified());
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddAttributeRefusalsTest, "System.VerseCodeModel.Class.AddAttributeRefusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddAttributeRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		add_attribute_refusal_subject<public> := class:
		    Existing<public>:int = 1
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("add_attribute_refusal_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelField> Existing = Class->GetMutableField(TEXT("Existing")).Pin())
	{
		TestFalse(TEXT("An attribute must name a Verse path"), Existing->AddAttribute(UE::Core::FVersePath()).bOk);
		TestFalse(TEXT("There is no attribute to take out"),
			Existing->RemoveAttribute(Private::MakeVersePath(TEXT("/Verse.org/Simulation/editable"))).bOk);
	}

	TestFalse(TEXT("Nothing modified"), Class->IsModified());

	if (const TSharedPtr<FVerseCodeModelField> Added =
			Class->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).Pin())
	{
		TestFalse(TEXT("An attribute must name a Verse path"), Added->AddAttribute(UE::Core::FVersePath()).bOk);
		TestEqual(TEXT("Nothing was added"), Added->GetAttributes().Num(), 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateAddedAssetFieldTest, "System.VerseCodeModel.Class.RegenerateAddedAssetField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateAddedAssetFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath MeshPath = MakeVersePath(TEXT("/Verse.org/Assets/mesh"));

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_added_asset_subject<public> := class:
			    Existing<public>:int = 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("regenerate_added_asset_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedRef<FVerseCodeModelValue> Asset = FVerseCodeModelValue::Make<FVerseCodeModelAssetValue>(
			MeshPath, FString(TEXT("/Game/Meshes/Cube.Cube")));
		if (!TestTrue(TEXT("Asset field added"), Class->AddField(TEXT("M"), Asset).IsValid()))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_added_asset_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("The declaration is added"), Stripped.Contains(TEXT("M<public>:mesh=MakeAsset(mesh,\"/Game/Meshes/Cube.Cube\")")));
	TestTrue(TEXT("The Assets module is brought into scope"), Stripped.Contains(TEXT("using{/Verse.org/Assets}")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("regenerate_added_asset_subject")))
	{
		const TSharedPtr<const FVerseCodeModelField> Field = Class->GetField(TEXT("M")).Pin();
		const TSharedPtr<const FVerseCodeModelAssetValue> Asset =
			Field.IsValid() ? CastNode<FVerseCodeModelAssetValue>(Field->GetValue().Pin()) : nullptr;
		if (TestNotNull(TEXT("Reparsed M is an asset value"), Asset.Get()))
		{
			TestTrue(TEXT("Reparsed asset type"), Asset->GetTypeVersePath() == MeshPath);
			TestEqual(TEXT("Reparsed object path"), Asset->GetObjectPath(), FString(TEXT("/Game/Meshes/Cube.Cube")));
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateChangedAssetPathTest, "System.VerseCodeModel.Class.RegenerateChangedAssetPath", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateChangedAssetPathTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			using { /Verse.org/Assets }

			regenerate_changed_asset_subject<public> := class:
			    M<public>:mesh = MakeAsset(mesh, "/Game/Meshes/Cube.Cube")
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("regenerate_changed_asset_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(TEXT("M")).Pin();
		const TSharedPtr<FVerseCodeModelAssetValue> Asset =
			Field.IsValid() ? CastNode<FVerseCodeModelAssetValue>(Field->GetMutableValue().Pin()) : nullptr;
		if (!TestNotNull(TEXT("M is an asset value"), Asset.Get()))
		{
			return false;
		}

		Asset->SetObjectPath(TEXT("/Game/Meshes/Sphere.Sphere"));
		TestTrue(TEXT("The class is modified"), Class->IsModified());

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_changed_asset_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("The new path is written"), Stripped.Contains(TEXT("M<public>:mesh=MakeAsset(mesh,\"/Game/Meshes/Sphere.Sphere\")")));
	TestFalse(TEXT("The old path is gone"), UpdatedSourceText.Contains(TEXT("Cube.Cube")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("regenerate_changed_asset_subject")))
	{
		const TSharedPtr<const FVerseCodeModelField> Field = Class->GetField(TEXT("M")).Pin();
		const TSharedPtr<const FVerseCodeModelAssetValue> Asset =
			Field.IsValid() ? CastNode<FVerseCodeModelAssetValue>(Field->GetValue().Pin()) : nullptr;
		if (TestNotNull(TEXT("Reparsed M is an asset value"), Asset.Get()))
		{
			TestEqual(TEXT("Reparsed object path"), Asset->GetObjectPath(), FString(TEXT("/Game/Meshes/Sphere.Sphere")));
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateUneditedAddedFieldTest, "System.VerseCodeModel.Class.RegenerateUneditedAddedField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateUneditedAddedFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_unedited_field_subject<public> := class:
			    Existing<public>:int = 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class =
			Scope.FindSubjectClass(*this, TEXT("regenerate_unedited_field_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Added =
			Class->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(TEXT("hi"))).Pin();
		if (!TestNotNull(TEXT("Added field"), Added.Get()))
		{
			return false;
		}

		TestTrue(TEXT("An added field is modified: its declaration is the write"), Added->IsModified());

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_unedited_field_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The declaration is added"),
		UpdatedSourceText.Contains(TEXT("Added<public>:string = \"hi\"")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Regenerating source for a removed field.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateRemovedFieldTest, "System.VerseCodeModel.Class.RegenerateRemovedField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateRemovedFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_removed_field_subject<public> := class:
			    Kept<public>:int = 1
			    Dropped<public>:int = 2
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class =
			Scope.FindSubjectClass(*this, TEXT("regenerate_removed_field_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("Dropped removed"), Class->RemoveField(TEXT("Dropped")).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_removed_field_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestFalse(TEXT("The declaration is gone"), UpdatedSourceText.Contains(TEXT("Dropped")));
	TestTrue(TEXT("The surviving member keeps its own line"),
		UpdatedSourceText.Contains(TEXT("Kept<public>:int = 1\n")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class =
			Reparsed.FindSubjectClass(*this, TEXT("regenerate_removed_field_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 1);
		TestIntField(*this, *Class, TEXT("Kept"), TEXT("Reparsed"), 1);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An add and a removal in one regeneration, which is what proves the removal is resolved to its node
// before the new declaration is appended.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateAddAndRemoveTest, "System.VerseCodeModel.Class.RegenerateAddAndRemove", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateAddAndRemoveTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_add_remove_subject<public> := class:
			    Kept<public>:int = 1
			    Dropped<public>:int = 2
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class =
			Scope.FindSubjectClass(*this, TEXT("regenerate_add_remove_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("Dropped removed"), Class->RemoveField(TEXT("Dropped")).bOk))
		{
			return false;
		}

		const TSharedRef<FVerseCodeModelValue> Value = FVerseCodeModelValue::Make<FVerseCodeModelLogicValue>(true);
		if (!TestTrue(TEXT("Added"), Class->AddField(TEXT("Added"), Value).IsValid()))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_add_remove_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The declaration is added"), UpdatedSourceText.Contains(TEXT("Added<public>:logic = true")));
	TestFalse(TEXT("The removed declaration is gone"), UpdatedSourceText.Contains(TEXT("Dropped")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class =
			Reparsed.FindSubjectClass(*this, TEXT("regenerate_add_remove_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 2);
		TestIntField(*this, *Class, TEXT("Kept"), TEXT("Reparsed"), 1);

		const TSharedPtr<const FVerseCodeModelField> Added = Class->GetField(TEXT("Added")).Pin();
		if (TestNotNull(TEXT("Reparsed Added field"), Added.Get()))
		{
			const TSharedPtr<const FVerseCodeModelLogicValue> Logic =
				CastNode<FVerseCodeModelLogicValue>(Added->GetValue().Pin());
			if (TestNotNull(TEXT("Reparsed Added is a logic"), Logic.Get()))
			{
				TestTrue(TEXT("Reparsed Added"), Logic->GetValue());
			}
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class body with no members at all, where there is no sibling declaration to follow.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddFieldToEmptyClassTest, "System.VerseCodeModel.Class.AddFieldToEmptyClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddFieldToEmptyClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			empty_field_subject<public> := class {}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("empty_field_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		TestEqual(TEXT("Field count"), Class->GetFields().Num(), 0);

		const TSharedRef<FVerseCodeModelValue> Value = FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(0.5);
		if (!TestTrue(TEXT("Added"), Class->AddField(TEXT("Added"), Value).IsValid()))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("empty_field_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The declaration is added"), UpdatedSourceText.Contains(TEXT("Added<public>:float = 0.5")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("empty_field_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 1);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Renaming a field: the handle survives, the value comes with it, and renaming back reports unmodified,
// since the model records the name the field was extracted under rather than the rename itself.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameFieldTest, "System.VerseCodeModel.Class.RenameField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		rename_field_subject<public> := class:
		    Original<public>:int = 1
		    Kept<public>:int = 2
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("rename_field_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("An untouched class is not modified"), Class->IsModified());

	const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(TEXT("Original")).Pin();
	if (!TestNotNull(TEXT("Original field"), Field.Get()))
	{
		return false;
	}

	if (!TestTrue(TEXT("Original renamed"), Class->RenameField(TEXT("Original"), TEXT("Renamed")).bOk))
	{
		return false;
	}

	TestEqual(TEXT("Renamed name"), Field->GetName().ToString(), FString(TEXT("Renamed")));
	TestTrue(TEXT("Renaming a field modifies it"), Field->IsModified());
	TestTrue(TEXT("Renaming a field modifies the class"), Class->IsModified());
	TestFalse(TEXT("Original is gone"), Class->GetField(TEXT("Original")).IsValid());
	TestEqual(TEXT("Field count"), Class->GetFields().Num(), 2);
	TestIntField(*this, *Class, TEXT("Renamed"), TEXT("Model"), 1);
	TestIntField(*this, *Class, TEXT("Kept"), TEXT("Model"), 2);

	TestTrue(TEXT("Renamed renamed back"), Class->RenameField(TEXT("Renamed"), TEXT("Original")).bOk);
	TestFalse(TEXT("A field renamed back is not modified"), Field->IsModified());
	TestFalse(TEXT("A class whose rename was undone is not modified"), Class->IsModified());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A build completing while a rename is pending puts the source's name back, the same way it puts the
// source's value back, so the field has nothing left to write.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameFieldDiscardedByBuildTest, "System.VerseCodeModel.Class.RenameFieldDiscardedByBuild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameFieldDiscardedByBuildTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		rename_field_build_subject<public> := class:
		    Original<public>:int = 1
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("rename_field_build_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	FString BaselineSourceText;
	if (!TestTrue(TEXT("Baseline regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(Class->GetVersePath(), BaselineSourceText)))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(TEXT("Original")).Pin();
	if (!TestNotNull(TEXT("Original field"), Field.Get())
		|| !TestTrue(TEXT("Original renamed"), Class->RenameField(TEXT("Original"), TEXT("Renamed")).bOk))
	{
		return false;
	}

	if (!TestTrue(TEXT("Rebuilt"), Scope.Recompile()))
	{
		return false;
	}

	TestEqual(TEXT("The build put the source's name back"), Field->GetName().ToString(), FString(TEXT("Original")));
	TestFalse(TEXT("The field is not modified"), Field->IsModified());
	TestFalse(TEXT("The class is not modified"), Class->IsModified());
	TestTrue(TEXT("Original is back"), Class->GetField(TEXT("Original")).IsValid());
	TestFalse(TEXT("Renamed is gone"), Class->GetField(TEXT("Renamed")).IsValid());

	FString SourceText;
	if (TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(Class->GetVersePath(), SourceText)))
	{
		TestEqual(TEXT("The source is unchanged"), SourceText, BaselineSourceText);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// What RenameField refuses, and the one it accepts without doing anything.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameFieldRefusalsTest, "System.VerseCodeModel.Class.RenameFieldRefusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameFieldRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		rename_field_refusal_subject<public> := class:
		    Existing<public>:int = 1
		    Other<public>:int = 2
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("rename_field_refusal_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("A name not declared is refused"),
		Class->RenameField(TEXT("NeverThere"), TEXT("Renamed")).bOk);
	TestFalse(TEXT("A name Verse cannot spell is refused"),
		Class->RenameField(TEXT("Existing"), TEXT("Not A Name")).bOk);
	TestFalse(TEXT("A name already declared is refused"),
		Class->RenameField(TEXT("Existing"), TEXT("Other")).bOk);
	TestTrue(TEXT("The name it already carries is accepted"),
		Class->RenameField(TEXT("Existing"), TEXT("Existing")).bOk);

	TestFalse(TEXT("A refused rename leaves the class unmodified"), Class->IsModified());
	TestTrue(TEXT("Existing is still there"), Class->GetField(TEXT("Existing")).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A rename that only changes the case of the name. Verse names are case-sensitive while FName equality
// is not, so every step has to see a different name: the rename itself, the lookups, the modified
// state and the patch the writer emits.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameFieldCaseOnlyTest, "System.VerseCodeModel.Class.RenameFieldCaseOnly", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameFieldCaseOnlyTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			rename_field_case_only_subject<public> := class:
			    Count<public>:int = 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class =
			Scope.FindSubjectClass(*this, TEXT("rename_field_case_only_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(TEXT("Count")).Pin();
		if (!TestNotNull(TEXT("Count field"), Field.Get()))
		{
			return false;
		}

		TestFalse(TEXT("A lookup with the wrong case finds nothing"), Class->GetField(TEXT("COUNT")).IsValid());

		if (!TestTrue(TEXT("Count renamed to COUNT"), Class->RenameField(TEXT("Count"), TEXT("COUNT")).bOk))
		{
			return false;
		}

		TestEqual(TEXT("Renamed name"), Field->GetName().ToString(), FString(TEXT("COUNT")));
		TestTrue(TEXT("A case-only rename modifies the field"), Field->IsModified());
		TestTrue(TEXT("A case-only rename modifies the class"), Class->IsModified());
		TestFalse(TEXT("Count is gone"), Class->GetField(TEXT("Count")).IsValid());
		TestTrue(TEXT("COUNT is there"), Class->GetField(TEXT("COUNT")).IsValid());

		if (!Scope.RegenerateSource(*this, TEXT("rename_field_case_only_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The declaration carries the new case"),
		UpdatedSourceText.Contains(TEXT("COUNT<public>:int = 1"), ESearchCase::CaseSensitive));
	TestFalse(TEXT("The old case is gone"),
		UpdatedSourceText.Contains(TEXT("Count<public>"), ESearchCase::CaseSensitive));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class =
			Reparsed.FindSubjectClass(*this, TEXT("rename_field_case_only_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 1);
		TestFalse(TEXT("Reparsed Count is gone"), Class->GetField(TEXT("Count")).IsValid());
		TestIntField(*this, *Class, TEXT("COUNT"), TEXT("Reparsed"), 1);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Regenerating source for a renamed field, with a value edit on the same field: the name and the value
// are two patches into one declaration, and the <public> specifier hangs off the name being rewritten.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateRenamedFieldTest, "System.VerseCodeModel.Class.RegenerateRenamedField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateRenamedFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_renamed_field_subject<public> := class:
			    Original<public>:int = 1
			    Kept<public>:int = 2
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class =
			Scope.FindSubjectClass(*this, TEXT("regenerate_renamed_field_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("Original renamed"), Class->RenameField(TEXT("Original"), TEXT("Renamed")).bOk))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(TEXT("Renamed")).Pin();
		if (!TestNotNull(TEXT("Renamed field"), Field.Get()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelIntValue> Int = CastNode<FVerseCodeModelIntValue>(Field->GetMutableValue().Pin());
		if (!TestNotNull(TEXT("Renamed is an int"), Int.Get()))
		{
			return false;
		}

		Int->SetValue(7);

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_renamed_field_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The declaration carries the new name and the new value"),
		UpdatedSourceText.Contains(TEXT("Renamed<public>:int = 7")));
	TestFalse(TEXT("The old name is gone"), UpdatedSourceText.Contains(TEXT("Original")));
	TestTrue(TEXT("The other member is untouched"),
		UpdatedSourceText.Contains(TEXT("Kept<public>:int = 2")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class =
			Reparsed.FindSubjectClass(*this, TEXT("regenerate_renamed_field_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 2);
		TestFalse(TEXT("Reparsed Original is gone"), Class->GetField(TEXT("Original")).IsValid());
		TestIntField(*this, *Class, TEXT("Renamed"), TEXT("Reparsed"), 7);
		TestIntField(*this, *Class, TEXT("Kept"), TEXT("Reparsed"), 2);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The two declaration shapes that do not hold their name directly: one the source leaves unset, which a
// rename must not hand an initializer, and a `var`, whose keyword wraps the declaration.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateRenamedDeclarationsTest, "System.VerseCodeModel.Class.RegenerateRenamedDeclarations", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateRenamedDeclarationsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_renamed_declarations_subject<public> := class:
			    NoInit<public>:int
			    var Mutable<public>:int = 3
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class =
			Scope.FindSubjectClass(*this, TEXT("regenerate_renamed_declarations_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("NoInit renamed"), Class->RenameField(TEXT("NoInit"), TEXT("RenamedUnset")).bOk)
			|| !TestTrue(TEXT("Mutable renamed"), Class->RenameField(TEXT("Mutable"), TEXT("RenamedVar")).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_renamed_declarations_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The unset declaration carries the new name"),
		UpdatedSourceText.Contains(TEXT("RenamedUnset<public>:int")));
	TestFalse(TEXT("A rename does not give the unset declaration a value"),
		UpdatedSourceText.Contains(TEXT("RenamedUnset<public>:int =")));
	TestTrue(TEXT("The var declaration carries the new name"),
		UpdatedSourceText.Contains(TEXT("var RenamedVar<public>:int = 3")));
	TestFalse(TEXT("The old names are gone"),
		UpdatedSourceText.Contains(TEXT("NoInit")) || UpdatedSourceText.Contains(TEXT("Mutable")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class =
			Reparsed.FindSubjectClass(*this, TEXT("regenerate_renamed_declarations_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 2);
		TestIntField(*this, *Class, TEXT("RenamedUnset"), TEXT("Reparsed"), 0);
		TestIntField(*this, *Class, TEXT("RenamedVar"), TEXT("Reparsed"), 3);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A rename onto the name of a field removed in the same edit, which is what proves the writer matches
// the source by the name each field was extracted under rather than by the one it now carries.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateRenameOntoRemovedTest, "System.VerseCodeModel.Class.RegenerateRenameOntoRemoved", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateRenameOntoRemovedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_rename_onto_removed_subject<public> := class:
			    Dropped<public>:int = 1
			    Other<public>:int = 2
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class =
			Scope.FindSubjectClass(*this, TEXT("regenerate_rename_onto_removed_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("Dropped removed"), Class->RemoveField(TEXT("Dropped")).bOk)
			|| !TestTrue(TEXT("Other renamed"), Class->RenameField(TEXT("Other"), TEXT("Dropped")).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_rename_onto_removed_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The surviving member took over the name"),
		UpdatedSourceText.Contains(TEXT("Dropped<public>:int = 2")));
	TestFalse(TEXT("The removed declaration is gone"),
		UpdatedSourceText.Contains(TEXT("Dropped<public>:int = 1")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class =
			Reparsed.FindSubjectClass(*this, TEXT("regenerate_rename_onto_removed_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 1);
		TestIntField(*this, *Class, TEXT("Dropped"), TEXT("Reparsed"), 2);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Changing a field's type: the type name and the value both come from the value handed in, and the field
// reports modified even though the new value has no original of its own to differ from.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelChangeFieldTypeTest, "System.VerseCodeModel.Class.ChangeFieldType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelChangeFieldTypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		change_field_type_subject<public> := class:
		    Count<public>:int = 5
		    Kept<public>:int = 2
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("change_field_type_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("An untouched class is not modified"), Class->IsModified());

	const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(TEXT("Count")).Pin();
	if (!TestNotNull(TEXT("Count field"), Field.Get()))
	{
		return false;
	}

	if (!TestTrue(TEXT("Count retyped"),
			Field->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(2.5))))
	{
		return false;
	}

	TestEqual(TEXT("Count type name"), Field->GetValue().Pin()->GetDeclaredType().ToDisplayText(), FString(TEXT("float")));
	TestTrue(TEXT("Retyping a field modifies it"), Field->IsModified());
	TestTrue(TEXT("Retyping a field modifies the class"), Class->IsModified());
	TestFloatField(*this, *Class, TEXT("Count"), TEXT("Model"), 2.5);
	TestIntField(*this, *Class, TEXT("Kept"), TEXT("Model"), 2);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// What ChangeType refuses, and the type it already carries, which is accepted without taking the value -
// a dropdown reselecting the current type must not quietly reset the member.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelChangeFieldTypeRefusalsTest, "System.VerseCodeModel.Class.ChangeFieldTypeRefusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelChangeFieldTypeRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		change_refusal_part<public> := class<concrete>:
		    Count<public>:int = 2

		change_field_type_refusal_subject<public> := class:
		    Count<public>:int = 5
		    Counts<public>:[]int = array{1}
		    Part<public>:change_refusal_part = change_refusal_part{}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class =
		Scope.FindSubjectClass(*this, TEXT("change_field_type_refusal_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(TEXT("Count")).Pin();
	const TSharedPtr<FVerseCodeModelField> Counts = Class->GetMutableField(TEXT("Counts")).Pin();
	if (!TestNotNull(TEXT("Count field"), Field.Get()) || !TestNotNull(TEXT("Counts field"), Counts.Get()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelValue> CountsValue = Counts->GetMutableValue().Pin();
	if (!TestNotNull(TEXT("Counts value"), CountsValue.Get()))
	{
		return false;
	}

	TestFalse(TEXT("An array declared as a type the model cannot write is refused"),
		Field->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
			TArray<TSharedRef<FVerseCodeModelValue>>(),
			FVerseCodeModelDefaultValue(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(0)),
			FVerseCodeModelType::Unsupported(TEXT("[int]int")))));
	TestFalse(TEXT("An array with an element Verse cannot spell is refused"),
		Field->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
			TArray<TSharedRef<FVerseCodeModelValue>>{FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(std::numeric_limits<double>::infinity())},
			FVerseCodeModelDefaultValue(FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(0.0)))));
	TestEqual(TEXT("A refused type change leaves the type name"), Field->GetValue().Pin()->GetDeclaredType().ToDisplayText(), FString(TEXT("int")));

	const TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> NoMembers;
	TestFalse(TEXT("An archetype naming no class is refused"),
		Field->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(
			UE::Core::FVersePath(), TArray<FVerseCodeModelType>(), NoMembers,
			FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("change_refusal_part"))), /*bInCanInstantiate*/ true)));
	TestFalse(TEXT("An archetype declared as a type the model cannot write is refused"),
		Field->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(
			FVerseCodeModelTestScope::MakeTestVersePath(TEXT("change_refusal_part")), TArray<FVerseCodeModelType>(), NoMembers,
			FVerseCodeModelType::Unsupported(TEXT("any")), /*bInCanInstantiate*/ true)));

	TestTrue(TEXT("The type it already carries is accepted"),
		Field->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(9)));
	TestIntField(*this, *Class, TEXT("Count"), TEXT("Model"), 5);
	TestFalse(TEXT("None of them leaves the class modified"), Class->IsModified());

	// Reselecting a class must keep the members the row has been edited through, not reset them.
	const TSharedPtr<FVerseCodeModelField> Part = Class->GetMutableField(TEXT("Part")).Pin();
	if (TestNotNull(TEXT("Part field"), Part.Get()))
	{
		if (const TSharedPtr<FVerseCodeModelArchetypeValue> Held =
				FindFieldArchetype(*this, *Class, TEXT("Part"), TEXT("Model")))
		{
			TestTrue(TEXT("Count set"), Held->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Count"), 7).bOk);
		}

		const TSharedPtr<FVerseCodeModelValue> SameClass = Scope.GetCodeModel().MakeValueForClass(
			FVerseCodeModelTestScope::MakeTestVersePath(TEXT("change_refusal_part")));
		if (TestNotNull(TEXT("Archetype value"), SameClass.Get()))
		{
			TestTrue(TEXT("The class it already carries is accepted"), Part->ChangeType(SameClass.ToSharedRef()));
		}

		if (const TSharedPtr<FVerseCodeModelArchetypeValue> Held =
				FindFieldArchetype(*this, *Class, TEXT("Part"), TEXT("Model")))
		{
			TestMember<FVerseCodeModelIntValue>(*this, *Held, TEXT("Count"), TEXT("Kept"), 7);
		}
	}

	// Reselecting an array type must keep the elements the row has been edited through, too.
	if (FVerseCodeModelArrayValue* Array = CastNode<FVerseCodeModelArrayValue>(CountsValue.Get()))
	{
		TestTrue(TEXT("Counts[0] set"), Array->TrySetElementValue<FVerseCodeModelIntValue>(0, 4).bOk);
		TestTrue(TEXT("The array type it already carries is accepted"),
			Counts->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
				TArray<TSharedRef<FVerseCodeModelValue>>(),
				FVerseCodeModelDefaultValue(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(0)))));
		TestTrue(TEXT("The array value is kept"), Counts->GetValue().Pin().Get() == CountsValue.Get());
		TestEqual(TEXT("Kept Counts elements"), Array->GetElementNum(), 1);
	}
	else
	{
		AddError(TEXT("Counts is not an array"));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Regenerating source for fields retyped to and from an array.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateChangedFieldTypeToArrayTest, "System.VerseCodeModel.Class.RegenerateChangedFieldTypeToArray", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateChangedFieldTypeToArrayTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regen_retype_array_subject<public> := class:
			    Count<public>:int = 5
			    Counts<public>:[]int = array{1, 2}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("regen_retype_array_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Count = Class->GetMutableField(TEXT("Count")).Pin();
		const TSharedPtr<FVerseCodeModelField> Counts = Class->GetMutableField(TEXT("Counts")).Pin();
		if (!TestNotNull(TEXT("Count field"), Count.Get()) || !TestNotNull(TEXT("Counts field"), Counts.Get()))
		{
			return false;
		}

		TestTrue(TEXT("Count retyped to an array"), Count->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
			TArray<TSharedRef<FVerseCodeModelValue>>{FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString(TEXT("a")))},
			FVerseCodeModelDefaultValue(FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString())))));
		TestTrue(TEXT("Counts retyped away from an array"),
			Counts->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)));

		if (!Scope.RegenerateSource(*this, TEXT("regen_retype_array_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString StrippedSourceText = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("Count is declared as an array"),
		StrippedSourceText.Contains(TEXT("Count<public>:[]string=array{\"a\"}")));
	TestTrue(TEXT("Counts is declared as an int"), StrippedSourceText.Contains(TEXT("Counts<public>:int=3")));
	TestTrue(TEXT("The retyped array keeps its own line"), UpdatedSourceText.Contains(TEXT("Count<public>:[]string = array {\"a\"}\n")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("regen_retype_array_subject")))
	{
		TestIntField(*this, *Class, TEXT("Counts"), TEXT("Reparsed"), 3);

		const TSharedPtr<const FVerseCodeModelField> CountField = Class->GetField(TEXT("Count")).Pin();
		const TSharedPtr<const FVerseCodeModelArrayValue> Count =
			CountField.IsValid() ? CastNode<FVerseCodeModelArrayValue>(CountField->GetValue().Pin()) : nullptr;
		if (TestNotNull(TEXT("Reparsed Count is an array"), Count.Get()) && TestEqual(TEXT("Reparsed Count element count"), Count->GetElementNum(), 1))
		{
			const TSharedPtr<const FVerseCodeModelStringValue> Element =
				CastNode<FVerseCodeModelStringValue>(Count->GetElementValue(0).Pin());
			if (TestNotNull(TEXT("Reparsed Count[0] is a string"), Element.Get()))
			{
				TestEqual(TEXT("Reparsed Count[0]"), Element->GetValue(), FString(TEXT("a")));
			}
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Regenerating source for a retyped field. `Signed` is the case a text patch cannot express: the sign of
// a negated literal lives in its parent, so the whole negation has to go. `Count` is also renamed, which
// puts a name patch and two node replacements in one declaration.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateChangedFieldTypeTest, "System.VerseCodeModel.Class.RegenerateChangedFieldType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateChangedFieldTypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_changed_type_subject<public> := class:
			    Count<public>:int = 5
			    Signed<public>:int = -7
			    Kept<public>:int = 2
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class =
			Scope.FindSubjectClass(*this, TEXT("regenerate_changed_type_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Count = Class->GetMutableField(TEXT("Count")).Pin();
		const TSharedPtr<FVerseCodeModelField> Signed = Class->GetMutableField(TEXT("Signed")).Pin();
		if (!TestNotNull(TEXT("Count field"), Count.Get()) || !TestNotNull(TEXT("Signed field"), Signed.Get()))
		{
			return false;
		}

		if (!TestTrue(TEXT("Count retyped"),
				Count->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(2.5)))
			|| !TestTrue(TEXT("Count renamed"), Class->RenameField(TEXT("Count"), TEXT("Renamed")).bOk)
			|| !TestTrue(TEXT("Signed retyped"),
				Signed->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(TEXT("hi")))))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regenerate_changed_type_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	// With the line break, because a replaced value node that drops its own would put the next member on
	// the same line - which still compiles, so a round trip alone cannot catch it.
	TestTrue(TEXT("The retyped and renamed declaration keeps its own line"),
		UpdatedSourceText.Contains(TEXT("Renamed<public>:float = 2.5\n")));
	TestTrue(TEXT("The negation is gone with the old value"),
		UpdatedSourceText.Contains(TEXT("Signed<public>:string = \"hi\"\n")));
	TestFalse(TEXT("No stray sign is left behind"), UpdatedSourceText.Contains(TEXT("-\"hi\"")));
	TestTrue(TEXT("The other member is untouched"), UpdatedSourceText.Contains(TEXT("Kept<public>:int = 2")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class =
			Reparsed.FindSubjectClass(*this, TEXT("regenerate_changed_type_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 3);
		TestFloatField(*this, *Class, TEXT("Renamed"), TEXT("Reparsed"), 2.5);
		TestStringField(*this, *Class, TEXT("Signed"), TEXT("Reparsed"), TEXT("hi"));
		TestIntField(*this, *Class, TEXT("Kept"), TEXT("Reparsed"), 2);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The two declaration shapes whose type does not sit beside the value: one the source leaves unset, where
// the new value has to be inserted after the type is replaced, and a `var`.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateChangedDeclarationTypesTest, "System.VerseCodeModel.Class.RegenerateChangedDeclarationTypes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateChangedDeclarationTypesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_changed_declaration_types_subject<public> := class:
			    NoInit<public>:int
			    var Mutable<public>:int = 3
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class =
			Scope.FindSubjectClass(*this, TEXT("regenerate_changed_declaration_types_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> NoInit = Class->GetMutableField(TEXT("NoInit")).Pin();
		const TSharedPtr<FVerseCodeModelField> Mutable = Class->GetMutableField(TEXT("Mutable")).Pin();
		if (!TestNotNull(TEXT("NoInit field"), NoInit.Get()) || !TestNotNull(TEXT("Mutable field"), Mutable.Get()))
		{
			return false;
		}

		if (!TestTrue(TEXT("NoInit retyped"),
				NoInit->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(2.5)))
			|| !TestTrue(TEXT("Mutable retyped"),
				Mutable->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelLogicValue>(true))))
		{
			return false;
		}

		if (!Scope.RegenerateSource(
				*this, TEXT("regenerate_changed_declaration_types_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The unset declaration takes the new type and a value"),
		UpdatedSourceText.Contains(TEXT("NoInit<public>:float = 2.5\n")));
	TestTrue(TEXT("The var declaration keeps its keyword"),
		UpdatedSourceText.Contains(TEXT("var Mutable<public>:logic = true")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class =
			Reparsed.FindSubjectClass(*this, TEXT("regenerate_changed_declaration_types_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 2);
		TestFloatField(*this, *Class, TEXT("NoInit"), TEXT("Reparsed"), 2.5);

		const TSharedPtr<const FVerseCodeModelField> Mutable = Class->GetField(TEXT("Mutable")).Pin();
		if (TestNotNull(TEXT("Reparsed Mutable field"), Mutable.Get()))
		{
			TestEqual(TEXT("Reparsed Mutable type name"), Mutable->GetValue().Pin()->GetDeclaredType().ToDisplayText(), FString(TEXT("logic")));

			const TSharedPtr<const FVerseCodeModelLogicValue> Logic =
				CastNode<FVerseCodeModelLogicValue>(Mutable->GetValue().Pin());
			if (TestNotNull(TEXT("Reparsed Mutable is a logic"), Logic.Get()))
			{
				TestTrue(TEXT("Reparsed Mutable"), Logic->GetValue());
			}
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Declaring a class as a field of another class: the value a class converts to, and the field it makes.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassFieldTest, "System.VerseCodeModel.Class.AddClassField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		add_class_field_part<public> := class<concrete>:
		    Count<public>:int = 2
		    Scale<public>:float = 0.5

		add_class_field_subject<public> := class:
		    Existing<public>:int = 1
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Part = Scope.FindSubjectClass(*this, TEXT("add_class_field_part"));
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("add_class_field_subject"));
	if (!Part.IsValid() || !Subject.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelValue> Value = Scope.GetCodeModel().MakeValueForClass(
		FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_field_part")));
	if (!TestNotNull(TEXT("Archetype value"), Value.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Archetype =
		CastNode<FVerseCodeModelArchetypeValue>(Value);
	if (!TestNotNull(TEXT("The value is an archetype"), Archetype.Get()))
	{
		return false;
	}

	TestEqual(TEXT("Archetype class"), Archetype->GetTypeVersePath().ToString(),
		FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_field_part")).ToString());
	TestEqual(TEXT("Archetype declared type"), Archetype->GetDeclaredType().ToDisplayText(),
		FString(TEXT("add_class_field_part")));
	TestEqual(TEXT("Archetype member count"), Archetype->GetElementNum(), 2);
	TestMember<FVerseCodeModelIntValue>(*this, *Archetype, TEXT("Count"), TEXT("Value"), 2);
	TestMember<FVerseCodeModelFloatValue>(*this, *Archetype, TEXT("Scale"), TEXT("Value"), 0.5);

	TestFalse(TEXT("An untouched class is not modified"), Subject->IsModified());

	const TSharedPtr<FVerseCodeModelField> Added =
		Subject->AddField(TEXT("Part"), Value.ToSharedRef()).Pin();
	if (!TestNotNull(TEXT("Added field"), Added.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Adding a field modifies the class"), Subject->IsModified());
	TestEqual(TEXT("Field count"), Subject->GetFields().Num(), 2);
	TestEqual(TEXT("Added type name"), Added->GetValue().Pin()->GetDeclaredType().ToDisplayText(),
		FString(TEXT("add_class_field_part")));
	TestEqual(TEXT("Added Verse path"), Added->GetVersePath().ToString(),
		MakeChildVersePath(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_field_subject")), TEXT("Part")).ToString());

	// The members are copies, so editing the new field cannot reach the class it was made from.
	if (const TSharedPtr<FVerseCodeModelArchetypeValue> Held =
			FindFieldArchetype(*this, *Subject, TEXT("Part"), TEXT("Model")))
	{
		TestTrue(TEXT("Count set"), Held->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Count"), 9).bOk);
		TestIntField(*this, *Part, TEXT("Count"), TEXT("Part"), 2);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The converted value is the one extraction would have built for a field of that type. These are two
// implementations of the same rule - MakeValueForClass reads the model, MakeArchetypeChildren reads the
// class - so this is what catches them drifting apart.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeValueMatchesExtractionTest, "System.VerseCodeModel.Class.ArchetypeValueMatchesExtraction", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeValueMatchesExtractionTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		match_part<public> := class<concrete>:
		    Count<public>:int = 2
		    Scale<public>:float = 0.5

		match_subject<public> := class:
		    Part<public>:match_part = match_part{}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("match_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelValue> Converted = Scope.GetCodeModel().MakeValueForClass(
		FVerseCodeModelTestScope::MakeTestVersePath(TEXT("match_part")));
	if (!TestNotNull(TEXT("Archetype value"), Converted.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> Field = Subject->GetField(TEXT("Part")).Pin();
	if (!TestNotNull(TEXT("Extracted field"), Field.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelValue> Extracted = Field->GetValue().Pin();
	if (!TestNotNull(TEXT("Extracted value"), Extracted.Get()))
	{
		return false;
	}

	TestTrue(TEXT("The converted value equals the extracted one"), Converted->Equals(*Extracted));
	TestTrue(TEXT("The extracted value equals the converted one"), Extracted->Equals(*Converted));

	// Not part of Equals, and the two derive it differently: the path's last step here, the compiler's
	// own spelling of the type there.
	TestEqual(TEXT("Declared type"), Converted->GetDeclaredType().ToDisplayText(), Extracted->GetDeclaredType().ToDisplayText());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Regenerating source for an added class field. No writer change was needed for this: the node builder
// already spelled archetypes for arguments and array elements.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateAddedClassFieldTest, "System.VerseCodeModel.Class.RegenerateAddedClassField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateAddedClassFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regen_class_field_part<public> := class<concrete>:
			    Count<public>:int = 2
			    Scale<public>:float = 0.5

			regen_class_field_subject<public> := class:
			    Existing<public>:int = 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Subject =
			Scope.FindSubjectClass(*this, TEXT("regen_class_field_subject"));
		if (!Subject.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelValue> Value = Scope.GetCodeModel().MakeValueForClass(
			FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regen_class_field_part")));
		if (!TestNotNull(TEXT("Archetype value"), Value.Get()))
		{
			return false;
		}

		if (!TestTrue(TEXT("Added"), Subject->AddField(TEXT("Part"), Value.ToSharedRef()).IsValid()))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regen_class_field_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	// Every member equals its declaration's default, so the archetype carries no arguments at all.
	TestTrue(TEXT("The declaration is added"), StripWhitespace(UpdatedSourceText).Contains(
		TEXT("Part<public>:regen_class_field_part=regen_class_field_part{}")));
	TestTrue(TEXT("The member it follows keeps its own line"),
		UpdatedSourceText.Contains(TEXT("Existing<public>:int = 1\n")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class =
			Reparsed.FindSubjectClass(*this, TEXT("regen_class_field_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 2);
		TestIntField(*this, *Class, TEXT("Existing"), TEXT("Reparsed"), 1);

		if (const TSharedPtr<FVerseCodeModelArchetypeValue> Held =
				FindFieldArchetype(*this, *Class, TEXT("Part"), TEXT("Reparsed")))
		{
			TestMember<FVerseCodeModelIntValue>(*this, *Held, TEXT("Count"), TEXT("Reparsed"), 2);
			TestMember<FVerseCodeModelFloatValue>(*this, *Held, TEXT("Scale"), TEXT("Reparsed"), 0.5);
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An added class field whose member was edited before the save. The argument that differs from the
// member's default is the only one written, which is the same rule an existing archetype field follows.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateAddedClassFieldArgumentTest, "System.VerseCodeModel.Class.RegenerateAddedClassFieldArgument", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateAddedClassFieldArgumentTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regen_arg_part<public> := class<concrete>:
			    Count<public>:int = 2
			    Scale<public>:float = 0.5

			regen_arg_subject<public> := class:
			    Existing<public>:int = 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("regen_arg_subject"));
		if (!Subject.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelValue> Value = Scope.GetCodeModel().MakeValueForClass(
			FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regen_arg_part")));
		if (!TestNotNull(TEXT("Archetype value"), Value.Get()))
		{
			return false;
		}

		if (!TestTrue(TEXT("Added"), Subject->AddField(TEXT("Part"), Value.ToSharedRef()).IsValid()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Held =
			FindFieldArchetype(*this, *Subject, TEXT("Part"), TEXT("Model"));
		if (!Held.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("Count set"),
				Held->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Count"), 7).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regen_arg_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Compacted = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("The edited member is written"),
		Compacted.Contains(TEXT("Part<public>:regen_arg_part=regen_arg_part{Count:=7}")));
	TestFalse(TEXT("The untouched member is left to its declaration's default"),
		Compacted.Contains(TEXT("Scale:=")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("regen_arg_subject")))
	{
		if (const TSharedPtr<FVerseCodeModelArchetypeValue> Held =
				FindFieldArchetype(*this, *Class, TEXT("Part"), TEXT("Reparsed")))
		{
			TestMember<FVerseCodeModelIntValue>(*this, *Held, TEXT("Count"), TEXT("Reparsed"), 7);
			TestMember<FVerseCodeModelFloatValue>(*this, *Held, TEXT("Scale"), TEXT("Reparsed"), 0.5);
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Retyping a field to a class and back. The value is replaced wholesale either way, so what the field
// holds afterwards is the new type's own default rather than anything carried across.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelChangeFieldTypeToClassTest, "System.VerseCodeModel.Class.ChangeFieldTypeToClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelChangeFieldTypeToClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		change_to_class_part<public> := class<concrete>:
		    Count<public>:int = 2
		    Scale<public>:float = 0.5

		change_to_class_subject<public> := class:
		    Existing<public>:int = 1
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("change_to_class_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(TEXT("Existing")).Pin();
	const TSharedPtr<FVerseCodeModelValue> Value = Scope.GetCodeModel().MakeValueForClass(
		FVerseCodeModelTestScope::MakeTestVersePath(TEXT("change_to_class_part")));
	if (!TestNotNull(TEXT("Existing field"), Field.Get()) || !TestNotNull(TEXT("Archetype value"), Value.Get()))
	{
		return false;
	}

	TestFalse(TEXT("An untouched class is not modified"), Class->IsModified());

	if (!TestTrue(TEXT("Retyped to a class"), Field->ChangeType(Value.ToSharedRef())))
	{
		return false;
	}

	TestTrue(TEXT("Retyping modifies the field"), Field->IsModified());
	TestTrue(TEXT("Retyping modifies the class"), Class->IsModified());
	TestEqual(TEXT("Declared type"), Field->GetValue().Pin()->GetDeclaredType().ToDisplayText(),
		FString(TEXT("change_to_class_part")));

	if (const TSharedPtr<FVerseCodeModelArchetypeValue> Held =
			FindFieldArchetype(*this, *Class, TEXT("Existing"), TEXT("Model")))
	{
		TestEqual(TEXT("Archetype class"), Held->GetTypeVersePath().ToString(),
			FVerseCodeModelTestScope::MakeTestVersePath(TEXT("change_to_class_part")).ToString());
		TestEqual(TEXT("Archetype member count"), Held->GetElementNum(), 2);
		TestMember<FVerseCodeModelIntValue>(*this, *Held, TEXT("Count"), TEXT("Model"), 2);
		TestMember<FVerseCodeModelFloatValue>(*this, *Held, TEXT("Scale"), TEXT("Model"), 0.5);
	}

	// And back out again, which is the direction nothing covered before.
	TestTrue(TEXT("Retyped back to an int"),
		Field->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)));
	TestIntField(*this, *Class, TEXT("Existing"), TEXT("Model"), 3);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Regenerating source for both retype directions in one save: the type identifier is replaced either
// way, and the initializer is replaced by a `type{...}` node one way and by a literal the other.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateChangedFieldTypeToClassTest, "System.VerseCodeModel.Class.RegenerateChangedFieldTypeToClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateChangedFieldTypeToClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regen_to_class_part<public> := class<concrete>:
			    Count<public>:int = 2

			regen_to_class_subject<public> := class:
			    Plain<public>:int = 5
			    Back<public>:regen_to_class_part = regen_to_class_part{Count := 7}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("regen_to_class_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Plain = Class->GetMutableField(TEXT("Plain")).Pin();
		const TSharedPtr<FVerseCodeModelField> Back = Class->GetMutableField(TEXT("Back")).Pin();
		const TSharedPtr<FVerseCodeModelValue> Value = Scope.GetCodeModel().MakeValueForClass(
			FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regen_to_class_part")));
		if (!TestNotNull(TEXT("Plain field"), Plain.Get())
			|| !TestNotNull(TEXT("Back field"), Back.Get())
			|| !TestNotNull(TEXT("Archetype value"), Value.Get()))
		{
			return false;
		}

		if (!TestTrue(TEXT("Plain retyped to a class"), Plain->ChangeType(Value.ToSharedRef()))
			|| !TestTrue(TEXT("Back retyped to an int"),
				Back->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3))))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("regen_to_class_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	// Every member equals its declaration's default, so the new initializer carries no arguments - and
	// the argument the old declaration carried goes with the value it belonged to.
	TestTrue(TEXT("Plain is declared as the class"), StripWhitespace(UpdatedSourceText).Contains(
		TEXT("Plain<public>:regen_to_class_part=regen_to_class_part{}")));
	TestTrue(TEXT("Back is declared as an int"), UpdatedSourceText.Contains(TEXT("Back<public>:int = 3")));
	TestFalse(TEXT("The old argument is gone"), UpdatedSourceText.Contains(TEXT("Count := 7")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("regen_to_class_subject")))
	{
		TestIntField(*this, *Class, TEXT("Back"), TEXT("Reparsed"), 3);

		if (const TSharedPtr<FVerseCodeModelArchetypeValue> Held =
				FindFieldArchetype(*this, *Class, TEXT("Plain"), TEXT("Reparsed")))
		{
			TestMember<FVerseCodeModelIntValue>(*this, *Held, TEXT("Count"), TEXT("Reparsed"), 2);
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class with a member that has no default of its own cannot be instantiated: the archetype would have
// to supply the value the declaration does not, which Verse rejects as script error 3600. Refused when
// the value is made, so that no such declaration is ever written.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMakeValueForClassRefusalsTest, "System.VerseCodeModel.Class.MakeValueForClassRefusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMakeValueForClassRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		gate_part<public> := class<concrete>:
		    Count<public>:int = 2

		gate_unset<public> := class:
		    Needed<public>:int

		gate_unwritable<public> := class:
		    Thing<public>:any

		gate_base<public> := class:
		    Inherited<public>:int

		gate_derived<public> := class(gate_base):
		    Count<public>:int = 2

		gate_abstract<public> := class<abstract>:
		    Count<public>:int = 2

		gate_holder<public> := class:
		    Held<public>:gate_abstract
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}


	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();

	TestNotNull(TEXT("A class whose members all have defaults is made"),
		CodeModel.MakeValueForClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gate_part"))).Get());

	// Its own unset member is supplied by an argument written from the value, so the class is usable.
	TestNotNull(TEXT("An unset member this class declares is made"),
		CodeModel.MakeValueForClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gate_unset"))).Get());

	// Neither of these can be supplied: an ancestor's declaration is not among an archetype's members,
	// and there is no value to write for a member this model cannot represent.
	TestNull(TEXT("An unset member with no value for its type is refused"),
		CodeModel.MakeValueForClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gate_unwritable"))).Get());
	TestNull(TEXT("An inherited unset member is refused"),
		CodeModel.MakeValueForClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gate_derived"))).Get());

	// The compiler rejects an archetype of an abstract class, whatever its members.
	TestNull(TEXT("An abstract class is refused"),
		CodeModel.MakeValueForClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gate_abstract"))).Get());

	// What the type list filters by, which is the same rule MakeValueForClass answers with.
	TestTrue(TEXT("Instantiable agrees"),
		CodeModel.Validation().CanInstantiateClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gate_part"))));
	TestTrue(TEXT("An unset member of its own agrees"),
		CodeModel.Validation().CanInstantiateClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gate_unset"))));
	TestFalse(TEXT("An unrepresentable unset member agrees"),
		CodeModel.Validation().CanInstantiateClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gate_unwritable"))));
	TestFalse(TEXT("An inherited unset member agrees"),
		CodeModel.Validation().CanInstantiateClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gate_derived"))));
	TestFalse(TEXT("An abstract class agrees"),
		CodeModel.Validation().CanInstantiateClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gate_abstract"))));
	TestFalse(TEXT("A path that is no class disagrees"),
		CodeModel.Validation().CanInstantiateClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("never_declared"))));

	// A declaration of the abstract class's type holds a value that stands in for it, which says the same.
	const TSharedPtr<const FVerseCodeModelClass> Holder = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gate_holder"))).Pin();
	const TSharedPtr<const FVerseCodeModelField> Held = Holder.IsValid() ? Holder->GetField(TEXT("Held")).Pin() : nullptr;
	const TSharedPtr<const FVerseCodeModelValue> HeldValue = Held.IsValid() ? Held->GetValue().Pin() : nullptr;
	const FVerseCodeModelArchetypeValue* HeldArchetype = CastNode<FVerseCodeModelArchetypeValue>(HeldValue.Get());
	TestTrue(TEXT("The value standing in for a declaration of an abstract class cannot be written as an archetype"), HeldArchetype != nullptr && !HeldArchetype->CanInstantiate());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A member with no default of its own is written rather than left out. The value it carries is the
// type's zero, which is exactly what the "equals its default" test would drop - and dropping it is what
// Verse rejects, since the declaration has no default to fall back on.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateUnsetMemberSuppliedTest, "System.VerseCodeModel.Class.RegenerateUnsetMemberSupplied", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateUnsetMemberSuppliedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			supplied_part<public> := class:
			    Needed<public>:int
			    Given<public>:float = 0.5

			supplied_subject<public> := class:
			    Existing<public>:int = 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("supplied_subject"));
		const TSharedPtr<FVerseCodeModelValue> Value = Scope.GetCodeModel().MakeValueForClass(
			FVerseCodeModelTestScope::MakeTestVersePath(TEXT("supplied_part")));
		if (!Class.IsValid() || !TestNotNull(TEXT("Archetype value"), Value.Get()))
		{
			return false;
		}

		if (!TestTrue(TEXT("Added"), Class->AddField(TEXT("Part"), Value.ToSharedRef()).IsValid()))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("supplied_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Compacted = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("The member with no default is supplied"), Compacted.Contains(TEXT("Needed:=0")));
	TestFalse(TEXT("The member with a default is left to it"), Compacted.Contains(TEXT("Given:=")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("supplied_subject")))
	{
		if (const TSharedPtr<FVerseCodeModelArchetypeValue> Held =
				FindFieldArchetype(*this, *Class, TEXT("Part"), TEXT("Reparsed")))
		{
			TestMember<FVerseCodeModelIntValue>(*this, *Held, TEXT("Needed"), TEXT("Reparsed"), 0);
			TestMember<FVerseCodeModelFloatValue>(*this, *Held, TEXT("Given"), TEXT("Reparsed"), 0.5);
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The model refuses every operation that would make the writer build an archetype it cannot spell: a
// value not proven instantiable, an element of such a class, and an override of a field holding one.
// The writer carries no check of its own, so these are what keep a save from writing source that would
// stop the file compiling - and a file that does not compile can no longer be extracted, so the model
// could not edit the mistake back out.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNonInstantiableRefusalsTest, "System.VerseCodeModel.Class.NonInstantiableRefusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNonInstantiableRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		unwritable_part<public> := class:
		    Thing<public>:any

		unwritable_base<public> := class:
		    Held<public>:unwritable_part = unwritable_part{Thing := 1}

		unwritable_subject<public> := class(unwritable_base):
		    Existing<public>:int = 1
		    Items<public>:[]unwritable_part = array{}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("unwritable_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	// Built by hand, since MakeValueForClass refuses this class outright - and a value nothing proved
	// instantiable is refused on those grounds alone.
	const TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> NoMembers;
	const TSharedRef<FVerseCodeModelValue> Unproven = FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(
		FVerseCodeModelTestScope::MakeTestVersePath(TEXT("unwritable_part")), NoMembers, /*bInCanInstantiate*/ false);

	TestFalse(TEXT("Declaring an unproven archetype is refused"),
		Class->AddField(TEXT("Part"), Unproven).IsValid());

	const TSharedRef<FVerseCodeModelValue> UnprovenArray = FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
		TArray<TSharedRef<FVerseCodeModelValue>>{Unproven},
		FVerseCodeModelDefaultValue(Unproven));

	TestFalse(TEXT("Declaring an array holding an unproven archetype is refused"),
		Class->AddField(TEXT("Parts"), UnprovenArray).IsValid());

	if (const TSharedPtr<FVerseCodeModelField> Existing = Class->GetMutableField(TEXT("Existing")).Pin())
	{
		TestFalse(TEXT("Retyping to an unproven archetype is refused"), Existing->ChangeType(Unproven));
		TestFalse(TEXT("Retyping to an array holding an unproven archetype is refused"), Existing->ChangeType(UnprovenArray));
	}

	// The element prototype the extractor built for this array names a class no archetype can spell.
	if (const TSharedPtr<FVerseCodeModelArrayValue> Items =
			CastNode<FVerseCodeModelArrayValue>(Class->GetMutableField(TEXT("Items")).Pin()->GetMutableValue().Pin()))
	{
		TestFalse(TEXT("Adding an element of such a class is refused"), Items->AddElement().IsValid());
		TestEqual(TEXT("The array is left alone"), Items->GetElementNum(), 0);
	}

	// Held is inherited and holds an archetype of that same class, so writing an override of it from the
	// value would drop the argument the ancestor supplied.
	TestFalse(TEXT("Overriding a field holding such a value is refused"),
		Class->RequestFieldOverride(TEXT("Held")).IsValid());

	TestFalse(TEXT("None of them modified the class"), Class->IsModified());
	TestEqual(TEXT("Member count"), Class->GetFields(EVerseCodeModelFieldFilter::All).Num(), 3);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A value this model cannot write to Verse source cannot become a field's type either.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelChangeTypeRefusesUnsupportedTest, "System.VerseCodeModel.Class.ChangeTypeRefusesUnsupported", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelChangeTypeRefusesUnsupportedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		change_unsupported_subject<public> := class:
		    Count<public>:int = 5
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("change_unsupported_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(TEXT("Count")).Pin();
	if (!TestNotNull(TEXT("Count field"), Field.Get()))
	{
		return false;
	}

	TestFalse(TEXT("An unsupported value is refused"),
		Field->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(TEXT("mystery"), FVerseCodeModelType::Unsupported(TEXT("mystery_type")))));
	TestEqual(TEXT("The type name is untouched"), Field->GetValue().Pin()->GetDeclaredType().ToDisplayText(), FString(TEXT("int")));
	TestFalse(TEXT("The field is not modified"), Field->IsModified());
	TestFalse(TEXT("The class is not modified"), Class->IsModified());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class declared inside an inline module: its path has the module as a step, and a regeneration
// patches it where it sits.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateInsideModuleTest, "System.VerseCodeModel.Class.RegenerateInsideModule", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateInsideModuleTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			module_outer<public> := module:
			    module_subject<public> := class:
			        Count<public>:int = 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("module_outer/module_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelIntValue> Count =
			ResolveMutableValueAs<FVerseCodeModelIntValue>(Class->GetMutableField(TEXT("Count")));
		if (!TestNotNull(TEXT("Count value"), Count.Get()))
		{
			return false;
		}

		Count->SetValue(4);

		if (!Scope.RegenerateSource(*this, TEXT("module_outer/module_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("module_outer/module_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestIntField(*this, *Class, TEXT("Count"), TEXT("Reparsed"), 4);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The exact file an insert produces. Every other regenerate test strips whitespace or reparses; this one
// pins the writer's indentation and line breaks, so a formatting regression has somewhere to fail.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInsertedFieldTextTest, "System.VerseCodeModel.Class.InsertedFieldText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInsertedFieldTextTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FScopedRegenerateBySplicing Splicing(true);

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		exact_insert_subject<public> := class:
		    Existing<public>:int = 1
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("exact_insert_subject"));
	if (!Class.IsValid() || !TestTrue(TEXT("Added"), Class->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid()))
	{
		return false;
	}

	FString UpdatedSourceText;
	if (!Scope.RegenerateSource(*this, TEXT("exact_insert_subject"), UpdatedSourceText))
	{
		return false;
	}

	TestEqual(TEXT("The exact text"), UpdatedSourceText, FString(TEXT(
		"\n"
		"\t\texact_insert_subject<public> := class:\n"
		"\t\t    Existing<public>:int = 1\n"
		"\t\t    Added<public>:int = 5\n"
		"\t")));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The exact file a removal produces: the declaration goes with its line, leaving no gap.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRemovedFieldTextTest, "System.VerseCodeModel.Class.RemovedFieldText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRemovedFieldTextTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FScopedRegenerateBySplicing Splicing(true);

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		exact_remove_subject<public> := class:
		    Existing<public>:int = 1
		    Gone<public>:int = 2
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("exact_remove_subject"));
	if (!Class.IsValid() || !TestTrue(TEXT("Removed"), Class->RemoveField(TEXT("Gone")).bOk))
	{
		return false;
	}

	FString UpdatedSourceText;
	if (!Scope.RegenerateSource(*this, TEXT("exact_remove_subject"), UpdatedSourceText))
	{
		return false;
	}

	TestEqual(TEXT("The exact text"), UpdatedSourceText, FString(TEXT(
		"\n"
		"\t\texact_remove_subject<public> := class:\n"
		"\t\t    Existing<public>:int = 1\n"
		"\t")));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
