// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests
{

// G's default is deliberately non-zero, so a test can tell "the value now equals the member's declared
// default" - which drops the argument - apart from "the value now equals the type's zero", which does not.
static const TCHAR* ArchetypeSnippet = TEXT(R"(
	arch_tint<public> := struct<concrete>:
	    R<public>:float = 0.0
	    G<public>:float = 0.5
	    B<public>:float = 0.0

	arch_subject<public> := class:
	    Tint<public>:arch_tint = arch_tint {R := 1.0, G := 0.25}
)");

static const TCHAR* EmptyArchetypeSnippet = TEXT(R"(
	empty_tint<public> := struct<concrete>:
	    R<public>:float = 0.0
	    G<public>:float = 0.5
	    B<public>:float = 0.0

	empty_subject<public> := class:
	    Tint<public>:empty_tint = empty_tint {}
)");

static const TCHAR* SignArchetypeSnippet = TEXT(R"(
	sign_point<public> := struct<concrete>:
	    X<public>:int = 0
	    Y<public>:int = 0
	    Z<public>:int = 0

	sign_subject<public> := class:
	    Point<public>:sign_point = sign_point {X := 7, Y := -3}
)");

// A plain class rather than struct<concrete>, which refuses a member with no default.
static const TCHAR* RequiredArchetypeSnippet = TEXT(R"(
	required_size<public> := class:
	    Width<public>:int
	    Height<public>:int = 2

	required_subject<public> := class:
	    Size<public>:required_size = required_size {Width := 5}
)");

static const TCHAR* NestedArchetypeSnippet = TEXT(R"(
	nest_inner<public> := struct<concrete>:
	    A<public>:float = 0.0
	    B<public>:float = 0.5

	nest_outer<public> := struct<concrete>:
	    Inner<public>:nest_inner = nest_inner {}
	    Scale<public>:float = 1.0

	nest_subject<public> := class:
	    Shape<public>:nest_outer = nest_outer {Scale := 2.0}
)");

static TSharedPtr<FVerseCodeModelArchetypeValue> FindMutableArchetype(
	FAutomationTestBase& Test,
	const FVerseCodeModelTestScope& Scope,
	const FString& ClassName,
	FName FieldName)
{

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();

	const TSharedPtr<FVerseCodeModelClass> Class =
		CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(ClassName)).Pin();
	if (!Class.IsValid())
	{
		Test.AddError(FString::Printf(TEXT("Class '%s' did not resolve."), *ClassName));
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(FieldName).Pin();
	if (!Field.IsValid())
	{
		Test.AddError(FString::Printf(TEXT("Field '%s.%s' did not resolve."), *ClassName, *FieldName.ToString()));
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype =
		CastNode<FVerseCodeModelArchetypeValue>(Field->GetMutableValue().Pin());
	if (!Archetype.IsValid())
	{
		Test.AddError(FString::Printf(TEXT("Field '%s.%s' does not hold an archetype."), *ClassName, *FieldName.ToString()));
	}

	return Archetype;
}

// Adding const on the way out is implicit, so the const flavour is the wrapper. Deriving the mutable one
// from this instead would need a ConstCastSharedPtr, and buys nothing: no object in the chain is ever
// actually const, only the pointer handed back to the caller.
static TSharedPtr<const FVerseCodeModelArchetypeValue> FindArchetype(
	FAutomationTestBase& Test,
	const FVerseCodeModelTestScope& Scope,
	const FString& ClassName,
	FName FieldName)
{
	return FindMutableArchetype(Test, Scope, ClassName, FieldName);
}

static TSharedPtr<const FVerseCodeModelArchetypeValue> FindChildArchetype(
	FAutomationTestBase& Test,
	const TSharedPtr<const FVerseCodeModelArchetypeValue>& Parent,
	FName MemberName)
{
	const TSharedPtr<const FVerseCodeModelArchetypeValue> Child =
		CastNode<FVerseCodeModelArchetypeValue>(Parent->GetElementValueByName(MemberName).Pin());
	if (!Child.IsValid())
	{
		Test.AddError(FString::Printf(TEXT("Member '%s' does not hold an archetype."), *MemberName.ToString()));
	}

	return Child;
}

static void TestFloatMember(
	FAutomationTestBase& Test,
	const TSharedPtr<const FVerseCodeModelArchetypeValue>& Archetype,
	FName MemberName,
	double Expected)
{
	const TSharedPtr<const FVerseCodeModelFloatValue> Float =
		CastNode<FVerseCodeModelFloatValue>(Archetype->GetElementValueByName(MemberName).Pin());
	if (Test.TestNotNull(*FString::Printf(TEXT("%s is a float"), *MemberName.ToString()), Float.Get()))
	{
		Test.TestEqual(*FString::Printf(TEXT("%s reads back"), *MemberName.ToString()), Float->GetValue(), Expected);
	}
}

static void TestIntMember(
	FAutomationTestBase& Test,
	const TSharedPtr<const FVerseCodeModelArchetypeValue>& Archetype,
	FName MemberName,
	int64 Expected)
{
	const TSharedPtr<const FVerseCodeModelIntValue> Int =
		CastNode<FVerseCodeModelIntValue>(Archetype->GetElementValueByName(MemberName).Pin());
	if (Test.TestNotNull(*FString::Printf(TEXT("%s is an int"), *MemberName.ToString()), Int.Get()))
	{
		Test.TestEqual(*FString::Printf(TEXT("%s reads back"), *MemberName.ToString()), Int->GetValue(), Expected);
	}
}

} // namespace UE::VerseCodeModel::Tests

// -----------------------------------------------------------------------------------------------------
// A modified member the source already sets, whose value is not its declaration's default, is patched
// in place and leaves its siblings alone.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelPatchArgumentTest, "System.VerseCodeModel.Archetype.PatchArgument", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelPatchArgumentTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(ArchetypeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Tint =
			FindMutableArchetype(*this, Scope, TEXT("arch_subject"), TEXT("Tint"));
		if (!Tint.IsValid())
		{
			return false;
		}

		TestFalse(TEXT("A member looked up with the wrong case is not found"), Tint->GetElementValueByName(FName(TEXT("r"))).IsValid());

		if (!TestTrue(TEXT("R set"), Tint->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("R")), 0.75).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("arch_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Compacted = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("R is patched"), Compacted.Contains(TEXT("R:=0.75")));
	TestTrue(TEXT("G is untouched"), Compacted.Contains(TEXT("G:=0.25")));
	TestFalse(TEXT("B is not added"), Compacted.Contains(TEXT("B:=")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Tint =
		FindArchetype(*this, Reparsed, TEXT("arch_subject"), TEXT("Tint"));
	if (!Tint.IsValid())
	{
		return false;
	}

	TestFloatMember(*this, Tint, TEXT("R"), 0.75);
	TestFloatMember(*this, Tint, TEXT("G"), 0.25);
	TestFloatMember(*this, Tint, TEXT("B"), 0.0);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A modified member the source omits is added as a new argument rather than patched.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInsertArgumentTest, "System.VerseCodeModel.Archetype.InsertArgument", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInsertArgumentTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(ArchetypeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Tint =
			FindMutableArchetype(*this, Scope, TEXT("arch_subject"), TEXT("Tint"));
		if (!Tint.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("B set"), Tint->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("B")), 0.75).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("arch_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Compacted = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("B is added"), Compacted.Contains(TEXT("B:=0.75")));
	TestTrue(TEXT("R is untouched"), Compacted.Contains(TEXT("R:=1.0")));
	TestTrue(TEXT("G is untouched"), Compacted.Contains(TEXT("G:=0.25")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Tint =
		FindArchetype(*this, Reparsed, TEXT("arch_subject"), TEXT("Tint"));
	if (!Tint.IsValid())
	{
		return false;
	}

	TestFloatMember(*this, Tint, TEXT("R"), 1.0);
	TestFloatMember(*this, Tint, TEXT("G"), 0.25);
	TestFloatMember(*this, Tint, TEXT("B"), 0.75);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A modified member whose value now equals its declaration's default has its argument dropped, so the
// member goes back to tracking the declaration. The dropped argument is the only thing distinguishing
// this from a patch: both reparse to the same value, hence the assertion on the generated text.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRemoveArgumentTest, "System.VerseCodeModel.Archetype.RemoveArgument", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRemoveArgumentTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(ArchetypeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Tint =
			FindMutableArchetype(*this, Scope, TEXT("arch_subject"), TEXT("Tint"));
		if (!Tint.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("G set to its declared default"), Tint->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("G")), 0.5).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("arch_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Compacted = StripWhitespace(UpdatedSourceText);
	TestFalse(TEXT("G's argument is dropped"), Compacted.Contains(TEXT("G:=")));
	TestTrue(TEXT("R is untouched"), Compacted.Contains(TEXT("R:=1.0")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Tint =
		FindArchetype(*this, Reparsed, TEXT("arch_subject"), TEXT("Tint"));
	if (!Tint.IsValid())
	{
		return false;
	}

	TestFloatMember(*this, Tint, TEXT("R"), 1.0);
	TestFloatMember(*this, Tint, TEXT("G"), 0.5);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Removal keys on the member's declared default, not on the type's zero: a member set to zero when its
// declaration says otherwise is patched, and its argument stays.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelPatchToNonDefaultTest, "System.VerseCodeModel.Archetype.PatchToNonDefault", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelPatchToNonDefaultTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(ArchetypeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Tint =
			FindMutableArchetype(*this, Scope, TEXT("arch_subject"), TEXT("Tint"));
		if (!Tint.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("G set to zero"), Tint->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("G")), 0.0).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("arch_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Compacted = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("G is patched rather than dropped"), Compacted.Contains(TEXT("G:=0.0")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Tint =
		FindArchetype(*this, Reparsed, TEXT("arch_subject"), TEXT("Tint"));
	if (!Tint.IsValid())
	{
		return false;
	}

	TestFloatMember(*this, Tint, TEXT("G"), 0.0);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A member with no declared default has nothing to fall back on when its argument is omitted, so a value
// equal to the type's zero is patched rather than dropped - the same rule the insert path applies.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelPatchRequiredArgumentTest, "System.VerseCodeModel.Archetype.PatchRequiredArgument", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelPatchRequiredArgumentTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(RequiredArchetypeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Size =
			FindMutableArchetype(*this, Scope, TEXT("required_subject"), TEXT("Size"));
		if (!Size.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("Width set to zero"), Size->TrySetElementValueByName<FVerseCodeModelIntValue>(FName(TEXT("Width")), 0).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("required_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Compacted = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("Width is patched rather than dropped"), Compacted.Contains(TEXT("Width:=0")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Size =
		FindArchetype(*this, Reparsed, TEXT("required_subject"), TEXT("Size"));
	if (!Size.IsValid())
	{
		return false;
	}

	TestIntMember(*this, Size, TEXT("Width"), 0);
	TestIntMember(*this, Size, TEXT("Height"), 2);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A member set away and back is not modified, so it produces no write at all - distinct from being set
// to its default, which drops the argument. Compared against a regeneration of the untouched model
// rather than against the input, since a whole-snippet reprint is not byte-identical to its source.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNoWriteWhenSetBackTest, "System.VerseCodeModel.Archetype.NoWriteWhenSetBack", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNoWriteWhenSetBackTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(ArchetypeSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Tint =
		FindMutableArchetype(*this, Scope, TEXT("arch_subject"), TEXT("Tint"));
	if (!Tint.IsValid())
	{
		return false;
	}

	FString BaselineSourceText;
	if (!Scope.RegenerateSource(*this, TEXT("arch_subject"), BaselineSourceText))
	{
		return false;
	}

	TestFalse(TEXT("Nothing is modified yet"), Tint->IsModified());

	if (!TestTrue(TEXT("R set away"), Tint->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("R")), 0.5).bOk))
	{
		return false;
	}

	TestTrue(TEXT("R is modified"), Tint->IsModified());

	if (!TestTrue(TEXT("R set back"), Tint->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("R")), 1.0).bOk))
	{
		return false;
	}

	TestFalse(TEXT("R is no longer modified"), Tint->IsModified());

	FString UpdatedSourceText;
	if (!Scope.RegenerateSource(*this, TEXT("arch_subject"), UpdatedSourceText))
	{
		return false;
	}

	TestEqual(TEXT("The source is unchanged"), UpdatedSourceText, BaselineSourceText);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A patch, an insert and a removal in one regeneration. This is what the pass ordering in
// FWriter::RegenerateClassSourceText exists for: every path is resolved before anything restructures the tree.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInsertPatchRemoveTogetherTest, "System.VerseCodeModel.Archetype.InsertPatchRemoveTogether", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInsertPatchRemoveTogetherTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(ArchetypeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Tint =
			FindMutableArchetype(*this, Scope, TEXT("arch_subject"), TEXT("Tint"));
		if (!Tint.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("R patched"), Tint->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("R")), 0.75).bOk)
			|| !TestTrue(TEXT("G set to its declared default"), Tint->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("G")), 0.5).bOk)
			|| !TestTrue(TEXT("B inserted"), Tint->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("B")), 0.75).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("arch_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Compacted = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("R is patched"), Compacted.Contains(TEXT("R:=0.75")));
	TestFalse(TEXT("G's argument is dropped"), Compacted.Contains(TEXT("G:=")));
	TestTrue(TEXT("B is added"), Compacted.Contains(TEXT("B:=0.75")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Tint =
		FindArchetype(*this, Reparsed, TEXT("arch_subject"), TEXT("Tint"));
	if (!Tint.IsValid())
	{
		return false;
	}

	TestFloatMember(*this, Tint, TEXT("R"), 0.75);
	TestFloatMember(*this, Tint, TEXT("G"), 0.5);
	TestFloatMember(*this, Tint, TEXT("B"), 0.75);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Two removals from the same argument clause. Taking one argument out shifts its later siblings, which
// is why removals are resolved to nodes up front and applied last.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRemoveTwoArgumentsTest, "System.VerseCodeModel.Archetype.RemoveTwoArguments", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRemoveTwoArgumentsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(ArchetypeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Tint =
			FindMutableArchetype(*this, Scope, TEXT("arch_subject"), TEXT("Tint"));
		if (!Tint.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("R set to its declared default"), Tint->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("R")), 0.0).bOk)
			|| !TestTrue(TEXT("G set to its declared default"), Tint->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("G")), 0.5).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("arch_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Compacted = StripWhitespace(UpdatedSourceText);
	TestFalse(TEXT("R's argument is dropped"), Compacted.Contains(TEXT("R:=")));
	TestFalse(TEXT("G's argument is dropped"), Compacted.Contains(TEXT("G:=")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Tint =
		FindArchetype(*this, Reparsed, TEXT("arch_subject"), TEXT("Tint"));
	if (!Tint.IsValid())
	{
		return false;
	}

	TestFloatMember(*this, Tint, TEXT("R"), 0.0);
	TestFloatMember(*this, Tint, TEXT("G"), 0.5);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A sign flip in both directions alongside an insert. The insert's path is resolved after the sign
// changes have already added and removed a level, so this only holds because both directions keep the
// literal at its original child index. The signs are asserted after the reparse rather than against the
// text, which does not pin how the printer spaces a unary minus.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSignChangeWithInsertTest, "System.VerseCodeModel.Archetype.SignChangeWithInsert", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSignChangeWithInsertTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(SignArchetypeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Point =
			FindMutableArchetype(*this, Scope, TEXT("sign_subject"), TEXT("Point"));
		if (!Point.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("X negated"), Point->TrySetElementValueByName<FVerseCodeModelIntValue>(FName(TEXT("X")), static_cast<int64>(-7)).bOk)
			|| !TestTrue(TEXT("Y un-negated"), Point->TrySetElementValueByName<FVerseCodeModelIntValue>(FName(TEXT("Y")), static_cast<int64>(3)).bOk)
			|| !TestTrue(TEXT("Z inserted"), Point->TrySetElementValueByName<FVerseCodeModelIntValue>(FName(TEXT("Z")), static_cast<int64>(5)).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("sign_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("Z is added"), StripWhitespace(UpdatedSourceText).Contains(TEXT("Z:=5")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Point =
		FindArchetype(*this, Reparsed, TEXT("sign_subject"), TEXT("Point"));
	if (!Point.IsValid())
	{
		return false;
	}

	TestIntMember(*this, Point, TEXT("X"), -7);
	TestIntMember(*this, Point, TEXT("Y"), 3);
	TestIntMember(*this, Point, TEXT("Z"), 5);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Inserting into an archetype with no arguments at all. There is no existing argument to take the
// printer's punctuation from, so the only assertion that matters is that the result still parses.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInsertIntoEmptyArchetypeTest, "System.VerseCodeModel.Archetype.InsertIntoEmptyArchetype", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInsertIntoEmptyArchetypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(EmptyArchetypeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Tint =
			FindMutableArchetype(*this, Scope, TEXT("empty_subject"), TEXT("Tint"));
		if (!Tint.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("B inserted"), Tint->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("B")), 0.75).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("empty_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("B is added"), StripWhitespace(UpdatedSourceText).Contains(TEXT("B:=0.75")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Tint =
		FindArchetype(*this, Reparsed, TEXT("empty_subject"), TEXT("Tint"));
	if (!Tint.IsValid())
	{
		return false;
	}

	TestFloatMember(*this, Tint, TEXT("B"), 0.75);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Editing a grandchild of a composite member the source omits inserts the whole nested archetype, and
// the inserted archetype carries only the members that differ from their declaration's default.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInsertNestedArchetypeTest, "System.VerseCodeModel.Archetype.InsertNestedArchetype", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInsertNestedArchetypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(NestedArchetypeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Shape =
			FindMutableArchetype(*this, Scope, TEXT("nest_subject"), TEXT("Shape"));
		if (!Shape.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Inner =
			CastNode<FVerseCodeModelArchetypeValue>(Shape->GetMutableElementValueByName(FName(TEXT("Inner"))).Pin());
		if (!TestNotNull(TEXT("Inner is an archetype"), Inner.Get()))
		{
			return false;
		}

		if (!TestTrue(TEXT("A set"), Inner->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("A")), 0.25).bOk))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("nest_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Compacted = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("Inner is added"), Compacted.Contains(TEXT("Inner:=nest_inner{A:=0.25}")));
	TestFalse(TEXT("B is left to its declaration's default"), Compacted.Contains(TEXT("B:=")));
	TestTrue(TEXT("Scale is untouched"), Compacted.Contains(TEXT("Scale:=2.0")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Shape =
		FindArchetype(*this, Reparsed, TEXT("nest_subject"), TEXT("Shape"));
	if (!Shape.IsValid())
	{
		return false;
	}

	TestFloatMember(*this, Shape, TEXT("Scale"), 2.0);

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Inner =
		FindChildArchetype(*this, Shape, TEXT("Inner"));
	if (!Inner.IsValid())
	{
		return false;
	}

	TestFloatMember(*this, Inner, TEXT("A"), 0.25);
	TestFloatMember(*this, Inner, TEXT("B"), 0.5);

	return true;
}

namespace UE::VerseCodeModel::Tests
{

// Roughness is declared by the base, so an archetype of the derived class can only set it as an inherited member.
static const TCHAR* InheritedMemberSnippet = TEXT(R"(
	inh_base<public> := class:
	    Roughness<public>:float = 0.25

	inh_derived<public> := class<concrete>(inh_base) {}

	inh_subject<public> := class:
	    Surface<public>:inh_base = inh_derived {}
)");

} // namespace UE::VerseCodeModel::Tests

// -----------------------------------------------------------------------------------------------------
// An archetype lists the members its class inherits, left unwritten until given a value; one given a value
// is written into the archetype and read back from it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInheritedMemberRoundTripTest, "System.VerseCodeModel.Archetype.InheritedMemberRoundTrip", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInheritedMemberRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(InheritedMemberSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelArchetypeValue> Surface = FindMutableArchetype(*this, Scope, TEXT("inh_subject"), TEXT("Surface"));
		if (!Surface.IsValid())
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelValue> Unwritten = Surface->GetElementValueByName(TEXT("Roughness")).Pin();
		if (!TestTrue(TEXT("The inherited member is listed, unwritten"), Unwritten.IsValid() && Unwritten->IsA<FVerseCodeModelUnknownDefaultValue>()))
		{
			return false;
		}
		TestFalse(TEXT("Listing it is not an edit"), Surface->IsModified());

		FString UnchangedSourceText;
		if (Scope.RegenerateSource(*this, TEXT("inh_subject"), UnchangedSourceText))
		{
			TestTrue(TEXT("An unwritten member is not written"), StripWhitespace(UnchangedSourceText).Contains(TEXT("Surface<public>:inh_base=inh_derived{}")));
		}

		FVerseCodeModelFloatValue* Roughness = CastNode<FVerseCodeModelFloatValue>(Surface->AddMemberInitializer(TEXT("Roughness")).Pin().Get());
		if (!TestNotNull(TEXT("The member is given a value of its type"), Roughness))
		{
			return false;
		}
		TestEqual(TEXT("Starting from the default it takes"), Roughness->GetValue(), 0.25);
		TestTrue(TEXT("Set"), Roughness->SetValue(0.75).bOk);

		if (!Scope.RegenerateSource(*this, TEXT("inh_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The inherited member is written"), StripWhitespace(UpdatedSourceText).Contains(TEXT("inh_derived{Roughness:=0.75}")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Surface = FindArchetype(*this, Reparsed, TEXT("inh_subject"), TEXT("Surface"));
	if (Surface.IsValid())
	{
		TestFloatMember(*this, Surface, TEXT("Roughness"), 0.75);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelValueForClassListsInheritedTest, "System.VerseCodeModel.Archetype.ValueForClassListsInherited", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelValueForClassListsInheritedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(InheritedMemberSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelValue> Value = Scope.GetCodeModel().MakeValueForClass(
		FVerseCodeModelTestScope::MakeTestVersePath(TEXT("inh_derived")), FVerseCodeModelTestScope::MakeTestVersePath(TEXT("inh_base")));
	const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(Value.Get());
	if (!TestNotNull(TEXT("A value of the derived class"), Archetype))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelValue> Roughness = Archetype->GetElementValueByName(TEXT("Roughness")).Pin();
	TestTrue(TEXT("Lists the inherited member, unwritten"), Roughness.IsValid() && Roughness->IsA<FVerseCodeModelUnknownDefaultValue>());
	TestFalse(TEXT("And is no edit"), Archetype->IsModified());
	return true;
}

#endif // WITH_AUTOMATION_TESTS
