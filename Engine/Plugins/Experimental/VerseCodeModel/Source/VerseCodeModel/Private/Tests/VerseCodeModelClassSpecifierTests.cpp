// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassSpecifierExtractTest, "System.VerseCodeModel.ClassSpecifier.Extract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassSpecifierExtractTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		cs_plain<public> := class {}
		cs_marked<public> := class<unique><abstract> {}
		cs_final<public> := class<final> {}
		cs_tint<public> := struct<concrete>:
		    R<public>:float = 0.0
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("cs_plain"));
	const TSharedPtr<FVerseCodeModelClass> Marked = Scope.FindSubjectClass(*this, TEXT("cs_marked"));
	const TSharedPtr<FVerseCodeModelClass> Final = Scope.FindSubjectClass(*this, TEXT("cs_final"));
	const TSharedPtr<FVerseCodeModelClass> Tint = Scope.FindSubjectClass(*this, TEXT("cs_tint"));
	if (!Plain.IsValid() || !Marked.IsValid() || !Final.IsValid() || !Tint.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("A bare class has no specifier"), Plain->GetSpecifiers().IsEmpty());

	// In enumerator order, whatever order the source spelled them in: the compiler keeps a set.
	const TArray<EVerseCodeModelClassSpecifier> Expected = { EVerseCodeModelClassSpecifier::Abstract, EVerseCodeModelClassSpecifier::Unique };
	TestTrue(TEXT("abstract and unique are read"), Marked->GetSpecifiers() == Expected);
	TestTrue(TEXT("HasSpecifier"), Marked->HasSpecifier(EVerseCodeModelClassSpecifier::Unique) && !Marked->HasSpecifier(EVerseCodeModelClassSpecifier::Final));
	TestTrue(TEXT("final is read"), Final->GetSpecifiers() == TArray<EVerseCodeModelClassSpecifier>{ EVerseCodeModelClassSpecifier::Final });
	TestTrue(TEXT("concrete is read on a struct"), Tint->GetSpecifiers() == TArray<EVerseCodeModelClassSpecifier>{ EVerseCodeModelClassSpecifier::Concrete });

	TestFalse(TEXT("A final class cannot be a supertype"), Plain->CanAddSupertype(Final->GetVersePath()).bOk);
	TestFalse(TEXT("Reading specifiers modifies nothing"), Marked->IsModified());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassSpecifierRegenerateTest, "System.VerseCodeModel.ClassSpecifier.Regenerate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassSpecifierRegenerateTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString PlainText;
	FString FinalText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			csr_plain<public> := class:
			    Count<public>:int = 1
			csr_final<public> := class<final><unique>:
			    Count<public>:int = 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("csr_plain"));
		const TSharedPtr<FVerseCodeModelClass> Final = Scope.FindSubjectClass(*this, TEXT("csr_final"));
		if (!Plain.IsValid() || !Final.IsValid())
		{
			return false;
		}

		TestTrue(TEXT("abstract added"), Plain->AddSpecifier(EVerseCodeModelClassSpecifier::Abstract).bOk);
		TestTrue(TEXT("Adding again is accepted"), Plain->AddSpecifier(EVerseCodeModelClassSpecifier::Abstract).bOk);
		TestEqual(TEXT("And held once"), Plain->GetSpecifiers().Num(), 1);
		TestTrue(TEXT("Adding modifies the class"), Plain->IsModified());

		TestTrue(TEXT("final removed"), Final->RemoveSpecifier(EVerseCodeModelClassSpecifier::Final).bOk);
		TestFalse(TEXT("Removing what is not there is refused"), Final->RemoveSpecifier(EVerseCodeModelClassSpecifier::Final).bOk);
		TestTrue(TEXT("unique stays"), Final->HasSpecifier(EVerseCodeModelClassSpecifier::Unique));
		TestTrue(TEXT("Removing modifies the class"), Final->IsModified());

		if (!Scope.RegenerateSource(*this, TEXT("csr_plain"), PlainText) || !Scope.RegenerateSource(*this, TEXT("csr_final"), FinalText))
		{
			return false;
		}

		TestTrue(TEXT("Putting final back leaves the class as it was"), Final->AddSpecifier(EVerseCodeModelClassSpecifier::Final).bOk);
		TestFalse(TEXT("Modified no more"), Final->IsModified());
	}

	TestTrue(*FString::Printf(TEXT("The added specifier is on the class macro: %s"), *PlainText), StripWhitespace(PlainText).Contains(TEXT("csr_plain<public>:=class<abstract>:")));
	TestFalse(*FString::Printf(TEXT("The removed specifier is gone: %s"), *FinalText), FinalText.Contains(TEXT("<final>")));
	TestTrue(TEXT("The other specifier stays"), StripWhitespace(FinalText).Contains(TEXT("csr_final<public>:=class<unique>:")));

	const FVerseCodeModelTestScope Reparsed(FinalText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Final = Reparsed.FindSubjectClass(*this, TEXT("csr_final")))
	{
		TestTrue(TEXT("Reparsed with unique alone"), Final->GetSpecifiers() == TArray<EVerseCodeModelClassSpecifier>{ EVerseCodeModelClassSpecifier::Unique });
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassSpecifierAddedClassTest, "System.VerseCodeModel.ClassSpecifier.AddedClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassSpecifierAddedClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT("csa_existing<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("csa_added"));
	if (!TestTrue(TEXT("Added"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("Added class"), Added.Get()))
	{
		return false;
	}

	TestTrue(TEXT("An added class starts with no specifier"), Added->GetSpecifiers().IsEmpty());
	TestTrue(TEXT("abstract added"), Added->AddSpecifier(EVerseCodeModelClassSpecifier::Abstract).bOk);
	TestTrue(TEXT("final_super added"), Added->AddSpecifier(EVerseCodeModelClassSpecifier::FinalSuper).bOk);

	FString GeneratedText;
	if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(ClassPath, GeneratedText)))
	{
		return false;
	}

	// The skeleton spells them, in the order the class holds them.
	TestTrue(*FString::Printf(TEXT("The skeleton carries the specifiers: %s"), *GeneratedText),
		StripWhitespace(GeneratedText).Contains(TEXT("csa_added<public>:=class<abstract><final_super>{}")));

	CodeModel.RemoveClass(ClassPath);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
