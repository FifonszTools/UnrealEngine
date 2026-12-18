// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Types/VerseCodeModelAccess.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Each test compiles every combination it checks, then asks the model the same question about the same declaration
// without the combination: the model's answer has to be the compiler's.
namespace UE::VerseCodeModel::Tests::KindRule
{
	static const TCHAR* const Kinds[] = { TEXT("class"), TEXT("interface"), TEXT("struct") };

	/** A module for a scoped level to name, a class, a struct and an interface to inherit. */
	static const TCHAR* Prelude = TEXT(
		"kr_module := module:\n"
		"    kr_inner<public> := class {}\n"
		"kr_base_class<public> := class:\n"
		"    X<public>:int = 1\n"
		"kr_base_struct<public> := struct:\n"
		"    X<public>:int = 1\n"
		"kr_base_interface<public> := interface {}\n");

	static FString Subject(const TCHAR* Kind, const FString& Name = TEXT("kr_subject<public>"), const FString& Macro = FString(), const FString& Member = TEXT("Value<public>:int = 1"))
	{
		return FString::Printf(TEXT("%s%s := %s%s:\n    %s\n"), Prelude, *Name, Kind, *Macro, *Member);
	}

	static bool Compiles(const FString& Text)
	{
		return FVerseCodeModelTestScope(Text).IsValid();
	}

	struct FAccessCase
	{
		const TCHAR* Text;
		FVerseCodeModelAccessSpecifier Specifier;
	};

	static TArray<FAccessCase> AccessCases()
	{
		return {
			{ TEXT("public"), FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Public) },
			{ TEXT("internal"), FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Internal) },
			{ TEXT("protected"), FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Protected) },
			{ TEXT("private"), FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Private) },
		};
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelKindRuleSpecifiersTest, "System.VerseCodeModel.KindRule.Specifiers", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelKindRuleSpecifiersTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	for (const TCHAR* Kind : KindRule::Kinds)
	{
		const FVerseCodeModelTestScope Scope(KindRule::Subject(Kind));
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("kr_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		for (int32 Index = 0; Index < static_cast<int32>(EVerseCodeModelClassSpecifier::Count); ++Index)
		{
			const EVerseCodeModelClassSpecifier Specifier = static_cast<EVerseCodeModelClassSpecifier>(Index);
			// final_super compiles only on a direct subtype of a final_super_base: not a question of the kind alone.
			if (Specifier == EVerseCodeModelClassSpecifier::FinalSuper)
			{
				continue;
			}

			const bool bCompiles = KindRule::Compiles(KindRule::Subject(Kind, TEXT("kr_subject<public>"), FString::Printf(TEXT("<%s>"), LexToString(Specifier))));
			TestEqual(*FString::Printf(TEXT("%s<%s>: CanAddSpecifier answers as the compiler"), Kind, LexToString(Specifier)), Class->CanAddSpecifier(Specifier).bOk, bCompiles);
		}

		// The mutator refuses what the query refuses, and changes nothing then. A class refuses no specifier by its kind alone.
		for (int32 Index = 0; Index < static_cast<int32>(EVerseCodeModelClassSpecifier::Count); ++Index)
		{
			const EVerseCodeModelClassSpecifier Refused = static_cast<EVerseCodeModelClassSpecifier>(Index);
			if (!Class->CanAddSpecifier(Refused).bOk)
			{
				TestFalse(*FString::Printf(TEXT("%s: AddSpecifier refuses <%s>"), Kind, LexToString(Refused)), Class->AddSpecifier(Refused).bOk);
				TestFalse(*FString::Printf(TEXT("%s: unmodified after <%s>"), Kind, LexToString(Refused)), Class->IsModified());
			}
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelKindRulePersistableClassTest, "System.VerseCodeModel.KindRule.PersistableClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelKindRulePersistableClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	struct FCase
	{
		const TCHAR* Macro;
		EVerseCodeModelClassSpecifier Added;
		const TCHAR* MacroWithAdded;
		bool bCompiles;
	};

	const FCase Cases[] = {
		{ TEXT(""), EVerseCodeModelClassSpecifier::Persistable, TEXT("<persistable>"), true },
		{ TEXT("<unique>"), EVerseCodeModelClassSpecifier::Persistable, TEXT("<unique><persistable>"), false },
		{ TEXT("<persistable>"), EVerseCodeModelClassSpecifier::Unique, TEXT("<persistable><unique>"), false },
		{ TEXT("(kr_base_class)"), EVerseCodeModelClassSpecifier::Persistable, TEXT("<persistable>(kr_base_class)"), false },
	};

	for (const FCase& Case : Cases)
	{
		const FVerseCodeModelTestScope Scope(KindRule::Subject(TEXT("class"), TEXT("kr_subject<public>"), Case.Macro));
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("kr_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const bool bCompiles = KindRule::Compiles(KindRule::Subject(TEXT("class"), TEXT("kr_subject<public>"), Case.MacroWithAdded));
		TestEqual(*FString::Printf(TEXT("class%s: the compiler takes it as expected"), Case.MacroWithAdded), bCompiles, Case.bCompiles);
		TestEqual(*FString::Printf(TEXT("class%s: CanAddSpecifier answers as the compiler"), Case.MacroWithAdded), Class->CanAddSpecifier(Case.Added).bOk, bCompiles);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelKindRuleAccessTest, "System.VerseCodeModel.KindRule.Access", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelKindRuleAccessTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	for (const TCHAR* Kind : KindRule::Kinds)
	{
		const FVerseCodeModelTestScope Scope(KindRule::Subject(Kind));
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("kr_subject"));
		const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? Class->GetMutableField(TEXT("Value")).Pin() : nullptr;
		if (!TestNotNull(TEXT("The subject and its field"), Field.Get()))
		{
			return false;
		}

		for (const KindRule::FAccessCase& Case : KindRule::AccessCases())
		{
			// The declaration's own level, a definition of a module.
			const bool bDeclaredCompiles = KindRule::Compiles(KindRule::Subject(Kind, FString::Printf(TEXT("kr_subject<%s>"), Case.Text)));
			TestEqual(*FString::Printf(TEXT("%s declared %s: CanSetAccess answers as the compiler"), Kind, Case.Text), Class->CanSetAccess(Case.Specifier).bOk, bDeclaredCompiles);

			// Who may construct it, on the macro. The model edits no interface constructor level, whatever the compiler takes.
			const bool bConstructorCompiles = KindRule::Compiles(KindRule::Subject(Kind, TEXT("kr_subject<public>"), FString::Printf(TEXT("<%s>"), Case.Text)));
			if (FCString::Strcmp(Kind, TEXT("interface")) == 0)
			{
				TestFalse(*FString::Printf(TEXT("interface<%s>: the model edits no interface's constructor level"), Case.Text), Class->CanSetConstructorAccess(Case.Specifier).bOk);
			}
			else
			{
				TestEqual(*FString::Printf(TEXT("%s<%s>: CanSetConstructorAccess answers as the compiler"), Kind, Case.Text), Class->CanSetConstructorAccess(Case.Specifier).bOk, bConstructorCompiles);
			}

			// A member's level.
			const bool bMemberCompiles = KindRule::Compiles(KindRule::Subject(Kind, TEXT("kr_subject<public>"), FString(), FString::Printf(TEXT("Value<%s>:int = 1"), Case.Text)));
			TestEqual(*FString::Printf(TEXT("%s member %s: CanSetAccess answers as the compiler"), Kind, Case.Text), Field->CanSetAccess(Case.Specifier).bOk, bMemberCompiles);
		}

		// The scoped level, naming a module.
		const FVerseCodeModelAccessSpecifier Scoped(TArray<FVerseCodeModelModulePath>{ FVerseCodeModelModulePath::Make(TEXT("/vcm_tests/kr_module")).GetValue() });
		const bool bScopedMemberCompiles = KindRule::Compiles(KindRule::Subject(Kind, TEXT("kr_subject<public>"), FString(), TEXT("Value<scoped{kr_module}>:int = 1")));
		TestEqual(*FString::Printf(TEXT("%s member scoped: CanSetAccess answers as the compiler"), Kind), Field->CanSetAccess(Scoped).bOk, bScopedMemberCompiles);

		// The mutators refuse what the queries refuse.
		if (FCString::Strcmp(Kind, TEXT("struct")) == 0)
		{
			TestFalse(TEXT("A struct's member is not made private"), Field->SetAccess(FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Private)));
			TestFalse(TEXT("A struct's constructor is not made protected"), Class->SetConstructorAccess(FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Protected)).bOk);
		}
		TestFalse(*FString::Printf(TEXT("%s: not made private"), Kind), Class->SetAccess(FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Private)).bOk);
		TestFalse(*FString::Printf(TEXT("%s: unmodified after the refusals"), Kind), Class->IsModified());
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelKindRuleStorageAndSupertypesTest, "System.VerseCodeModel.KindRule.StorageAndSupertypes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelKindRuleStorageAndSupertypesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	for (const TCHAR* Kind : KindRule::Kinds)
	{
		const FVerseCodeModelTestScope Scope(KindRule::Subject(Kind));
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("kr_subject"));
		const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? Class->GetMutableField(TEXT("Value")).Pin() : nullptr;
		if (!TestNotNull(TEXT("The subject and its field"), Field.Get()))
		{
			return false;
		}

		const bool bVarCompiles = KindRule::Compiles(KindRule::Subject(Kind, TEXT("kr_subject<public>"), FString(), TEXT("var Value<public>:int = 1")));
		TestEqual(*FString::Printf(TEXT("%s var member: CanSetStorage answers as the compiler"), Kind), Field->CanSetStorage(EVerseCodeModelFieldStorage::Var).bOk, bVarCompiles);
		TestEqual(*FString::Printf(TEXT("%s var member: SetStorage answers as the compiler"), Kind), Field->SetStorage(EVerseCodeModelFieldStorage::Var), bVarCompiles);
		TestTrue(*FString::Printf(TEXT("%s: back to a value"), Kind), Field->SetStorage(EVerseCodeModelFieldStorage::Value));

		for (const TCHAR* Super : { TEXT("kr_base_class"), TEXT("kr_base_struct"), TEXT("kr_base_interface") })
		{
			const bool bCompiles = KindRule::Compiles(KindRule::Subject(Kind, TEXT("kr_subject<public>"), FString::Printf(TEXT("(%s)"), Super)));
			TestEqual(*FString::Printf(TEXT("%s(%s): CanAddSupertype answers as the compiler"), Kind, Super), Class->CanAddSupertype(FVerseCodeModelTestScope::MakeTestVersePath(Super)).bOk, bCompiles);
		}
	}

	return true;
}

// Text imported into a struct follows the rules an edit does.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelKindRuleStructImportTest, "System.VerseCodeModel.KindRule.StructImport", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelKindRuleStructImportTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(KindRule::Subject(TEXT("struct")));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Struct = Scope.FindSubjectClass(*this, TEXT("kr_subject"));
	if (!Struct.IsValid())
	{
		return false;
	}

	// Each refused text is one the compiler refuses in a struct.
	const TCHAR* const Refused[] =
	{
		TEXT("kr_import<public> := struct:\n    Hidden<private>:int = 1\n"),
		TEXT("kr_import<public> := struct:\n    Inner<internal>:int = 1\n"),
		TEXT("kr_import<public> := struct:\n    var Count<public>:int = 1\n"),
		TEXT("kr_import<public> := struct:\n    Count<public>:int = 1\n    Twice<public>():int = Count * 2\n"),
	};
	for (const TCHAR* Text : Refused)
	{
		TestFalse(*FString::Printf(TEXT("Refused as a new struct: %s"), Text), CodeModel.Text().ImportClassText(Text, FVerseCodeModelTestScope::MakeTestVersePath(TEXT("kr_import"))).bOk);
		TestFalse(*FString::Printf(TEXT("Nothing was made for: %s"), Text), CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("kr_import"))).IsValid());
	}

	TestTrue(TEXT("A field with no level stated imports into a struct"), CodeModel.Text().ImportClassText(TEXT("kr_import<public> := struct:\n    Count:int = 1\n"), FVerseCodeModelTestScope::MakeTestVersePath(TEXT("kr_import"))).bOk);

	TestTrue(TEXT("A private field is not pasted into a struct"), !Struct->ImportFieldVerseText(TEXT("Hidden<private>:int = 2")).IsValid());
	TestFalse(TEXT("No function is pasted into a struct"), Struct->ImportFunctionVerseText(TEXT("Twice<public>():int = 2")).IsValid());
	TestFalse(TEXT("The struct is unmodified"), Struct->IsModified());

	return true;
}

#endif // WITH_AUTOMATION_TESTS
