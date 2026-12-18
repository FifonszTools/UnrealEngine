// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests
{

/** The named field of the named test class as a mutable array, with any failure already reported. */
static TSharedPtr<FVerseCodeModelArrayValue> FindMutableArray(
	FAutomationTestBase& Test,
	const FVerseCodeModelTestScope& Scope,
	const FString& ClassName,
	FName FieldName)
{
	const TSharedPtr<FVerseCodeModelClass> Class =
		Scope.GetCodeModel().FindClass(FVerseCodeModelTestScope::MakeTestVersePath(ClassName)).Pin();
	if (!Test.TestNotNull(TEXT("Class resolved"), Class.Get()))
	{
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(FieldName).Pin();
	if (!Test.TestNotNull(*FString::Printf(TEXT("%s field"), *FieldName.ToString()), Field.Get()))
	{
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Array =
		CastNode<FVerseCodeModelArrayValue>(Field->GetMutableValue().Pin());
	Test.TestNotNull(*FString::Printf(TEXT("%s is an array"), *FieldName.ToString()), Array.Get());
	return Array;
}

// Adding const on the way out is implicit, so the const flavour is the wrapper - no object in the chain
// is ever actually const, only the pointer handed back.
static TSharedPtr<const FVerseCodeModelArrayValue> FindArray(
	FAutomationTestBase& Test,
	const FVerseCodeModelTestScope& Scope,
	const FString& ClassName,
	FName FieldName)
{
	return FindMutableArray(Test, Scope, ClassName, FieldName);
}

/** Appends an element and sets it to an int, with any failure already reported. */
static void AddIntElement(FAutomationTestBase& Test, FVerseCodeModelArrayValue& Array, int64 Value)
{
	const TSharedPtr<FVerseCodeModelIntValue> Added =
		CastNode<FVerseCodeModelIntValue>(Array.AddElement().Pin());
	if (Test.TestNotNull(TEXT("The added element is an int"), Added.Get()))
	{
		Added->SetValue(Value);
	}
}

/** Asserts the array holds exactly these int elements, in order. */
static void TestIntElements(
	FAutomationTestBase& Test,
	const FVerseCodeModelArrayValue& Array,
	const FString& Label,
	const TArray<int64>& Expected)
{
	if (!Test.TestEqual(*FString::Printf(TEXT("%s element count"), *Label), Array.GetElementNum(), Expected.Num()))
	{
		return;
	}

	for (int32 Index = 0; Index < Expected.Num(); ++Index)
	{
		const TSharedPtr<const FVerseCodeModelIntValue> Int =
			CastNode<FVerseCodeModelIntValue>(Array.GetElementValue(Index).Pin());
		if (Test.TestNotNull(*FString::Printf(TEXT("%s element %d is an int"), *Label, Index), Int.Get()))
		{
			Test.TestEqual(*FString::Printf(TEXT("%s element %d"), *Label, Index), Int->GetValue(), Expected[Index]);
		}
	}
}

/**
 * Reparses regenerated source and asserts the field reads back as exactly these int elements.
 *
 * @param UpdatedSourceText  What RegenerateClassSourceText produced, which has to compile on its own.
 */
static void TestIntElementsAfterRoundTrip(
	FAutomationTestBase& Test,
	const FString& ClassName,
	FName FieldName,
	const FString& UpdatedSourceText,
	const TArray<int64>& Expected)
{
	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(Test))
	{
		return;
	}

	if (const TSharedPtr<const FVerseCodeModelArrayValue> Array = FindArray(Test, Reparsed, ClassName, FieldName))
	{
		TestIntElements(Test, *Array, TEXT("Reparsed"), Expected);
	}
}

} // namespace UE::VerseCodeModel::Tests

// -----------------------------------------------------------------------------------------------------
// Reading array literals: elements of each kind, an array of archetypes, and one left unauthored.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelReadArrayTest, "System.VerseCodeModel.Array.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelReadArrayTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		using {/Verse.org/Colors}

		read_array<public> := class:
		    Counts<public>:[]int = array{1, 2, 3}
		    Words<public>:[]string = array{"a", "b"}
		    Empty<public>:[]int = array{}
		    Tints<public>:[]color = array{color{R := 1.0}, color{R := 0.5}}
		    NoInit<public>:[]int
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<const FVerseCodeModelArrayValue> Counts = FindArray(*this, Scope, TEXT("read_array"), TEXT("Counts")))
	{
		TestIntElements(*this, *Counts, TEXT("Counts"), {1, 2, 3});
		TestFalse(TEXT("Counts has no element past its last"), Counts->GetElementValue(3).IsValid());
	}

	if (const TSharedPtr<const FVerseCodeModelArrayValue> Words = FindArray(*this, Scope, TEXT("read_array"), TEXT("Words")))
	{
		TestEqual(TEXT("Words has 2 elements"), Words->GetElementNum(), 2);

		const TSharedPtr<const FVerseCodeModelStringValue> Element = CastNode<FVerseCodeModelStringValue>(Words->GetElementValue(0).Pin());
		if (TestNotNull(TEXT("Words element 0 is a string value"), Element.Get()))
		{
			TestEqual(TEXT("Words element 0 is a"), Element->GetValue(), FString(TEXT("a")));
		}
	}

	if (const TSharedPtr<const FVerseCodeModelArrayValue> Empty = FindArray(*this, Scope, TEXT("read_array"), TEXT("Empty")))
	{
		TestEqual(TEXT("Empty has no elements"), Empty->GetElementNum(), 0);
	}

	if (const TSharedPtr<const FVerseCodeModelArrayValue> Tints = FindArray(*this, Scope, TEXT("read_array"), TEXT("Tints")))
	{
		TestEqual(TEXT("Tints has 2 elements"), Tints->GetElementNum(), 2);

		const TSharedPtr<const FVerseCodeModelArchetypeValue> Element = CastNode<FVerseCodeModelArchetypeValue>(Tints->GetElementValue(0).Pin());
		if (TestNotNull(TEXT("Tints element 0 is an archetype"), Element.Get()))
		{
			const TSharedPtr<const FVerseCodeModelFloatValue> R = CastNode<FVerseCodeModelFloatValue>(Element->GetElementValueByName(TEXT("R")).Pin());
			if (TestNotNull(TEXT("Tints element 0 R is a float value"), R.Get()))
			{
				TestEqual(TEXT("Tints element 0 R is 1.0"), R->GetValue(), 1.0);
			}
		}
	}

	// An unauthored member reads as an empty array of its declared element kind, not as absent.
	if (const TSharedPtr<const FVerseCodeModelArrayValue> NoInit = FindArray(*this, Scope, TEXT("read_array"), TEXT("NoInit")))
	{
		TestEqual(TEXT("NoInit has no elements"), NoInit->GetElementNum(), 0);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Setting array elements, and regenerating source with those edits: the array keeps its length and
// its untouched elements, and a sign change lands inside the array.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateArrayElementTest, "System.VerseCodeModel.Array.RegenerateElement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateArrayElementTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_array_subject<public> := class:
			    Counts<public>:[]int = array{1, 2, 3}
			    Words<public>:[]string = array{"a", "b"}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArrayValue> Counts =
			FindMutableArray(*this, Scope, TEXT("regenerate_array_subject"), TEXT("Counts"));
		if (!Counts.IsValid())
		{
			return false;
		}

		TestTrue(TEXT("Sets an element"), Counts->TrySetElementValue<FVerseCodeModelIntValue>(1, 9).bOk);

		// Negating an element restructures the syntax tree around it, not only its text.
		TestTrue(TEXT("Sets an element to a negative"), Counts->TrySetElementValue<FVerseCodeModelIntValue>(0, -4).bOk);

		TestFalse(TEXT("Refuses a class the elements cannot hold"), Counts->TrySetElementValue<FVerseCodeModelStringValue>(2, FString(TEXT("nope"))).bOk);

		TestFalse(TEXT("Refuses an element that does not exist"), Counts->TrySetElementValue<FVerseCodeModelIntValue>(3, 1).bOk);

		TestTrue(TEXT("The array reports the edit"), Counts->IsModified());

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regenerate_array_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	{
		const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
		if (!Reparsed.ReportCompiled(*this))
		{
			return false;
		}

		if (const TSharedPtr<const FVerseCodeModelArrayValue> Counts =
				FindArray(*this, Reparsed, TEXT("regenerate_array_subject"), TEXT("Counts")))
		{
			TestIntElements(*this, *Counts, TEXT("Counts"), {-4, 9, 3});
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.GetCodeModel().FindClass(
			FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regenerate_array_subject"))).Pin();
		if (!TestNotNull(TEXT("Class resolved after the round trip"), Class.Get()))
		{
			return false;
		}

		if (const TSharedPtr<const FVerseCodeModelField> WordsField = Class->GetField(TEXT("Words")).Pin())
		{
			const TSharedPtr<const FVerseCodeModelArrayValue> Words = CastNode<FVerseCodeModelArrayValue>(WordsField->GetValue().Pin());
			if (TestNotNull(TEXT("Words is still an array"), Words.Get()))
			{
				TestEqual(TEXT("Words keeps its length"), Words->GetElementNum(), 2);

				const TSharedPtr<const FVerseCodeModelStringValue> Second = CastNode<FVerseCodeModelStringValue>(Words->GetElementValue(1).Pin());
				if (TestNotNull(TEXT("Words element 1 is still a string"), Second.Get()))
				{
					TestEqual(TEXT("The untouched array survives"), Second->GetValue(), FString(TEXT("b")));
				}
			}
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An added archetype element is editable straight away, the way a member the source omits is: the
// element prototype carries the element class's members, so there is something to set before any
// rebuild has read the printed `color{}`.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddedArchetypeElementEditableTest, "System.VerseCodeModel.Array.AddedArchetypeElementIsEditable", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddedArchetypeElementEditableTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			using {/Verse.org/Colors}

			added_archetype_editable_subject<public> := class:
			    Tints<public>:[]color = array{color{R := 1.0}}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArrayValue> Tints =
			FindMutableArray(*this, Scope, TEXT("added_archetype_editable_subject"), TEXT("Tints"));
		if (!Tints.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Added =
			CastNode<FVerseCodeModelArchetypeValue>(Tints->AddElement().Pin());
		if (!TestNotNull(TEXT("The added element is an archetype"), Added.Get()))
		{
			return false;
		}

		TestTrue(TEXT("The added element carries color's members"), Added->GetElementValueByName(TEXT("R")).IsValid());

		TestTrue(TEXT("Sets a member on the added element"),
			Added->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("R")), 0.5).bOk);

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("added_archetype_editable_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	{
		const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
		if (!Reparsed.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelArrayValue> Tints =
			FindArray(*this, Reparsed, TEXT("added_archetype_editable_subject"), TEXT("Tints"));
		if (!Tints.IsValid())
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelArchetypeValue> Added =
			CastNode<FVerseCodeModelArchetypeValue>(Tints->GetElementValue(1).Pin());
		if (!TestNotNull(TEXT("The added element survives as an archetype"), Added.Get()))
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelFloatValue> R =
			CastNode<FVerseCodeModelFloatValue>(Added->GetElementValueByName(TEXT("R")).Pin());
		if (TestNotNull(TEXT("The added element still carries R"), R.Get()))
		{
			TestEqual(TEXT("The member set on the added element was written"), R->GetValue(), 0.5);
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class that holds an array of itself: building its members' defaults reaches the same class again,
// which has to stop rather than expand forever. It stops with no members, which is as much structure
// as can be known without recursing.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSelfReferencingPrototypeTest, "System.VerseCodeModel.Array.SelfReferencingElementPrototype", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSelfReferencingPrototypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		self_referencing_holder<public> := class:
		    Items<public>:[]self_referencing_holder = array{}

		self_referencing_subject<public> := class:
		    Holders<public>:[]self_referencing_holder = array{}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Holders =
		FindMutableArray(*this, Scope, TEXT("self_referencing_subject"), TEXT("Holders"));
	if (!Holders.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Added =
		CastNode<FVerseCodeModelArchetypeValue>(Holders->AddElement().Pin());
	TestEqual(TEXT("Holders has one element"), Holders->GetElementNum(), 1);

	if (!TestNotNull(TEXT("The added element is an archetype"), Added.Get()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Items =
		CastNode<FVerseCodeModelArrayValue>(Added->GetMutableElementValueByName(TEXT("Items")).Pin());
	if (!TestNotNull(TEXT("The added element carries its own array member"), Items.Get()))
	{
		return false;
	}

	TestEqual(TEXT("That member starts empty"), Items->GetElementNum(), 0);

	// One level deeper is where the expansion stopped, so the row it adds has no members of its own.
	const TSharedPtr<const FVerseCodeModelArchetypeValue> Row =
		CastNode<FVerseCodeModelArchetypeValue>(Items->AddElement().Pin());
	TestEqual(TEXT("A row can still be added to it"), Items->GetElementNum(), 1);

	if (Row.IsValid())
	{
		TestEqual(TEXT("The row stopped with no members"), Row->GetElementNum(), 0);
	}
	else
	{
		AddError(TEXT("The added row does not read as an archetype."));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Editing an element of an array the source leaves out: the whole array is added as an argument,
// seeded from the member's declaration, rather than patched.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInsertArrayArgumentTest, "System.VerseCodeModel.Array.InsertArrayArgument", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInsertArrayArgumentTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			insert_array_holder<public> := struct<concrete>:
			    Counts<public>:[]int = array{1, 2}
			    Weight<public>:float = 1.0

			insert_array_subject<public> := class:
			    Holder<public>:insert_array_holder = insert_array_holder{Weight := 0.5}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("insert_array_subject"))).Pin();
		if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> HolderField = Class->GetMutableField(TEXT("Holder")).Pin();
		if (!TestNotNull(TEXT("Holder field"), HolderField.Get()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Holder = CastNode<FVerseCodeModelArchetypeValue>(HolderField->GetMutableValue().Pin());
		if (!TestNotNull(TEXT("Holder is an archetype"), Holder.Get()))
		{
			return false;
		}

		// The source omits Counts, so this is the declaration's default read back as a value.
		const TSharedPtr<FVerseCodeModelArrayValue> Counts = CastNode<FVerseCodeModelArrayValue>(Holder->GetMutableElementValueByName(TEXT("Counts")).Pin());
		if (!TestNotNull(TEXT("Counts is an array"), Counts.Get()))
		{
			return false;
		}

		TestEqual(TEXT("Counts starts at its declared default"), Counts->GetElementNum(), 2);

		TestTrue(TEXT("Sets an element of the omitted array"), Counts->TrySetElementValue<FVerseCodeModelIntValue>(0, 5).bOk);

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("insert_array_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	{
		const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
		if (!Reparsed.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Reparsed.GetMutableCodeModel();
		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("insert_array_subject"))).Pin();
		if (!TestNotNull(TEXT("Class resolved after the round trip"), Class.Get()))
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelField> HolderField = Class->GetField(TEXT("Holder")).Pin();
		if (!TestNotNull(TEXT("Holder field after the round trip"), HolderField.Get()))
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelArchetypeValue> Holder = CastNode<FVerseCodeModelArchetypeValue>(HolderField->GetValue().Pin());
		if (!TestNotNull(TEXT("Holder is still an archetype"), Holder.Get()))
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelArrayValue> Counts = CastNode<FVerseCodeModelArrayValue>(Holder->GetElementValueByName(TEXT("Counts")).Pin());
		if (TestNotNull(TEXT("Counts is still an array"), Counts.Get()))
		{
			// The edit to element 0, and the rest of the declaration's default alongside it.
			TestIntElements(*this, *Counts, TEXT("Counts"), {5, 2});
		}

		const TSharedPtr<const FVerseCodeModelFloatValue> Weight = CastNode<FVerseCodeModelFloatValue>(Holder->GetElementValueByName(TEXT("Weight")).Pin());
		if (TestNotNull(TEXT("Weight is still a float"), Weight.Get()))
		{
			TestEqual(TEXT("The argument the source already wrote survives"), Weight->GetValue(), 0.5);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddElementTest, "System.VerseCodeModel.Array.AddElement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddElementTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		add_element_subject<public> := class:
		    Counts<public>:[]int = array{1, 2}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Counts =
		FindMutableArray(*this, Scope, TEXT("add_element_subject"), TEXT("Counts"));
	if (!Counts.IsValid())
	{
		return false;
	}

	const TWeakPtr<FVerseCodeModelValue> AddedElement = Counts->AddElement().Node;

	TestNull(TEXT("The added element is not a kind the array cannot hold"),
		CastNode<FVerseCodeModelStringValue>(AddedElement.Pin()).Get());

	const TSharedPtr<FVerseCodeModelIntValue> Added = CastNode<FVerseCodeModelIntValue>(AddedElement.Pin());
	if (!TestNotNull(TEXT("The added element is an int"), Added.Get()))
	{
		return false;
	}

	Added->SetValue(3);
	TestIntElements(*this, *Counts, TEXT("Counts"), {1, 2, 3});
	TestTrue(TEXT("The array reports the addition"), Counts->IsModified());

	TestTrue(TEXT("Removes an element"), Counts->RemoveElementAt(0).bOk);
	TestIntElements(*this, *Counts, TEXT("Counts"), {2, 3});

	TestFalse(TEXT("Refuses an element that does not exist"), Counts->RemoveElementAt(5).bOk);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Each added element is its own value: editing one leaves the others alone, and leaves what later
// additions start from alone as well.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddedDefaultsIndependentTest, "System.VerseCodeModel.Array.AddedDefaultsAreIndependent", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddedDefaultsIndependentTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		added_defaults_subject<public> := class:
		    Counts<public>:[]int = array{1}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Counts =
		FindMutableArray(*this, Scope, TEXT("added_defaults_subject"), TEXT("Counts"));
	if (!Counts.IsValid())
	{
		return false;
	}

	Counts->AddElement();
	Counts->AddElement();
	TestIntElements(*this, *Counts, TEXT("Counts"), {1, 0, 0});

	TestTrue(TEXT("Sets one of the added elements"), Counts->TrySetElementValue<FVerseCodeModelIntValue>(1, 5).bOk);
	TestIntElements(*this, *Counts, TEXT("Counts"), {1, 5, 0});

	Counts->AddElement();
	TestIntElements(*this, *Counts, TEXT("Counts"), {1, 5, 0, 0});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Adding an element and then removing that same element is no change at all - the array is back to
// exactly what the source says, so nothing should be written.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddThenRemoveTest, "System.VerseCodeModel.Array.AddThenRemoveNotModified", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddThenRemoveTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		add_then_remove_subject<public> := class:
		    Counts<public>:[]int = array{1, 2}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Counts =
		FindMutableArray(*this, Scope, TEXT("add_then_remove_subject"), TEXT("Counts"));
	if (!Counts.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("Starts unmodified"), Counts->IsModified());

	AddIntElement(*this, *Counts, 3);
	TestTrue(TEXT("Modified while the element is there"), Counts->IsModified());

	TestTrue(TEXT("Removes it again"), Counts->RemoveElementAt(2).bOk);
	TestFalse(TEXT("Back to what the source says"), Counts->IsModified());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A copy of an array is a new baseline, as a copy of any other value is: it starts unmodified and equal to
// what it was made from, and edits to it leave the original alone.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelCopyStartsUnmodifiedTest, "System.VerseCodeModel.Array.CopyStartsUnmodified", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelCopyStartsUnmodifiedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		copy_subject<public> := class:
		    Counts<public>:[]int = array{1, 2}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Counts = FindMutableArray(*this, Scope, TEXT("copy_subject"), TEXT("Counts"));
	if (!Counts.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Copy =
		CastNode<FVerseCodeModelArrayValue>(FVerseCodeModelDefaultValue(Counts.ToSharedRef()).MakeInstance().ToSharedPtr());
	if (!TestNotNull(TEXT("The copy is an array"), Copy.Get()))
	{
		return false;
	}

	TestFalse(TEXT("The copy starts unmodified"), Copy->IsModified());
	TestTrue(TEXT("The copy equals what it was made from"), Copy->Equals(*Counts));
	TestIntElements(*this, *Copy, TEXT("Copy"), { 1, 2 });

	AddIntElement(*this, *Copy, 3);
	TestTrue(TEXT("An edit modifies the copy"), Copy->IsModified());
	TestFalse(TEXT("The original is untouched"), Counts->IsModified());
	TestIntElements(*this, *Counts, TEXT("Original"), { 1, 2 });

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Regenerating source for every shape of length change.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateAddedElementTest, "System.VerseCodeModel.Array.RegenerateAddedElement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateAddedElementTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_added_subject<public> := class:
			    Counts<public>:[]int = array{1, 2}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArrayValue> Counts =
			FindMutableArray(*this, Scope, TEXT("regenerate_added_subject"), TEXT("Counts"));
		if (!Counts.IsValid())
		{
			return false;
		}

		AddIntElement(*this, *Counts, 3);

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regenerate_added_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	TestIntElementsAfterRoundTrip(*this, TEXT("regenerate_added_subject"), TEXT("Counts"), UpdatedSourceText, {1, 2, 3});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateRemovedElementTest, "System.VerseCodeModel.Array.RegenerateRemovedElement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateRemovedElementTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_removed_subject<public> := class:
			    Counts<public>:[]int = array{1, 2, 3}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArrayValue> Counts =
			FindMutableArray(*this, Scope, TEXT("regenerate_removed_subject"), TEXT("Counts"));
		if (!Counts.IsValid())
		{
			return false;
		}

		// The middle one, so the survivors cannot be recovered by position alone.
		TestTrue(TEXT("Removes the middle element"), Counts->RemoveElementAt(1).bOk);

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regenerate_removed_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	TestIntElementsAfterRoundTrip(*this, TEXT("regenerate_removed_subject"), TEXT("Counts"), UpdatedSourceText, {1, 3});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateAddRemovePatchTest, "System.VerseCodeModel.Array.RegenerateAddRemoveAndPatch", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateAddRemovePatchTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_all_three_subject<public> := class:
			    Counts<public>:[]int = array{1, 2, 3}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArrayValue> Counts =
			FindMutableArray(*this, Scope, TEXT("regenerate_all_three_subject"), TEXT("Counts"));
		if (!Counts.IsValid())
		{
			return false;
		}

		// A removal, a patch of a survivor, and an addition in one save: every pending path is resolved
		// before anything restructures the tree.
		TestTrue(TEXT("Removes the first element"), Counts->RemoveElementAt(0).bOk);
		TestTrue(TEXT("Patches a survivor"), Counts->TrySetElementValue<FVerseCodeModelIntValue>(0, 9).bOk);
		AddIntElement(*this, *Counts, 4);

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regenerate_all_three_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	TestIntElementsAfterRoundTrip(*this, TEXT("regenerate_all_three_subject"), TEXT("Counts"), UpdatedSourceText, {9, 3, 4});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateEmptiedArrayTest, "System.VerseCodeModel.Array.RegenerateEmptied", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateEmptiedArrayTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_emptied_subject<public> := class:
			    Counts<public>:[]int = array{1, 2}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArrayValue> Counts =
			FindMutableArray(*this, Scope, TEXT("regenerate_emptied_subject"), TEXT("Counts"));
		if (!Counts.IsValid())
		{
			return false;
		}

		TestTrue(TEXT("Removes the last element"), Counts->RemoveElementAt(1).bOk);
		TestTrue(TEXT("Removes the first element"), Counts->RemoveElementAt(0).bOk);

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regenerate_emptied_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	TestIntElementsAfterRoundTrip(*this, TEXT("regenerate_emptied_subject"), TEXT("Counts"), UpdatedSourceText, {});
	return true;
}

// -----------------------------------------------------------------------------------------------------
// An empty literal joins no element type of its own, so this only works because the array carries the
// element kind its declaration names.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateAddToEmptyTest, "System.VerseCodeModel.Array.RegenerateAddToEmpty", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateAddToEmptyTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_add_to_empty_subject<public> := class:
			    Counts<public>:[]int = array{}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArrayValue> Counts =
			FindMutableArray(*this, Scope, TEXT("regenerate_add_to_empty_subject"), TEXT("Counts"));
		if (!Counts.IsValid())
		{
			return false;
		}

		TestEqual(TEXT("Starts empty"), Counts->GetElementNum(), 0);
		AddIntElement(*this, *Counts, 5);

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regenerate_add_to_empty_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	TestIntElementsAfterRoundTrip(*this, TEXT("regenerate_add_to_empty_subject"), TEXT("Counts"), UpdatedSourceText, {5});
	return true;
}

// -----------------------------------------------------------------------------------------------------
// An added archetype element starts at every member's declared default, so the writer has nothing to
// print but `color{}`, and the next build reads back the same values.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateAddedArchetypeElementTest, "System.VerseCodeModel.Array.RegenerateAddedArchetypeElement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateAddedArchetypeElementTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			using {/Verse.org/Colors}

			regenerate_added_archetype_subject<public> := class:
			    Tints<public>:[]color = array{color{R := 1.0}}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArrayValue> Tints =
			FindMutableArray(*this, Scope, TEXT("regenerate_added_archetype_subject"), TEXT("Tints"));
		if (!Tints.IsValid())
		{
			return false;
		}

		Tints->AddElement();
		TestEqual(TEXT("Tints has two elements"), Tints->GetElementNum(), 2);

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regenerate_added_archetype_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	{
		const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
		if (!Reparsed.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArrayValue> Tints =
			FindMutableArray(*this, Reparsed, TEXT("regenerate_added_archetype_subject"), TEXT("Tints"));
		if (!Tints.IsValid())
		{
			return false;
		}

		TestEqual(TEXT("Both elements survive the round trip"), Tints->GetElementNum(), 2);

		const TSharedPtr<const FVerseCodeModelArchetypeValue> Added =
			CastNode<FVerseCodeModelArchetypeValue>(Tints->GetElementValue(1).Pin());
		if (TestNotNull(TEXT("The added element is an archetype"), Added.Get()))
		{
			const TSharedPtr<const FVerseCodeModelFloatValue> R =
				CastNode<FVerseCodeModelFloatValue>(Added->GetElementValueByName(TEXT("R")).Pin());
			if (TestNotNull(TEXT("It carries color's members"), R.Get()))
			{
				TestEqual(TEXT("R reads as its default"), R->GetValue(), 0.0);
			}
		}

		// The element the source already had is untouched.
		const TSharedPtr<const FVerseCodeModelArchetypeValue> Existing =
			CastNode<FVerseCodeModelArchetypeValue>(Tints->GetElementValue(0).Pin());
		if (TestNotNull(TEXT("The first element is still an archetype"), Existing.Get()))
		{
			const TSharedPtr<const FVerseCodeModelFloatValue> R =
				CastNode<FVerseCodeModelFloatValue>(Existing->GetElementValueByName(TEXT("R")).Pin());
			if (TestNotNull(TEXT("Its R survives"), R.Get()))
			{
				TestEqual(TEXT("R is still 1.0"), R->GetValue(), 1.0);
			}
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Adding to an array the source leaves out entirely: the whole array is written as a new argument, so
// this goes through MakeArrayValueNode rather than an element insert.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddToOmittedMemberTest, "System.VerseCodeModel.Array.AddElementToOmittedMember", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddToOmittedMemberTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			add_to_omitted_holder<public> := struct<concrete>:
			    Counts<public>:[]int = array{1, 2}
			    Weight<public>:float = 1.0

			add_to_omitted_subject<public> := class:
			    Holder<public>:add_to_omitted_holder = add_to_omitted_holder{Weight := 0.5}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.GetCodeModel().FindClass(
			FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_to_omitted_subject"))).Pin();
		if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> HolderField = Class->GetMutableField(TEXT("Holder")).Pin();
		if (!TestNotNull(TEXT("Holder field"), HolderField.Get()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Holder =
			CastNode<FVerseCodeModelArchetypeValue>(HolderField->GetMutableValue().Pin());
		if (!TestNotNull(TEXT("Holder is an archetype"), Holder.Get()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArrayValue> Counts =
			CastNode<FVerseCodeModelArrayValue>(Holder->GetMutableElementValueByName(TEXT("Counts")).Pin());
		if (!TestNotNull(TEXT("Counts is an array"), Counts.Get()))
		{
			return false;
		}

		AddIntElement(*this, *Counts, 3);

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_to_omitted_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	{
		const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
		if (!Reparsed.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.GetCodeModel().FindClass(
			FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_to_omitted_subject"))).Pin();
		if (!TestNotNull(TEXT("Class resolved after the round trip"), Class.Get()))
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelField> HolderField = Class->GetField(TEXT("Holder")).Pin();
		if (!TestNotNull(TEXT("Holder field after the round trip"), HolderField.Get()))
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelArchetypeValue> Holder =
			CastNode<FVerseCodeModelArchetypeValue>(HolderField->GetValue().Pin());
		if (!TestNotNull(TEXT("Holder is still an archetype"), Holder.Get()))
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelArrayValue> Counts =
			CastNode<FVerseCodeModelArrayValue>(Holder->GetElementValueByName(TEXT("Counts")).Pin());
		if (TestNotNull(TEXT("Counts is still an array"), Counts.Get()))
		{
			TestIntElements(*this, *Counts, TEXT("Counts"), {1, 2, 3});
		}

		const TSharedPtr<const FVerseCodeModelFloatValue> Weight =
			CastNode<FVerseCodeModelFloatValue>(Holder->GetElementValueByName(TEXT("Weight")).Pin());
		if (TestNotNull(TEXT("Weight is still a float"), Weight.Get()))
		{
			TestEqual(TEXT("The argument the source already wrote survives"), Weight->GetValue(), 0.5);
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An element type the model has no value for - `any` - is not reported as an array at all, whether the source authored
// a literal for it, held then as the expression it spells, or left the member alone.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelUnsupportedElementTypeTest, "System.VerseCodeModel.Array.UnsupportedElementType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelUnsupportedElementTypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		unsupported_element_subject<public> := class:
		    Authored<public>:[]any = array{}
		    Unauthored<public>:[]any
		    Counts<public>:[]int = array{1}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.GetCodeModel().FindClass(
		FVerseCodeModelTestScope::MakeTestVersePath(TEXT("unsupported_element_subject"))).Pin();
	if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
	{
		return false;
	}

	// Both routes into an array value have to agree: the authored literal and the member's declaration.
	for (const FName FieldName : {FName(TEXT("Authored")), FName(TEXT("Unauthored"))})
	{
		if (const TSharedPtr<const FVerseCodeModelField> Field = Class->GetField(FieldName).Pin())
		{
			const TSharedPtr<const FVerseCodeModelValue> Value = Field->GetValue().Pin();
			if (TestNotNull(*FString::Printf(TEXT("%s resolved"), *FieldName.ToString()), Value.Get()))
			{
				TestFalse(*FString::Printf(TEXT("%s is not reported as an array"), *FieldName.ToString()), Value->IsA<FVerseCodeModelArrayValue>());
				TestTrue(*FString::Printf(TEXT("%s is held as its text, when it has one"), *FieldName.ToString()),
					FieldName == TEXT("Authored") ? Value->IsA<FVerseCodeModelExpressionValue>() : Value->IsA<FVerseCodeModelUnsupportedValue>());
			}
		}
	}

	// The rule is about the element type, not about arrays.
	if (const TSharedPtr<const FVerseCodeModelArrayValue> Counts =
			FindArray(*this, Scope, TEXT("unsupported_element_subject"), TEXT("Counts")))
	{
		TestIntElements(*this, *Counts, TEXT("Counts"), {1});
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An array of arrays: the element an array adds is a clone of what its element type reads as, so a
// nested one needs nothing beyond the prototype the extractor built recursively.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddNestedArrayElementTest, "System.VerseCodeModel.Array.AddNestedArrayElement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddNestedArrayElementTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			add_nested_array_subject<public> := class:
			    Grid<public>:[][]int = array{array{1}, array{2, 3}}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArrayValue> Grid =
			FindMutableArray(*this, Scope, TEXT("add_nested_array_subject"), TEXT("Grid"));
		if (!Grid.IsValid())
		{
			return false;
		}

		TestEqual(TEXT("Grid starts with two rows"), Grid->GetElementNum(), 2);

		if (const TSharedPtr<const FVerseCodeModelArrayValue> FirstRow =
				CastNode<FVerseCodeModelArrayValue>(Grid->GetElementValue(0).Pin()))
		{
			TestIntElements(*this, *FirstRow, TEXT("Grid[0]"), {1});
		}
		else
		{
			AddError(TEXT("Grid element 0 does not read as an array."));
			return false;
		}

		const TSharedPtr<const FVerseCodeModelArrayValue> AddedRow =
			CastNode<FVerseCodeModelArrayValue>(Grid->AddElement().Pin());
		TestEqual(TEXT("Grid has three rows"), Grid->GetElementNum(), 3);

		if (AddedRow.IsValid())
		{
			TestEqual(TEXT("The added row is empty"), AddedRow->GetElementNum(), 0);
		}
		else
		{
			AddError(TEXT("The added row does not read as an array."));
		}

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_nested_array_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	{
		const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
		if (!Reparsed.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArrayValue> Grid =
			FindMutableArray(*this, Reparsed, TEXT("add_nested_array_subject"), TEXT("Grid"));
		if (!Grid.IsValid())
		{
			return false;
		}

		TestEqual(TEXT("All three rows survive the round trip"), Grid->GetElementNum(), 3);

		if (const TSharedPtr<const FVerseCodeModelArrayValue> SecondRow =
				CastNode<FVerseCodeModelArrayValue>(Grid->GetElementValue(1).Pin()))
		{
			TestIntElements(*this, *SecondRow, TEXT("Grid[1]"), {2, 3});
		}

		if (const TSharedPtr<FVerseCodeModelArrayValue> AddedRow =
				CastNode<FVerseCodeModelArrayValue>(Grid->GetMutableElementValue(2).Pin()))
		{
			TestEqual(TEXT("The added row is still empty"), AddedRow->GetElementNum(), 0);

			// An `array{}` reports no element type of its own, so accepting an int here is the declared
			// `[][]int` having been carried two levels down into the row's own prototype.
			TestNotNull(TEXT("The reparsed empty row still knows what it holds"),
				CastNode<FVerseCodeModelIntValue>(AddedRow->AddElement().Pin()).Get());
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Elements are named by their index spelled the one canonical way, so `01` and `x` name nothing, and
// removing by name is removing by that index.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelElementNamesCanonicalTest, "System.VerseCodeModel.Array.ElementNamesAreCanonical", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelElementNamesCanonicalTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		element_names_subject<public> := class:
		    Counts<public>:[]int = array{1, 2, 3}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Counts = FindMutableArray(*this, Scope, TEXT("element_names_subject"), TEXT("Counts"));
	if (!Counts.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("The second element is named 1"), Counts->GetElementName(1).ToString(), FString(TEXT("1")));
	TestEqual(TEXT("Out of range has no name"), Counts->GetElementName(3), FName(NAME_None));
	TestEqual(TEXT("A canonical name resolves"), Counts->GetElementIndex(FName(TEXT("2"))), 2);
	TestEqual(TEXT("A leading zero names nothing"), Counts->GetElementIndex(FName(TEXT("01"))), static_cast<int32>(INDEX_NONE));
	TestEqual(TEXT("A word names nothing"), Counts->GetElementIndex(FName(TEXT("x"))), static_cast<int32>(INDEX_NONE));
	TestEqual(TEXT("Past the end names nothing"), Counts->GetElementIndex(FName(TEXT("3"))), static_cast<int32>(INDEX_NONE));

	TestTrue(TEXT("Removes by name"), Counts->RemoveElementByName(FName(TEXT("1"))).bOk);
	TestIntElements(*this, *Counts, TEXT("After removal"), { 1, 3 });
	TestFalse(TEXT("Refuses a name that is gone"), Counts->RemoveElementByName(FName(TEXT("2"))).bOk);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Inserting and moving elements: positional, a move counts as a change, and a save writes the new order.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInsertElementTest, "System.VerseCodeModel.Array.InsertElement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInsertElementTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			insert_element_subject<public> := class:
			    Counts<public>:[]int = array{1, 2, 3}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArrayValue> Counts = FindMutableArray(*this, Scope, TEXT("insert_element_subject"), TEXT("Counts"));
		if (!Counts.IsValid())
		{
			return false;
		}

		TestFalse(TEXT("A position past the end is refused"), Counts->InsertElement(4).IsValid());
		TestFalse(TEXT("A negative position is refused"), Counts->InsertElement(-1).IsValid());
		TestFalse(TEXT("A refused insert changes nothing"), Counts->IsModified());

		const TSharedPtr<FVerseCodeModelIntValue> First = CastNode<FVerseCodeModelIntValue>(Counts->InsertElement(0).Pin());
		const TSharedPtr<FVerseCodeModelIntValue> Middle = CastNode<FVerseCodeModelIntValue>(Counts->InsertElement(2).Pin());
		if (!TestNotNull(TEXT("Inserts at the front"), First.Get()) || !TestNotNull(TEXT("Inserts in the middle"), Middle.Get()))
		{
			return false;
		}
		First->SetValue(0);
		Middle->SetValue(9);
		TestIntElements(*this, *Counts, TEXT("After the inserts"), {0, 1, 9, 2, 3});
		TestTrue(TEXT("Inserting modifies the array"), Counts->IsModified());

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("insert_element_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	TestIntElementsAfterRoundTrip(*this, TEXT("insert_element_subject"), TEXT("Counts"), UpdatedSourceText, {0, 1, 9, 2, 3});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMoveElementTest, "System.VerseCodeModel.Array.MoveElement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMoveElementTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			move_element_subject<public> := class:
			    Counts<public>:[]int = array{1, 2, 3}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArrayValue> Counts = FindMutableArray(*this, Scope, TEXT("move_element_subject"), TEXT("Counts"));
		if (!Counts.IsValid())
		{
			return false;
		}

		TestFalse(TEXT("A move out of range is refused"), Counts->MoveElement(0, 3).bOk);
		TestTrue(TEXT("A move in place is accepted"), Counts->MoveElement(1, 1).bOk);
		TestFalse(TEXT("A move in place changes nothing"), Counts->IsModified());

		TestTrue(TEXT("Moves the last element to the front"), Counts->MoveElement(2, 0).bOk);
		TestIntElements(*this, *Counts, TEXT("After the move"), {3, 1, 2});
		TestTrue(TEXT("A reorder alone modifies the array"), Counts->IsModified());

		TestTrue(TEXT("Moves it back"), Counts->MoveElement(0, 2).bOk);
		TestFalse(TEXT("Back in source order is unmodified again"), Counts->IsModified());

		TestTrue(TEXT("Moves the first element to the end"), Counts->MoveElement(0, 2).bOk);
		TestTrue(TEXT("Patches a moved element"), Counts->TrySetElementValue<FVerseCodeModelIntValue>(2, 7).bOk);
		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("move_element_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	TestIntElementsAfterRoundTrip(*this, TEXT("move_element_subject"), TEXT("Counts"), UpdatedSourceText, {2, 3, 7});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMoveArchetypeElementTest, "System.VerseCodeModel.Array.MoveArchetypeElement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMoveArchetypeElementTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		move_step<public> := class:
		    Name<public>:string = ""
		    Count<public>:int = 1

		move_archetype_subject<public> := class:
		    Steps<public>:[]move_step = array{move_step{Name := "Find key", Count := 3}, move_step{Name := "Open door"}}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Steps = FindMutableArray(*this, Scope, TEXT("move_archetype_subject"), TEXT("Steps"));
	if (!Steps.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("Swaps the two steps"), Steps->MoveElement(1, 0).bOk);
	FString UpdatedSourceText;
	if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
			FVerseCodeModelTestScope::MakeTestVersePath(TEXT("move_archetype_subject")), UpdatedSourceText)))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	const int32 OpenDoor = Stripped.Find(TEXT("\"Opendoor\""));
	const int32 FindKey = Stripped.Find(TEXT("\"Findkey\""));
	TestTrue(TEXT("Both steps are still written"), OpenDoor != INDEX_NONE && FindKey != INDEX_NONE);
	TestTrue(TEXT("The moved step is written first"), OpenDoor < FindKey);
	TestTrue(TEXT("The first step keeps its count"), Stripped.Contains(TEXT("Count:=3")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMoveKeepsSpellingTest, "System.VerseCodeModel.Array.MoveKeepsElementSpelling", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMoveKeepsSpellingTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		move_spelling_subject<public> := class:
		    Ratios<public>:[]float = array{1.50, 2.0, 3.0}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.GetCodeModel().FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("move_spelling_subject"))).Pin();
	const TSharedPtr<FVerseCodeModelArrayValue> Ratios = Class.IsValid() ? CastNode<FVerseCodeModelArrayValue>(Class->GetMutableField(TEXT("Ratios")).Pin()->GetMutableValue().Pin()) : nullptr;
	if (!TestNotNull(TEXT("Ratios"), Ratios.Get()))
	{
		return false;
	}

	// A reorder rewrites the array, but an element the edit did not touch keeps the spelling the source gave it.
	TestTrue(TEXT("Moves the first element last"), Ratios->MoveElement(0, 2).bOk);
	TestTrue(TEXT("Changes the new first element"), Ratios->TrySetElementValue<FVerseCodeModelFloatValue>(0, 4.0).bOk);
	FString UpdatedSourceText;
	if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(Class->GetVersePath(), UpdatedSourceText)))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	AddInfo(Stripped);
	TestTrue(TEXT("The untouched element keeps its spelling, in its new place"), Stripped.Contains(TEXT(",1.50}")));
	TestTrue(TEXT("The changed element is written"), Stripped.Contains(TEXT("{4")));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
