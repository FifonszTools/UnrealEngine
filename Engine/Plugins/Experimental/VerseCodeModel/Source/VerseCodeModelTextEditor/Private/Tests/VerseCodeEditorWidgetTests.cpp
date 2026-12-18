// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Documents/VerseSourceDocument.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/PlatformTime.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Tests/VerseSourceDocumentTestUtils.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"
#include "Views/SVerseCodeEditor.h"

namespace VerseCodeEditorWidgetTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

const FString WidgetSnippet = TEXT(R"(
	widget_subject<public> := class<concrete>:
	    Width<public>:int = 5
)");

const FString WidgetTypedSnippet = TEXT(R"(
	widget_subject<public> := class<concrete>:
	    Width<public>:int = 5
	    Typed<public>:int = 42
)");

} // namespace VerseCodeEditorWidgetTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeEditorWidgetViewsShareDocumentTest, "System.VerseCodeModel.TextEditor.Widget.ViewsShareADocument", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeEditorWidgetViewsShareDocumentTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeEditorWidgetTestsPrivate;

	const UE::VerseCodeModelTextEditor::Tests::FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	if (!TestTrue(TEXT("Slate is up"), FSlateApplication::IsInitialized()))
	{
		return false;
	}

	const FTestScope Scope(WidgetSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	UE::VerseCodeModelTextEditor::Tests::FDocumentFixture Fixture(Scope, TEXT("widget_subject"), WidgetSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	// Two views of one document, as two tabs on one file.
	const TSharedRef<SVerseCodeEditor> First = SNew(SVerseCodeEditor);
	const TSharedRef<SVerseCodeEditor> Second = SNew(SVerseCodeEditor);
	First->SetDocument(Fixture.Document);
	Second->SetDocument(Fixture.Document);

	TestEqual(TEXT("A view shows the document's text"), FVerseSourceDocument::NormalizeText(First->GetText().ToString()), Document.GetText());
	TestFalse(TEXT("Showing a document compiles nothing"), Fixture.Workspace->IsCompilePending());

	// Typed in the first view.
	First->ReplaceText(WidgetTypedSnippet);
	TestEqual(TEXT("What is typed in a view is the document's text"), Document.GetText(), FVerseSourceDocument::NormalizeText(WidgetTypedSnippet));
	TestTrue(TEXT("The other view shows it"), Second->GetText().ToString().Contains(TEXT("Typed<public>")));
	TestTrue(TEXT("It waits to be compiled, once for both views"), Fixture.Workspace->IsCompilePending());

	// A view stamps what is typed with the platform's clock, not the fixture's.
	Fixture.NowSeconds = FPlatformTime::Seconds();
	Fixture.Pause();
	TestTrue(TEXT("The text compiled"), Fixture.Workspace->IsLatestTextCompiled());
	const TSharedPtr<FVerseCodeModelClass> Subject = Fixture.CodeModel.FindClass(FTestScope::MakeTestVersePath(TEXT("widget_subject"))).Pin();
	TestTrue(TEXT("The host model has the typed field"), Subject.IsValid() && Subject->GetField(TEXT("Typed")).IsValid());

	// A view let go of leaves the document and the other view as they are.
	First->SetPreviewText(TEXT("anything"));
	TestNull(TEXT("A preview shows no document"), First->GetDocument().Get());
	First->ReplaceText(TEXT("more"));
	TestEqual(TEXT("Editing a preview does not reach the document"), Document.GetText(), FVerseSourceDocument::NormalizeText(WidgetTypedSnippet));
	TestTrue(TEXT("The other view still shows the document"), Second->GetDocument().Get() == &Document);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeEditorWidgetHostModelTextTest, "System.VerseCodeModel.TextEditor.Widget.HostModelTextIsShownNotTyped", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeEditorWidgetHostModelTextTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeEditorWidgetTestsPrivate;

	const UE::VerseCodeModelTextEditor::Tests::FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	if (!TestTrue(TEXT("Slate is up"), FSlateApplication::IsInitialized()))
	{
		return false;
	}

	const FTestScope Scope(WidgetSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("widget_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	UE::VerseCodeModelTextEditor::Tests::FDocumentFixture Fixture(Scope, TEXT("widget_subject"), WidgetSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	const TSharedRef<SVerseCodeEditor> View = SNew(SVerseCodeEditor);
	View->SetDocument(Fixture.Document);

	const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
	if (!TestTrue(TEXT("The field is edited in the host model"), WidthValue.IsValid() && WidthValue->SetValue(6)))
	{
		return false;
	}

	Fixture.Workspace->RequestFoldHostModelEdits(FTestScope::MakeTestVersePath(TEXT("widget_subject")));
	Fixture.Tick();
	TestTrue(TEXT("The document has the host model's edit"), Document.HasUnsavedText());
	TestTrue(TEXT("The view shows the host model's edit"), UE::VerseCodeModelTextEditor::Tests::StripWhitespace(View->GetText().ToString()).Contains(TEXT("Width<public>:int=6")));
	TestTrue(TEXT("Which the view did not give back to the document as typed text"), Document.IsTextReadByHostModel());
	TestFalse(TEXT("So no compile waits"), Fixture.Workspace->IsCompilePending());

	// Typed in the view, over the host model's text.
	View->ReplaceText(Document.GetText() + TEXT("\t    Typed<public>:int = 42\n"));
	TestFalse(TEXT("What is typed in the view is not read by the host model before it compiles"), Document.IsTextReadByHostModel());
	TestTrue(TEXT("And waits to be compiled"), Fixture.Workspace->IsCompilePending());

	return true;
}

#endif // WITH_AUTOMATION_TESTS
