// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Tests/VerseCodeModelEditSequence.h"
#include "Types/VerseCodeModelAccess.h"
#include "VerseCodeModel.h"

// Series of edits made one after the other and only held: each test is a script of steps, run by
// FVerseCodeModelEditSequence, which checks the model after every step against a build of what a save would write and
// then ends the series each way one can end: a save, a failed build, a build without a save, a discard. The other test
// files make one edit and look at it closely; these make many, on the same declarations and on unrelated ones, and
// look at whether the model as a whole still reads as the program its save would make.
//
// A series the model does not get right yet is not here but in VerseCodeModelEditSequenceGapTests.cpp, and these
// scripts are written around it: none edits the default or the type of a field whose class another class holds an
// archetype of.

namespace UE::VerseCodeModel::Tests
{

/** The file a class added alone is saved to: a local compile builds only the files a scope starts with. */
static const TCHAR* EditSequenceOwnFile = TEXT("# Where a class added to a file of its own is saved.\n");

static TSharedRef<FVerseCodeModelValue> MakeEditSequenceInt(int64 Value)
{
	return FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(Value);
}

/** The archetype the field holds; null when it holds anything else. */
static TSharedPtr<FVerseCodeModelArchetypeValue> FindEditSequenceArchetype(FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	return ResolveMutableValueAs<FVerseCodeModelArchetypeValue>(Class.GetMutableField(FieldName));
}

static const TCHAR* FieldLifeSnippet = TEXT(R"(
	es_field_base<public> := class:
	    Count<public>:int = 1
	    Label<public>:string = "base"

	es_field_child<public> := class(es_field_base):
	    Extra<public>:int = 2

	es_field_user<public> := class:
	    Held<public>:es_field_base = es_field_base{Count := 3}
	    Read<public>():int =
	        Held.Count
)");

static const TCHAR* RenameChainSnippet = TEXT(R"(
	es_ren_base<public> := class:
	    var Count<public>:int = 0
	    Limit<public>:int = 10
	    Bump<public>():void=
	        set Count = Count + 1
	    block:
	        set Count = Limit

	es_ren_child<public> := class(es_ren_base):
	    Report<public>():int=
	        Bump()
	        Count + Limit

	es_ren_other<public> := class:
	    Holder<public>:es_ren_base = es_ren_base{}
	    Read<public>():int=
	        Holder.Bump()
	        Holder.Count
	    Make<public>():es_ren_base=
	        es_ren_base{Count := 2}
)");

static const TCHAR* AddedClassesSnippet = TEXT(R"(
	es_add_base<public> := class:
	    Size<public>:int = 1
	    Grow<public>():int = Size + 1

	es_add_contract<public> := interface {}

	es_add_host<public> := class {}
)");

static const TCHAR* InversesSnippet = TEXT(R"(
	es_inv_contract<public> := interface {}

	es_inv_subject<public> := class:
	    Count<public>:int = 1
	    Flag<public>:logic = false
	    Name<public>:string = "n"
	    var Total<public>:int = 0
	    Step<public>():int = Count + 1
	    block:
	        set Total = 1

	es_inv_other<public> := class {}

	es_inv_gone<public> := class {}
)");

static const TCHAR* ValuesSnippet = TEXT(R"(
	es_val_kind<public> := enum:
	    Red
	    Green
	    Blue

	es_val_part<public> := struct:
	    Width<public>:int = 1
	    Tag<public>:string = "t"

	es_val_state<public> := class<abstract> {}

	es_val_idle<public> := class(es_val_state) {}

	es_val_move<public> := class(es_val_state) {}

	es_val_holder<public> := class:
	    Parts<public>:[]es_val_part = array{es_val_part{Width := 2}}
	    Counts<public>:[]int = array{1, 2}
	    Maybe<public>:?int = false
	    Best<public>:?es_val_part = false
	    Kind<public>:es_val_kind = es_val_kind.Red
	    Child<public>:subtype(es_val_state) = es_val_idle
	    One<public>:es_val_part = es_val_part{}
)");

static const TCHAR* FunctionsSnippet = TEXT(R"(
	es_fn_base<public> := class:
	    var Total<public>:int = 0
	    Step<public>(N:int):int =
	        N + 1
	    Apply<public>(N:int):void =
	        set Total = Step(N)
	    block:
	        set Total = 1

	es_fn_child<public> := class(es_fn_base):
	    Twice<public>(N:int):int =
	        Step(N) * 2
)");

static const TCHAR* SupertypesSnippet = TEXT(R"(
	es_sup_a<public> := class:
	    Size<public>:int = 1
	    Name<public>():string = "a"

	es_sup_b<public> := class:
	    Size<public>:int = 2
	    Name<public>():string = "b"

	es_sup_i<public> := interface:
	    Weight<public>:int = 1

	es_sup_d<public> := class(es_sup_a):
	    Own<public>:int = 0
)");

static const TCHAR* TwoFilesSnippet = TEXT(R"(
	es_file_base<public> := class:
	    Size<public>:int = 1

	es_file_gone<public> := class {}

	es_file_kept<public> := class {}
)");

static const TCHAR* TwoFilesOtherFile = TEXT(
	"es_file_user<public> := class(es_file_base):\n"
	"    Held<public>:es_file_base = es_file_base{Size := 2}\n"
	"    Read<public>():int =\n"
	"        Held.Size + Size\n"
	"\n"
	"es_file_peer<public> := class {}\n");

static const TCHAR* RoundsSnippet = TEXT(R"(
	es_round_base<public> := class:
	    Count<public>:int = 1

	es_round_user<public> := class:
	    Held<public>:es_round_base = es_round_base{}
)");

} // namespace UE::VerseCodeModel::Tests

// -----------------------------------------------------------------------------------------------------
// One field through everything a field can take: its value, its name twice, an override that follows the
// second rename and is dropped, its storage and levels, and back to how the source declares it. A field of
// the subclass is retyped, renamed, removed, and its name taken by a new field.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequenceFieldLifeTest, "System.VerseCodeModel.EditSequence.FieldLife", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequenceFieldLifeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, FieldLifeSnippet, {}, [](FSequence& S)
	{
		// The class that uses the field is not opened here: in the runs that open nothing else, the renames reach it
		// through its source.
		const TSharedPtr<FVerseCodeModelClass> Base = S.Class(TEXT("es_field_base"));
		const TSharedPtr<FVerseCodeModelField> Count = S.Field(TEXT("es_field_base"), TEXT("Count"));
		const TSharedPtr<FVerseCodeModelIntValue> CountValue = S.Value<FVerseCodeModelIntValue>(TEXT("es_field_base"), TEXT("Count"));

		S.Step(TEXT("A value is set"), [&] { return CountValue->SetValue(5).bOk; });
		S.Step(TEXT("The field is renamed"), [&] { return Base->RenameField(TEXT("Count"), TEXT("Total")).bOk; });
		S.Step(TEXT("The value is set again, through the node held since before the rename"), [&]
		{
			return CountValue->SetValue(6).bOk && Count->GetName() == TEXT("Total") && Base->GetField(TEXT("Total")).Pin() == Count;
		});

		const TSharedPtr<FVerseCodeModelClass> Child = S.Class(TEXT("es_field_child"));
		S.Step(TEXT("A subclass overrides the renamed field"), [&] { return Child->RequestFieldOverride(TEXT("Total"), MakeEditSequenceInt(7)).IsValid(); });
		S.Step(TEXT("The field is renamed a second time, and its override with it"), [&] { return Base->RenameField(TEXT("Total"), TEXT("Amount")).bOk; });
		S.Step(TEXT("The override's value is set"), [&]
		{
			const TSharedPtr<FVerseCodeModelIntValue> Overriding = ResolveMutableValueAs<FVerseCodeModelIntValue>(Child->GetMutableField(TEXT("Amount")));
			return Overriding.IsValid() && Overriding != CountValue && Overriding->SetValue(8).bOk;
		});
		S.Step(TEXT("The override is dropped"), [&] { return Child->ClearFieldOverride(TEXT("Amount")).IsValid(); });

		S.Step(TEXT("The field is made a var that its class alone sets"), [&]
		{
			return Count->SetStorage(EVerseCodeModelFieldStorage::Var) && Count->SetVarAccess(EVerseCodeModelAccess::Private);
		});
		S.Step(TEXT("The field's level is narrowed"), [&] { return Count->SetAccess(EVerseCodeModelAccess::Internal); });

		const TSharedPtr<FVerseCodeModelField> Extra = S.Field(TEXT("es_field_child"), TEXT("Extra"));
		S.Step(TEXT("A field of the subclass is retyped, renamed and set"), [&]
		{
			if (!Extra->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString(TEXT("x")))) || !Child->RenameField(TEXT("Extra"), TEXT("Note")).bOk)
			{
				return false;
			}

			const TSharedPtr<FVerseCodeModelStringValue> Note = ResolveMutableValueAs<FVerseCodeModelStringValue>(Child->GetMutableField(TEXT("Note")));
			return Note.IsValid() && Note->SetValue(TEXT("y")).bOk;
		});
		S.Step(TEXT("The retyped field is removed"), [&] { return Child->RemoveField(TEXT("Note")).bOk; });
		S.Step(TEXT("A new field takes the removed field's name"), [&] { return Child->AddField(TEXT("Note"), MakeEditSequenceInt(4)).IsValid(); });

		S.Step(TEXT("The var is a value again, at the level it had"), [&]
		{
			return Count->ClearVarAccess() && Count->SetStorage(EVerseCodeModelFieldStorage::Value) && Count->SetAccess(EVerseCodeModelAccess::Public);
		});
		S.Step(TEXT("The field takes back its first name and its first value"), [&]
		{
			return Base->RenameField(TEXT("Amount"), TEXT("Count")).bOk && CountValue->SetValue(1).bOk;
		});
		S.Check(TEXT("A field put back as the source declares it is not modified."), Count.IsValid() && !Count->IsModified());
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Renames on top of renames: a field twice, a function there and back, their class twice, the classes
// that use them, and two classes swapping names. Every rename respells what the ones before it respelled.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequenceRenameChainTest, "System.VerseCodeModel.EditSequence.RenameChain", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequenceRenameChainTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, RenameChainSnippet, {}, [](FSequence& S)
	{
		const auto RenameClass = [&S](const TCHAR* Name, const TCHAR* NewName)
		{
			return S.Model().RenameClass(FSequence::Path(Name), NewName) == FSequence::Path(NewName);
		};

		const TSharedPtr<FVerseCodeModelClass> Base = S.Class(TEXT("es_ren_base"));
		S.Step(TEXT("A field is renamed"), [&] { return Base->RenameField(TEXT("Count"), TEXT("Total")).bOk; });
		S.Step(TEXT("A function is renamed"), [&] { return Base->RenameFunction(TEXT("Bump"), TEXT("Increment")).bOk; });
		S.Step(TEXT("Their class is renamed"), [&] { return RenameClass(TEXT("es_ren_base"), TEXT("es_ren_root")) && Base->GetVersePath() == FSequence::Path(TEXT("es_ren_root")); });
		S.Step(TEXT("The field is renamed a second time"), [&] { return Base->RenameField(TEXT("Total"), TEXT("Sum")).bOk; });
		S.Step(TEXT("The class is renamed a second time"), [&] { return RenameClass(TEXT("es_ren_root"), TEXT("es_ren_trunk")); });

		const TSharedPtr<FVerseCodeModelClass> Child = S.Class(TEXT("es_ren_child"));
		S.Step(TEXT("A function of the subclass is renamed"), [&] { return Child->RenameFunction(TEXT("Report"), TEXT("Summary")).bOk; });
		S.Step(TEXT("Another field is renamed"), [&] { return Base->RenameField(TEXT("Limit"), TEXT("Cap")).bOk; });
		S.Step(TEXT("The subclass is renamed"), [&] { return RenameClass(TEXT("es_ren_child"), TEXT("es_ren_leaf")); });

		const TSharedPtr<FVerseCodeModelClass> Other = S.Class(TEXT("es_ren_other"));
		S.Step(TEXT("The field holding an instance is renamed"), [&] { return Other->RenameField(TEXT("Holder"), TEXT("Source")).bOk; });
		S.Step(TEXT("The function takes back its first name"), [&] { return Base->RenameFunction(TEXT("Increment"), TEXT("Bump")).bOk; });
		S.Step(TEXT("Two classes swap names"), [&]
		{
			return RenameClass(TEXT("es_ren_other"), TEXT("es_ren_temp")) && RenameClass(TEXT("es_ren_leaf"), TEXT("es_ren_other")) && RenameClass(TEXT("es_ren_temp"), TEXT("es_ren_leaf"))
				&& S.Model().FindClass(FSequence::Path(TEXT("es_ren_leaf"))).Pin() == Other && S.Model().FindClass(FSequence::Path(TEXT("es_ren_other"))).Pin() == Child;
		});
		S.Step(TEXT("The first field and its class take back their first names"), [&]
		{
			return Base->RenameField(TEXT("Sum"), TEXT("Count")).bOk && RenameClass(TEXT("es_ren_trunk"), TEXT("es_ren_base"));
		});
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Classes that exist in the model alone, built up and used by each other before any save: supertypes and
// overrides on an added class, an added class held by another, renamed twice, removed and added again.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequenceAddedClassesTest, "System.VerseCodeModel.EditSequence.AddedClasses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequenceAddedClassesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, AddedClassesSnippet, { EditSequenceOwnFile }, [](FSequence& S)
	{
		FVerseCodeModel& CodeModel = S.Model();
		TSharedPtr<FVerseCodeModelClass> First;
		TSharedPtr<FVerseCodeModelClass> Second;

		S.Step(TEXT("A class is added and given a field"), [&]
		{
			First = CodeModel.AddClass(FSequence::Path(TEXT("es_add_one"))).Pin();
			return First.IsValid() && First->AddField(TEXT("Count"), MakeEditSequenceInt(1)).IsValid();
		});
		S.Step(TEXT("It takes a superclass"), [&] { return First->AddSupertype(FSequence::Path(TEXT("es_add_base"))).bOk; });
		S.Step(TEXT("It overrides a field it inherits"), [&] { return First->RequestFieldOverride(TEXT("Size"), MakeEditSequenceInt(4)).IsValid(); });
		S.Step(TEXT("It overrides a function it inherits"), [&]
		{
			const TSharedPtr<FVerseCodeModelFunction> Grow = First->RequestFunctionOverride(TEXT("Grow")).Pin();
			return Grow.IsValid() && Grow->SetBodyText(TEXT("Size + 2"));
		});
		S.Step(TEXT("It is renamed"), [&] { return CodeModel.RenameClass(FSequence::Path(TEXT("es_add_one")), TEXT("es_add_first")).IsValid(); });

		S.Step(TEXT("A second class is added, to a file of its own, holding the first"), [&]
		{
			Second = CodeModel.AddClass(FSequence::Path(TEXT("es_add_two"))).Pin();
			const TSharedPtr<FVerseCodeModelValue> Archetype = CodeModel.MakeValueForClass(FSequence::Path(TEXT("es_add_first")));
			return Second.IsValid() && Archetype.IsValid() && Second->AddField(TEXT("First"), Archetype.ToSharedRef()).IsValid();
		});
		S.Step(TEXT("The first is renamed again"), [&] { return CodeModel.RenameClass(FSequence::Path(TEXT("es_add_first")), TEXT("es_add_prime")).IsValid(); });
		S.Step(TEXT("A field of the first is renamed, then set in the archetype the second holds"), [&]
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = First->RenameField(TEXT("Count"), TEXT("Total")).bOk ? FindEditSequenceArchetype(*Second, TEXT("First")) : nullptr;
			return Archetype.IsValid() && Archetype->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Total"), 7).bOk;
		});

		S.Step(TEXT("The first takes an interface"), [&] { return First->AddSupertype(FSequence::Path(TEXT("es_add_contract"))).bOk; });
		S.Step(TEXT("And lets go of it"), [&] { return First->RemoveSupertype(FSequence::Path(TEXT("es_add_contract"))).bOk; });
		S.Step(TEXT("Its overrides are dropped"), [&] { return First->ClearFieldOverride(TEXT("Size")).IsValid() && First->ClearFunctionOverride(TEXT("Grow")).IsValid(); });

		S.Step(TEXT("The second is removed, and added again"), [&]
		{
			if (!CodeModel.RemoveClass(FSequence::Path(TEXT("es_add_two"))).bOk)
			{
				return false;
			}

			Second = CodeModel.AddClass(FSequence::Path(TEXT("es_add_two"))).Pin();
			return Second.IsValid() && Second->AddField(TEXT("Count"), MakeEditSequenceInt(2)).IsValid();
		});
		S.Step(TEXT("A third is added, as a subclass of the first"), [&]
		{
			const TSharedPtr<FVerseCodeModelClass> Third = CodeModel.AddClass(FSequence::Path(TEXT("es_add_three"))).Pin();
			return Third.IsValid() && Third->AddSupertype(FSequence::Path(TEXT("es_add_prime"))).bOk;
		});
		S.Step(TEXT("The first takes back an earlier name"), [&] { return CodeModel.RenameClass(FSequence::Path(TEXT("es_add_prime")), TEXT("es_add_first")).IsValid(); });
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Edits of several kinds, then the edits that undo them, in another order: the model ends where it started,
// with no class modified and nothing left for a save to write.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequenceInversesTest, "System.VerseCodeModel.EditSequence.Inverses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequenceInversesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, InversesSnippet, {}, [](FSequence& S)
	{
		FVerseCodeModel& CodeModel = S.Model();
		const UE::Core::FVersePath ContractPath = FSequence::Path(TEXT("es_inv_contract"));
		const TSharedPtr<FVerseCodeModelClass> Subject = S.Class(TEXT("es_inv_subject"));
		const TSharedPtr<FVerseCodeModelIntValue> CountValue = S.Value<FVerseCodeModelIntValue>(TEXT("es_inv_subject"), TEXT("Count"));
		const TSharedPtr<FVerseCodeModelField> Flag = S.Field(TEXT("es_inv_subject"), TEXT("Flag"));
		const TSharedPtr<FVerseCodeModelField> Name = S.Field(TEXT("es_inv_subject"), TEXT("Name"));
		const TSharedPtr<FVerseCodeModelFunction> Step = S.Function(TEXT("es_inv_subject"), TEXT("Step"));

		S.Step(TEXT("A field is set and renamed"), [&] { return CountValue->SetValue(9).bOk && Subject->RenameField(TEXT("Count"), TEXT("Tmp")).bOk; });
		S.Step(TEXT("A field is added and another made a var"), [&]
		{
			return Subject->AddField(TEXT("Extra"), MakeEditSequenceInt(3)).IsValid() && Flag->SetStorage(EVerseCodeModelFieldStorage::Var);
		});
		S.Step(TEXT("A level is narrowed, an interface taken and a specifier added"), [&]
		{
			return Name->SetAccess(EVerseCodeModelAccess::Internal) && Subject->AddSupertype(ContractPath).bOk && Subject->AddSpecifier(EVerseCodeModelClassSpecifier::Unique).bOk;
		});
		S.Step(TEXT("A class is renamed, one removed and one added"), [&]
		{
			return CodeModel.RenameClass(FSequence::Path(TEXT("es_inv_other")), TEXT("es_inv_moved")).IsValid()
				&& CodeModel.RemoveClass(FSequence::Path(TEXT("es_inv_gone"))).bOk
				&& CodeModel.AddClass(FSequence::Path(TEXT("es_inv_new"))).IsValid();
		});
		S.Step(TEXT("A block clause is added and moved first"), [&] { return Subject->AddBlockClause(TEXT("set Total = 2")).IsValid() && Subject->MoveBlockClause(1, 0).bOk; });
		S.Step(TEXT("A body is replaced"), [&] { return Step->SetBodyText(TEXT("Tmp + 2")); });

		S.Step(TEXT("The added field is removed and the first set back"), [&] { return Subject->RemoveField(TEXT("Extra")).bOk && CountValue->SetValue(1).bOk; });
		S.Step(TEXT("The renamed class takes its name back, the removed one is restored and the added one removed"), [&]
		{
			return CodeModel.RenameClass(FSequence::Path(TEXT("es_inv_moved")), TEXT("es_inv_other")).IsValid()
				&& CodeModel.RestoreRemovedClass(FSequence::Path(TEXT("es_inv_gone"))).IsValid()
				&& CodeModel.RemoveClass(FSequence::Path(TEXT("es_inv_new"))).bOk;
		});
		S.Step(TEXT("The field takes its name back and the body its text"), [&] { return Subject->RenameField(TEXT("Tmp"), TEXT("Count")).bOk && Step->SetBodyText(TEXT("Count + 1")); });
		S.Step(TEXT("The interface, the specifier, the level and the var are put back"), [&]
		{
			return Subject->RemoveSupertype(ContractPath).bOk && Subject->RemoveSpecifier(EVerseCodeModelClassSpecifier::Unique).bOk
				&& Name->SetAccess(EVerseCodeModelAccess::Public) && Flag->SetStorage(EVerseCodeModelFieldStorage::Value);
		});
		S.Step(TEXT("The block clause is moved back and removed"), [&] { return Subject->MoveBlockClause(0, 1).bOk && Subject->RemoveBlockClause(1).bOk; });

		S.CheckBackToStart();
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Values inside values: archetypes in an array added, set, moved and removed while their struct's members
// and the struct itself are renamed under them; options set, unset and set again; references to an
// enumerator and to a class that is then renamed.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequenceValuesTest, "System.VerseCodeModel.EditSequence.Values", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequenceValuesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, ValuesSnippet, {}, [](FSequence& S)
	{
		FVerseCodeModel& CodeModel = S.Model();
		const TSharedPtr<FVerseCodeModelClass> Holder = S.Class(TEXT("es_val_holder"));
		const TSharedPtr<FVerseCodeModelArrayValue> Parts = S.Value<FVerseCodeModelArrayValue>(TEXT("es_val_holder"), TEXT("Parts"));
		const TSharedPtr<FVerseCodeModelArrayValue> Counts = S.Value<FVerseCodeModelArrayValue>(TEXT("es_val_holder"), TEXT("Counts"));
		const TSharedPtr<FVerseCodeModelOptionValue> Maybe = S.Value<FVerseCodeModelOptionValue>(TEXT("es_val_holder"), TEXT("Maybe"));
		const TSharedPtr<FVerseCodeModelOptionValue> Best = S.Value<FVerseCodeModelOptionValue>(TEXT("es_val_holder"), TEXT("Best"));
		const TSharedPtr<FVerseCodeModelReferenceValue> Kind = S.Value<FVerseCodeModelReferenceValue>(TEXT("es_val_holder"), TEXT("Kind"));
		const TSharedPtr<FVerseCodeModelReferenceValue> Child = S.Value<FVerseCodeModelReferenceValue>(TEXT("es_val_holder"), TEXT("Child"));
		const TSharedPtr<FVerseCodeModelArchetypeValue> One = S.Value<FVerseCodeModelArchetypeValue>(TEXT("es_val_holder"), TEXT("One"));

		S.Step(TEXT("Archetypes are added to an array, last and first, and set"), [&]
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Last = CastNode<FVerseCodeModelArchetypeValue>(Parts->AddElement().Pin());
			const TSharedPtr<FVerseCodeModelArchetypeValue> Leading = CastNode<FVerseCodeModelArchetypeValue>(Parts->InsertElement(0).Pin());
			return Last.IsValid() && Leading.IsValid()
				&& Last->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Width"), 5).bOk
				&& Leading->TrySetElementValueByName<FVerseCodeModelStringValue>(TEXT("Tag"), TEXT("first")).bOk;
		});

		const TSharedPtr<FVerseCodeModelClass> Part = S.Class(TEXT("es_val_part"));
		S.Step(TEXT("A member of their struct is renamed"), [&] { return Part->RenameField(TEXT("Width"), TEXT("Breadth")).bOk; });
		S.Step(TEXT("An element is set through the renamed member, then moved first"), [&]
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Last = CastNode<FVerseCodeModelArchetypeValue>(Parts->GetMutableElementValue(2).Pin());
			return Last.IsValid() && Last->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Breadth"), 6).bOk && Parts->MoveElement(2, 0).bOk;
		});
		S.Step(TEXT("An element is removed from the middle"), [&] { return Parts->RemoveElementAt(1).bOk; });
		S.Step(TEXT("The struct is renamed"), [&] { return CodeModel.RenameClass(FSequence::Path(TEXT("es_val_part")), TEXT("es_val_piece")).IsValid(); });

		S.Step(TEXT("Two options are set, one to an archetype of the renamed struct"), [&]
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> BestPart = CastNode<FVerseCodeModelArchetypeValue>(Best->Set().Pin());
			const TSharedPtr<FVerseCodeModelIntValue> MaybeInt = CastNode<FVerseCodeModelIntValue>(Maybe->Set().Pin());
			return BestPart.IsValid() && MaybeInt.IsValid()
				&& BestPart->TrySetElementValueByName<FVerseCodeModelStringValue>(TEXT("Tag"), TEXT("best")).bOk && MaybeInt->SetValue(4).bOk;
		});
		S.Step(TEXT("An option is unset and set again"), [&]
		{
			const TSharedPtr<FVerseCodeModelIntValue> MaybeInt = Maybe->Unset().bOk ? CastNode<FVerseCodeModelIntValue>(Maybe->Set().Pin()) : nullptr;
			return MaybeInt.IsValid() && MaybeInt->SetValue(8).bOk;
		});
		S.Step(TEXT("An int is added to an array, set, moved first, and another removed"), [&]
		{
			return Counts->AddElement().IsValid() && Counts->TrySetElementValue<FVerseCodeModelIntValue>(2, 3).bOk && Counts->MoveElement(2, 0).bOk && Counts->RemoveElementAt(1).bOk;
		});

		S.Step(TEXT("Two references name something else"), [&]
		{
			return Kind->SetReferencedVersePath(FSequence::Path(TEXT("es_val_kind/Blue"))).bOk && Child->SetReferencedVersePath(FSequence::Path(TEXT("es_val_move"))).bOk;
		});
		S.Step(TEXT("The class a reference names is renamed"), [&] { return CodeModel.RenameClass(FSequence::Path(TEXT("es_val_move")), TEXT("es_val_run")).IsValid(); });

		S.Step(TEXT("An archetype is set, its struct's other member renamed, and that one set"), [&]
		{
			return One->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Breadth"), 9).bOk && Part->RenameField(TEXT("Tag"), TEXT("Label")).bOk
				&& One->TrySetElementValueByName<FVerseCodeModelStringValue>(TEXT("Label"), TEXT("x")).bOk;
		});
		S.Step(TEXT("The array's field is renamed and an option unset"), [&] { return Holder->RenameField(TEXT("Parts"), TEXT("Pieces")).bOk && Best->Unset().bOk; });
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Functions edited piece by piece while the members their bodies use are renamed: bodies as text and as
// trees, parameters, an override made and dropped, block clauses added, moved and removed, a function
// imported, renamed and removed.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequenceFunctionsTest, "System.VerseCodeModel.EditSequence.Functions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequenceFunctionsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, FunctionsSnippet, {}, [](FSequence& S)
	{
		const TSharedPtr<FVerseCodeModelClass> Base = S.Class(TEXT("es_fn_base"));
		const TSharedPtr<FVerseCodeModelFunction> Advance = S.Function(TEXT("es_fn_base"), TEXT("Step"));
		const TSharedPtr<FVerseCodeModelFunction> Apply = S.Function(TEXT("es_fn_base"), TEXT("Apply"));

		S.Step(TEXT("A body is replaced"), [&] { return Advance->SetBodyText(TEXT("N + 2")); });
		S.Step(TEXT("A parameter is renamed, and the body with it"), [&] { return Advance->RenameParameter(0, TEXT("Amount")) && Advance->SetBodyText(TEXT("Amount + 2")); });

		// The subclass that calls the function is not opened yet: the rename reaches it through its source.
		S.Step(TEXT("The function is renamed"), [&] { return Base->RenameFunction(TEXT("Step"), TEXT("Advance")).bOk; });

		const TSharedPtr<FVerseCodeModelClass> Child = S.Class(TEXT("es_fn_child"));
		const TSharedPtr<FVerseCodeModelFunction> Twice = S.Function(TEXT("es_fn_child"), TEXT("Twice"));
		S.Step(TEXT("A parameter is added, and every call given an argument for it"), [&]
		{
			return Advance->AddParameter(TEXT("Scale:int")) && Advance->SetBodyText(TEXT("Amount * Scale"))
				&& Apply->SetBodyText(TEXT("set Total = Advance(N, 2)")) && Twice->SetBodyText(TEXT("Advance(N, 2) * 2"));
		});
		S.Step(TEXT("The subclass overrides the edited function"), [&]
		{
			const TSharedPtr<FVerseCodeModelFunction> Overriding = Child->RequestFunctionOverride(TEXT("Advance")).Pin();
			return Overriding.IsValid() && Overriding->SetBodyText(TEXT("Amount + Scale"));
		});

		S.Step(TEXT("The field the bodies set is renamed"), [&] { return Base->RenameField(TEXT("Total"), TEXT("Sum")).bOk; });
		S.Step(TEXT("A statement is inserted into a body's tree"), [&]
		{
			const TSharedPtr<FVerseCodeModelBlockExpr> Body = Apply->GetMutableBody().Pin();
			const TSharedPtr<FVerseCodeModelExpr> Statement = Apply->ParseExpr(TEXT("set Sum = Sum + 1"));
			return Body.IsValid() && Statement.IsValid() && Body->InsertStatement(1, Statement.ToSharedRef());
		});
		S.Step(TEXT("The field is renamed again, under the edited tree"), [&] { return Base->RenameField(TEXT("Sum"), TEXT("Acc")).bOk; });

		S.Step(TEXT("A block clause is added, moved first, and the other given a new body"), [&]
		{
			return Base->AddBlockClause(TEXT("set Acc = Acc + 5")).IsValid() && Base->MoveBlockClause(1, 0).bOk
				&& Base->GetMutableBlockClauses().IsValidIndex(1) && Base->GetMutableBlockClauses()[1]->SetBodyText(TEXT("set Acc = 3"));
		});
		S.Step(TEXT("The override is dropped"), [&] { return Child->ClearFunctionOverride(TEXT("Advance")).IsValid(); });
		S.Step(TEXT("A function is imported from text and renamed"), [&]
		{
			return Base->ImportFunctionVerseText(TEXT("Reset<public>():void =\n    set Acc = 0")).IsValid()
				&& Base->RenameFunction(TEXT("Reset"), TEXT("Clear")).bOk;
		});
		S.Step(TEXT("A declaration is replaced whole"), [&] { return Advance->SetDeclarationText(TEXT("Advance<public>(Amount:int, Scale:int):int = Amount * Scale + 1")); });
		S.Step(TEXT("The imported function and the added block clause are removed"), [&] { return Base->RemoveFunction(TEXT("Clear")).bOk && Base->RemoveBlockClause(0).bOk; });
		S.Step(TEXT("The added parameter is removed, and its argument from every call"), [&]
		{
			return Advance->RemoveParameter(1) && Advance->SetBodyText(TEXT("Amount + 1"))
				&& Apply->SetBodyText(TEXT("set Acc = Advance(N)")) && Twice->SetBodyText(TEXT("Advance(N) * 2"));
		});
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class changing what it inherits from while it overrides what it inherits: an interface taken, the
// superclass swapped for another, overrides made against each, the supertypes' members and the superclass
// renamed under the overrides, the interface dropped and taken again.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequenceSupertypesTest, "System.VerseCodeModel.EditSequence.Supertypes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequenceSupertypesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, SupertypesSnippet, {}, [](FSequence& S)
	{
		FVerseCodeModel& CodeModel = S.Model();
		const UE::Core::FVersePath InterfacePath = FSequence::Path(TEXT("es_sup_i"));
		const TSharedPtr<FVerseCodeModelClass> Derived = S.Class(TEXT("es_sup_d"));

		S.Step(TEXT("A field of the superclass is overridden"), [&] { return Derived->RequestFieldOverride(TEXT("Size"), MakeEditSequenceInt(5)).IsValid(); });
		S.Step(TEXT("An interface is taken"), [&] { return Derived->AddSupertype(InterfacePath).bOk; });
		S.Step(TEXT("A field of the interface is overridden"), [&] { return Derived->RequestFieldOverride(TEXT("Weight"), MakeEditSequenceInt(3)).IsValid(); });
		S.Step(TEXT("The first override is dropped, and the superclass with it"), [&]
		{
			return Derived->ClearFieldOverride(TEXT("Size")).IsValid() && Derived->RemoveSupertype(FSequence::Path(TEXT("es_sup_a"))).bOk;
		});
		S.Step(TEXT("Another superclass is taken"), [&] { return Derived->AddSupertype(FSequence::Path(TEXT("es_sup_b"))).bOk; });
		S.Step(TEXT("A field and a function of the new superclass are overridden"), [&]
		{
			const TSharedPtr<FVerseCodeModelFunction> Name = Derived->RequestFieldOverride(TEXT("Size"), MakeEditSequenceInt(7)).IsValid()
				? Derived->RequestFunctionOverride(TEXT("Name")).Pin()
				: nullptr;
			return Name.IsValid() && Name->SetBodyText(TEXT("\"d\""));
		});

		// The supertypes are opened only now: in the runs that open nothing else, the edits so far read them from
		// the program.
		const TSharedPtr<FVerseCodeModelClass> Super = S.Class(TEXT("es_sup_b"));
		S.Step(TEXT("The overridden field is renamed in the superclass"), [&] { return Super->RenameField(TEXT("Size"), TEXT("Extent")).bOk; });
		S.Step(TEXT("The superclass is renamed"), [&] { return CodeModel.RenameClass(FSequence::Path(TEXT("es_sup_b")), TEXT("es_sup_bee")).IsValid(); });

		const TSharedPtr<FVerseCodeModelClass> Interface = S.Class(TEXT("es_sup_i"));
		S.Step(TEXT("The overridden field is renamed in the interface"), [&] { return Interface->RenameField(TEXT("Weight"), TEXT("Mass")).bOk; });
		S.Step(TEXT("That override is dropped, and the interface with it"), [&]
		{
			return Derived->ClearFieldOverride(TEXT("Mass")).IsValid() && Derived->RemoveSupertype(InterfacePath).bOk;
		});
		S.Step(TEXT("The interface is taken again"), [&] { return Derived->AddSupertype(InterfacePath).bOk; });
		S.Step(TEXT("The class's own field is renamed, then the class"), [&]
		{
			return Derived->RenameField(TEXT("Own"), TEXT("Mine")).bOk && CodeModel.RenameClass(FSequence::Path(TEXT("es_sup_d")), TEXT("es_sup_derived")).IsValid();
		});
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Two files and a third still to be made: a rename in one file respells the other, classes are added to
// the second and to a file of their own, a class is removed, restored, edited, removed and restored again.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequenceTwoFilesTest, "System.VerseCodeModel.EditSequence.TwoFiles", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequenceTwoFilesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, TwoFilesSnippet, { TwoFilesOtherFile, EditSequenceOwnFile }, [](FSequence& S)
	{
		FVerseCodeModel& CodeModel = S.Model();
		const UE::Core::FVersePath GonePath = FSequence::Path(TEXT("es_file_gone"));
		const TSharedPtr<FVerseCodeModelClass> Base = S.Class(TEXT("es_file_base"));
		TSharedPtr<FVerseCodeModelClass> Gone;

		// The class of the other file that uses the field is not opened here: in the runs that open nothing else, the
		// renames reach it through its source.
		S.Step(TEXT("A field used from the other file is renamed"), [&] { return Base->RenameField(TEXT("Size"), TEXT("Extent")).bOk; });
		S.Step(TEXT("Its class is renamed"), [&] { return CodeModel.RenameClass(FSequence::Path(TEXT("es_file_base")), TEXT("es_file_root")).IsValid(); });
		S.Step(TEXT("A class is added and given a field"), [&]
		{
			const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.AddClass(FSequence::Path(TEXT("es_file_new"))).Pin();
			return Added.IsValid() && Added->AddField(TEXT("Count"), MakeEditSequenceInt(1)).IsValid();
		});
		S.Step(TEXT("A class is removed from the first file"), [&] { return CodeModel.RemoveClass(GonePath).bOk; });
		S.Step(TEXT("A class is added to a file of its own, under the renamed class"), [&]
		{
			const TSharedPtr<FVerseCodeModelClass> Alone = CodeModel.AddClass(FSequence::Path(TEXT("es_file_alone"))).Pin();
			return Alone.IsValid() && Alone->AddSupertype(FSequence::Path(TEXT("es_file_root"))).bOk;
		});
		S.Step(TEXT("A class of the other file is renamed"), [&] { return CodeModel.RenameClass(FSequence::Path(TEXT("es_file_peer")), TEXT("es_file_mate")).IsValid(); });

		S.Step(TEXT("The removed class is restored and given a field"), [&]
		{
			Gone = CodeModel.RestoreRemovedClass(GonePath).Pin();
			return Gone.IsValid() && Gone->AddField(TEXT("Back"), MakeEditSequenceInt(1)).IsValid();
		});
		S.Step(TEXT("It is removed again"), [&] { return CodeModel.RemoveClass(GonePath).bOk; });
		S.Step(TEXT("The class in a file of its own is renamed"), [&] { return CodeModel.RenameClass(FSequence::Path(TEXT("es_file_alone")), TEXT("es_file_solo")).IsValid(); });

		const TSharedPtr<FVerseCodeModelClass> User = S.Class(TEXT("es_file_user"));
		S.Step(TEXT("The field is renamed again, and set in the archetype the other file writes"), [&]
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Held = Base->RenameField(TEXT("Extent"), TEXT("Span")).bOk ? FindEditSequenceArchetype(*User, TEXT("Held")) : nullptr;
			return Held.IsValid() && Held->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Span"), 5).bOk;
		});
		S.Step(TEXT("The class removed twice is restored, with the field it was given"), [&]
		{
			return CodeModel.RestoreRemovedClass(GonePath).Pin() == Gone && Gone->GetField(TEXT("Back")).IsValid();
		});
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Edits, a save and its build, then more edits on what the build made of the first ones: a member renamed
// again from the name the save gave it, an added class renamed and then removed now that the source
// declares it, a class given back a name the program no longer has.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequenceRoundsTest, "System.VerseCodeModel.EditSequence.Rounds", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequenceRoundsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunCheckingEveryStep(*this, RoundsSnippet, {}, [](FSequence& S)
	{
		FVerseCodeModel& CodeModel = S.Model();
		const TSharedPtr<FVerseCodeModelClass> Base = S.Class(TEXT("es_round_base"));
		const TSharedPtr<FVerseCodeModelField> Count = S.Field(TEXT("es_round_base"), TEXT("Count"));
		TSharedPtr<FVerseCodeModelClass> Added;

		S.Step(TEXT("A field is renamed"), [&] { return Base->RenameField(TEXT("Count"), TEXT("Total")).bOk; });
		S.Step(TEXT("A class is added and given a field"), [&]
		{
			Added = CodeModel.AddClass(FSequence::Path(TEXT("es_round_new"))).Pin();
			return Added.IsValid() && Added->AddField(TEXT("Extra"), MakeEditSequenceInt(2)).IsValid();
		});
		S.Step(TEXT("The field's class is renamed"), [&] { return CodeModel.RenameClass(FSequence::Path(TEXT("es_round_base")), TEXT("es_round_root")).IsValid(); });
		S.SaveAndBuild();
		S.Check(TEXT("The field is the node it was before the save, under the name the save wrote."), Count.IsValid() && Base.IsValid() && Base->GetField(TEXT("Total")).Pin() == Count);

		S.Step(TEXT("The field is renamed from the name the save gave it"), [&] { return Base->RenameField(TEXT("Total"), TEXT("Sum")).bOk; });
		S.Step(TEXT("The class the save declared is renamed and given a field"), [&]
		{
			return CodeModel.RenameClass(FSequence::Path(TEXT("es_round_new")), TEXT("es_round_newer")).IsValid() && Added->AddField(TEXT("More"), MakeEditSequenceInt(3)).IsValid();
		});
		S.Step(TEXT("A field the save declared is set"), [&]
		{
			const TSharedPtr<FVerseCodeModelIntValue> Extra = ResolveMutableValueAs<FVerseCodeModelIntValue>(Added->GetMutableField(TEXT("Extra")));
			return Extra.IsValid() && Extra->SetValue(4).bOk;
		});
		S.SaveAndBuild();

		S.Step(TEXT("The class added two saves ago is removed"), [&] { return CodeModel.RemoveClass(FSequence::Path(TEXT("es_round_newer"))).bOk; });
		S.Step(TEXT("The first class takes back the name the program no longer has"), [&] { return CodeModel.RenameClass(FSequence::Path(TEXT("es_round_root")), TEXT("es_round_base")).IsValid(); });
		S.SaveAndBuild();
		S.Check(TEXT("The removed class is gone once a build no longer has it."), !CodeModel.FindClass(FSequence::Path(TEXT("es_round_newer"))).IsValid());
		S.Check(TEXT("The first class is the node it was, under its first name."), CodeModel.FindClass(FSequence::Path(TEXT("es_round_base"))).Pin() == Base);
	});

	return true;
}

#endif // WITH_AUTOMATION_TESTS
