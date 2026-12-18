// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests
{

static TSharedPtr<FVerseCodeModelFunction> FindOverload(FVerseCodeModelClass& Class, const TCHAR* FunctionName, const TCHAR* ParametersText)
{
	for (const TSharedRef<FVerseCodeModelFunction>& Function : Class.GetMutableFunctions())
	{
		if (Function->GetName() == FName(FunctionName) && Function->GetParametersText() == ParametersText)
		{
			return Function;
		}
	}

	return nullptr;
}

static bool HasArchetypeChild(FAutomationTestBase& Test, const FVerseCodeModelClass& Class, const TCHAR* FieldName, const TCHAR* ChildName)
{
	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	const TSharedPtr<const FVerseCodeModelArchetypeValue> Archetype = Field.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Field->GetValue().Pin()) : nullptr;
	if (!Test.TestNotNull(*FString::Printf(TEXT("'%s' holds an archetype"), FieldName), Archetype.Get()))
	{
		return false;
	}

	return Archetype->GetElementIndex(ChildName) != INDEX_NONE;
}

static void ExpectIntField(FAutomationTestBase& Test, const FVerseCodeModelClass& Class, const TCHAR* FieldName, const TCHAR* Label, int64 Expected)
{
	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	const TSharedPtr<const FVerseCodeModelIntValue> Int = Field.IsValid() ? CastNode<FVerseCodeModelIntValue>(Field->GetValue().Pin()) : nullptr;
	if (Test.TestNotNull(*FString::Printf(TEXT("%s: %s is an int field"), Label, FieldName), Int.Get()))
	{
		Test.TestEqual(*FString::Printf(TEXT("%s: %s"), Label, FieldName), Int->GetValue(), Expected);
	}
}

} // namespace UE::VerseCodeModel::Tests

// -----------------------------------------------------------------------------------------------------
// A rename on the class reaches, through the code model, what the model holds under the old name: the
// declarations overriding the member in every implementor, loaded for the purpose, and the archetype
// arguments that set it in any loaded class.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenamePropagationTest, "System.VerseCodeModel.Class.RenamePropagation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenamePropagationTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		rename_prop_base<public> := class:
		    Foo<public>(X:int):int = X
		    Pick<public>(X:int):int = X
		    Pick<public>(X:float):float = X
		    Field<public>:int = 1

		rename_prop_child<public> := class(rename_prop_base):
		    Foo<override>(X:int):int = X + 1
		    Pick<override>(X:int):int = X + 1
		    Field<override>:int = 2

		rename_prop_grandchild<public> := class(rename_prop_child):
		    Foo<override>(X:int):int = X + 2

		rename_prop_holder<public> := class:
		    B<public>:rename_prop_base = rename_prop_base{Field := 3}
		    C<public>:rename_prop_child = rename_prop_child{Field := 4}
		    D<public>:rename_prop_base = rename_prop_base{}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	// The holder and the grandchild are loaded before the rename; the child only by the rename itself.
	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("rename_prop_base"));
	const TSharedPtr<FVerseCodeModelClass> Grandchild = Scope.FindSubjectClass(*this, TEXT("rename_prop_grandchild"));
	const TSharedPtr<FVerseCodeModelClass> Holder = Scope.FindSubjectClass(*this, TEXT("rename_prop_holder"));
	if (!Base.IsValid() || !Grandchild.IsValid() || !Holder.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> Foo = Base->GetMutableFunction(TEXT("Foo")).Pin();
	const TSharedPtr<FVerseCodeModelFunction> PickInt = FindOverload(*Base, TEXT("Pick"), TEXT("(X:int)"));
	if (!TestNotNull(TEXT("Foo"), Foo.Get()) || !TestNotNull(TEXT("The int overload"), PickInt.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Foo renames"), Base->RenameFunction(*Foo, TEXT("Bar")).bOk);
	TestTrue(TEXT("The int overload renames"), Base->RenameFunction(*PickInt, TEXT("PickInt")).bOk);
	TestTrue(TEXT("Field renames"), Base->RenameField(TEXT("Field"), TEXT("Value")).bOk);

	if (const TSharedPtr<FVerseCodeModelClass> Child = Scope.FindSubjectClass(*this, TEXT("rename_prop_child")))
	{
		const TSharedPtr<const FVerseCodeModelFunction> Bar = Child->GetFunction(TEXT("Bar")).Pin();
		if (TestNotNull(TEXT("The child's override follows Foo"), Bar.Get()))
		{
			TestTrue(TEXT("And stays an override"), Bar->GetOrigin() == EVerseCodeModelMemberOrigin::Override);
		}
		TestNotNull(TEXT("The child's override follows the int overload"), Child->GetFunction(TEXT("PickInt")).Pin().Get());
		TestNotNull(TEXT("The float overload is untouched"), Child->GetFunction(TEXT("Pick")).Pin().Get());
		TestTrue(TEXT("Which the child inherits"), Child->IsNameDeclared(TEXT("Pick")) && !Child->IsNameDeclared(TEXT("Pick"), EVerseCodeModelFieldFilter::Own));
		TestNotNull(TEXT("The child's override follows Field"), Child->GetField(TEXT("Value")).Pin().Get());
		TestFalse(TEXT("No Foo is left in the child"), Child->IsNameDeclared(TEXT("Foo")));
		TestFalse(TEXT("No Field is left in the child"), Child->IsNameDeclared(TEXT("Field")));
		TestTrue(TEXT("The child is modified"), Child->IsModified());

		FString ChildSource;
		if (Scope.RegenerateSource(*this, TEXT("rename_prop_child"), ChildSource))
		{
			const FString Stripped = StripWhitespace(ChildSource);
			TestTrue(TEXT("The child writes its renamed overrides"),
				Stripped.Contains(TEXT("Bar<override>(X:int):int=X+1")) && Stripped.Contains(TEXT("PickInt<override>(X:int):int=X+1")) && Stripped.Contains(TEXT("Value<override>:int=2")));
		}
	}

	TestNotNull(TEXT("The grandchild's override follows through the child's"), Grandchild->GetFunction(TEXT("Bar")).Pin().Get());
	TestFalse(TEXT("No Foo is left in the grandchild"), Grandchild->IsNameDeclared(TEXT("Foo")));

	TestTrue(TEXT("The base archetype's argument follows"), HasArchetypeChild(*this, *Holder, TEXT("B"), TEXT("Value")) && !HasArchetypeChild(*this, *Holder, TEXT("B"), TEXT("Field")));
	TestTrue(TEXT("The child archetype's argument follows"), HasArchetypeChild(*this, *Holder, TEXT("C"), TEXT("Value")));
	TestTrue(TEXT("The unauthored member follows"), HasArchetypeChild(*this, *Holder, TEXT("D"), TEXT("Value")));
	TestTrue(TEXT("The holder is modified"), Holder->IsModified());

	TArray<UE::Core::FVersePath> SavedTogether;
	Scope.GetCodeModel().Query().GatherSavedWith(Base->GetVersePath(), SavedTogether);
	TestEqual(TEXT("Saving the base saves the three classes its renames reached"), SavedTogether.Num(), 4);
	TestTrue(TEXT("Starting with the base itself"), SavedTogether.Num() > 0 && SavedTogether[0] == Base->GetVersePath());
	TestTrue(TEXT("Including the holder"), SavedTogether.Contains(Holder->GetVersePath()));
	TestTrue(TEXT("And the grandchild"), SavedTogether.Contains(Grandchild->GetVersePath()));

	FString BaseSource;
	if (Scope.RegenerateSource(*this, TEXT("rename_prop_base"), BaseSource))
	{
		const FString Stripped = StripWhitespace(BaseSource);
		TestTrue(TEXT("The base writes its renamed declarations"),
			Stripped.Contains(TEXT("Bar<public>(X:int):int=X")) && Stripped.Contains(TEXT("PickInt<public>(X:int):int=X")) && Stripped.Contains(TEXT("Value<public>:int=1")));
		TestTrue(TEXT("The float overload keeps its name"), Stripped.Contains(TEXT("Pick<public>(X:float):float=X")));
	}

	FString HolderSource;
	if (Scope.RegenerateSource(*this, TEXT("rename_prop_holder"), HolderSource))
	{
		const FString Stripped = StripWhitespace(HolderSource);
		TestTrue(TEXT("The arguments are respelled in place"),
			Stripped.Contains(TEXT("rename_prop_base{Value:=3}")) && Stripped.Contains(TEXT("rename_prop_child{Value:=4}")));
		TestTrue(TEXT("An unauthored member is not written"), Stripped.Contains(TEXT("D<public>:rename_prop_base=rename_prop_base{}")));
		TestFalse(TEXT("No old spelling is left in the holder's own declarations"), Stripped.Contains(TEXT("{Field")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenamePropagationRefusedTest, "System.VerseCodeModel.Class.RenamePropagationRefused", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenamePropagationRefusedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		rename_clash_base<public> := class:
		    Foo<public>():int = 1

		rename_clash_child<public> := class(rename_clash_base):
		    Bar():int = 2
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("rename_clash_base"));
	const TSharedPtr<FVerseCodeModelFunction> Foo = Base.IsValid() ? Base->GetMutableFunction(TEXT("Foo")).Pin() : nullptr;
	if (!TestNotNull(TEXT("Foo"), Foo.Get()))
	{
		return false;
	}

	TestFalse(TEXT("A name a subclass declares is refused"), Base->RenameFunction(*Foo, TEXT("Bar")).bOk);
	TestTrue(TEXT("Leaving the base untouched"), Foo->GetName() == FName(TEXT("Foo")) && !Base->IsModified());
	TestTrue(TEXT("Another name goes through"), Base->RenameFunction(*Foo, TEXT("Baz")).bOk);
	TestTrue(TEXT("The same name is a no-op"), Base->RenameFunction(*Foo, TEXT("Baz")).bOk);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Renames that reuse names: a name a rename freed, a name taken back, two members trading names. Each goes through the
// model, the writer and a reparse of what was written.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameSwapTest, "System.VerseCodeModel.Class.RenameSwap", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameSwapTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			rename_swap_subject<public> := class:
			    A<public>:int = 1
			    B<public>:int = 2

			rename_swap_sub<public> := class(rename_swap_subject):
			    Own<public>:int = 0
		)"));
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("rename_swap_subject"));
		const TSharedPtr<FVerseCodeModelClass> Sub = Scope.FindSubjectClass(*this, TEXT("rename_swap_sub"));
		if (!Class.IsValid() || !Sub.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> WasA = Class->GetMutableField(TEXT("A")).Pin();
		const TSharedPtr<FVerseCodeModelField> WasB = Class->GetMutableField(TEXT("B")).Pin();
		if (!TestNotNull(TEXT("A"), WasA.Get()) || !TestNotNull(TEXT("B"), WasB.Get()))
		{
			return false;
		}

		TestTrue(TEXT("A to C"), Class->RenameField(TEXT("A"), TEXT("C")).bOk);
		TestTrue(TEXT("B to A, a name the first rename freed"), Class->RenameField(TEXT("B"), TEXT("A")).bOk);
		TestTrue(TEXT("C to B, a name the second rename freed"), Class->RenameField(TEXT("C"), TEXT("B")).bOk);

		TestEqual(TEXT("The field that was A is B"), WasA->GetName().ToString(), FString(TEXT("B")));
		TestEqual(TEXT("The field that was B is A"), WasB->GetName().ToString(), FString(TEXT("A")));
		TestEqual(TEXT("Its own path follows"), WasA->GetVersePath().ToString(), MakeChildVersePath(Class->GetVersePath(), TEXT("B")).ToString());
		TestEqual(TEXT("Its source path is where it was built"), WasA->GetSourceVersePath().ToString(), MakeChildVersePath(Class->GetVersePath(), TEXT("A")).ToString());
		TestEqual(TEXT("Its own path follows"), WasB->GetVersePath().ToString(), MakeChildVersePath(Class->GetVersePath(), TEXT("A")).ToString());
		TestEqual(TEXT("Its source path is where it was built"), WasB->GetSourceVersePath().ToString(), MakeChildVersePath(Class->GetVersePath(), TEXT("B")).ToString());
		TestTrue(TEXT("Both are modified"), WasA->IsModified() && WasB->IsModified());
		TestEqual(TEXT("Still two fields"), Class->GetFields().Num(), 2);
		ExpectIntField(*this, *Class, TEXT("B"), TEXT("Model"), 1);
		ExpectIntField(*this, *Class, TEXT("A"), TEXT("Model"), 2);

		// Each swapped member's own path is the other's source path, which must not read as one member twice.
		TestEqual(TEXT("The subclass inherits both"), Sub->GetFields(EVerseCodeModelFieldFilter::All).Num(), 3);
		TestTrue(TEXT("Under their new names"), Sub->GetField(TEXT("A")).IsValid() && Sub->GetField(TEXT("B")).IsValid());

		if (!Scope.RegenerateSource(*this, TEXT("rename_swap_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("The first declaration carries the second's name"), Stripped.Contains(TEXT("B<public>:int=1")));
	TestTrue(TEXT("The second declaration carries the first's name"), Stripped.Contains(TEXT("A<public>:int=2")));
	TestFalse(TEXT("No C is written"), Stripped.Contains(TEXT("C<public>")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("rename_swap_subject")))
	{
		TestEqual(TEXT("Reparsed field count"), Class->GetFields().Num(), 2);
		ExpectIntField(*this, *Class, TEXT("B"), TEXT("Reparsed"), 1);
		ExpectIntField(*this, *Class, TEXT("A"), TEXT("Reparsed"), 2);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameOntoFreedNameTest, "System.VerseCodeModel.Class.RenameOntoFreedName", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameOntoFreedNameTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			rename_freed_subject<public> := class:
			    A<public>:int = 1
			    B<public>:int = 2
		)"));
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("rename_freed_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		TestFalse(TEXT("A cannot take B while B holds it"), Class->RenameField(TEXT("A"), TEXT("B")).bOk);
		TestTrue(TEXT("A to C"), Class->RenameField(TEXT("A"), TEXT("C")).bOk);
		TestTrue(TEXT("B to A, which the first rename freed"), Class->RenameField(TEXT("B"), TEXT("A")).bOk);
		TestFalse(TEXT("C cannot take A while the renamed B holds it"), Class->RenameField(TEXT("C"), TEXT("A")).bOk);
		ExpectIntField(*this, *Class, TEXT("C"), TEXT("Model"), 1);
		ExpectIntField(*this, *Class, TEXT("A"), TEXT("Model"), 2);
		TestFalse(TEXT("No B is left"), Class->GetField(TEXT("B")).IsValid());

		if (!Scope.RegenerateSource(*this, TEXT("rename_freed_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("Both renames are written"), Stripped.Contains(TEXT("C<public>:int=1")) && Stripped.Contains(TEXT("A<public>:int=2")));
	TestFalse(TEXT("No B is written"), Stripped.Contains(TEXT("B<public>")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("rename_freed_subject")))
	{
		ExpectIntField(*this, *Class, TEXT("C"), TEXT("Reparsed"), 1);
		ExpectIntField(*this, *Class, TEXT("A"), TEXT("Reparsed"), 2);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameTwiceTest, "System.VerseCodeModel.Class.RenameTwice", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameTwiceTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		rename_twice_subject<public> := class:
		    A<public>:int = 1
		    Run<public>():int = 1
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("rename_twice_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(TEXT("A")).Pin();
	const TSharedPtr<FVerseCodeModelFunction> Function = Class->GetMutableFunction(TEXT("Run")).Pin();
	if (!TestNotNull(TEXT("A"), Field.Get()) || !TestNotNull(TEXT("Run"), Function.Get()))
	{
		return false;
	}

	TestTrue(TEXT("A to C"), Class->RenameField(TEXT("A"), TEXT("C")).bOk);
	TestTrue(TEXT("C to D"), Class->RenameField(TEXT("C"), TEXT("D")).bOk);
	TestTrue(TEXT("Run to Go"), Class->RenameFunction(TEXT("Run"), TEXT("Go")).bOk);
	TestTrue(TEXT("Go to Walk"), Class->RenameFunction(TEXT("Go"), TEXT("Walk")).bOk);

	TestEqual(TEXT("The field is at its last name"), Field->GetVersePath().ToString(), MakeChildVersePath(Class->GetVersePath(), TEXT("D")).ToString());
	TestEqual(TEXT("Its source path is still the first"), Field->GetSourceVersePath().ToString(), MakeChildVersePath(Class->GetVersePath(), TEXT("A")).ToString());
	TestFalse(TEXT("Nothing is at the middle name"), Class->GetField(TEXT("C")).IsValid() || Class->GetFunction(TEXT("Go")).IsValid());
	TestEqual(TEXT("The function is at its last name"), Function->GetVersePath().ToString(), MakeChildVersePath(Class->GetVersePath(), TEXT("Walk")).ToString());
	TestEqual(TEXT("Its source path is still the first"), Function->GetSourceVersePath().ToString(), MakeChildVersePath(Class->GetVersePath(), TEXT("Run")).ToString());

	FString UpdatedSourceText;
	if (Scope.RegenerateSource(*this, TEXT("rename_twice_subject"), UpdatedSourceText))
	{
		const FString Stripped = StripWhitespace(UpdatedSourceText);
		TestTrue(TEXT("The last names are written"), Stripped.Contains(TEXT("D<public>:int=1")) && Stripped.Contains(TEXT("Walk<public>():int=1")));
		TestFalse(TEXT("Neither the first nor the middle name is left"),
			Stripped.Contains(TEXT("A<public>")) || Stripped.Contains(TEXT("C<public>")) || Stripped.Contains(TEXT("Run<public>")) || Stripped.Contains(TEXT("Go<public>")));
	}

	TestTrue(TEXT("D back to A"), Class->RenameField(TEXT("D"), TEXT("A")).bOk);
	TestTrue(TEXT("Walk back to Run"), Class->RenameFunction(TEXT("Walk"), TEXT("Run")).bOk);
	TestFalse(TEXT("Renamed back is not modified"), Field->IsModified() || Function->IsModified() || Class->IsModified());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A rename re-points the overrides at the member's new path, which is neither of the paths the member has after it
// is renamed again. The second rename has to find them by the path the first one left them at. The same for an
// override of a member no build has seen, which has no compiled path at all.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameTwiceWithOverridesTest, "System.VerseCodeModel.Class.RenameTwiceWithOverrides", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameTwiceWithOverridesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		rename_twice_base<public> := class:
		    X<public>:int = 1
		    Run<public>():int = 1

		rename_twice_child<public> := class(rename_twice_base):
		    X<override>:int = 2
		    Run<override>():int = 2

		rename_twice_grandchild<public> := class(rename_twice_child):
		    Run<override>():int = 3
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("rename_twice_base"));
	const TSharedPtr<FVerseCodeModelClass> Child = Scope.FindSubjectClass(*this, TEXT("rename_twice_child"));
	const TSharedPtr<FVerseCodeModelClass> Grandchild = Scope.FindSubjectClass(*this, TEXT("rename_twice_grandchild"));
	if (!Base.IsValid() || !Child.IsValid() || !Grandchild.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> X = Base->GetMutableField(TEXT("X")).Pin();
	const TSharedPtr<FVerseCodeModelFunction> Run = Base->GetMutableFunction(TEXT("Run")).Pin();
	const TSharedPtr<const FVerseCodeModelField> ChildX = Child->GetField(TEXT("X")).Pin();
	const TSharedPtr<const FVerseCodeModelFunction> GrandchildRun = Grandchild->GetFunction(TEXT("Run")).Pin();
	if (!TestNotNull(TEXT("X"), X.Get()) || !TestNotNull(TEXT("Run"), Run.Get()) || !TestNotNull(TEXT("The child's X"), ChildX.Get()) || !TestNotNull(TEXT("The grandchild's Run"), GrandchildRun.Get())
		|| !TestTrue(TEXT("X to Y"), Base->RenameField(TEXT("X"), TEXT("Y")).bOk)
		|| !TestTrue(TEXT("Y to Z"), Base->RenameField(TEXT("Y"), TEXT("Z")).bOk)
		|| !TestTrue(TEXT("Run to Go"), Base->RenameFunction(TEXT("Run"), TEXT("Go")).bOk)
		|| !TestTrue(TEXT("Go to Walk"), Base->RenameFunction(TEXT("Go"), TEXT("Walk")).bOk))
	{
		return false;
	}

	TestEqual(TEXT("The child's override followed both renames"), ChildX->GetName().ToString(), FString(TEXT("Z")));
	TestTrue(TEXT("And still overrides the base's"), ChildX->IsOverrideOf(*X));
	TestEqual(TEXT("Pointing at the last path"), ChildX->GetOverriddenVersePath().ToString(), X->GetVersePath().ToString());
	TestFalse(TEXT("Nothing is left at the middle name"), Child->IsNameDeclared(TEXT("Y")) || Child->IsNameDeclared(TEXT("Go")));
	TestEqual(TEXT("The grandchild's override followed through the child's"), GrandchildRun->GetName().ToString(), FString(TEXT("Walk")));
	TestEqual(TEXT("The child shows one Z row"), Child->GetFields(EVerseCodeModelFieldFilter::All).Num(), 1);

	FString ChildSource;
	if (Scope.RegenerateSource(*this, TEXT("rename_twice_child"), ChildSource))
	{
		const FString Stripped = StripWhitespace(ChildSource);
		TestTrue(TEXT("The child writes the last names"), Stripped.Contains(TEXT("Z<override>:int=2")) && Stripped.Contains(TEXT("Walk<override>():int=2")));
	}

	// An override of a member added in memory: the member has no compiled path, so only the old path finds it.
	const TSharedPtr<FVerseCodeModelField> Added = Base->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).Pin();
	const TSharedPtr<FVerseCodeModelField> AddedOverride = Added.IsValid() ? Child->RequestFieldOverride(TEXT("Added")).Pin() : nullptr;
	if (TestNotNull(TEXT("Adds a field"), Added.Get()) && TestNotNull(TEXT("The child overrides it"), AddedOverride.Get())
		&& TestTrue(TEXT("Added to Extra"), Base->RenameField(TEXT("Added"), TEXT("Extra")).bOk))
	{
		TestEqual(TEXT("The override of an added member follows"), AddedOverride->GetName().ToString(), FString(TEXT("Extra")));
		TestTrue(TEXT("And still overrides it"), AddedOverride->IsOverrideOf(*Added));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An implementor the rename itself loads: its override comes out of the build pointing at the overridden member's
// compiled path, which the renamed member no longer has as its own, and has to be found and renamed all the same.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameOverrideLoadedByRenameTest, "System.VerseCodeModel.Class.RenameOverrideLoadedByRename", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameOverrideLoadedByRenameTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		rename_late_base<public> := class:
		    X<public>:int = 1
		    Run<public>():int = 1

		rename_late_child<public> := class(rename_late_base):
		    X<override>:int = 2
		    Run<override>():int = 2

		rename_late_grandchild<public> := class(rename_late_child):
		    Run<override>():int = 3
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	// Only the base is open before the rename.
	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("rename_late_base"));
	if (!Base.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> X = Base->GetMutableField(TEXT("X")).Pin();
	const TSharedPtr<FVerseCodeModelFunction> Run = Base->GetMutableFunction(TEXT("Run")).Pin();
	if (!TestNotNull(TEXT("X"), X.Get()) || !TestNotNull(TEXT("Run"), Run.Get())
		|| !TestTrue(TEXT("X to Z"), Base->RenameField(TEXT("X"), TEXT("Z")).bOk)
		|| !TestTrue(TEXT("Run to Go"), Base->RenameFunction(TEXT("Run"), TEXT("Go")).bOk))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Child = Scope.FindSubjectClass(*this, TEXT("rename_late_child"));
	const TSharedPtr<FVerseCodeModelClass> Grandchild = Scope.FindSubjectClass(*this, TEXT("rename_late_grandchild"));
	if (!Child.IsValid() || !Grandchild.IsValid())
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> ChildZ = Child->GetField(TEXT("Z")).Pin();
	if (TestNotNull(TEXT("The child's override follows"), ChildZ.Get()))
	{
		TestTrue(TEXT("It is an override of the renamed member"), ChildZ->IsOverrideOf(*X));
		TestEqual(TEXT("Pointing at the member's new path"), ChildZ->GetOverriddenVersePath().ToString(), X->GetVersePath().ToString());
		TestEqual(TEXT("Its source path is its compiled one"), ChildZ->GetSourceVersePath().ToString(), MakeChildVersePath(Child->GetVersePath(), TEXT("X")).ToString());
	}
	TestEqual(TEXT("The child shows one Z row, not the base's beside its own"), Child->GetFields(EVerseCodeModelFieldFilter::All).Num(), 1);
	TestFalse(TEXT("No X is left in the child"), Child->IsNameDeclared(TEXT("X")));

	const TSharedPtr<const FVerseCodeModelFunction> ChildGo = Child->GetFunction(TEXT("Go")).Pin();
	const TSharedPtr<const FVerseCodeModelFunction> GrandchildGo = Grandchild->GetFunction(TEXT("Go")).Pin();
	if (TestNotNull(TEXT("The child's function override follows"), ChildGo.Get()) && TestNotNull(TEXT("The grandchild's too"), GrandchildGo.Get()))
	{
		TestTrue(TEXT("The child's overrides the base's"), ChildGo->IsOverrideOf(*Run));
		TestTrue(TEXT("The grandchild's overrides the child's"), GrandchildGo->IsOverrideOf(*ChildGo));
		TestEqual(TEXT("Pointing at the child's new path"), GrandchildGo->GetOverriddenVersePath().ToString(), ChildGo->GetVersePath().ToString());
	}
	TestEqual(TEXT("The grandchild shows one Go row"), Grandchild->GetFunctions(EVerseCodeModelFieldFilter::All).Num(), 1);
	TestEqual(TEXT("And one Z row, the child's override"), Grandchild->GetFields(EVerseCodeModelFieldFilter::All).Num(), 1);

	TArray<UE::Core::FVersePath> SavedTogether;
	Scope.GetCodeModel().Query().GatherSavedWith(Base->GetVersePath(), SavedTogether);
	TestTrue(TEXT("Saving the base saves both implementors"), SavedTogether.Contains(Child->GetVersePath()) && SavedTogether.Contains(Grandchild->GetVersePath()));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Verse names are case-sensitive while FName equality is not: a function may take a name that differs from a
// declared one only by case, and is refused the declared one itself.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameFunctionCaseOnlyNameTest, "System.VerseCodeModel.Class.RenameFunctionCaseOnlyName", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameFunctionCaseOnlyNameTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			rename_case_subject<public> := class:
			    Pick<public>(X:int):int = X
			    Third<public>(X:int):int = X + 1
		)"));
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("rename_case_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		TestFalse(TEXT("The declared name is refused"), Class->RenameFunction(TEXT("Third"), TEXT("Pick")).bOk);
		TestTrue(TEXT("The same name in another case is another name"), Class->RenameFunction(TEXT("Third"), TEXT("pick")).bOk);
		TestTrue(TEXT("Both are declared"), Class->GetFunction(TEXT("Pick")).IsValid() && Class->GetFunction(TEXT("pick")).IsValid());
		TestEqual(TEXT("As two functions"), Class->GetFunctions().Num(), 2);
		TestTrue(TEXT("pick to Pick is refused in turn"), !Class->RenameFunction(TEXT("pick"), TEXT("Pick")));

		if (!Scope.RegenerateSource(*this, TEXT("rename_case_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	// FString::Contains ignores case by default, which is the one thing this test must not do.
	TestTrue(TEXT("Both spellings are written, each with its own body"),
		Stripped.Contains(TEXT("Pick<public>(X:int):int=Xpick<public>(X:int):int=X+1"), ESearchCase::CaseSensitive));
	TestFalse(TEXT("Third is gone"), Stripped.Contains(TEXT("Third<public>"), ESearchCase::CaseSensitive));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("rename_case_subject")))
	{
		TestTrue(TEXT("Reparsed: both are declared"), Class->GetFunction(TEXT("Pick")).IsValid() && Class->GetFunction(TEXT("pick")).IsValid());
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An override requested after the member was renamed is written under the new name, so the subclass's file cannot
// compile without the base's: either class's save takes the other with it. One class per file, or the classes would
// go out together as companions whatever the renames say.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameThenRequestOverrideTest, "System.VerseCodeModel.Class.RenameThenRequestOverride", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameThenRequestOverrideTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		rename_request_base<public> := class:
		    X<public>:int = 1
		    Run<public>():int = 1
	)"),
	{
		TEXT(R"(
		rename_request_sub<public> := class(rename_request_base):
		    Own<public>:int = 0
		)"),
		TEXT(R"(
		rename_request_leaf<public> := class(rename_request_sub):
		    Leaf<public>:int = 0
		)"),
	});
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("rename_request_base"));
	const TSharedPtr<FVerseCodeModelClass> Sub = Scope.FindSubjectClass(*this, TEXT("rename_request_sub"));
	const TSharedPtr<FVerseCodeModelClass> Leaf = Scope.FindSubjectClass(*this, TEXT("rename_request_leaf"));
	if (!Base.IsValid() || !Sub.IsValid() || !Leaf.IsValid())
	{
		return false;
	}

	if (!TestTrue(TEXT("X to Z"), Base->RenameField(TEXT("X"), TEXT("Z")).bOk) || !TestTrue(TEXT("Run to Go"), Base->RenameFunction(TEXT("Run"), TEXT("Go")).bOk))
	{
		return false;
	}

	TestFalse(TEXT("Nothing reached the subclass yet"), Sub->IsModified());

	const TSharedPtr<FVerseCodeModelField> Z = Sub->RequestFieldOverride(TEXT("Z")).Pin();
	const TSharedPtr<FVerseCodeModelFunction> Go = Sub->RequestFunctionOverride(TEXT("Go")).Pin();
	if (!TestNotNull(TEXT("The field override is requested under the new name"), Z.Get()) || !TestNotNull(TEXT("The function override too"), Go.Get()))
	{
		return false;
	}

	TestTrue(TEXT("The field override points at the renamed member"), Z->GetOverriddenVersePath() == MakeChildVersePath(Base->GetVersePath(), TEXT("Z")));
	TestFalse(TEXT("A requested override has no source path"), Z->GetSourceVersePath().IsValid());

	FString SubSource;
	if (Scope.RegenerateSource(*this, TEXT("rename_request_sub"), SubSource))
	{
		const FString Stripped = StripWhitespace(SubSource);
		TestTrue(TEXT("The overrides are written under the new names"), Stripped.Contains(TEXT("Z<override>:int=1")) && Stripped.Contains(TEXT("Go<override>():int=")));
	}

	TArray<UE::Core::FVersePath> SavedWithSub;
	Scope.GetCodeModel().Query().GatherSavedWith(Sub->GetVersePath(), SavedWithSub);
	TestTrue(TEXT("Saving the subclass saves the base, whose renames its overrides spell"), SavedWithSub.Contains(Base->GetVersePath()));

	TArray<UE::Core::FVersePath> SavedWithBase;
	Scope.GetCodeModel().Query().GatherSavedWith(Base->GetVersePath(), SavedWithBase);
	TestTrue(TEXT("Saving the base saves the subclass"), SavedWithBase.Contains(Sub->GetVersePath()));

	// A third class overriding the subclass's override spells the base's rename at one remove.
	if (TestNotNull(TEXT("The leaf overrides the subclass's override"), Leaf->RequestFieldOverride(TEXT("Z")).Pin().Get()))
	{
		TArray<UE::Core::FVersePath> SavedWithLeaf;
		Scope.GetCodeModel().Query().GatherSavedWith(Leaf->GetVersePath(), SavedWithLeaf);
		TestTrue(TEXT("Saving the leaf saves the subclass and the base"), SavedWithLeaf.Contains(Sub->GetVersePath()) && SavedWithLeaf.Contains(Base->GetVersePath()));
	}

	// A class that cleared its override has nothing left that spells the rename.
	if (const TSharedPtr<FVerseCodeModelField> Cleared = Leaf->GetMutableField(TEXT("Z")).Pin(); TestNotNull(TEXT("The leaf's pending override"), Cleared.Get()))
	{
		TestTrue(TEXT("Clears it, back to the inherited field"), Leaf->ClearFieldOverride(TEXT("Z")).IsValid());
		TArray<UE::Core::FVersePath> SavedWithLeaf;
		Scope.GetCodeModel().Query().GatherSavedWith(Leaf->GetVersePath(), SavedWithLeaf);
		TestFalse(TEXT("Saving the leaf no longer saves the base"), SavedWithLeaf.Contains(Base->GetVersePath()));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Two members trade names in memory and a build completes without a save. Extraction matches a compiled declaration
// on a member's own path before its source path, so each handle takes the other's declaration: documented here as
// the accepted cost of keeping a renamed handle alive across an unsaved build.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameSwapDiscardedByBuildTest, "System.VerseCodeModel.Class.RenameSwapDiscardedByBuild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameSwapDiscardedByBuildTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		rename_swap_build_subject<public> := class:
		    A<public>:int = 1
		    B<public>:int = 2
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("rename_swap_build_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> WasA = Class->GetMutableField(TEXT("A")).Pin();
	const TSharedPtr<FVerseCodeModelField> WasB = Class->GetMutableField(TEXT("B")).Pin();
	if (!TestNotNull(TEXT("A"), WasA.Get()) || !TestNotNull(TEXT("B"), WasB.Get())
		|| !TestTrue(TEXT("A to C"), Class->RenameField(TEXT("A"), TEXT("C")).bOk)
		|| !TestTrue(TEXT("B to A"), Class->RenameField(TEXT("B"), TEXT("A")).bOk)
		|| !TestTrue(TEXT("C to B"), Class->RenameField(TEXT("C"), TEXT("B")).bOk)
		|| !TestTrue(TEXT("Rebuilt without a save"), Scope.Recompile()))
	{
		return false;
	}

	TestTrue(TEXT("Both handles survive"), WasA->GetOwningClass() == Class.Get() && WasB->GetOwningClass() == Class.Get());
	TestEqual(TEXT("The handle that was A now holds the compiled B"), WasA->GetName().ToString(), FString(TEXT("B")));
	TestEqual(TEXT("The handle that was B now holds the compiled A"), WasB->GetName().ToString(), FString(TEXT("A")));
	TestFalse(TEXT("Nothing is modified"), Class->IsModified());
	ExpectIntField(*this, *Class, TEXT("A"), TEXT("Rebuilt"), 1);
	ExpectIntField(*this, *Class, TEXT("B"), TEXT("Rebuilt"), 2);

	return true;
}

namespace UE::VerseCodeModel::Tests::RenameOverrides
{
	static const TCHAR* Snippet = TEXT(
		"ro_base<public> := class:\n"
		"    Size<public>:int = 1\n"
		"    Grow<public>():int = 1\n"
		"    Grow<public>(Amount:int):int = Amount\n"
		"ro_sub<public> := class(ro_base):\n"
		"    Size<override>:int = 2\n"
		"    Grow<override>():int = 3\n"
		"    Grow<override>(Amount:int):int = Amount + 1\n"
		"ro_plain<public> := class(ro_base):\n"
		"    Other<public>:int = 4\n");
}

// What a class does when a member it overrides was renamed: its overrides of that member follow, and nothing else.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameOverridesOfTest, "System.VerseCodeModel.Class.RenameOverridesOf", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameOverridesOfTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameOverrides::Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("ro_base"));
	const TSharedPtr<FVerseCodeModelClass> Sub = Scope.FindSubjectClass(*this, TEXT("ro_sub"));
	const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("ro_plain"));
	if (!Base.IsValid() || !Sub.IsValid() || !Plain.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Size = Base->GetMutableField(TEXT("Size")).Pin();
	const TArray<TSharedRef<const FVerseCodeModelFunction>> BaseFunctions = Base->GetFunctions();
	const TSharedRef<const FVerseCodeModelFunction>* GrowNoArgs = BaseFunctions.FindByPredicate([](const TSharedRef<const FVerseCodeModelFunction>& Function)
		{
			return Function->GetName() == TEXT("Grow") && Function->GetParameters().IsEmpty();
		});
	if (!TestNotNull(TEXT("The base's field"), Size.Get()) || !TestNotNull(TEXT("The base's function of no parameter"), GrowNoArgs))
	{
		return false;
	}

	// Refused, in effect: a class that does not override the member renames nothing and is left unmodified.
	TestTrue(TEXT("A class without an override renames nothing"), Plain->RenameOverridesOf(*Size, TEXT("Size"), TEXT("Width")).IsEmpty());
	TestFalse(TEXT("And is not modified"), Plain->IsModified());

	const TArray<TSharedRef<FVerseCodeModelMember>> RenamedFields = Sub->RenameOverridesOf(*Size, TEXT("Size"), TEXT("Width"));
	if (TestEqual(TEXT("The field's override is renamed"), RenamedFields.Num(), 1))
	{
		TestEqual(TEXT("To the new name"), RenamedFields[0]->GetName(), FName(TEXT("Width")));
		TestTrue(TEXT("It is the subclass's override"), CastNode<FVerseCodeModelField>(&RenamedFields[0].Get()) != nullptr && RenamedFields[0]->GetOrigin() == EVerseCodeModelMemberOrigin::Override);
	}

	const TArray<TSharedRef<FVerseCodeModelMember>> RenamedFunctions = Sub->RenameOverridesOf(GrowNoArgs->Get(), TEXT("Grow"), TEXT("Expand"));
	if (TestEqual(TEXT("Only the overload of the same signature is renamed"), RenamedFunctions.Num(), 1))
	{
		const FVerseCodeModelFunction* Renamed = CastNode<FVerseCodeModelFunction>(&RenamedFunctions[0].Get());
		TestTrue(TEXT("The function of no parameter"), Renamed != nullptr && Renamed->GetName() == TEXT("Expand") && Renamed->GetParameters().IsEmpty());
	}

	TestTrue(TEXT("The other overload keeps its name"), Sub->GetFunctions().ContainsByPredicate([](const TSharedRef<const FVerseCodeModelFunction>& Function)
		{
			return Function->GetName() == TEXT("Grow") && Function->GetParameters().Num() == 1;
		}));
	TestTrue(TEXT("The subclass is modified"), Sub->IsModified());

	// What a save would write: the renamed overrides, the other overload as it was. The base is not renamed here, so
	// the text is not compiled; Class.RenamePropagation builds a base rename that reaches the overrides through this.
	FString Text;
	if (Scope.RegenerateSource(*this, TEXT("ro_sub"), Text))
	{
		const FString Stripped = StripWhitespace(Text);
		TestTrue(*FString::Printf(TEXT("The overrides are written renamed: %s"), *Text), Stripped.Contains(TEXT("Width<override>:int=2")) && Stripped.Contains(TEXT("Expand<override>():int=3")));
		TestTrue(TEXT("The other overload is not"), Stripped.Contains(TEXT("Grow<override>(Amount:int):int")));
	}

	// A build without a save puts the names back.
	if (TestTrue(TEXT("Recompiles"), Scope.Recompile()))
	{
		TestTrue(TEXT("The field's override is named as the source names it"), Sub->GetField(TEXT("Size")).IsValid() && !Sub->GetField(TEXT("Width")).IsValid());
		TestFalse(TEXT("Nothing left to write"), Sub->IsModified());
	}
	return true;
}

#endif // WITH_AUTOMATION_TESTS
