// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelAccess.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelScopedAccessTestsPrivate
{

/** Scoped to the test package's own module, as the compiler spells it. */
FVerseCodeModelAccessSpecifier TestScopedSpecifier()
{
	return FVerseCodeModelAccessSpecifier(TArray<FVerseCodeModelModulePath>{ FVerseCodeModelModulePath::Make(TEXT("/vcm_tests")).GetValue() });
}

} // namespace VerseCodeModelScopedAccessTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelScopedAccessClassReadTest, "System.VerseCodeModel.ScopedAccess.ClassScopesRead", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelScopedAccessClassReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT("sa_scoped_class<scoped{/vcm_tests}> := class<scoped{/vcm_tests}><concrete> {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("sa_scoped_class"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("Reads as scoped"), Class->GetAccess().GetLevel(), EVerseCodeModelAccess::Scoped);
	TestEqual(TEXT("With its module list"), Class->GetAccess().ToText(), FString(TEXT("scoped{/vcm_tests}")));
	TestTrue(TEXT("Editable"), Class->IsAccessEditable());
	TestEqual(TEXT("The constructor level reads with its module list"), Class->GetConstructorAccess().ToText(), FString(TEXT("scoped{/vcm_tests}")));
	TestTrue(TEXT("The constructor level is editable"), Class->IsConstructorAccessEditable());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelScopedAccessRegenerateTest, "System.VerseCodeModel.ScopedAccess.SetAndRegenerate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelScopedAccessRegenerateTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelScopedAccessTestsPrivate;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		sa_compiled<public> := class<concrete>:
		    Open<public>:int = 1
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();

	// A compiled class and its member change to a scoped level: the writer patches the words the source states.
	const TSharedPtr<FVerseCodeModelClass> Compiled = Scope.FindSubjectClass(*this, TEXT("sa_compiled"));
	if (!Compiled.IsValid())
	{
		return false;
	}
	TestTrue(TEXT("The class takes a scoped level"), Compiled->SetAccess(TestScopedSpecifier()).bOk);
	TestTrue(TEXT("The field takes a scoped level"), Compiled->GetMutableField(TEXT("Open")).Pin()->SetAccess(TestScopedSpecifier()));

	FString CompiledText;
	if (Scope.RegenerateSource(*this, TEXT("sa_compiled"), CompiledText))
	{
		const FString Stripped = StripWhitespace(CompiledText);
		TestTrue(TEXT("The class is written with its list"), Stripped.Contains(TEXT("sa_compiled<scoped{/vcm_tests}>:=class<concrete>"), ESearchCase::CaseSensitive));
		TestTrue(TEXT("The field is written with its list"), Stripped.Contains(TEXT("Open<scoped{/vcm_tests}>:int=1"), ESearchCase::CaseSensitive));
	}

	// An added class and its member: the writer builds the words from scratch.
	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("sa_added"));
	if (!TestTrue(TEXT("Added"), CodeModel.AddClass(AddedPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.FindClass(AddedPath).Pin();
	if (!TestNotNull(TEXT("The added class opens"), Added.Get()))
	{
		return false;
	}
	TestTrue(TEXT("The added class takes a scoped level"), Added->SetAccess(TestScopedSpecifier()).bOk);
	const TSharedPtr<FVerseCodeModelField> Count = Added->AddField(FName("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(2)).Pin();
	TestTrue(TEXT("The added field takes a scoped level"), Count.IsValid() && Count->SetAccess(TestScopedSpecifier()));

	FString AddedText;
	if (!TestTrue(TEXT("The added class regenerates"), CodeModel.Source().RegenerateClassSourceText(AddedPath, AddedText)))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(AddedText);
	TestTrue(TEXT("The added class is written with its list"), Stripped.Contains(TEXT("sa_added<scoped{/vcm_tests}>:=class"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The added field is written with its list"), Stripped.Contains(TEXT("Count<scoped{/vcm_tests}>:int=2"), ESearchCase::CaseSensitive));

	// What was written compiles.
	const FVerseCodeModelTestScope Reparsed(CompiledText + TEXT("\n") + AddedText + TEXT("\n"));
	if (Reparsed.ReportCompiled(*this))
	{
		const TSharedPtr<FVerseCodeModelClass> Recompiled = Reparsed.FindSubjectClass(*this, TEXT("sa_added"));
		TestTrue(TEXT("The recompiled class is scoped"), Recompiled.IsValid() && Recompiled->GetAccess().ToText() == TEXT("scoped{/vcm_tests}"));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelScopedAccessReplaceTest, "System.VerseCodeModel.ScopedAccess.ReplaceScopedLevel", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelScopedAccessReplaceTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		sa_source<scoped{/vcm_tests}> := class<scoped{/vcm_tests}><concrete>:
		    Narrowed<scoped{/vcm_tests}>:int = 1
		    Run<scoped{/vcm_tests}>():void = {}
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("sa_source"));
	if (!Class.IsValid())
	{
		return false;
	}

	// Every level the source states as scoped is given a keyword: the module list goes with the word.
	TestTrue(TEXT("The class takes public"), Class->SetAccess(FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Public)).bOk);
	TestTrue(TEXT("The constructor takes public"), Class->SetConstructorAccess(FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Public)).bOk);
	const TSharedPtr<FVerseCodeModelField> Narrowed = Class->GetMutableField(TEXT("Narrowed")).Pin();
	TestTrue(TEXT("The field takes private"), Narrowed.IsValid() && Narrowed->SetAccess(FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Private)));
	const TSharedPtr<FVerseCodeModelFunction> Run = Class->GetMutableFunction(TEXT("Run")).Pin();
	TestTrue(TEXT("The function takes public"), Run.IsValid() && Run->SetAccess(FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Public)));

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("sa_source"), Source))
	{
		const FString Stripped = StripWhitespace(Source);
		TestFalse(*FString::Printf(TEXT("No module list is left behind:\n%s"), *Source), Stripped.Contains(TEXT("{/vcm_tests}")));
		TestTrue(TEXT("The class and its constructor are written with the keywords"), Stripped.Contains(TEXT("sa_source<public>:=class<public><concrete>:"), ESearchCase::CaseSensitive));
		TestTrue(TEXT("The field is written private"), Stripped.Contains(TEXT("Narrowed<private>:int=1"), ESearchCase::CaseSensitive));
		TestTrue(TEXT("The function is written public"), Stripped.Contains(TEXT("Run<public>():void"), ESearchCase::CaseSensitive));
		if (TestTrue(TEXT("What was written compiles"), Scope.RecompileWithTexts(Source)))
		{
			TestEqual(TEXT("The build reads the field's new level"), Narrowed->GetAccess().GetSourceLevel(), EVerseCodeModelAccess::Private);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelScopedAccessGeneratedTest, "System.VerseCodeModel.ScopedAccess.GeneratedClassPrints", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelScopedAccessGeneratedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelScopedAccessTestsPrivate;

	const FVerseCodeModelTestScope Scope(TEXT("sa_generated_unrelated<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath GeneratedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("sa_generated"));
	if (!TestTrue(TEXT("Generated"), CodeModel.AddGeneratedClass(GeneratedPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Generated = CodeModel.FindClass(GeneratedPath).Pin();
	if (!TestNotNull(TEXT("The generated class opens"), Generated.Get()))
	{
		return false;
	}
	TestTrue(TEXT("Takes a scoped level"), Generated->SetAccess(TestScopedSpecifier()).bOk);
	TestTrue(TEXT("Concrete"), Generated->AddSpecifier(EVerseCodeModelClassSpecifier::Concrete).bOk);

	FString Declaration;
	if (!TestTrue(TEXT("Prints"), CodeModel.Text().BuildClassDeclarationText(GeneratedPath, Declaration)))
	{
		return false;
	}
	TestTrue(TEXT("Printed with its list"), StripWhitespace(Declaration).Contains(TEXT("sa_generated<scoped{/vcm_tests}>:=class<concrete>"), ESearchCase::CaseSensitive));

	const FVerseCodeModelTestScope Reparsed(Declaration + TEXT("\n"));
	TestTrue(TEXT("The printed declaration compiles"), Reparsed.ReportCompiled(*this));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
