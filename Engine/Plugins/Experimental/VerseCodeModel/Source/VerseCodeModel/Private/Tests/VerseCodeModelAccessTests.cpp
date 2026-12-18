// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelAccess.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelResult.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelAccessTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/**
 * One member per access level, plus the two levels nothing is written for.
 *
 * The struct is the interesting half: an unwritten level is Internal in a class and Public in a struct,
 * so a model that hardcodes one default is only wrong on one of these two.
 */
const TCHAR* AccessSnippet = TEXT(R"(
	access_base<public> := class<concrete>:
	    OpenValue<public>:int = 1
	    SharedValue<protected>:int = 2
	    OwnValue<private>:int = 3
	    UnwrittenValue:int = 4

	access_derived<public> := class<concrete>(access_base):
	    OpenValue<override>:int = 5

	access_struct<public> := struct:
	    StructValue:int = 6
)");

/**
 * Checks the level, how it is spelled, and whether the source states it.
 *
 * One helper for all three because they have to agree: a field reporting Public while claiming nothing
 * was written says something quite different from one reporting Public because `<public>` is there.
 */
void TestFieldAccess(
	FAutomationTestBase& Test,
	const FVerseCodeModelClass& Class,
	FName FieldName,
	EVerseCodeModelAccess ExpectedAccess,
	const TCHAR* ExpectedText,
	bool bExpectedExplicit)
{
	const FString FieldText = FieldName.ToString();

	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	if (!Test.TestNotNull(*FString::Printf(TEXT("'%s' is present"), *FieldText), Field.Get()))
	{
		return;
	}

	Test.TestEqual(
		*FString::Printf(TEXT("'%s' access"), *FieldText),
		static_cast<int32>(Field->GetAccess().GetLevel()),
		static_cast<int32>(ExpectedAccess));

	Test.TestEqual(
		*FString::Printf(TEXT("'%s' access text"), *FieldText),
		Field->GetAccess().ToText(),
		FString(ExpectedText));

	Test.TestEqual(
		*FString::Printf(TEXT("'%s' access is explicit"), *FieldText),
		Field->GetAccess().IsExplicit(),
		bExpectedExplicit);
}

/** A scoped declaration, read with its module list and written back with it. */
const TCHAR* ScopedSnippet = TEXT(R"(
	scoped_subject<public> := class<concrete>:
	    Secret<scoped{/vcm_tests}>:int = 7
	    Open<public>:int = 1

	scoped_target<public> := class<concrete>:
	    Open<public>:int = 1
)");

/** What only Epic's source declares: compiled under an Epic path. */
const TCHAR* EpicInternalSourceSnippet = TEXT(R"(
ei_source<epic_internal> := class<epic_internal>:
    Hidden<epic_internal>:int = 2
    var<epic_internal> Count<public>:int = 0
    Do<epic_internal>():void = {}
    Open<public>:int = 1
)");

} // namespace VerseCodeModelAccessTestsPrivate

// -----------------------------------------------------------------------------------------------------
// Each written level reaches the model as itself.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelWrittenAccessTest, "System.VerseCodeModel.Access.Written", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelWrittenAccessTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessTestsPrivate;

	const FTestScope Scope(AccessSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("access_base"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestFieldAccess(*this, *Class, TEXT("OpenValue"), EVerseCodeModelAccess::Public, TEXT("public"), true);
	TestFieldAccess(*this, *Class, TEXT("SharedValue"), EVerseCodeModelAccess::Protected, TEXT("protected"), true);
	TestFieldAccess(*this, *Class, TEXT("OwnValue"), EVerseCodeModelAccess::Private, TEXT("private"), true);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An unwritten level is the enclosing scope's, which is not the same answer in a class and a struct.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelDefaultAccessTest, "System.VerseCodeModel.Access.Default", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelDefaultAccessTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessTestsPrivate;

	const FTestScope Scope(AccessSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("access_base"));
	const TSharedPtr<FVerseCodeModelClass> Struct = Scope.FindSubjectClass(*this, TEXT("access_struct"));
	if (!Class.IsValid() || !Struct.IsValid())
	{
		return false;
	}

	TestFieldAccess(*this, *Class, TEXT("UnwrittenValue"), EVerseCodeModelAccess::Internal, TEXT("internal"), false);

	// Not Internal, and still nothing written: a struct's members are public unless they say otherwise.
	TestFieldAccess(*this, *Struct, TEXT("StructValue"), EVerseCodeModelAccess::Public, TEXT("public"), false);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An <override> cannot state a level, so it reports the one it inherits rather than a default.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOverriddenAccessTest, "System.VerseCodeModel.Access.Overridden", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOverriddenAccessTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessTestsPrivate;

	const FTestScope Scope(AccessSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("access_derived"));
	if (!Class.IsValid())
	{
		return false;
	}

	// Public from access_base's declaration, and not explicit here, which is the pair that says the
	// override took it rather than restated it. Reading SelfAccessLevel would answer Internal.
	TestFieldAccess(*this, *Class, TEXT("OpenValue"), EVerseCodeModelAccess::Public, TEXT("public"), false);

	// Inherited without overriding, so the answer comes from the declaration in the base either way.
	TestFieldAccess(*this, *Class, TEXT("SharedValue"), EVerseCodeModelAccess::Protected, TEXT("protected"), true);

	// <private> in the base still owns its name in a subclass (script error 3532), so the member is
	// listed there, reporting the level that says why it cannot be touched.
	TestFieldAccess(*this, *Class, TEXT("OwnValue"), EVerseCodeModelAccess::Private, TEXT("private"), true);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Setting a level marks the field for a save, and choosing the one it already has writes nothing.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSetAccessTest, "System.VerseCodeModel.Access.Set", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSetAccessTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessTestsPrivate;

	const FTestScope Scope(AccessSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("access_base"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(TEXT("OpenValue")).Pin();
	if (!TestNotNull(TEXT("'OpenValue' is present"), Field.Get()))
	{
		return false;
	}

	TestFalse(TEXT("Nothing is modified to begin with"), Class->IsModified());

	// The level it already has, so there is nothing for a save to do - a declaration that says public
	// must not be rewritten to say public.
	TestTrue(TEXT("Setting the same level is accepted"), Field->SetAccess(EVerseCodeModelAccess::Public));
	TestFalse(TEXT("Setting the same level changes nothing"), Field->IsModified());

	TestTrue(TEXT("Setting another level is accepted"), Field->SetAccess(EVerseCodeModelAccess::Private));
	TestEqual(
		TEXT("The field reports the new level"),
		static_cast<int32>(Field->GetAccess().GetLevel()),
		static_cast<int32>(EVerseCodeModelAccess::Private));
	TestEqual(TEXT("And spells it"), Field->GetAccess().ToText(), FString(TEXT("private")));
	TestTrue(TEXT("The field is now modified"), Field->IsModified());

	// Back to where it started, which is the undo a user gets by picking the original level again.
	TestTrue(TEXT("Setting it back is accepted"), Field->SetAccess(EVerseCodeModelAccess::Public));
	TestFalse(TEXT("And leaves nothing to save"), Field->IsModified());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A declaration this class does not own refuses the change rather than writing somebody else's file.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSetAccessRefusedTest, "System.VerseCodeModel.Access.SetRefused", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSetAccessRefusedTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessTestsPrivate;

	const FTestScope Scope(AccessSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("access_derived"));
	if (!Class.IsValid())
	{
		return false;
	}

	// Declared in access_base and only inherited here, so the declaration to change is in another class.
	TestTrue(TEXT("'SharedValue' is present"), Class->GetField(TEXT("SharedValue")).IsValid());
	TestFalse(TEXT("An inherited field is not handed out for editing"), Class->GetMutableField(TEXT("SharedValue")).IsValid());

	// Declared here, but as an <override>, which Verse forbids from stating an access level at all.
	const TSharedPtr<FVerseCodeModelField> Override = Class->GetMutableField(TEXT("OpenValue")).Pin();
	if (TestNotNull(TEXT("'OpenValue' is present"), Override.Get()))
	{
		TestFalse(TEXT("An override is not editable"), Override->IsAccessEditable());
		TestFalse(TEXT("And refuses the change"), Override->SetAccess(EVerseCodeModelAccess::Private));
	}

	TestFalse(TEXT("A refused change leaves nothing to save"), Class->IsModified());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The two levels this model cannot author are refused as targets, and refusing them changes nothing.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSetAccessUnauthorableTest, "System.VerseCodeModel.Access.SetRefusesUnauthorableLevels", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSetAccessUnauthorableTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessTestsPrivate;

	const FTestScope Scope(AccessSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("access_base"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(TEXT("OpenValue")).Pin();
	if (!TestNotNull(TEXT("'OpenValue' is present"), Field.Get()))
	{
		return false;
	}

	TestFalse(TEXT("EpicInternal is refused"), Field->SetAccess(EVerseCodeModelAccess::EpicInternal));
	TestEqual(
		TEXT("The level is untouched"),
		static_cast<int32>(Field->GetAccess().GetLevel()),
		static_cast<int32>(EVerseCodeModelAccess::Public));
	TestFalse(TEXT("Nothing is modified"), Field->IsModified());

	const FVerseCodeModelResult FieldCheck = Field->CanSetAccess(EVerseCodeModelAccess::EpicInternal);
	TestTrue(TEXT("The field's refusal names the level"), !FieldCheck.bOk && FieldCheck.Reason.ToString().Contains(TEXT("epic_internal")));

	TestFalse(TEXT("The user's class states every level but epic_internal"), Class->CanStateAccessLevel(EVerseCodeModelAccess::EpicInternal));
	TestTrue(TEXT("Scoped among them"), Class->CanStateAccessLevel(EVerseCodeModelAccess::Scoped));
	const FVerseCodeModelResult ClassCheck = Class->SetAccess(EVerseCodeModelAccess::EpicInternal);
	TestTrue(TEXT("The class's refusal names the level"), !ClassCheck.bOk && ClassCheck.Reason.ToString().Contains(TEXT("epic_internal")));
	const FVerseCodeModelResult ConstructorCheck = Class->SetConstructorAccess(EVerseCodeModelAccess::EpicInternal);
	TestTrue(TEXT("The constructor's refusal names the level"), !ConstructorCheck.bOk && ConstructorCheck.Reason.ToString().Contains(TEXT("epic_internal")));

	TestTrue(TEXT("The field is made a var"), Field->SetStorage(EVerseCodeModelFieldStorage::Var));
	TestFalse(TEXT("Its var is refused epic_internal"), Field->SetVarAccess(EVerseCodeModelAccess::EpicInternal));
	TestFalse(TEXT("And states no level"), Field->GetVarAccess().IsExplicit());

	const TSharedPtr<FVerseCodeModelFunction> Function = Class->ImportFunctionVerseText(TEXT("Do():void = {}")).Pin();
	if (TestNotNull(TEXT("A function is added"), Function.Get()))
	{
		TestFalse(TEXT("The function is refused epic_internal"), Function->SetAccess(EVerseCodeModelAccess::EpicInternal));
		TestEqual(TEXT("The function keeps its level"), Function->GetAccess().GetLevel(), EVerseCodeModelAccess::Internal);
	}

	// A class the user adds is theirs as one read from source is.
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.AddClass(FTestScope::MakeTestVersePath(TEXT("access_added"))).Pin();
	if (TestNotNull(TEXT("A class is added"), Added.Get()))
	{
		TestFalse(TEXT("The added class is refused epic_internal"), Added->SetAccess(EVerseCodeModelAccess::EpicInternal).bOk);
		const TSharedPtr<FVerseCodeModelField> AddedField = Added->AddField(FName("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(1)).Pin();
		TestTrue(TEXT("Its field is refused epic_internal"), AddedField.IsValid() && !AddedField->SetAccess(EVerseCodeModelAccess::EpicInternal));
	}

	FString SourceText;
	if (Scope.RegenerateSource(*this, TEXT("access_base"), SourceText))
	{
		TestFalse(TEXT("No refusal reached the source"), SourceText.Contains(TEXT("epic_internal")));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An epic_internal level the source declares is kept against the access setters: neither replaced nor taken
// off, on the class, its constructor, a field or a function, while the rest of the declaration stays editable.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSourceEpicInternalKeptTest, "System.VerseCodeModel.Access.SourceEpicInternalIsKept", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSourceEpicInternalKeptTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessTestsPrivate;
	using namespace UE::VerseCodeModel::Tests;

	const FTestScope Scope(EpicInternalSourceSnippet, EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("ei_source"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("The class reads as epic_internal"), Class->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
	TestFalse(TEXT("Which is not the user's to replace"), Class->IsAccessEditable());
	const FVerseCodeModelResult ClassCheck = Class->SetAccess(EVerseCodeModelAccess::Public);
	TestTrue(TEXT("The class keeps it, with the reason"), !ClassCheck.bOk && !ClassCheck.Reason.IsEmpty());
	TestFalse(TEXT("The constructor's is not replaced"), Class->SetConstructorAccess(EVerseCodeModelAccess::Public).bOk);
	TestFalse(TEXT("Nor taken off"), Class->ClearConstructorAccess().bOk);

	const TSharedPtr<FVerseCodeModelField> Hidden = Class->GetMutableField(TEXT("Hidden")).Pin();
	const TSharedPtr<FVerseCodeModelField> Count = Class->GetMutableField(TEXT("Count")).Pin();
	const TSharedPtr<FVerseCodeModelFunction> Do = Class->GetMutableFunction(TEXT("Do")).Pin();
	if (!TestNotNull(TEXT("'Hidden' is present"), Hidden.Get()) || !TestNotNull(TEXT("'Count' is present"), Count.Get()) || !TestNotNull(TEXT("'Do' is present"), Do.Get()))
	{
		return false;
	}

	TestEqual(TEXT("The field reads as epic_internal"), Hidden->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
	TestFalse(TEXT("Which is not editable"), Hidden->IsAccessEditable());
	TestFalse(TEXT("The field keeps it against public"), Hidden->SetAccess(EVerseCodeModelAccess::Public));
	TestFalse(TEXT("And against internal, which would take it off"), Hidden->SetAccess(EVerseCodeModelAccess::Internal));
	TestFalse(TEXT("Even set to itself"), Hidden->SetAccess(EVerseCodeModelAccess::EpicInternal));

	TestEqual(TEXT("The var reads as set at epic_internal"), Count->GetVarAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);

	TestEqual(TEXT("The function reads as epic_internal"), Do->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
	TestFalse(TEXT("The function keeps it"), Do->SetAccess(EVerseCodeModelAccess::Public));
	TestFalse(TEXT("No refusal modified anything"), Class->IsModified());

	// The rest of each declaration is the user's to edit.
	TestTrue(TEXT("Text that keeps the level is taken"), Do->SetDeclarationText(TEXT("Do<epic_internal>(X:int):void = {}")));
	const TSharedPtr<FVerseCodeModelIntValue> HiddenValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Hidden);
	TestTrue(TEXT("The field's value is edited"), HiddenValue.IsValid() && HiddenValue->SetValue(int64(5)).bOk);

	FString SourceText;
	if (Scope.RegenerateSource(*this, TEXT("ei_source"), SourceText))
	{
		const FString Stripped = StripWhitespace(SourceText);
		TestTrue(TEXT("The class is written as the source has it"), Stripped.Contains(TEXT("ei_source<epic_internal>:=class<epic_internal>:")));
		TestTrue(TEXT("The field keeps its level around the edit"), Stripped.Contains(TEXT("Hidden<epic_internal>:int=5")));
		TestTrue(TEXT("The var keeps its level"), Stripped.Contains(TEXT("var<epic_internal>Count<public>:int=0")));
		TestTrue(TEXT("The function keeps its level around the edit"), Stripped.Contains(TEXT("Do<epic_internal>(X:int):void={}")));

		if (TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(SourceText)))
		{
			TestTrue(TEXT("The handle survives the build"), Scope.FindSubjectClass(*this, TEXT("ei_source")) == Class);
			TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
			TestEqual(TEXT("The function is still epic_internal"), Do->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A scoped declaration names its modules as the compiler spells them, so it reads as scoped with its list and
// takes another level, or another list, like any other.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelScopedAccessEditableTest, "System.VerseCodeModel.Access.ScopedIsEditable", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelScopedAccessEditableTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessTestsPrivate;

	const FTestScope Scope(ScopedSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("scoped_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Secret = Class->GetMutableField(TEXT("Secret")).Pin();
	if (!TestNotNull(TEXT("'Secret' is present"), Secret.Get()))
	{
		return false;
	}

	TestEqual(
		TEXT("Reads as scoped"),
		static_cast<int32>(Secret->GetAccess().GetLevel()),
		static_cast<int32>(EVerseCodeModelAccess::Scoped));
	TestEqual(TEXT("Spelled with its module list"), Secret->GetAccess().ToText(), FString(TEXT("scoped{/vcm_tests}")));
	TestTrue(TEXT("The source states it"), Secret->GetAccess().IsExplicit());
	TestEqual(TEXT("One scope"), Secret->GetAccess().GetScopes().Num(), 1);
	TestEqual(TEXT("The scope as a path"), Secret->GetAccess().GetScopes()[0].ToVersePath().ToString(), FString(TEXT("/vcm_tests")));
	TestTrue(TEXT("Editable"), Secret->IsAccessEditable());
	TestFalse(TEXT("Nothing is modified by a refusal"), Class->IsModified());
	TestTrue(TEXT("Takes another level"), Secret->SetAccess(EVerseCodeModelAccess::Public));
	TestEqual(TEXT("Public now"), Secret->GetAccess().ToText(), FString(TEXT("public")));
	TestTrue(TEXT("Modified"), Class->IsModified());
	TestTrue(TEXT("Takes the source's scoped level again"), Secret->SetAccess(FVerseCodeModelAccessSpecifier(TArray<FVerseCodeModelModulePath>{ FVerseCodeModelModulePath::Make(TEXT("/vcm_tests")).GetValue() })));
	TestEqual(TEXT("Spelled with its module list again"), Secret->GetAccess().ToText(), FString(TEXT("scoped{/vcm_tests}")));
	TestFalse(TEXT("Back to what the source states: nothing is modified"), Class->IsModified());
	TestTrue(TEXT("Takes another module list"), Secret->SetAccess(FVerseCodeModelAccessSpecifier(TArray<FVerseCodeModelModulePath>{ FVerseCodeModelModulePath::Make(TEXT("/vcm_tests/sub")).GetValue() })));
	TestTrue(TEXT("A module list of its own is a change"), Class->IsModified());
	TestFalse(TEXT("Not a module path"), FVerseCodeModelModulePath::Make(TEXT("not a path")).IsSet());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A scoped or epic_internal declaration copies and pastes with its level as the source spelled it, module
// list included, rather than widening to public.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelScopedAccessCopyTest, "System.VerseCodeModel.Access.ScopedCopies", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelScopedAccessCopyTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessTestsPrivate;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FTestScope Scope(ScopedSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("scoped_subject"));
	const TSharedPtr<FVerseCodeModelClass> Target = Scope.FindSubjectClass(*this, TEXT("scoped_target"));
	if (!Class.IsValid() || !Target.IsValid())
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> Secret = Class->GetField(TEXT("Secret")).Pin();
	if (!TestNotNull(TEXT("'Secret' is present"), Secret.Get()))
	{
		return false;
	}

	const FString Copied = Secret->ExportVerseText().Get(FString());
	TestTrue(TEXT("The copy keeps the module list"), StripWhitespace(Copied).Contains(TEXT("Secret<scoped{/vcm_tests}>:int=7")));

	const TSharedPtr<FVerseCodeModelField> Pasted = Target->ImportFieldVerseText(Copied).Pin();
	if (TestNotNull(TEXT("The copy pastes"), Pasted.Get()))
	{
		TestEqual(TEXT("As scoped"), Pasted->GetAccess().GetLevel(), EVerseCodeModelAccess::Scoped);
		TestTrue(TEXT("Which the text states"), Pasted->GetAccess().IsExplicit());
		TestEqual(TEXT("With its module list"), Pasted->GetAccess().ToText(), FString(TEXT("scoped{/vcm_tests}")));
		TestTrue(TEXT("Editable"), Pasted->IsAccessEditable());
	}

	const TSharedPtr<FVerseCodeModelField> Hidden = Target->ImportFieldVerseText(TEXT("Hidden<epic_internal>:int = 2")).Pin();
	if (TestNotNull(TEXT("An epic_internal declaration pastes"), Hidden.Get()))
	{
		TestEqual(TEXT("As epic_internal"), Hidden->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
		TestEqual(TEXT("Spelled as such"), Hidden->GetAccess().ToText(), FString(TEXT("epic_internal")));
	}

	FString SourceText;
	if (Scope.RegenerateSource(*this, TEXT("scoped_target"), SourceText))
	{
		const FString Stripped = StripWhitespace(SourceText);
		TestTrue(TEXT("The scoped field is written with its list"), Stripped.Contains(TEXT("Secret<scoped{/vcm_tests}>:int=7")));
		TestTrue(TEXT("The epic_internal field is written as such"), Stripped.Contains(TEXT("Hidden<epic_internal>:int=2")));
		TestFalse(TEXT("Neither widened to public"), Stripped.Contains(TEXT("Secret<public>")) || Stripped.Contains(TEXT("Hidden<public>")));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
