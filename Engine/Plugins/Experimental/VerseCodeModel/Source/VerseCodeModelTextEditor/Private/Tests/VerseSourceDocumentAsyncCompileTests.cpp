// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Documents/VerseSourceDocument.h"
#include "Documents/VerseSourceWorkspace.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Templates/SharedPointer.h"
#include "Tests/VerseSourceDocumentTestUtils.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseSourceDocumentAsyncCompileTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;
using FDocumentFixture = UE::VerseCodeModelTextEditor::Tests::FDocumentFixture;
using FScopedCompileAsYouType = UE::VerseCodeModelTextEditor::Tests::FScopedCompileAsYouType;

const FString SavedSnippet = TEXT(R"(
	async_document_subject<public> := class<concrete>:
	    Width<public>:int = 5
)");

const FString TypedSnippet = TEXT(R"(
	async_document_subject<public> := class<concrete>:
	    Width<public>:int = 5
	    Typed<public>:int = 42
)");

const FString TypedAgainSnippet = TEXT(R"(
	async_document_subject<public> := class<concrete>:
	    Width<public>:int = 5
	    Typed<public>:int = 42
	    TypedAgain<public>:int = 43
)");

const TCHAR* SubjectName = TEXT("async_document_subject");

bool HasField(const FVerseCodeModel& CodeModel, const TCHAR* FieldName)
{
	const TSharedPtr<const FVerseCodeModelClass> Subject = CodeModel.FindClass(FTestScope::MakeTestVersePath(SubjectName)).Pin();
	return Subject.IsValid() && Subject->GetField(FieldName).IsValid();
}

} // namespace VerseSourceDocumentAsyncCompileTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentAsyncCompileLaterTest, "System.VerseCodeModel.TextEditor.Document.CompileResultComesInLater", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentAsyncCompileLaterTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentAsyncCompileTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FTestScope Scope(SavedSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, SavedSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	Fixture.Type(TypedSnippet);
	Fixture.PauseAndStartCompile();
	if (!TestTrue(TEXT("The compile is running once the tick that started it returned"), Fixture.Workspace->IsCompileRunning()))
	{
		return false;
	}
	TestTrue(TEXT("Which a progress indicator shows"), Fixture.Workspace->IsCompileDueOrRunning());
	TestFalse(TEXT("Nothing compiled yet"), Fixture.Workspace->IsLatestTextCompiled());
	TestFalse(TEXT("And the host model reads nothing of the text yet"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));

	// Typing goes on while the build runs.
	Fixture.Type(TypedAgainSnippet);
	TestTrue(TEXT("The later text waits behind the running compile"), Fixture.Workspace->IsCompilePending());

	if (!TestTrue(TEXT("The running compile ends"), Fixture.WaitForCompile()))
	{
		return false;
	}
	TestTrue(TEXT("The first text compiled"), Fixture.Workspace->GetLastCompileSucceeded().Get(false));
	TestFalse(TEXT("It is not the latest text"), Fixture.Workspace->IsLatestTextCompiled());
	TestFalse(TEXT("So the host model does not adopt it over what is typed now"), Document.IsTextReadByHostModel());
	TestFalse(TEXT("Nor hold its field"), HasField(Fixture.CodeModel, TEXT("Typed")));
	TestTrue(TEXT("The later text still waits"), Fixture.Workspace->IsCompilePending());

	Fixture.Pause();
	TestTrue(TEXT("After its pause the later text compiled"), Fixture.Workspace->IsLatestTextCompiled());
	TestTrue(TEXT("And the host model reads it"), Document.IsTextReadByHostModel());
	TestTrue(TEXT("With both typed fields"), HasField(Fixture.CodeModel, TEXT("Typed")) && HasField(Fixture.CodeModel, TEXT("TypedAgain")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentAsyncCompileBuildTest, "System.VerseCodeModel.TextEditor.Document.BuildDropsARunningCompile", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentAsyncCompileBuildTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentAsyncCompileTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FTestScope Scope(SavedSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, SavedSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	Fixture.Type(TypedSnippet);
	Fixture.PauseAndStartCompile();
	if (!TestTrue(TEXT("The compile is running"), Fixture.Workspace->IsCompileRunning()))
	{
		return false;
	}

	// A build of the file on disk, on the game thread, while the text's build runs on its own thread.
	if (!TestTrue(TEXT("The file on disk builds beside the running compile"), Scope.Recompile()))
	{
		return false;
	}
	TestTrue(TEXT("The text waits to be compiled against the new program"), Fixture.Workspace->IsCompilePending());

	if (!TestTrue(TEXT("The running compile ends"), Fixture.WaitForCompile()))
	{
		return false;
	}
	TestTrue(TEXT("Its result, a variant of the program that is gone, is dropped"), Fixture.Workspace->GetCompiledCodeModel() == nullptr);
	TestFalse(TEXT("Nothing of it is adopted"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));
	TestFalse(TEXT("The latest text does not count as compiled"), Fixture.Workspace->IsLatestTextCompiled());
	TestTrue(TEXT("The text still waits"), Fixture.Workspace->IsCompilePending());

	Fixture.Pause();
	TestTrue(TEXT("After a pause the text compiled against the new program"), Fixture.Workspace->IsLatestTextCompiled());
	TestTrue(TEXT("And the host model reads it"), Document.IsTextReadByHostModel() && HasField(Fixture.CodeModel, TEXT("Typed")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentAsyncCompileTypedBackTest, "System.VerseCodeModel.TextEditor.Document.TypingBackDropsARunningCompile", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentAsyncCompileTypedBackTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentAsyncCompileTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FTestScope Scope(SavedSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, SavedSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	Fixture.Type(TypedSnippet);
	Fixture.PauseAndStartCompile();
	if (!TestTrue(TEXT("The compile is running"), Fixture.Workspace->IsCompileRunning()))
	{
		return false;
	}

	// Back to the file's own text: there is nothing left to compile, and nothing the running compile is good for.
	Fixture.Type(SavedSnippet);
	TestFalse(TEXT("The text is the file's again"), Document.HasUnsavedText());

	if (!TestTrue(TEXT("The running compile ends"), Fixture.WaitForCompile()))
	{
		return false;
	}
	TestTrue(TEXT("Its result is dropped"), Fixture.Workspace->GetCompiledCodeModel() == nullptr);
	TestFalse(TEXT("No compile is on record"), Fixture.Workspace->GetLastCompileSucceeded().IsSet());
	TestFalse(TEXT("Nothing is adopted"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));
	TestFalse(TEXT("Nor held by the host model"), HasField(Fixture.CodeModel, TEXT("Typed")));
	TestFalse(TEXT("And nothing waits"), Fixture.Workspace->IsCompilePending());
	TestTrue(TEXT("The host model reads the file as the text has it"), Document.IsTextReadByHostModel());

	// A workspace released with a compile running waits for the build and takes no result.
	Fixture.Type(TypedSnippet);
	Fixture.PauseAndStartCompile();
	TestTrue(TEXT("Another compile is running as the fixture goes"), Fixture.Workspace->IsCompileRunning());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentAsyncCompileNowTest, "System.VerseCodeModel.TextEditor.Document.CompileNowWaitsForTheResult", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentAsyncCompileNowTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentAsyncCompileTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FTestScope Scope(SavedSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, SavedSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	Fixture.Type(TypedSnippet);
	Fixture.Workspace->CompileNow();
	TestFalse(TEXT("No compile is left running when CompileNow returns"), Fixture.Workspace->IsCompileRunning());
	TestTrue(TEXT("The text compiled"), Fixture.Workspace->IsLatestTextCompiled());
	TestTrue(TEXT("And the host model reads it"), Document.IsTextReadByHostModel() && HasField(Fixture.CodeModel, TEXT("Typed")));

	// With a compile of older text running: that one is seen through first, then the latest text is compiled.
	Fixture.Type(SavedSnippet);
	Fixture.Type(TypedSnippet);
	Fixture.PauseAndStartCompile();
	if (!TestTrue(TEXT("A compile is running"), Fixture.Workspace->IsCompileRunning()))
	{
		return false;
	}
	Fixture.Type(TypedAgainSnippet);
	Fixture.Workspace->CompileNow();
	TestFalse(TEXT("Neither compile is left running"), Fixture.Workspace->IsCompileRunning() || Fixture.Workspace->IsCompilePending());
	TestTrue(TEXT("The latest text compiled"), Fixture.Workspace->IsLatestTextCompiled());
	TestTrue(TEXT("And the host model reads it"), Document.IsTextReadByHostModel() && HasField(Fixture.CodeModel, TEXT("TypedAgain")));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
