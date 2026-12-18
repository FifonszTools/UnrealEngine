// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelScopedRegenerateBySplicing.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelSupertypeTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/**
 * Two interfaces and the three cases a write has to tell apart: a class that declares none and so has no
 * clause to append to, one that declares a single super whose clause has to go when it does, and one that
 * declares two so a removal leaves the clause standing.
 *
 * Every interface member carries a default, so implementing one needs no <override> - which keeps the
 * regenerated source compiling for a reason that has nothing to do with what is under test.
 */
const TCHAR* SupertypeSnippet = TEXT(R"(
	base_contract<public> := interface:
	    Label<public>:string = "unnamed"

	extra_contract<public> := interface:
	    Extra<public>:int = 7

	adds_to_none<public> := class<concrete>:
	    Value<public>:int = 1

	adds_to_existing<public> := class<concrete>(base_contract):
	    Value<public>:int = 2

	implements_both<public> := class<concrete>(base_contract, extra_contract):
	    Value<public>:int = 3
)");

/**
 * Kept apart from SupertypeSnippet so that, should naming an interface the superclass already brings stop
 * compiling, only the tests about overrides fail.
 *
 * overrides_contracts overrides a member of each interface it names. reaches_label_twice gets Label both
 * from labelled_base and by naming base_contract itself, so dropping either one still leaves it the member.
 */
const TCHAR* OverrideSnippet = TEXT(R"(
	base_contract<public> := interface:
	    Label<public>:string = "unnamed"

	extra_contract<public> := interface:
	    Extra<public>:int = 7

	overrides_contracts<public> := class<concrete>(base_contract, extra_contract):
	    Label<override>:string = "own"
	    Value<public>:int = 4

	labelled_base<public> := class<concrete>(base_contract) {}

	reaches_label_twice<public> := class<concrete>(labelled_base, base_contract):
	    Label<override>:string = "twice"
)");

/**
 * names_qualified spells one of its supers through its module, the way the writer itself spells a sibling
 * module's class, so a removal has to find it by what it resolves to rather than by its text.
 */
const TCHAR* QualifiedSnippet = TEXT(R"(
	base_contract<public> := interface:
	    Label<public>:string = "unnamed"

	qualified_mod<public> := module:
	    qualified_contract<public> := interface:
	        Extra<public>:int = 7

	names_qualified<public> := class<concrete>(base_contract, qualified_mod.qualified_contract):
	    Value<public>:int = 5
)");

/**
 * One of each kind on both sides of an inheritance, so every rule the compiler applies to a super list has
 * a class here to refuse it on: a struct may not have supertypes, an interface may only name interfaces, a
 * class may name interfaces and at most one class, and a final class may not be named at all.
 */
const TCHAR* KindSnippet = TEXT(R"(
	kind_contract<public> := interface:
	    Label<public>:string = "unnamed"

	kind_other_contract<public> := interface:
	    Extra<public>:int = 7

	kind_base<public> := class<concrete>:
	    Value<public>:int = 1

	kind_other_base<public> := class<concrete>:
	    Other<public>:int = 2

	kind_struct<public> := struct<concrete>:
	    X<public>:int = 0

	kind_final<public> := class<concrete><final>:
	    Sealed<public>:int = 5

	kind_sub<public> := class<concrete>(kind_base):
	    Own<public>:int = 3

	kind_bare<public> := class<concrete>:
	    Bare<public>:int = 4
)");

/**
 * Compares the whole list at once, as one string, so a mismatch reports both sides.
 *
 * An entry flagged to come out is spelled with a leading '-', since it is still in the list and the
 * difference between "gone" and "going" is the thing most worth catching.
 */
void TestSupertypes(
	FAutomationTestBase& Test,
	const FVerseCodeModelClass& Class,
	const TArray<FString>& ExpectedNames)
{
	TArray<FString> Actual;
	Actual.Reserve(Class.GetSupertypes().Num());
	for (const FVerseCodeModelSupertype& Supertype : Class.GetSupertypes())
	{
		Actual.Add(Supertype.IsRemoved()
			? TEXT("-") + Supertype.GetVersePath().ToString()
			: Supertype.GetVersePath().ToString());
	}

	TArray<FString> Expected;
	Expected.Reserve(ExpectedNames.Num());
	for (const FString& ExpectedName : ExpectedNames)
	{
		// Same marker on the expected side, written in front of the name rather than the path.
		Expected.Add(ExpectedName.StartsWith(TEXT("-"))
			? TEXT("-") + FTestScope::MakeTestVersePath(ExpectedName.RightChop(1)).ToString()
			: FTestScope::MakeTestVersePath(ExpectedName).ToString());
	}

	Test.TestEqual(
		*FString::Printf(TEXT("'%s' supertypes"), *Class.GetVersePath()),
		FString::Join(Actual, TEXT(", ")),
		FString::Join(Expected, TEXT(", ")));
}

} // namespace VerseCodeModelSupertypeTestsPrivate

// -----------------------------------------------------------------------------------------------------
// What the declaration names, which is not what the class inherits at any depth.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelExtractSupertypesTest, "System.VerseCodeModel.Supertype.Extract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelExtractSupertypesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSupertypeTestsPrivate;

	const FTestScope Scope(SupertypeSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Bare = Scope.FindSubjectClass(*this, TEXT("adds_to_none"));
	const TSharedPtr<FVerseCodeModelClass> Derived = Scope.FindSubjectClass(*this, TEXT("adds_to_existing"));
	if (!Bare.IsValid() || !Derived.IsValid())
	{
		return false;
	}

	TestSupertypes(*this, *Bare, {});
	TestSupertypes(*this, *Derived, { TEXT("base_contract") });

	TestFalse(TEXT("Nothing is modified to begin with"), Derived->IsModified());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Adding one, and the three it refuses.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddSupertypeTest, "System.VerseCodeModel.Supertype.Add", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddSupertypeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSupertypeTestsPrivate;

	const FTestScope Scope(SupertypeSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("adds_to_existing"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("Adds an interface"), Class->AddSupertype(FTestScope::MakeTestVersePath(TEXT("extra_contract"))).bOk);

	// Appended, so the order the source names them in is kept.
	TestSupertypes(*this, *Class, { TEXT("base_contract"), TEXT("extra_contract") });
	TestTrue(TEXT("The class reports the change"), Class->IsModified());

	TestFalse(TEXT("Refuses one already named"), Class->AddSupertype(FTestScope::MakeTestVersePath(TEXT("base_contract"))).bOk);
	TestFalse(TEXT("Refuses one added a moment ago"), Class->AddSupertype(FTestScope::MakeTestVersePath(TEXT("extra_contract"))).bOk);
	TestFalse(TEXT("Refuses the class itself"), Class->AddSupertype(Class->GetVersePath()).bOk);
	TestFalse(TEXT("Refuses an empty path"), Class->AddSupertype(UE::Core::FVersePath()).bOk);

	TestSupertypes(*this, *Class, { TEXT("base_contract"), TEXT("extra_contract") });

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The kinds a super list may combine, refused here rather than at the next build: nothing under a struct,
// only interfaces under an interface, one class at most under a class, and nothing over a final class.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddSupertypeKindsTest, "System.VerseCodeModel.Supertype.AddRefusesKinds", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddSupertypeKindsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSupertypeTestsPrivate;

	const FTestScope Scope(KindSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Struct = Scope.FindSubjectClass(*this, TEXT("kind_struct"));
	const TSharedPtr<FVerseCodeModelClass> Contract = Scope.FindSubjectClass(*this, TEXT("kind_contract"));
	const TSharedPtr<FVerseCodeModelClass> Sub = Scope.FindSubjectClass(*this, TEXT("kind_sub"));
	const TSharedPtr<FVerseCodeModelClass> Bare = Scope.FindSubjectClass(*this, TEXT("kind_bare"));
	if (!Struct.IsValid() || !Contract.IsValid() || !Sub.IsValid() || !Bare.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("A struct refuses a supertype"), Struct->AddSupertype(FTestScope::MakeTestVersePath(TEXT("kind_contract"))).bOk);

	TestFalse(TEXT("An interface refuses a class"), Contract->AddSupertype(FTestScope::MakeTestVersePath(TEXT("kind_base"))).bOk);
	TestTrue(TEXT("An interface accepts an interface"), Contract->AddSupertype(FTestScope::MakeTestVersePath(TEXT("kind_other_contract"))).bOk);

	TestFalse(TEXT("A class with a superclass refuses another"), Sub->AddSupertype(FTestScope::MakeTestVersePath(TEXT("kind_other_base"))).bOk);
	TestFalse(TEXT("A class refuses a struct"), Sub->AddSupertype(FTestScope::MakeTestVersePath(TEXT("kind_struct"))).bOk);
	TestTrue(TEXT("A class with a superclass accepts an interface"), Sub->AddSupertype(FTestScope::MakeTestVersePath(TEXT("kind_contract"))).bOk);
	TestSupertypes(*this, *Sub, { TEXT("kind_base"), TEXT("kind_contract") });

	TestFalse(TEXT("A class refuses a final class"), Bare->AddSupertype(FTestScope::MakeTestVersePath(TEXT("kind_final"))).bOk);
	TestTrue(TEXT("A class with no superclass accepts one"), Bare->AddSupertype(FTestScope::MakeTestVersePath(TEXT("kind_base"))).bOk);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Removing one the source declares flags it; removing one only added here drops it outright.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRemoveSupertypeTest, "System.VerseCodeModel.Supertype.Remove", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRemoveSupertypeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSupertypeTestsPrivate;

	const FTestScope Scope(SupertypeSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("adds_to_existing"));
	if (!Class.IsValid())
	{
		return false;
	}

	// One the source declares: the entry stays, flagged, so the row can say it is going rather than
	// vanishing before a build has seen it go.
	TestTrue(TEXT("Removes a declared supertype"), Class->RemoveSupertype(FTestScope::MakeTestVersePath(TEXT("base_contract"))).bOk);
	TestSupertypes(*this, *Class, { TEXT("-base_contract") });
	TestTrue(TEXT("The class reports the change"), Class->IsModified());

	TestFalse(TEXT("Refuses one already flagged"), Class->RemoveSupertype(FTestScope::MakeTestVersePath(TEXT("base_contract"))).bOk);

	// Adding it back is the way out, rather than a third call that means "unflag".
	TestTrue(TEXT("Adds it back"), Class->AddSupertype(FTestScope::MakeTestVersePath(TEXT("base_contract"))).bOk);
	TestSupertypes(*this, *Class, { TEXT("base_contract") });
	TestFalse(TEXT("And leaves nothing to save"), Class->IsModified());

	// One added here has nothing in the file behind it, so removing it leaves no trace at all.
	TestTrue(TEXT("Adds an interface"), Class->AddSupertype(FTestScope::MakeTestVersePath(TEXT("extra_contract"))).bOk);
	TestTrue(TEXT("Removes the one just added"), Class->RemoveSupertype(FTestScope::MakeTestVersePath(TEXT("extra_contract"))).bOk);
	TestSupertypes(*this, *Class, { TEXT("base_contract") });
	TestFalse(TEXT("Which leaves nothing to save either"), Class->IsModified());

	TestFalse(TEXT("Refuses one the class does not declare"),
		Class->RemoveSupertype(FTestScope::MakeTestVersePath(TEXT("extra_contract"))).bOk);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The write, taking out the only super there is: the clause has to go with it, since `class()` is not
// what a class with no supers looks like.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelWriteRemovedSupertypeTest, "System.VerseCodeModel.Supertype.WriteRemoved", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelWriteRemovedSupertypeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSupertypeTestsPrivate;

	FString UpdatedSourceText;

	{
		const FTestScope Scope(SupertypeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("adds_to_existing"));
		if (!Class.IsValid())
		{
			return false;
		}

		TestTrue(TEXT("Removes its only supertype"),
			Class->RemoveSupertype(FTestScope::MakeTestVersePath(TEXT("base_contract"))).bOk);

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FTestScope::MakeTestVersePath(TEXT("adds_to_existing")), UpdatedSourceText)))
		{
			return false;
		}
	}

	const FTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("adds_to_existing"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestSupertypes(*this, *Class, {});

	// The member the interface brought with it goes when the inheritance does.
	TestFalse(TEXT("No longer inherits the interface's member"), Class->GetField(TEXT("Label")).IsValid());
	TestTrue(TEXT("Keeps its own member"), Class->GetField(TEXT("Value")).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The write, taking one of two out: the clause stays, with the other still in it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelWriteRemovedOfTwoTest, "System.VerseCodeModel.Supertype.WriteRemovedOfTwo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelWriteRemovedOfTwoTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSupertypeTestsPrivate;

	FString UpdatedSourceText;

	{
		const FTestScope Scope(SupertypeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("implements_both"));
		if (!Class.IsValid())
		{
			return false;
		}

		TestTrue(TEXT("Removes the first of two"),
			Class->RemoveSupertype(FTestScope::MakeTestVersePath(TEXT("base_contract"))).bOk);

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FTestScope::MakeTestVersePath(TEXT("implements_both")), UpdatedSourceText)))
		{
			return false;
		}
	}

	const FTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("implements_both"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestSupertypes(*this, *Class, { TEXT("extra_contract") });

	TestFalse(TEXT("Drops the removed interface's member"), Class->GetField(TEXT("Label")).IsValid());
	TestTrue(TEXT("Keeps the other interface's member"), Class->GetField(TEXT("Extra")).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The write, taking out a super the source names through its module: matched by the class it resolves to,
// not by its spelling, and the bare one beside it stays.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelWriteRemovedQualifiedSupertypeTest, "System.VerseCodeModel.Supertype.WriteRemovedQualified", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelWriteRemovedQualifiedSupertypeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSupertypeTestsPrivate;

	FString UpdatedSourceText;

	{
		const FTestScope Scope(QualifiedSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("names_qualified"));
		if (!Class.IsValid())
		{
			return false;
		}

		TestTrue(TEXT("Removes the qualified supertype"),
			Class->RemoveSupertype(FTestScope::MakeTestVersePath(TEXT("qualified_mod/qualified_contract"))).bOk);

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FTestScope::MakeTestVersePath(TEXT("names_qualified")), UpdatedSourceText)))
		{
			return false;
		}
	}

	const FString Compacted = UE::VerseCodeModel::Tests::StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("The bare super stays in the clause"), Compacted.Contains(TEXT("class<concrete>(base_contract)")));
	TestFalse(TEXT("The qualified super is gone"), Compacted.Contains(TEXT("qualified_contract)")));

	const FTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("names_qualified"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestSupertypes(*this, *Class, { TEXT("base_contract") });

	TestFalse(TEXT("No longer inherits the removed interface's member"), Class->GetField(TEXT("Extra")).IsValid());
	TestTrue(TEXT("Still inherits the kept interface's member"), Class->GetField(TEXT("Label")).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The write, on a class that has no super clause to append to: one has to be created, and it has to
// print as `(...)` rather than as a colon or braces.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelWriteFirstSupertypeTest, "System.VerseCodeModel.Supertype.WriteFirst", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelWriteFirstSupertypeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSupertypeTestsPrivate;

	FString UpdatedSourceText;

	{
		const FTestScope Scope(SupertypeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("adds_to_none"));
		if (!Class.IsValid())
		{
			return false;
		}

		TestTrue(TEXT("Adds an interface"), Class->AddSupertype(FTestScope::MakeTestVersePath(TEXT("extra_contract"))).bOk);

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FTestScope::MakeTestVersePath(TEXT("adds_to_none")), UpdatedSourceText)))
		{
			return false;
		}
	}

	// Reparsed rather than string-matched: a super list written with the wrong bracketing either fails to
	// compile or comes back as something other than inheritance, and both show up here.
	const FTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("adds_to_none"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestSupertypes(*this, *Class, { TEXT("extra_contract") });

	// The members the interface brings with it, which only arrive if the class really does inherit it.
	TestTrue(TEXT("Inherits the interface's member"), Class->GetField(TEXT("Extra")).IsValid());
	TestTrue(TEXT("Keeps its own member"), Class->GetField(TEXT("Value")).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The write, on a class that already declares one: appended into the clause that is already there.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelWriteAnotherSupertypeTest, "System.VerseCodeModel.Supertype.WriteAnother", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelWriteAnotherSupertypeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSupertypeTestsPrivate;

	FString UpdatedSourceText;

	{
		const FTestScope Scope(SupertypeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("adds_to_existing"));
		if (!Class.IsValid())
		{
			return false;
		}

		TestTrue(TEXT("Adds an interface"), Class->AddSupertype(FTestScope::MakeTestVersePath(TEXT("extra_contract"))).bOk);

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FTestScope::MakeTestVersePath(TEXT("adds_to_existing")), UpdatedSourceText)))
		{
			return false;
		}
	}

	const FTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("adds_to_existing"));
	if (!Class.IsValid())
	{
		return false;
	}

	// Both, in the order the file lists them: the one that was there and the one appended after it.
	TestSupertypes(*this, *Class, { TEXT("base_contract"), TEXT("extra_contract") });

	TestTrue(TEXT("Inherits the original interface's member"), Class->GetField(TEXT("Label")).IsValid());
	TestTrue(TEXT("Inherits the added interface's member"), Class->GetField(TEXT("Extra")).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Removing a supertype takes the overrides of its members with it: a pending one is forgotten, a written
// one is flagged, and the regenerated source compiles without either.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRemoveSupertypeOverridesTest, "System.VerseCodeModel.Supertype.RemoveOverrides", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRemoveSupertypeOverridesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSupertypeTestsPrivate;

	FString UpdatedSourceText;

	{
		const FTestScope Scope(OverrideSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("overrides_contracts"));
		if (!Class.IsValid())
		{
			return false;
		}

		if (!TestTrue(TEXT("Overrides Extra"), Class->RequestFieldOverride(TEXT("Extra")).IsValid()))
		{
			return false;
		}

		TestTrue(TEXT("Removes extra_contract"), Class->RemoveSupertype(FTestScope::MakeTestVersePath(TEXT("extra_contract"))).bOk);
		TestFalse(TEXT("The pending override of Extra is gone"), Class->GetField(TEXT("Extra")).IsValid());

		TestTrue(TEXT("Removes base_contract"), Class->RemoveSupertype(FTestScope::MakeTestVersePath(TEXT("base_contract"))).bOk);
		TestFalse(TEXT("Label is no longer a member"), Class->GetField(TEXT("Label")).IsValid());

		const TArray<TSharedRef<const FVerseCodeModelField>> OwnFields = Class->GetFields();
		const TSharedRef<const FVerseCodeModelField>* Label = OwnFields.FindByPredicate(
			[](const TSharedRef<const FVerseCodeModelField>& Field)
			{
				return Field->GetName() == TEXT("Label");
			});

		if (TestNotNull(TEXT("The written override of Label is still declared"), Label))
		{
			TestTrue(TEXT("And flagged for removal"), (*Label)->IsDeclarationRemoved());
		}

		if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(
				FTestScope::MakeTestVersePath(TEXT("overrides_contracts")), UpdatedSourceText)))
		{
			return false;
		}
	}

	const FTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("overrides_contracts"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestSupertypes(*this, *Class, {});
	TestFalse(TEXT("No Label left"), Class->GetField(TEXT("Label")).IsValid());
	TestFalse(TEXT("No Extra left"), Class->GetField(TEXT("Extra")).IsValid());
	TestTrue(TEXT("Keeps its own member"), Class->GetField(TEXT("Value")).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An override is listed where the member it overrides is, not ahead of everything inherited.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOverrideOrderTest, "System.VerseCodeModel.Supertype.OverrideOrder", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOverrideOrderTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSupertypeTestsPrivate;

	const FTestScope Scope(OverrideSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("overrides_contracts"));
	if (!Class.IsValid())
	{
		return false;
	}

	const auto GetMemberNames = [&Class]()
	{
		TArray<FString> Names;
		for (const TSharedRef<const FVerseCodeModelField>& Member : Class->GetFields(EVerseCodeModelFieldFilter::All))
		{
			Names.Add(Member->GetName().ToString());
		}

		return FString::Join(Names, TEXT(", "));
	};

	TestEqual(TEXT("A written override"), GetMemberNames(), FString(TEXT("Value, Label, Extra")));

	if (!TestTrue(TEXT("Overrides Extra"), Class->RequestFieldOverride(TEXT("Extra")).IsValid()))
	{
		return false;
	}

	TestEqual(TEXT("A pending override"), GetMemberNames(), FString(TEXT("Value, Label, Extra")));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An override survives removing a supertype that another one still brings the member through.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRemoveSupertypeKeepsReachableOverrideTest, "System.VerseCodeModel.Supertype.RemoveKeepsReachableOverride", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRemoveSupertypeKeepsReachableOverrideTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSupertypeTestsPrivate;

	const FTestScope Scope(OverrideSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("reaches_label_twice"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("Removes base_contract"), Class->RemoveSupertype(FTestScope::MakeTestVersePath(TEXT("base_contract"))).bOk);

	if (const TSharedPtr<const FVerseCodeModelField> Label = Class->GetField(TEXT("Label")).Pin())
	{
		TestFalse(TEXT("The override of Label stays"), Label->IsDeclarationRemoved());
	}
	else
	{
		AddError(TEXT("Label disappeared although labelled_base still brings it."));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The exact file a first supertype produces: the clause appears between the class keyword's attributes
// and the colon, and nothing else in the file moves.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInsertedSupertypeTextTest, "System.VerseCodeModel.Supertype.InsertedSupertypeText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInsertedSupertypeTextTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSupertypeTestsPrivate;

	const UE::VerseCodeModel::Tests::FScopedRegenerateBySplicing Splicing(true);

	const FTestScope Scope(TEXT(R"(
		exact_contract<public> := interface:
		    Label<public>:string = "unnamed"

		exact_subject<public> := class<concrete>:
		    Value<public>:int = 1
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("exact_subject"));
	if (!Class.IsValid() || !TestTrue(TEXT("Added"), Class->AddSupertype(FTestScope::MakeTestVersePath(TEXT("exact_contract"))).bOk))
	{
		return false;
	}

	FString UpdatedSourceText;
	if (!TestTrue(TEXT("Regenerated"), Scope.GetCodeModel().Source().RegenerateClassSourceText(FTestScope::MakeTestVersePath(TEXT("exact_subject")), UpdatedSourceText)))
	{
		return false;
	}

	TestEqual(TEXT("The exact text"), UpdatedSourceText, FString(TEXT(
		"\n"
		"\t\texact_contract<public> := interface:\n"
		"\t\t    Label<public>:string = \"unnamed\"\n"
		"\n"
		"\t\texact_subject<public> := class<concrete>(exact_contract):\n"
		"\t\t    Value<public>:int = 1\n"
		"\t")));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
