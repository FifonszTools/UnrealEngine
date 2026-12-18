// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Documents/VerseSourceDocument.h"
#include "Documents/VerseSourceWorkspace.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Internationalization/Text.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/SharedPointer.h"
#include "Tests/VerseSourceDocumentTestUtils.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"
#include "VerseEditScope.h"

namespace VerseSourceAdoptionUndoTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;
using FDocumentFixture = UE::VerseCodeModelTextEditor::Tests::FDocumentFixture;
using FScopedCompileAsYouType = UE::VerseCodeModelTextEditor::Tests::FScopedCompileAsYouType;

const FString AdoptionSnippet = TEXT(R"(
	adoption_subject<public> := class<concrete>:
	    Width<public>:int = 5
)");

const FString AdoptionTypedSnippet = TEXT(R"(
	adoption_subject<public> := class<concrete>:
	    Width<public>:int = 5
	    Typed<public>:int = 42
)");

const TCHAR* SubjectName = TEXT("adoption_subject");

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

/** Empties the editor's undo buffer, so that a test only ever undoes its own transactions and leaves none behind. */
void ResetUndoBuffer()
{
	GEditor->ResetTransaction(FText::FromString(TEXT("Verse source adoption test")));
}

/** Transactions over the fixture's host model, given to its workspace as the editor's subsystem gives it the editor's. */
TSharedRef<FVerseCodeModelTransactionContext> RecordAdoptions(FDocumentFixture& Fixture)
{
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = FVerseCodeModelTransactionContext::Create(Fixture.CodeModel, *UVerseCodeModelTransactionSubsystem::Get());
	Fixture.Workspace->SetHostTransactions(Transactions);
	return Transactions;
}

} // namespace VerseSourceAdoptionUndoTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceAdoptionUndoTest, "System.VerseCodeModel.TextEditor.Adoption.UndoPutsTheClassBack", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceAdoptionUndoTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceAdoptionUndoTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	ResetUndoBuffer();
	const FTestScope Scope(AdoptionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
	if (!Subject.IsValid())
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, AdoptionSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = RecordAdoptions(Fixture);

	Fixture.Type(AdoptionTypedSnippet);
	Fixture.Pause();
	if (!TestTrue(TEXT("The typed text compiled and was adopted"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath) && Document.IsTextReadByHostModel()))
	{
		ResetUndoBuffer();
		return false;
	}

	TestEqual(TEXT("The host model has the typed field"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("42")));
	TestEqual(TEXT("The adoption is one undo entry"), GEditor->Trans->GetQueueLength(), 1);

	TestTrue(TEXT("Undoes the adoption"), GEditor->UndoTransaction());
	TestFalse(TEXT("The class no longer has the typed field"), Subject->GetField(TEXT("Typed")).IsValid());
	TestEqual(TEXT("And keeps the field it had"), ValueText(*Subject, TEXT("Width")), FString(TEXT("5")));

	// The text goes back with the classes, and nothing is compiled for it.
	TestEqual(TEXT("The text is the one typed over"), Document.GetText(), FVerseSourceDocument::NormalizeText(AdoptionSnippet));
	TestFalse(TEXT("Which is the file's"), Document.HasUnsavedText());
	TestFalse(TEXT("The file is no longer adopted"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));
	TestTrue(TEXT("The host model reads the text"), Document.IsTextReadByHostModel());
	Fixture.Pause();
	TestFalse(TEXT("Nothing is compiled or adopted after a pause"), Fixture.Workspace->IsCompilePending() || Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));
	TestFalse(TEXT("The class is as the file has it"), Subject->IsModified());

	TestTrue(TEXT("Redoes the adoption"), GEditor->RedoTransaction());
	TestEqual(TEXT("The class has the typed field again"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("42")));
	TestEqual(TEXT("The text is the typed one again"), Document.GetText(), FVerseSourceDocument::NormalizeText(AdoptionTypedSnippet));
	TestTrue(TEXT("The file is adopted again, and its text read"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath) && Document.IsTextReadByHostModel());
	TestFalse(TEXT("No compile waits after the redo"), Fixture.Workspace->IsCompilePending());

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceAdoptionUndoTypedSinceTest, "System.VerseCodeModel.TextEditor.Adoption.TextTypedSinceIsExchanged", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceAdoptionUndoTypedSinceTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceAdoptionUndoTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	ResetUndoBuffer();
	const FTestScope Scope(AdoptionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
	if (!Subject.IsValid())
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, AdoptionSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = RecordAdoptions(Fixture);

	Fixture.Type(AdoptionTypedSnippet);
	Fixture.Pause();
	if (!TestTrue(TEXT("The typed text compiled and was adopted"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath) && Document.IsTextReadByHostModel()))
	{
		ResetUndoBuffer();
		return false;
	}

	// Typed on, and undone before the pause is over: the undo takes that text with the adoption, and the redo gives both back.
	const FString TypedOn = FVerseSourceDocument::NormalizeText(AdoptionTypedSnippet.Replace(TEXT("42"), TEXT("43")));
	Fixture.Type(TypedOn);
	TestTrue(TEXT("Undoes the adoption under the text typed since"), GEditor->UndoTransaction());
	TestEqual(TEXT("The text is the file's"), Document.GetText(), FVerseSourceDocument::NormalizeText(AdoptionSnippet));
	TestFalse(TEXT("The class has no typed field"), Subject->GetField(TEXT("Typed")).IsValid());
	TestTrue(TEXT("The host model reads the text, with the file no longer adopted"), Document.IsTextReadByHostModel() && !Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));
	Fixture.Pause();
	TestFalse(TEXT("The compile that waited for the typed text is gone with it"), Fixture.Workspace->IsCompilePending() || Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));

	TestTrue(TEXT("Redoes the adoption"), GEditor->RedoTransaction());
	TestEqual(TEXT("The text is the one typed since"), Document.GetText(), TypedOn);
	TestEqual(TEXT("The class is as the adopted text had it"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("42")));
	TestTrue(TEXT("The text typed since waits to be compiled"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath) && !Document.IsTextReadByHostModel() && Fixture.Workspace->IsCompilePending());
	Fixture.Pause();
	TestTrue(TEXT("After a pause it is adopted"), Document.IsTextReadByHostModel());
	TestEqual(TEXT("With its value"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("43")));

	// Typed over an undone adoption, then redone: the classes and the text are redone together, and the undo gives the typed text back.
	ResetUndoBuffer();
	const FString TypedOver = FVerseSourceDocument::NormalizeText(AdoptionTypedSnippet.Replace(TEXT("42"), TEXT("44")));
	Fixture.Type(AdoptionTypedSnippet);
	Fixture.Pause();
	TestTrue(TEXT("Undoes a new adoption"), GEditor->UndoTransaction());
	Fixture.Type(TypedOver);
	TestTrue(TEXT("Redoes it over the text typed since"), GEditor->RedoTransaction());
	TestEqual(TEXT("The text is the adopted one"), Document.GetText(), FVerseSourceDocument::NormalizeText(AdoptionTypedSnippet));
	TestEqual(TEXT("And the class is as it has it"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("42")));
	TestTrue(TEXT("Which the host model reads"), Document.IsTextReadByHostModel());

	TestTrue(TEXT("Undoes it again"), GEditor->UndoTransaction());
	TestEqual(TEXT("The text typed over the undone adoption is back"), Document.GetText(), TypedOver);
	TestEqual(TEXT("And the class is as before the adoption"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("43")));
	TestFalse(TEXT("Typed text is not read by the host model before it compiles"), Document.IsTextReadByHostModel());

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceAdoptionUndoSecondRoundTest, "System.VerseCodeModel.TextEditor.Adoption.UndoOfASecondRoundOfTyping", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceAdoptionUndoSecondRoundTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceAdoptionUndoTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	ResetUndoBuffer();
	const FTestScope Scope(AdoptionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
	if (!Subject.IsValid())
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, AdoptionSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = RecordAdoptions(Fixture);

	const FString SecondTypedSnippet = AdoptionTypedSnippet + TEXT("\t    Second<public>:int = 7\n");
	Fixture.Type(AdoptionTypedSnippet);
	Fixture.Pause();
	Fixture.Type(SecondTypedSnippet);
	Fixture.Pause();
	if (!TestTrue(TEXT("Both typed texts compiled and were adopted"), Document.IsTextReadByHostModel() && ValueText(*Subject, TEXT("Second")) == TEXT("7")))
	{
		ResetUndoBuffer();
		return false;
	}

	TestEqual(TEXT("Each adoption is one undo entry"), GEditor->Trans->GetQueueLength(), 2);

	// The first typed text stays adopted, and what is compiled is the second: the first is compiled again, not adopted again.
	TestTrue(TEXT("Undoes the second adoption"), GEditor->UndoTransaction());
	TestFalse(TEXT("The class no longer has the second field"), Subject->GetField(TEXT("Second")).IsValid());
	TestEqual(TEXT("And keeps the first"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("42")));
	TestEqual(TEXT("The text is the first typed one"), Document.GetText(), FVerseSourceDocument::NormalizeText(AdoptionTypedSnippet));
	TestTrue(TEXT("The file is still adopted"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));
	TestTrue(TEXT("Its text waits to be compiled"), Fixture.Workspace->IsCompilePending());

	Fixture.Pause();
	TestTrue(TEXT("After a pause the host model reads the text"), Document.IsTextReadByHostModel());
	TestEqual(TEXT("That compile adopted nothing: the class is as the undo left it"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("42")));
	TestTrue(TEXT("And made no undo entry: the second adoption can still be redone"), GEditor->Trans->CanRedo());

	TestTrue(TEXT("Redoes the second adoption"), GEditor->RedoTransaction());
	TestEqual(TEXT("The class has the second field again"), ValueText(*Subject, TEXT("Second")), FString(TEXT("7")));
	TestEqual(TEXT("The text is the second typed one"), Document.GetText(), FVerseSourceDocument::NormalizeText(SecondTypedSnippet));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceAdoptionUndoKeepsEditsTest, "System.VerseCodeModel.TextEditor.Adoption.EarlierEditIsStillUndone", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceAdoptionUndoKeepsEditsTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceAdoptionUndoTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	ResetUndoBuffer();
	const FTestScope Scope(AdoptionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
	if (!Subject.IsValid())
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, AdoptionSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = RecordAdoptions(Fixture);

	// An edit of the host model, as a details panel makes it, then text typed over it.
	{
		FVerseEditScope Edit(Transactions, SubjectPath(), FText::FromString(TEXT("Set Width")));
		const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
		Edit.Check(WidthValue.IsValid() && WidthValue->SetValue(6), FText::FromString(TEXT("Width is not set")));
	}

	Fixture.Tick();
	if (!TestTrue(TEXT("The edit is in the text"), UE::VerseCodeModelTextEditor::Tests::StripWhitespace(Document.GetText()).Contains(TEXT("Width<public>:int=6"))))
	{
		ResetUndoBuffer();
		return false;
	}

	const FString TextWithEdit = Document.GetText();
	Fixture.Type(TextWithEdit + TEXT("\t    Typed<public>:int = 42\n"));
	Fixture.Pause();
	if (!TestTrue(TEXT("The typed text compiled and was adopted"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath) && Document.IsTextReadByHostModel()))
	{
		ResetUndoBuffer();
		return false;
	}

	TestEqual(TEXT("The host model has the typed field"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("42")));
	TestEqual(TEXT("The edit and the adoption are two undo entries"), GEditor->Trans->GetQueueLength(), 2);

	TestTrue(TEXT("Undoes the adoption"), GEditor->UndoTransaction());
	TestFalse(TEXT("The class no longer has the typed field"), Subject->GetField(TEXT("Typed")).IsValid());
	TestEqual(TEXT("And keeps the edit made before the typing"), ValueText(*Subject, TEXT("Width")), FString(TEXT("6")));
	TestEqual(TEXT("The text is the one typed over, which holds the edit"), Document.GetText(), TextWithEdit);
	TestTrue(TEXT("The host model reads it, with the file no longer adopted"), Document.IsTextReadByHostModel() && !Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));
	Fixture.Pause();
	TestFalse(TEXT("Nothing is compiled or adopted after a pause"), Fixture.Workspace->IsCompilePending() || Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));

	TestTrue(TEXT("Undoes the edit made before the typing"), GEditor->UndoTransaction());
	TestEqual(TEXT("The field is as the file has it"), ValueText(*Subject, TEXT("Width")), FString(TEXT("5")));

	TestTrue(TEXT("Redoes the edit"), GEditor->RedoTransaction());
	TestEqual(TEXT("The field is edited again"), ValueText(*Subject, TEXT("Width")), FString(TEXT("6")));
	TestTrue(TEXT("Redoes the adoption"), GEditor->RedoTransaction());
	TestEqual(TEXT("The class has the typed field again"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("42")));
	TestEqual(TEXT("And the edit"), ValueText(*Subject, TEXT("Width")), FString(TEXT("6")));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceAdoptionUndoClassesTest, "System.VerseCodeModel.TextEditor.Adoption.UndoPutsBackATypedAwayClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceAdoptionUndoClassesTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceAdoptionUndoTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	ResetUndoBuffer();
	const FString TwoClassSnippet = AdoptionSnippet + TEXT("\n\tadoption_other<public> := class<concrete>:\n\t    Depth<public>:int = 1\n");
	const FTestScope Scope(TwoClassSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, TwoClassSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = RecordAdoptions(Fixture);

	const UE::Core::FVersePath OtherPath = FTestScope::MakeTestVersePath(TEXT("adoption_other"));
	const UE::Core::FVersePath NewPath = FTestScope::MakeTestVersePath(TEXT("adoption_new"));
	if (!TestTrue(TEXT("The host model has the second class"), Fixture.CodeModel.FindClass(OtherPath).IsValid()))
	{
		return false;
	}

	// Typed text that takes one class out and declares another.
	Fixture.Type(AdoptionSnippet + TEXT("\n\tadoption_new<public> := class<concrete>:\n\t    Height<public>:int = 2\n"));
	Fixture.Pause();
	if (!TestTrue(TEXT("The typed text compiled and was adopted"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath) && Document.IsTextReadByHostModel()))
	{
		ResetUndoBuffer();
		return false;
	}

	TestFalse(TEXT("The class typed away is gone"), Fixture.CodeModel.FindClass(OtherPath).IsValid());
	TestTrue(TEXT("The class typed in is there"), Fixture.CodeModel.FindClass(NewPath).IsValid());

	TestTrue(TEXT("Undoes the adoption"), GEditor->UndoTransaction());
	const TSharedPtr<FVerseCodeModelClass> Other = Fixture.CodeModel.FindClass(OtherPath).Pin();
	if (TestTrue(TEXT("The class typed away is back"), Other.IsValid()))
	{
		TestEqual(TEXT("With its field"), ValueText(*Other, TEXT("Depth")), FString(TEXT("1")));
	}
	TestFalse(TEXT("The class typed in is gone"), Fixture.CodeModel.FindClass(NewPath).IsValid());
	TestEqual(TEXT("The text declares the classes it did"), Document.GetText(), FVerseSourceDocument::NormalizeText(TwoClassSnippet));
	TestFalse(TEXT("The file is no longer adopted"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));

	TestTrue(TEXT("Redoes the adoption"), GEditor->RedoTransaction());
	TestFalse(TEXT("The class typed away is gone again"), Fixture.CodeModel.FindClass(OtherPath).IsValid());
	const TSharedPtr<FVerseCodeModelClass> New = Fixture.CodeModel.FindClass(NewPath).Pin();
	if (TestTrue(TEXT("The class typed in is there again"), New.IsValid()))
	{
		TestEqual(TEXT("With its field"), ValueText(*New, TEXT("Height")), FString(TEXT("2")));
	}

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceAdoptionUndoLeavesFileWritableTest, "System.VerseCodeModel.TextEditor.Adoption.FileIsWrittenAfterUndoOfATypedClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceAdoptionUndoLeavesFileWritableTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceAdoptionUndoTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FString NewClassText = TEXT("\n\tadoption_new<public> := class<concrete>:\n\t    Height<public>:int = 2\n");

	/**
	 * Types a class into the file, over the file's text or over a first typed text the host model adopted, undoes that,
	 * then edits another class of the file in the host model: the class the undone text had declared is in no source any
	 * more, and the file is written without it.
	 */
	const auto EditAfterUndo = [this, &NewClassText](bool bOverAdoptedText)
	{
		ResetUndoBuffer();
		const FTestScope Scope(AdoptionSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return;
		}

		const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
		if (!Subject.IsValid())
		{
			return;
		}

		FDocumentFixture Fixture(Scope, SubjectName, AdoptionSnippet);
		FVerseSourceDocument& Document = Fixture.Document.Get();
		const TSharedRef<FVerseCodeModelTransactionContext> Transactions = RecordAdoptions(Fixture);

		const FString TextTypedOver = bOverAdoptedText ? AdoptionTypedSnippet : AdoptionSnippet;
		if (bOverAdoptedText)
		{
			Fixture.Type(AdoptionTypedSnippet);
			Fixture.Pause();
		}

		Fixture.Type(TextTypedOver + NewClassText);
		Fixture.Pause();
		const UE::Core::FVersePath NewPath = FTestScope::MakeTestVersePath(TEXT("adoption_new"));
		if (!TestTrue(TEXT("The typed class compiled and was adopted"), Document.IsTextReadByHostModel() && Fixture.CodeModel.FindClass(NewPath).IsValid()))
		{
			return;
		}

		TestTrue(TEXT("Undoes the adoption of the typed class"), GEditor->UndoTransaction());
		Fixture.Pause();
		TestEqual(TEXT("The file is adopted only when it was before"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath), bOverAdoptedText);
		if (!TestTrue(TEXT("The host model reads the text put back"), Document.IsTextReadByHostModel() && !Fixture.CodeModel.FindClass(NewPath).IsValid()))
		{
			return;
		}

		{
			FVerseEditScope Edit(Transactions, SubjectPath(), FText::FromString(TEXT("Set Width")));
			const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
			Edit.Check(WidthValue.IsValid() && WidthValue->SetValue(6), FText::FromString(TEXT("Width is not set")));
		}

		Fixture.Tick();
		const FString Stripped = UE::VerseCodeModelTextEditor::Tests::StripWhitespace(Document.GetText());
		TestTrue(TEXT("At the next tick the edit is in the text"), Stripped.Contains(TEXT("Width<public>:int=6")));
		TestEqual(TEXT("Which keeps the first typed text when there was one"), Stripped.Contains(TEXT("Typed<public>:int=42")), bOverAdoptedText);
		TestFalse(TEXT("And does not declare the class the undone text had"), Stripped.Contains(TEXT("adoption_new")));
	};

	EditAfterUndo(/*bOverAdoptedText*/ false);
	EditAfterUndo(/*bOverAdoptedText*/ true);

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceAdoptionNotRecordedTest, "System.VerseCodeModel.TextEditor.Adoption.NotRecordedWithoutTransactions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceAdoptionNotRecordedTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceAdoptionUndoTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	ResetUndoBuffer();
	const FTestScope Scope(AdoptionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, AdoptionSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();

	Fixture.Type(AdoptionTypedSnippet);
	Fixture.Pause();
	TestTrue(TEXT("The typed text compiled and was adopted"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath) && Document.IsTextReadByHostModel());
	TestFalse(TEXT("A workspace given no transactions records nothing"), GEditor->Trans->CanUndo());

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceAdoptionUndoneEditTextTest, "System.VerseCodeModel.TextEditor.Adoption.UndoneHostModelEditLeavesTheText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceAdoptionUndoneEditTextTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceAdoptionUndoTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	/**
	 * Edits a field in the host model in a transaction, over the file's text or over typed text the host model adopted,
	 * then undoes and redoes the edit: the text follows the host model each time, with no compile.
	 */
	const auto UndoEdit = [this](bool bOverAdoptedText)
	{
		ResetUndoBuffer();
		const FTestScope Scope(AdoptionSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return;
		}

		const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
		if (!Subject.IsValid())
		{
			return;
		}

		FDocumentFixture Fixture(Scope, SubjectName, AdoptionSnippet);
		FVerseSourceDocument& Document = Fixture.Document.Get();
		const TSharedRef<FVerseCodeModelTransactionContext> Transactions = RecordAdoptions(Fixture);

		if (bOverAdoptedText)
		{
			Fixture.Type(AdoptionTypedSnippet);
			Fixture.Pause();
		}

		const FString TextRead = Document.GetText();
		{
			FVerseEditScope Edit(Transactions, SubjectPath(), FText::FromString(TEXT("Set Width")));
			const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
			Edit.Check(WidthValue.IsValid() && WidthValue->SetValue(6), FText::FromString(TEXT("Width is not set")));
		}

		Fixture.Tick();
		if (!TestTrue(TEXT("The edit is in the text"), UE::VerseCodeModelTextEditor::Tests::StripWhitespace(Document.GetText()).Contains(TEXT("Width<public>:int=6"))))
		{
			return;
		}

		TestTrue(TEXT("Undoes the edit"), GEditor->UndoTransaction());
		Fixture.Tick();
		TestEqual(TEXT("At the next tick the text is the one the host model read before the edit"), Document.GetText(), TextRead);
		TestEqual(TEXT("Which is unsaved only when it was typed"), Document.HasUnsavedText(), bOverAdoptedText);
		TestTrue(TEXT("The host model reads it"), Document.IsTextReadByHostModel());
		Fixture.Pause();
		TestFalse(TEXT("Nothing is compiled for it"), Fixture.Workspace->IsCompilePending());
		TestEqual(TEXT("The file is adopted only when it was"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath), bOverAdoptedText);
		TestEqual(TEXT("The field is as it was"), ValueText(*Subject, TEXT("Width")), FString(TEXT("5")));

		TestTrue(TEXT("Redoes the edit"), GEditor->RedoTransaction());
		Fixture.Tick();
		TestTrue(TEXT("At the next tick the edit is in the text again"), UE::VerseCodeModelTextEditor::Tests::StripWhitespace(Document.GetText()).Contains(TEXT("Width<public>:int=6")));
	};

	UndoEdit(/*bOverAdoptedText*/ false);
	UndoEdit(/*bOverAdoptedText*/ true);

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceAdoptionUndoOverEditTest, "System.VerseCodeModel.TextEditor.Adoption.UndoOverAHostModelEditOfAdoptedText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceAdoptionUndoOverEditTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceAdoptionUndoTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	ResetUndoBuffer();
	const FTestScope Scope(AdoptionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
	if (!Subject.IsValid())
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, AdoptionSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = RecordAdoptions(Fixture);

	// Typed text, an edit of the host model over it, then more typed text.
	Fixture.Type(AdoptionTypedSnippet);
	Fixture.Pause();
	{
		FVerseEditScope Edit(Transactions, SubjectPath(), FText::FromString(TEXT("Set Width")));
		const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
		Edit.Check(WidthValue.IsValid() && WidthValue->SetValue(6), FText::FromString(TEXT("Width is not set")));
	}

	Fixture.Tick();
	const FString TextWithEdit = Document.GetText();
	const FString StrippedWithEdit = UE::VerseCodeModelTextEditor::Tests::StripWhitespace(TextWithEdit);
	if (!TestTrue(TEXT("The edit is in the text, over the typed text"), StrippedWithEdit.Contains(TEXT("Width<public>:int=6")) && StrippedWithEdit.Contains(TEXT("Typed<public>:int=42"))))
	{
		ResetUndoBuffer();
		return false;
	}

	Fixture.Type(TextWithEdit + TEXT("\t    Second<public>:int = 7\n"));
	Fixture.Pause();
	if (!TestTrue(TEXT("The second typed text compiled and was adopted"), Document.IsTextReadByHostModel() && ValueText(*Subject, TEXT("Second")) == TEXT("7")))
	{
		ResetUndoBuffer();
		return false;
	}

	TestEqual(TEXT("The two adoptions and the edit are three undo entries"), GEditor->Trans->GetQueueLength(), 3);

	// The text put back is the host model's own over the first typed text: that typed text is compiled again, and nothing is adopted.
	TestTrue(TEXT("Undoes the second adoption"), GEditor->UndoTransaction());
	TestEqual(TEXT("The text is the one typed over, which holds the edit"), Document.GetText(), TextWithEdit);
	TestFalse(TEXT("The class no longer has the second field"), Subject->GetField(TEXT("Second")).IsValid());
	Fixture.Pause();
	TestTrue(TEXT("After a pause the host model reads the text"), Document.IsTextReadByHostModel());
	TestEqual(TEXT("Nothing was adopted: there is no new undo entry"), GEditor->Trans->GetQueueLength(), 3);
	TestTrue(TEXT("And the second adoption can still be redone"), GEditor->Trans->CanRedo());
	TestTrue(TEXT("The edit is still the host model's"), Subject->IsModified() && ValueText(*Subject, TEXT("Width")) == TEXT("6"));

	TestTrue(TEXT("Undoes the edit made before the second typing"), GEditor->UndoTransaction());
	TestEqual(TEXT("The field is as the first typed text has it"), ValueText(*Subject, TEXT("Width")), FString(TEXT("5")));
	Fixture.Tick();
	TestEqual(TEXT("At the next tick the text is the first typed one"), Document.GetText(), FVerseSourceDocument::NormalizeText(AdoptionTypedSnippet));

	TestTrue(TEXT("Redoes the edit"), GEditor->RedoTransaction());
	Fixture.Tick();
	TestTrue(TEXT("Redoes the second adoption"), GEditor->RedoTransaction());
	Fixture.Pause();
	TestTrue(TEXT("The host model reads the second typed text"), Document.IsTextReadByHostModel());
	TestEqual(TEXT("With its field"), ValueText(*Subject, TEXT("Second")), FString(TEXT("7")));
	TestEqual(TEXT("And the edit it was typed over"), ValueText(*Subject, TEXT("Width")), FString(TEXT("6")));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceAdoptionOtherFileTest, "System.VerseCodeModel.TextEditor.Adoption.TypingInAnotherFileLeavesHostModelEdits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceAdoptionOtherFileTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceAdoptionUndoTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FString UserSnippet = TEXT(R"(
	adoption_user<public> := class<concrete>(adoption_subject):
	    Extra<public>:int = 1
)");

	ResetUndoBuffer();
	const FTestScope Scope(AdoptionSnippet, TArray<FString>{ UserSnippet });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
	if (!Subject.IsValid())
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, AdoptionSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = RecordAdoptions(Fixture);

	const UE::Core::FVersePath UserPath = FTestScope::MakeTestVersePath(TEXT("adoption_user"));
	const FString UserFilePath = Fixture.CodeModel.Source().GetClassSourceFilePath(UserPath);
	if (!TestTrue(TEXT("The two classes are in two files"), !UserFilePath.IsEmpty() && UserFilePath != Fixture.FilePath))
	{
		return false;
	}

	const TSharedRef<FVerseSourceDocument> UserDocument = Fixture.Workspace->OpenDocument(UserFilePath, UserSnippet);

	// An edit of the host model in one file, then text typed in the other.
	{
		FVerseEditScope Edit(Transactions, SubjectPath(), FText::FromString(TEXT("Set Width")));
		const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
		Edit.Check(WidthValue.IsValid() && WidthValue->SetValue(6), FText::FromString(TEXT("Width is not set")));
	}

	Fixture.Tick();
	if (!TestTrue(TEXT("The edit is in the first file's text"), UE::VerseCodeModelTextEditor::Tests::StripWhitespace(Document.GetText()).Contains(TEXT("Width<public>:int=6"))))
	{
		ResetUndoBuffer();
		return false;
	}

	UserDocument->SetText(UserSnippet.Replace(TEXT("Extra<public>:int = 1"), TEXT("Extra<public>:int = 2")), Fixture.NowSeconds);
	Fixture.Pause();
	const TSharedPtr<FVerseCodeModelClass> User = Fixture.CodeModel.FindClass(UserPath).Pin();
	if (!TestTrue(TEXT("The typed file compiled and was adopted"), Fixture.CodeModel.Source().IsFileAdopted(UserFilePath) && UserDocument->IsTextReadByHostModel() && User.IsValid()))
	{
		ResetUndoBuffer();
		return false;
	}

	TestEqual(TEXT("With the typed value"), ValueText(*User, TEXT("Extra")), FString(TEXT("2")));
	TestFalse(TEXT("The file that holds the host model's edit is not adopted with it"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));
	TestTrue(TEXT("Its edit stays the host model's, and its text read"), Subject->IsModified() && Document.IsTextReadByHostModel());
	TestEqual(TEXT("The edit and the adoption are two undo entries"), GEditor->Trans->GetQueueLength(), 2);

	TestTrue(TEXT("Undoes the adoption"), GEditor->UndoTransaction());
	TestEqual(TEXT("The typed file's class is as its file has it"), ValueText(*User, TEXT("Extra")), FString(TEXT("1")));
	TestTrue(TEXT("Undoes the edit made before the typing"), GEditor->UndoTransaction());
	TestEqual(TEXT("The edited field is as its file has it"), ValueText(*Subject, TEXT("Width")), FString(TEXT("5")));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceAdoptionRedoDuringCompileTest, "System.VerseCodeModel.TextEditor.Adoption.RedoDuringARunningCompile", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceAdoptionRedoDuringCompileTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceAdoptionUndoTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	ResetUndoBuffer();
	const FTestScope Scope(AdoptionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, SubjectName);
	if (!Subject.IsValid())
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, AdoptionSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = RecordAdoptions(Fixture);

	Fixture.Type(AdoptionTypedSnippet);
	Fixture.Pause();
	if (!TestTrue(TEXT("The typed text compiled and was adopted"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath) && Document.IsTextReadByHostModel()))
	{
		ResetUndoBuffer();
		return false;
	}

	// Typed over an undone adoption, and redone while the build of that text runs.
	TestTrue(TEXT("Undoes the adoption"), GEditor->UndoTransaction());
	Fixture.Type(FVerseSourceDocument::NormalizeText(AdoptionTypedSnippet.Replace(TEXT("42"), TEXT("44"))));
	Fixture.PauseAndStartCompile();
	if (!TestTrue(TEXT("The compile of the text typed over is running"), Fixture.Workspace->IsCompileRunning()))
	{
		ResetUndoBuffer();
		return false;
	}

	TestTrue(TEXT("Redoes the adoption while it runs"), GEditor->RedoTransaction());
	TestEqual(TEXT("The text is the adopted one"), Document.GetText(), FVerseSourceDocument::NormalizeText(AdoptionTypedSnippet));
	TestTrue(TEXT("Which the host model reads"), Document.IsTextReadByHostModel());

	if (!TestTrue(TEXT("The running compile ends"), Fixture.WaitForCompile()))
	{
		ResetUndoBuffer();
		return false;
	}
	TestTrue(TEXT("The host model still reads the text once the compile of the text taken away is over"), Document.IsTextReadByHostModel());

	Fixture.Pause();
	TestTrue(TEXT("And after a pause"), Document.IsTextReadByHostModel());
	TestFalse(TEXT("With nothing left to compile"), Fixture.Workspace->IsCompilePending());
	TestEqual(TEXT("The class is as the adopted text has it"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("42")));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceAdoptionUndoDuringCompileTest, "System.VerseCodeModel.TextEditor.Adoption.UndoDuringARunningCompile", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceAdoptionUndoDuringCompileTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceAdoptionUndoTestsPrivate;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	ResetUndoBuffer();
	const FTestScope Scope(AdoptionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FDocumentFixture Fixture(Scope, SubjectName, AdoptionSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = RecordAdoptions(Fixture);

	Fixture.Type(AdoptionTypedSnippet);
	Fixture.Pause();
	if (!TestTrue(TEXT("The typed text compiled and was adopted"), Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath) && Document.IsTextReadByHostModel()))
	{
		ResetUndoBuffer();
		return false;
	}

	// Typed on with text that does not compile, and undone while the build of that text runs.
	Fixture.Type(AdoptionTypedSnippet + TEXT("\t    Broken<public>:no_such_type = 7\n"));
	Fixture.PauseAndStartCompile();
	if (!TestTrue(TEXT("The compile of the text typed on is running"), Fixture.Workspace->IsCompileRunning()))
	{
		ResetUndoBuffer();
		return false;
	}

	TestTrue(TEXT("Undoes the adoption while it runs"), GEditor->UndoTransaction());
	TestEqual(TEXT("The text is the file's"), Document.GetText(), FVerseSourceDocument::NormalizeText(AdoptionSnippet));

	if (!TestTrue(TEXT("The running compile ends"), Fixture.WaitForCompile()))
	{
		ResetUndoBuffer();
		return false;
	}
	TestTrue(TEXT("The errors of the text taken away are not reported"), Fixture.Workspace->FindFirstError() == nullptr);
	TestFalse(TEXT("Nothing waits to be compiled"), Fixture.Workspace->IsCompilePending());
	TestTrue(TEXT("The host model reads the text, with the file no longer adopted"), Document.IsTextReadByHostModel() && !Fixture.CodeModel.Source().IsFileAdopted(Fixture.FilePath));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceModuleEditUndoTest, "System.VerseCodeModel.TextEditor.Adoption.UndoOfAModuleEditPutsTheTextBack", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceModuleEditUndoTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceAdoptionUndoTestsPrivate;
	using UE::VerseCodeModelTextEditor::Tests::StripWhitespace;

	const FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	const FString ModuleSnippet = TEXT(R"(
	adoption_module<public> := module:
	    adoption_limit<public>:int = 20
	    adoption_holder<public> := class<concrete>:
	        Width<public>:int = 5
)");

	ResetUndoBuffer();
	const FTestScope Scope(ModuleSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const UE::Core::FVersePath ModulePath = FTestScope::MakeTestVersePath(TEXT("adoption_module"));

	// The fixture tells its workspace of the host model's module edits, as the editor's subsystem does.
	FDocumentFixture Fixture(Scope, TEXT("adoption_module/adoption_holder"), ModuleSnippet);
	FVerseSourceDocument& Document = Fixture.Document.Get();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = RecordAdoptions(Fixture);

	const FString TextRead = Document.GetText();
	{
		FVerseEditScope Edit(Transactions, ModulePath, FText::FromString(TEXT("Set adoption_limit")));
		FVerseCodeModelVerseModule* Module = Edit.GetMutableModule(ModulePath);
		const TSharedPtr<FVerseCodeModelIntValue> LimitValue = Module != nullptr ? ResolveMutableValueAs<FVerseCodeModelIntValue>(Module->GetMutableField(TEXT("adoption_limit"))) : nullptr;
		Edit.Check(LimitValue.IsValid() && LimitValue->SetValue(30), FText::FromString(TEXT("adoption_limit is not set")));
	}

	Fixture.Tick();
	if (!TestTrue(TEXT("The module's edit is in the text"), StripWhitespace(Document.GetText()).Contains(TEXT("adoption_limit<public>:int=30"))))
	{
		ResetUndoBuffer();
		return false;
	}

	TestTrue(TEXT("Undoes the edit"), GEditor->UndoTransaction());
	const TSharedPtr<const FVerseCodeModelVerseModule> Module = Fixture.CodeModel.FindModule(ModulePath).Pin();
	TestTrue(TEXT("The module has nothing left to write"), Module.IsValid() && !Module->IsModified());

	Fixture.Tick();
	TestEqual(TEXT("At the next tick the text is the one the host model read before the edit"), Document.GetText(), TextRead);
	TestFalse(TEXT("Which is the file's"), Document.HasUnsavedText());
	TestTrue(TEXT("The host model reads it"), Document.IsTextReadByHostModel());
	Fixture.Pause();
	TestFalse(TEXT("Nothing is compiled for it"), Fixture.Workspace->IsCompilePending());

	TestTrue(TEXT("Redoes the edit"), GEditor->RedoTransaction());
	Fixture.Tick();
	TestTrue(TEXT("At the next tick the text has the edit again"), StripWhitespace(Document.GetText()).Contains(TEXT("adoption_limit<public>:int=30")));
	TestTrue(TEXT("The host model reads it"), Document.IsTextReadByHostModel());

	ResetUndoBuffer();
	return true;
}

#endif // WITH_AUTOMATION_TESTS
