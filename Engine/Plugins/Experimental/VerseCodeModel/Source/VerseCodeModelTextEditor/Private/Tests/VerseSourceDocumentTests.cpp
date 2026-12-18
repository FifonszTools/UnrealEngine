// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelSource.h"
#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Documents/VerseSourceDocument.h"
#include "Documents/VerseSourceWorkspace.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Tests/VerseSourceDocumentTestUtils.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace VerseSourceDocumentTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;
using FDocumentFixture = UE::VerseCodeModelTextEditor::Tests::FDocumentFixture;
using FScopedCompileAsYouType = UE::VerseCodeModelTextEditor::Tests::FScopedCompileAsYouType;

const FString DocumentSnippet = TEXT(R"(
	document_subject<public> := class<concrete>:
	    Width<public>:int = 5
)");

const FString TypedSnippet = TEXT(R"(
	document_subject<public> := class<concrete>:
	    Width<public>:int = 5
	    Typed<public>:int = 42
)");

const FString BrokenSnippet = TEXT(R"(
	document_subject<public> := class<concrete>:
	    Width<public>:int = "five"
)");

const TCHAR* SubjectName = TEXT("document_subject");

UE::Core::FVersePath SubjectPath()
{
	return FTestScope::MakeTestVersePath(SubjectName);
}

FString ValueText(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	const TSharedPtr<const FVerseCodeModelValue> Value = Field.IsValid() ? Field->GetValue().Pin() : nullptr;
	return Value.IsValid() ? Value->ToDisplayString() : FString();
}

} // namespace VerseSourceDocumentTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentTypedTextTest, "System.VerseCodeModel.TextEditor.Document.TypedTextReachesTheHostModel", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentTypedTextTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FTestScope Scope(DocumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
	if (!Subject.IsValid())
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, DocumentSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	TestFalse(TEXT("A document just opened has no unsaved text"), Document.HasUnsavedText());
	TestFalse(TEXT("And nothing to compile"), Fixture.Workspace->IsCompilePending());
	TestTrue(TEXT("The host model reads the file as the text has it"), Document.IsTextReadByHostModel());

	Fixture.Type(TypedSnippet);
	TestTrue(TEXT("Typed text is unsaved"), Document.HasUnsavedText());
	TestTrue(TEXT("It waits to be compiled"), Fixture.Workspace->IsCompilePending());
	TestFalse(TEXT("The host model does not read it yet"), Document.IsTextReadByHostModel());
	TestFalse(TEXT("Nor hold the typed field"), Subject->GetField(TEXT("Typed")).IsValid());

	Fixture.Pause();
	TestTrue(TEXT("After a pause the text compiled"), Fixture.Workspace->IsLatestTextCompiled());
	TestTrue(TEXT("The workspace has a model of its own over it"), Fixture.Workspace->GetCompiledCodeModel() != nullptr);
	TestTrue(TEXT("The host model adopted the file"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));
	TestTrue(TEXT("And reads the text"), Document.IsTextReadByHostModel());
	TestEqual(TEXT("The typed field is in the host model, in the node held before"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("42")));
	TestTrue(TEXT("The text is still unsaved"), Document.HasUnsavedText());

	// Typed back to the file's own text: nothing is adopted any more.
	Fixture.Type(DocumentSnippet);
	TestFalse(TEXT("The file's own text is not unsaved"), Document.HasUnsavedText());
	TestFalse(TEXT("The host model reads the file as built again"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));
	TestFalse(TEXT("Without the typed field"), Subject->GetField(TEXT("Typed")).IsValid());
	TestTrue(TEXT("Which is what the text has"), Document.IsTextReadByHostModel());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentBrokenTextTest, "System.VerseCodeModel.TextEditor.Document.BrokenTextIsNotAdopted", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentBrokenTextTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FTestScope Scope(DocumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
	if (!Subject.IsValid())
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, DocumentSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	Fixture.Type(TypedSnippet);
	Fixture.Pause();
	if (!TestTrue(TEXT("The typed text compiled and was adopted"), Document.IsTextReadByHostModel()))
	{
		return false;
	}

	Fixture.Type(BrokenSnippet);
	Fixture.Pause();
	TestFalse(TEXT("The broken text does not compile"), Fixture.Workspace->IsLatestTextCompiled());
	TestTrue(TEXT("The compile failed"), Fixture.Workspace->GetLastCompileSucceeded().IsSet() && !Fixture.Workspace->GetLastCompileSucceeded().GetValue());
	const FVerseCodeModelDiagnostic* Error = Fixture.Workspace->FindFirstError();
	TestTrue(TEXT("Its error is reported, on the field's line"), Error != nullptr && Error->Range.StartLine == 2);
	TestFalse(TEXT("The host model does not read the broken text"), Document.IsTextReadByHostModel());
	TestEqual(TEXT("It keeps the last text that compiled"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("42")));

	Fixture.Type(TypedSnippet);
	Fixture.Pause();
	TestTrue(TEXT("Fixed, the text is read by the host model again"), Document.IsTextReadByHostModel());
	TestNull(TEXT("With no error"), Fixture.Workspace->FindFirstError());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentHostEditTest, "System.VerseCodeModel.TextEditor.Document.HostModelEditIsFoldedIntoTheText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentHostEditTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FTestScope Scope(DocumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
	if (!Subject.IsValid())
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, DocumentSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	int32 TextChangedNum = 0;
	int32 TextUpdatedFromHostModelNum = 0;
	Document.OnTextChanged().AddLambda(
		[&TextChangedNum](const void* Source)
		{
			++TextChangedNum;
		});
	Document.OnTextUpdatedFromHostModel().AddLambda(
		[&TextUpdatedFromHostModelNum]()
		{
			++TextUpdatedFromHostModelNum;
		});

	// An edit in the host model while the document holds the file's own text: it becomes text.
	const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
	if (!TestTrue(TEXT("The field is edited in the host model"), WidthValue.IsValid() && WidthValue->SetValue(6)))
	{
		return false;
	}

	Fixture.Workspace->RequestFoldHostModelEdits(SubjectPath());
	TestFalse(TEXT("The edit is not folded from inside its own notification"), Document.HasUnsavedText());

	Fixture.Tick();
	TestTrue(TEXT("At the next tick the edit is in the text"), UE::VerseCodeModelTextEditor::Tests::StripWhitespace(Document.GetText()).Contains(TEXT("Width<public>:int=6")));
	TestTrue(TEXT("Which is unsaved"), Document.HasUnsavedText());
	TestTrue(TEXT("And read by the host model"), Document.IsTextReadByHostModel());
	TestEqual(TEXT("Views are told the host model updated the text"), TextUpdatedFromHostModelNum, 1);
	TestEqual(TEXT("And not that it was typed"), TextChangedNum, 0);

	// The host model's own text is not compiled, at once or after a pause.
	TestFalse(TEXT("No compile waits"), Fixture.Workspace->IsCompilePending());
	Fixture.Pause();
	TestFalse(TEXT("Nothing compiled after a pause"), Fixture.Workspace->GetLastCompileSucceeded().IsSet());
	TestFalse(TEXT("The host model adopted nothing"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));
	TestTrue(TEXT("The edit stays the host model's"), Subject->IsModified());
	TestEqual(TEXT("With the edited value"), ValueText(*Subject, TEXT("Width")), FString(TEXT("6")));

	// Typing, then another edit in the host model: both are in the text, in the order they were made.
	Fixture.Type(Document.GetText() + TEXT("\t    Typed<public>:int = 42\n"));
	TestFalse(TEXT("Typed text is not read by the host model before it compiles"), Document.IsTextReadByHostModel());
	TestEqual(TEXT("Views are told it was typed"), TextChangedNum, 1);
	TestTrue(TEXT("It waits to be compiled"), Fixture.Workspace->IsCompilePending());
	Fixture.Pause();
	if (!TestTrue(TEXT("The typed text compiled and was adopted"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath) && Document.IsTextReadByHostModel()))
	{
		return false;
	}

	TestFalse(TEXT("The earlier edit is the text's now: the class has nothing left to write"), Subject->IsModified());

	const TSharedPtr<FVerseCodeModelIntValue> TypedValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Typed")));
	if (!TestTrue(TEXT("The typed field is edited in the host model"), TypedValue.IsValid() && TypedValue->SetValue(43)))
	{
		return false;
	}

	Fixture.Workspace->RequestFoldHostModelEdits(SubjectPath());
	Fixture.Tick();
	const FString Stripped = UE::VerseCodeModelTextEditor::Tests::StripWhitespace(Document.GetText());
	TestTrue(TEXT("The text has the edit of the typed field"), Stripped.Contains(TEXT("Typed<public>:int=43")));
	TestTrue(TEXT("And keeps the earlier one"), Stripped.Contains(TEXT("Width<public>:int=6")));
	TestTrue(TEXT("The host model reads it"), Document.IsTextReadByHostModel());
	TestFalse(TEXT("No compile waits for it"), Fixture.Workspace->IsCompilePending());
	TestTrue(TEXT("The edit stays the host model's"), Subject->IsModified());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentHostModuleEditTest, "System.VerseCodeModel.TextEditor.Document.HostModelModuleEditIsFoldedIntoTheText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentHostModuleEditTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentTestsPrivate;
	using UE::VerseCodeModelTextEditor::Tests::StripWhitespace;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FString ModuleSnippet = TEXT(R"(
	document_module<public> := module:
	    document_limit<public>:int = 3
	    document_holder<public> := class<concrete>:
	        Width<public>:int = 5
)");
	const FTestScope Scope(ModuleSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TCHAR* HolderName = TEXT("document_module/document_holder");
	const UE::Core::FVersePath ModulePath = FTestScope::MakeTestVersePath(TEXT("document_module"));
	const UE::Core::FVersePath HolderPath = FTestScope::MakeTestVersePath(HolderName);

	FDocumentFixture Fixture(Scope, HolderName, ModuleSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	const TSharedPtr<FVerseCodeModelClass> Holder = Fixture.CodeModel.FindClass(HolderPath).Pin();
	const TSharedPtr<FVerseCodeModelField> Limit = Fixture.CodeModel.FindField(FTestScope::MakeTestVersePath(TEXT("document_module/document_limit"))).Pin();
	const TSharedPtr<FVerseCodeModelIntValue> LimitValue = Limit.IsValid() ? CastNode<FVerseCodeModelIntValue>(Limit->GetMutableValue().Pin()) : nullptr;
	if (!TestNotNull(TEXT("The class"), Holder.Get()) || !TestNotNull(TEXT("The module's constant"), LimitValue.Get()))
	{
		return false;
	}

	if (!TestTrue(TEXT("The module's constant is edited in the host model"), LimitValue->SetValue(4).bOk))
	{
		return false;
	}

	Fixture.Workspace->RequestFoldHostModelEdits(ModulePath);
	TestFalse(TEXT("The edit is not folded from inside its own notification"), Document.HasUnsavedText());

	Fixture.Tick();
	TestTrue(TEXT("At the next tick the module's edit is in the text"), StripWhitespace(Document.GetText()).Contains(TEXT("document_limit<public>:int=4")));
	TestTrue(TEXT("Which is unsaved"), Document.HasUnsavedText());
	TestTrue(TEXT("And read by the host model"), Document.IsTextReadByHostModel());
	TestFalse(TEXT("No compile waits for it"), Fixture.Workspace->IsCompilePending());

	// A class of the same text that has no edit of its own: its event leaves the module's edit in the text.
	TestFalse(TEXT("The class has no edit"), Holder->IsModified());
	Fixture.Workspace->RequestFoldHostModelEdits(HolderPath);
	Fixture.Tick();
	TestTrue(TEXT("An event of the unedited class keeps the module's edit in the text"), StripWhitespace(Document.GetText()).Contains(TEXT("document_limit<public>:int=4")));

	const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Holder->GetMutableField(TEXT("Width")));
	if (!TestTrue(TEXT("The class is edited in the host model"), WidthValue.IsValid() && WidthValue->SetValue(6)))
	{
		return false;
	}

	Fixture.Workspace->RequestFoldHostModelEdits(HolderPath);
	Fixture.Tick();
	const FString Stripped = StripWhitespace(Document.GetText());
	TestTrue(TEXT("The text has the class's edit"), Stripped.Contains(TEXT("Width<public>:int=6")));
	TestTrue(TEXT("And keeps the module's"), Stripped.Contains(TEXT("document_limit<public>:int=4")));
	TestTrue(TEXT("The host model reads it"), Document.IsTextReadByHostModel());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentOpenedAfterModuleEditTest, "System.VerseCodeModel.TextEditor.Document.OpenedAfterAModuleEditHasTheEdit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentOpenedAfterModuleEditTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentTestsPrivate;
	using UE::VerseCodeModelTextEditor::Tests::StripWhitespace;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FString ModuleSnippet = TEXT(R"(
	document_split<public> := module:
	    document_split_limit<public>:int = 20
)");
	const FTestScope Scope(DocumentSnippet, TArray<FString>{ ModuleSnippet });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	// The fixture's document is of the class's file: the module's file has none yet.
	FDocumentFixture Fixture(Scope, SubjectName, DocumentSnippet);

	const UE::Core::FVersePath ModulePath = FTestScope::MakeTestVersePath(TEXT("document_split"));
	const TSharedPtr<FVerseCodeModelField> Limit = Fixture.CodeModel.FindField(FTestScope::MakeTestVersePath(TEXT("document_split/document_split_limit"))).Pin();
	const TSharedPtr<FVerseCodeModelIntValue> LimitValue = Limit.IsValid() ? CastNode<FVerseCodeModelIntValue>(Limit->GetMutableValue().Pin()) : nullptr;
	if (!TestNotNull(TEXT("The module's constant"), LimitValue.Get()))
	{
		return false;
	}

	const FString ModuleFilePath = Limit->GetCodeModel()->Source().GetSourceFilePath(Limit->GetVersePath());
	if (!TestTrue(TEXT("The module's constant is in a file of its own"), !ModuleFilePath.IsEmpty() && ModuleFilePath != Fixture.FilePath))
	{
		return false;
	}

	if (!TestTrue(TEXT("The module's constant is edited in the host model"), LimitValue->SetValue(30).bOk))
	{
		return false;
	}

	Fixture.Workspace->RequestFoldHostModelEdits(ModulePath);
	Fixture.Tick();
	TestFalse(TEXT("The file has no document to take the edit"), Fixture.Workspace->FindDocument(ModuleFilePath).IsValid());

	const TSharedRef<FVerseSourceDocument> ModuleDocument = Fixture.Workspace->OpenDocument(ModuleFilePath, ModuleSnippet);
	TestFalse(TEXT("A document just opened holds the file's text"), ModuleDocument->HasUnsavedText());

	Fixture.Tick();
	TestTrue(TEXT("At the next tick it has the edit made before it was opened"), StripWhitespace(ModuleDocument->GetText()).Contains(TEXT("document_split_limit<public>:int=30")));
	TestTrue(TEXT("Which is unsaved"), ModuleDocument->HasUnsavedText());
	TestTrue(TEXT("And read by the host model"), ModuleDocument->IsTextReadByHostModel());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentHostRemovalTest,"System.VerseCodeModel.TextEditor.Document.HostModelRemovalIsFoldedIntoTheText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentHostRemovalTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FString TwoClassSnippet = DocumentSnippet + TEXT("\n\tdocument_other<public> := class<concrete>:\n\t    Depth<public>:int = 1\n");
	const FTestScope Scope(TwoClassSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, TwoClassSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	// Typed text first, so that the class is taken out of a file the host model adopted.
	Fixture.Type(TwoClassSnippet.Replace(TEXT("Width<public>:int = 5"), TEXT("Width<public>:int = 7")));
	Fixture.Pause();
	if (!TestTrue(TEXT("The typed text compiled and was adopted"), Document.IsTextReadByHostModel()))
	{
		return false;
	}

	const UE::Core::FVersePath OtherPath = FTestScope::MakeTestVersePath(TEXT("document_other"));
	if (!TestTrue(TEXT("The class is taken out in the host model"), Fixture.CodeModel.RemoveClass(OtherPath).bOk))
	{
		return false;
	}

	Fixture.Workspace->RequestFoldHostModelEdits(OtherPath);
	Fixture.Tick();
	TestFalse(TEXT("The text no longer declares the class"), Document.GetText().Contains(TEXT("document_other")));
	TestTrue(TEXT("And keeps what was typed"), UE::VerseCodeModelTextEditor::Tests::StripWhitespace(Document.GetText()).Contains(TEXT("Width<public>:int=7")));
	TestTrue(TEXT("The host model reads it"), Document.IsTextReadByHostModel());
	TestFalse(TEXT("Where the class stays gone"), Fixture.CodeModel.FindClass(OtherPath).IsValid());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentSaveTest, "System.VerseCodeModel.TextEditor.Document.SaveThenBuild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentSaveTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FTestScope Scope(DocumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, DocumentSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	Fixture.Type(TypedSnippet);
	Fixture.Pause();
	if (!TestTrue(TEXT("The typed text compiled and was adopted"), Document.IsTextReadByHostModel()))
	{
		return false;
	}

	if (!TestTrue(TEXT("The document saves"), Document.Save()))
	{
		return false;
	}

	TestFalse(TEXT("Saved text is not unsaved"), Document.HasUnsavedText());
	TestTrue(TEXT("The host model keeps reading it until its build"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath) && Document.IsTextReadByHostModel());

	// The build of what was saved: the program has the text now.
	if (!TestTrue(TEXT("The saved text builds"), Scope.RecompileWithTexts(Document.GetText())))
	{
		return false;
	}

	TestFalse(TEXT("The build ends the adoption"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));
	TestTrue(TEXT("The host model reads the file, which is the text"), Document.IsTextReadByHostModel());
	Fixture.Pause();
	TestFalse(TEXT("Nothing is compiled for text the build has"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));

	const TSharedPtr<FVerseCodeModelClass> Rebuilt = Fixture.CodeModel.FindClass(SubjectPath()).Pin();
	TestTrue(TEXT("The typed field is read from the program"), Rebuilt.IsValid() && ValueText(*Rebuilt, TEXT("Typed")) == TEXT("42"));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentHostSaveTest, "System.VerseCodeModel.TextEditor.Document.HostModelSaveGoesThroughTheDocument", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentHostSaveTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FTestScope Scope(DocumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
	if (!Subject.IsValid())
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, DocumentSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	Fixture.Type(TypedSnippet);
	Fixture.Pause();
	if (!TestTrue(TEXT("The typed text compiled and was adopted"), Document.IsTextReadByHostModel()))
	{
		return false;
	}

	// An edit in the host model saved at once, before any tick folds it into the text.
	const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
	TestTrue(TEXT("The field is edited in the host model"), WidthValue.IsValid() && WidthValue->SetValue(6));
	if (!TestTrue(TEXT("The host model saves the class through the document"), Fixture.CodeModel.Save(SubjectPath())))
	{
		return false;
	}

	const FString Stripped = UE::VerseCodeModelTextEditor::Tests::StripWhitespace(Document.GetText());
	TestTrue(TEXT("The text has what was typed"), Stripped.Contains(TEXT("Typed<public>:int=42")));
	TestTrue(TEXT("And the host model's edit"), Stripped.Contains(TEXT("Width<public>:int=6")));
	TestFalse(TEXT("It was saved"), Document.HasUnsavedText());

	Fixture.Tick();
	TestTrue(TEXT("At the next tick the host model reads the saved text"), Document.IsTextReadByHostModel());
	TestFalse(TEXT("With nothing left to write"), Subject->IsModified());

	if (!TestTrue(TEXT("The saved text builds"), Scope.RecompileWithTexts(Document.GetText())))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Rebuilt = Fixture.CodeModel.FindClass(SubjectPath()).Pin();
	if (TestTrue(TEXT("The class is read from the build"), Rebuilt.IsValid()))
	{
		TestEqual(TEXT("With the typed field"), ValueText(*Rebuilt, TEXT("Typed")), FString(TEXT("42")));
		TestEqual(TEXT("And the edit"), ValueText(*Rebuilt, TEXT("Width")), FString(TEXT("6")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentBuildTest, "System.VerseCodeModel.TextEditor.Document.BuildCompilesUnsavedTextAgain", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentBuildTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FTestScope Scope(DocumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, DocumentSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	Fixture.Type(TypedSnippet);
	Fixture.Pause();
	if (!TestTrue(TEXT("The typed text compiled and was adopted"), Document.IsTextReadByHostModel()))
	{
		return false;
	}

	// A build of the file on disk, which does not have the text.
	if (!TestTrue(TEXT("The file on disk builds"), Scope.Recompile()))
	{
		return false;
	}

	TestFalse(TEXT("The build ends the adoption"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));
	TestTrue(TEXT("The text is still unsaved"), Document.HasUnsavedText() && Document.GetText() == FVerseSourceDocument::NormalizeText(TypedSnippet));
	TestFalse(TEXT("And no longer read by the host model"), Document.IsTextReadByHostModel());
	TestTrue(TEXT("It waits to be compiled against the new program"), Fixture.Workspace->IsCompilePending());

	Fixture.Pause();
	TestTrue(TEXT("After a pause the host model reads it again"), Document.IsTextReadByHostModel());
	const TSharedPtr<FVerseCodeModelClass> Subject = Fixture.CodeModel.FindClass(SubjectPath()).Pin();
	TestTrue(TEXT("With the typed field"), Subject.IsValid() && ValueText(*Subject, TEXT("Typed")) == TEXT("42"));

	// Discarding the host model's edits puts its classes back as built; the text is not an edit of the model's.
	TestTrue(TEXT("The host model's edits are discarded"), Fixture.CodeModel.DiscardEdits().bOk);
	TestTrue(TEXT("The document has the file adopted again"), Document.IsTextReadByHostModel());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentFileWrittenTest, "System.VerseCodeModel.TextEditor.Document.FileWrittenElsewhere", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentFileWrittenTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FTestScope Scope(DocumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, DocumentSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	int32 TextChangedNum = 0;
	Document.OnTextChanged().AddLambda(
		[&TextChangedNum](const void* Source)
		{
			++TextChangedNum;
		});

	// A document without unsaved text follows the file.
	Document.SetSavedText(TypedSnippet, Fixture.NowSeconds);
	TestEqual(TEXT("The text is the file's new text"), Document.GetText(), FVerseSourceDocument::NormalizeText(TypedSnippet));
	TestFalse(TEXT("Which is not unsaved"), Document.HasUnsavedText());
	TestEqual(TEXT("Views are told"), TextChangedNum, 1);

	// One with unsaved text keeps it.
	const FString Typed = TypedSnippet.Replace(TEXT("42"), TEXT("43"));
	Fixture.Type(Typed);
	AddExpectedError(TEXT("holds unsaved text"), EAutomationExpectedErrorFlags::Contains, 1);
	Document.SetSavedText(DocumentSnippet, Fixture.NowSeconds);
	TestEqual(TEXT("The unsaved text is kept"), Document.GetText(), FVerseSourceDocument::NormalizeText(Typed));
	TestTrue(TEXT("Typed over the new file"), Document.HasUnsavedText() && Document.GetSavedText() == FVerseSourceDocument::NormalizeText(DocumentSnippet));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentOffTest, "System.VerseCodeModel.TextEditor.Document.NothingCompilesWhileOff", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentOffTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ false);

	const FTestScope Scope(DocumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
	if (!Subject.IsValid())
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, DocumentSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	Fixture.Type(TypedSnippet);
	Fixture.Pause();
	TestTrue(TEXT("The text is kept, unsaved"), Document.HasUnsavedText());
	TestFalse(TEXT("Nothing compiled"), Fixture.Workspace->IsLatestTextCompiled() || Fixture.Workspace->GetLastCompileSucceeded().IsSet());
	TestFalse(TEXT("The host model adopted nothing"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));
	TestFalse(TEXT("And does not read the text"), Document.IsTextReadByHostModel());
	TestFalse(TEXT("The class is as the file has it"), Subject->GetField(TEXT("Typed")).IsValid());

	// Nor is an edit of the host model written into the text: nothing would compile it back.
	Fixture.Type(DocumentSnippet);
	const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
	TestTrue(TEXT("The field is edited in the host model"), WidthValue.IsValid() && WidthValue->SetValue(6));
	Fixture.Workspace->RequestFoldHostModelEdits(SubjectPath());
	Fixture.Tick();
	TestFalse(TEXT("The text is left alone"), Document.HasUnsavedText());
	TestTrue(TEXT("The edit stays the host model's"), Subject->IsModified());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentTogetherTest, "System.VerseCodeModel.TextEditor.Document.DocumentsCompileTogether", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentTogetherTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FString UserSnippet = TEXT(R"(
	document_user<public> := class<concrete>(document_subject):
	    Extra<public>:int = 1
)");

	const FTestScope Scope(DocumentSnippet, TArray<FString>{ UserSnippet });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, DocumentSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	const UE::Core::FVersePath UserPath = FTestScope::MakeTestVersePath(TEXT("document_user"));
	const FString UserFilePath = Fixture.CodeModel.Source().GetClassSourceFilePath(UserPath);
	if (!TestTrue(TEXT("The two classes are in two files"), !UserFilePath.IsEmpty() && UserFilePath != Fixture.FilePath))
	{
		return false;
	}

	const TSharedRef<FVerseSourceDocument> UserDocument = Fixture.Workspace->OpenDocument(UserFilePath, UserSnippet);
	TestTrue(TEXT("A file is opened once"), Fixture.Workspace->OpenDocument(UserFilePath, UserSnippet) == UserDocument);

	// A class typed in one file, used by text typed in the other: neither compiles against the other's file on disk.
	Fixture.Type(DocumentSnippet + TEXT("\n\tdocument_typed<public> := class<concrete>:\n\t    Depth<public>:int = 3\n"));
	UserDocument->SetText(UserSnippet + TEXT("\n\tdocument_typed_user<public> := class<concrete>(document_typed):\n\t    More<public>:int = 4\n"), Fixture.NowSeconds);
	Fixture.Pause();

	TestTrue(TEXT("The two texts compile, in one program"), Fixture.Workspace->IsLatestTextCompiled());
	TestTrue(TEXT("The host model reads the first"), Document.IsTextReadByHostModel());
	TestTrue(TEXT("And the second"), UserDocument->IsTextReadByHostModel());
	TestTrue(TEXT("The class typed in the first file is in the host model"), Fixture.CodeModel.FindClass(FTestScope::MakeTestVersePath(TEXT("document_typed"))).IsValid());
	const TSharedPtr<FVerseCodeModelClass> TypedUser = Fixture.CodeModel.FindClass(FTestScope::MakeTestVersePath(TEXT("document_typed_user"))).Pin();
	TestTrue(TEXT("With the class of the second file that inherits from it"), TypedUser.IsValid() && TypedUser->GetField(TEXT("More")).IsValid());

	// An error in one file fails the program: the other's new text is not adopted either.
	UserDocument->SetText(UserDocument->GetText().Replace(TEXT("More<public>:int = 4"), TEXT("More<public>:int = \"four\"")), Fixture.NowSeconds);
	Fixture.Type(Document.GetText().Replace(TEXT("Depth<public>:int = 3"), TEXT("Depth<public>:int = 5")));
	Fixture.Pause();

	TestFalse(TEXT("The program does not compile"), Fixture.Workspace->IsLatestTextCompiled());
	const FVerseCodeModelDiagnostic* Error = Fixture.Workspace->FindFirstError();
	TestTrue(TEXT("Its error names the file it is in"), Error != nullptr && FPaths::IsSamePath(FPaths::ConvertRelativePathToFull(Error->Path), FPaths::ConvertRelativePathToFull(UserFilePath)));
	TestFalse(TEXT("The host model reads neither the broken text"), UserDocument->IsTextReadByHostModel());
	TestFalse(TEXT("Nor the other file's new text"), Document.IsTextReadByHostModel());

	// Fixed: both are adopted.
	UserDocument->SetText(UserDocument->GetText().Replace(TEXT("More<public>:int = \"four\""), TEXT("More<public>:int = 6")), Fixture.NowSeconds);
	Fixture.Pause();
	TestTrue(TEXT("Fixed, the host model reads the first file"), Document.IsTextReadByHostModel());
	TestTrue(TEXT("And the second"), UserDocument->IsTextReadByHostModel());
	const TSharedPtr<FVerseCodeModelClass> Typed = Fixture.CodeModel.FindClass(FTestScope::MakeTestVersePath(TEXT("document_typed"))).Pin();
	TestTrue(TEXT("With the first file's new text"), Typed.IsValid() && ValueText(*Typed, TEXT("Depth")) == TEXT("5"));

	// One file back to what is on disk: the other is compiled against the file again.
	UserDocument->SetText(UserSnippet, Fixture.NowSeconds);
	TestFalse(TEXT("A text typed back to its file is no longer adopted"), Fixture.CodeModel.Source().IsFileAdopted(UserFilePath));
	Fixture.Pause();
	TestTrue(TEXT("The other document's text still compiles, and is read"), Document.IsTextReadByHostModel());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentHostFileWrittenTest, "System.VerseCodeModel.TextEditor.Document.FileWrittenFromTheHostModel", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentHostFileWrittenTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FTestScope Scope(DocumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
	if (!Subject.IsValid())
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, DocumentSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
	if (!TestTrue(TEXT("The field is edited in the host model"), WidthValue.IsValid() && WidthValue->SetValue(6)))
	{
		return false;
	}

	Fixture.Workspace->RequestFoldHostModelEdits(SubjectPath());
	Fixture.Tick();
	const FString TextWithEdit = Document.GetText();
	if (!TestTrue(TEXT("The edit is in the text, which is unsaved"), Document.HasUnsavedText() && UE::VerseCodeModelTextEditor::Tests::StripWhitespace(TextWithEdit).Contains(TEXT("Width<public>:int=6"))))
	{
		return false;
	}

	// The host model saves its class by itself, the file not being adopted, and the document is told what the file holds.
	Document.SetSavedText(TextWithEdit, Fixture.NowSeconds);
	TestEqual(TEXT("The text is the one the host model wrote"), Document.GetText(), TextWithEdit);
	TestFalse(TEXT("Which is the file's now"), Document.HasUnsavedText());
	TestTrue(TEXT("And still read by the host model"), Document.IsTextReadByHostModel());
	TestTrue(TEXT("Whose edit stays its own"), Subject->IsModified());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentHostDiscardTest, "System.VerseCodeModel.TextEditor.Document.DiscardedHostModelEditsLeaveTheText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentHostDiscardTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	/**
	 * Edits a field in the host model, over the file's text or over typed text the host model adopted, has the host
	 * model discard its edits, and tells the workspace as whoever asked for the discard does.
	 */
	const auto DiscardAfterEdit = [this](bool bOverAdoptedText)
	{
		const FTestScope Scope(DocumentSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return;
		}

		const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
		if (!Subject.IsValid())
		{
			return;
		}

		FDocumentFixture Fixture(Scope, SubjectName, DocumentSnippet);
		FVerseSourceDocument& Document = Fixture.Document.Get();

		if (bOverAdoptedText)
		{
			Fixture.Type(TypedSnippet);
			Fixture.Pause();
			if (!TestTrue(TEXT("The typed text compiled and was adopted"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath) && Document.IsTextReadByHostModel()))
			{
				return;
			}
		}

		const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
		TestTrue(TEXT("The field is edited in the host model"), WidthValue.IsValid() && WidthValue->SetValue(6));
		Fixture.Workspace->RequestFoldHostModelEdits(SubjectPath());
		Fixture.Tick();
		if (!TestTrue(TEXT("The edit is in the text"), UE::VerseCodeModelTextEditor::Tests::StripWhitespace(Document.GetText()).Contains(TEXT("Width<public>:int=6"))))
		{
			return;
		}

		TestTrue(TEXT("The host model's edits are discarded"), Fixture.CodeModel.DiscardEdits().bOk);
		Fixture.Workspace->HandleHostModelEditsDiscarded(Fixture.NowSeconds);
		Fixture.Pause();

		const FString& TextLeft = bOverAdoptedText ? TypedSnippet : DocumentSnippet;
		TestEqual(TEXT("The text is the file's, or the typed text, without the edit"), Document.GetText(), FVerseSourceDocument::NormalizeText(TextLeft));
		TestEqual(TEXT("Typed text is still unsaved"), Document.HasUnsavedText(), bOverAdoptedText);
		TestEqual(TEXT("And adopted again"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath), bOverAdoptedText);
		TestTrue(TEXT("The host model reads the text"), Document.IsTextReadByHostModel());

		const TSharedPtr<FVerseCodeModelClass> Left = Fixture.CodeModel.FindClass(SubjectPath()).Pin();
		if (TestTrue(TEXT("The class is still there"), Left.IsValid()))
		{
			TestEqual(TEXT("Without the edit"), ValueText(*Left, TEXT("Width")), FString(TEXT("5")));
			TestEqual(TEXT("And with the typed field when there was one"), Left->GetField(TEXT("Typed")).IsValid(), bOverAdoptedText);
		}
	};

	DiscardAfterEdit(/*bOverAdoptedText*/ false);
	DiscardAfterEdit(/*bOverAdoptedText*/ true);

	return true;
}

#endif // WITH_AUTOMATION_TESTS
