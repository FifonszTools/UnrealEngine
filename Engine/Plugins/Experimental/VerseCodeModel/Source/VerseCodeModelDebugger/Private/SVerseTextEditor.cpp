// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseTextEditor.h"

#include "Documents/VerseSourceDocument.h"
#include "Documents/VerseSourceDocumentSubsystem.h"
#include "Documents/VerseSourceWorkspace.h"
#include "HAL/PlatformApplicationMisc.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/StyleColors.h"
#include "Templates/UnrealTemplate.h"
#include "VerseCodeModelDebuggerLog.h"
#include "Views/SVerseCodeEditor.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelDebugger"

namespace VerseCodeModelDebugger
{
	/**
	 * Rewrites line endings to the form the text layout hands back.
	 *
	 * The layout splits on either ending but always rejoins with LINE_TERMINATOR, so an LF-only file would
	 * otherwise compare as edited on every line. Every comparison against the buffer has to go through
	 * this, or a CRLF file reports a spurious external change on each save.
	 */
	static void NormalizeLineEndings(FString& InOutText)
	{
		InOutText.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
		InOutText.ReplaceInline(TEXT("\n"), LINE_TERMINATOR);
	}
}

void SVerseTextEditor::Construct(const FArguments& InArgs)
{
	ChildSlot
	[
		SNew(SOverlay)

		+ SOverlay::Slot()
		[
			SNew(SVerticalBox)

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 4.0f)
			[
				SNew(SHorizontalBox)
				.Visibility(this, &SVerseTextEditor::GetTitleVisibility)

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.TextStyle(FAppStyle::Get(), "LargeText")
					.Text(this, &SVerseTextEditor::GetTitleText)
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.ContentPadding(2.0f)
					.ToolTipText(LOCTEXT("CopyFilePathToolTip", "Copy the full path of the file"))
					.OnClicked(this, &SVerseTextEditor::OnCopyFilePathClicked)
					[
						SNew(SImage)
						.Image(FAppStyle::Get().GetBrush("GenericCommands.Copy"))
						.ColorAndOpacity(FSlateColor::UseForeground())
					]
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 4.0f)
			[
				SNew(STextBlock)
				.Text(this, &SVerseTextEditor::GetNoticeText)
				.AutoWrapText(true)
				.ColorAndOpacity(FStyleColors::AccentYellow)
				.Visibility(this, &SVerseTextEditor::GetNoticeVisibility)
			]

			+ SVerticalBox::Slot()
			.FillHeight(1.0f)
			[
				SAssignNew(CodeEditor, SVerseCodeEditor)
				.Font(FCoreStyle::GetDefaultFontStyle("Mono", 10))
				.IsReadOnly(this, &SVerseTextEditor::IsReadOnly)
				.OnTextChanged(this, &SVerseTextEditor::OnTextChanged)
				.OnSaveRequested(this, &SVerseTextEditor::OnSaveRequested)
				.Visibility(this, &SVerseTextEditor::GetTextBoxVisibility)
			]

			+ SVerticalBox::Slot()
			.FillHeight(1.0f)
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(this, &SVerseTextEditor::GetMessageText)
				.Visibility(this, &SVerseTextEditor::GetMessageVisibility)
			]
		]

		// Clear of the text box's vertical scrollbar.
		+ SOverlay::Slot()
		.HAlign(HAlign_Right)
		.VAlign(VAlign_Bottom)
		.Padding(0.0f, 0.0f, 24.0f, 16.0f)
		[
			SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), "PrimaryButton")
			.Text(LOCTEXT("Save", "Save"))
			.ToolTipText(LOCTEXT("TextEditorSaveToolTip", "Write the edited buffer back to the .verse file"))
			.OnClicked(this, &SVerseTextEditor::OnSaveClicked)
			.Visibility(this, &SVerseTextEditor::GetSaveButtonVisibility)
		]

		// Same slot as the Save button: the two are mutually exclusive, so they never overlap.
		+ SOverlay::Slot()
		.HAlign(HAlign_Right)
		.VAlign(VAlign_Bottom)
		.Padding(0.0f, 0.0f, 24.0f, 16.0f)
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("AssetEditor.ReadOnlyBorder"))
			.Padding(0.0f)
			.ToolTipText(this, &SVerseTextEditor::GetReadOnlyToolTipText)
			.Visibility(this, &SVerseTextEditor::GetReadOnlyPillVisibility)
			[
				SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(8.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(SBox)
					.HeightOverride(16.0f)
					.WidthOverride(16.0f)
					[
						SNew(SImage)
						.Image(FAppStyle::GetBrush("AssetEditor.ReadOnlyOpenable"))
						.ColorAndOpacity(FStyleColors::AccentBlack)
					]
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.0f, 2.0f, 8.0f, 2.0f)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("ReadOnly", "Read Only"))
					.ColorAndOpacity(FStyleColors::AccentBlack)
				]
			]
		]
	];

	SetVerseSource(FString(), FString(), /*bInIsEditable*/ false);
}

SVerseTextEditor::~SVerseTextEditor()
{
	ReleaseDocument();
}

void SVerseTextEditor::SetVerseSource(const FString& InFilePath, const FString& InSourceText, bool bInIsEditable)
{
	ReleaseDocument();

	FilePath = InFilePath;
	bIsEditable = bInIsEditable;
	LoadError = FText::GetEmpty();
	bIsModelPreview = false;
	Notice = FText::GetEmpty();

	// The compiler's snippet, not the file: generated source - asset reflection digests, for one - is
	// never written to disk, so reading the path the snippet reports would find nothing.
	ContentsOnDisk = InSourceText;

	if (ContentsOnDisk.IsEmpty() && !FilePath.IsEmpty())
	{
		UE_LOGF(LogVerseCodeModelDebugger, Warning, "No Verse source for '%ls'", *FilePath);
		LoadError = FText::Format(LOCTEXT("NoSource", "No source available for {0}"), FText::FromString(FilePath));
	}

	VerseCodeModelDebugger::NormalizeLineEndings(ContentsOnDisk);

	// A file that can be written is edited through its document, which every view of the file shares and which holds
	// what was typed and not saved, here or in a view closed since. Source without a file is only shown.
	UVerseSourceDocumentSubsystem* DocumentSubsystem = UVerseSourceDocumentSubsystem::Get();
	if (bIsEditable && LoadError.IsEmpty() && DocumentSubsystem != nullptr)
	{
		Document = DocumentSubsystem->OpenDocument(FilePath);
		if (Document.IsValid())
		{
			Document->OnStateChanged().AddSP(this, &SVerseTextEditor::OnDocumentStateChanged);
		}
	}

	ShowFile();

	// Slate suppresses the change event while the widget is still being constructed, so the handler
	// cannot be relied on to have run.
	SetUnsavedEdits(Document.IsValid() && Document->HasUnsavedText());
}

void SVerseTextEditor::ShowFile()
{
	if (Document.IsValid())
	{
		CodeEditor->SetDocument(Document);
	}
	else
	{
		CodeEditor->SetPreviewText(ContentsOnDisk);
	}
}

void SVerseTextEditor::ReleaseDocument()
{
	if (Document.IsValid())
	{
		Document->OnStateChanged().RemoveAll(this);
		Document.Reset();
	}
}

void SVerseTextEditor::OnDocumentStateChanged()
{
	SetUnsavedEdits(Document->HasUnsavedText());
	OnTextStateChanged.ExecuteIfBound();
}

void SVerseTextEditor::OnTextChanged(const FText& InText)
{
	// A document says itself whether its text is saved; a preview is the model's text, not an edit of the file.
	if (!Document.IsValid() && !bIsModelPreview)
	{
		SetUnsavedEdits(!InText.ToString().Equals(ContentsOnDisk, ESearchCase::CaseSensitive));
	}
}

void SVerseTextEditor::RevealLocation(int32 Line, int32 Column)
{
	CodeEditor->RevealLocation(Line, Column);
}

void SVerseTextEditor::ReloadFromDisk()
{
	if (FilePath.IsEmpty())
	{
		return;
	}

	FString Contents;
	if (!FFileHelper::LoadFileToString(Contents, *FilePath))
	{
		UE_LOGF(LogVerseCodeModelDebugger, Warning, "Could not re-read '%ls' from disk.", *FilePath);

		// The buffer is left alone: it is the only copy of what was displayed, and replacing it with an
		// error message would lose that too.
		return;
	}

	ContentsOnDisk = MoveTemp(Contents);
	VerseCodeModelDebugger::NormalizeLineEndings(ContentsOnDisk);
	LoadError = FText::GetEmpty();

	if (Document.IsValid())
	{
		// The document is told what the file holds, then given it as its text: a reload discards what was typed.
		const double NowSeconds = FPlatformTime::Seconds();
		Document->SetSavedText(ContentsOnDisk, NowSeconds);
		Document->SetText(Document->GetSavedText(), NowSeconds);
	}

	if (!bIsModelPreview)
	{
		ShowFile();
	}

	SetUnsavedEdits(false);
}

FText SVerseTextEditor::GetTitleText() const
{
	const FString FileName = FPaths::GetCleanFilename(FilePath);
	if (bIsModelPreview)
	{
		return FText::Format(LOCTEXT("TitlePendingSource", "{0} - pending source"), FText::FromString(FileName));
	}
	if (bHasUnsavedEdits)
	{
		return FText::Format(LOCTEXT("TitleUnsaved", "{0} *"), FText::FromString(FileName));
	}
	return FText::FromString(FileName);
}

FReply SVerseTextEditor::OnCopyFilePathClicked()
{
	// Absolute and with the platform's separators, so it pastes into a file dialog or a shell as it is.
	FString FullPath = FPaths::ConvertRelativePathToFull(FilePath);
	FPaths::MakePlatformFilename(FullPath);
	FPlatformApplicationMisc::ClipboardCopy(*FullPath);
	return FReply::Handled();
}

FText SVerseTextEditor::GetMessageText() const
{
	if (!LoadError.IsEmpty())
	{
		return LoadError;
	}
	return LOCTEXT("NoFile", "No Verse file selected");
}

EVisibility SVerseTextEditor::GetTitleVisibility() const
{
	return FilePath.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
}

EVisibility SVerseTextEditor::GetTextBoxVisibility() const
{
	return FilePath.IsEmpty() || !LoadError.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
}

EVisibility SVerseTextEditor::GetMessageVisibility() const
{
	return FilePath.IsEmpty() || !LoadError.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed;
}

bool SVerseTextEditor::IsReadOnly() const
{
	return !bIsEditable || bIsModelPreview;
}

EVisibility SVerseTextEditor::GetReadOnlyPillVisibility() const
{
	// Only alongside actual content: on the empty state the message already explains there is nothing.
	return (!bIsEditable || bIsModelPreview) && GetTextBoxVisibility() == EVisibility::Visible
		? EVisibility::Visible
		: EVisibility::Collapsed;
}

FText SVerseTextEditor::GetReadOnlyToolTipText() const
{
	if (bIsModelPreview)
	{
		return Notice;
	}

	return LOCTEXT("ReadOnlyToolTip",
		"This Verse source is generated and has no file on disk, so it cannot be edited here.");
}

EVisibility SVerseTextEditor::GetSaveButtonVisibility() const
{
	// Gated on editability too: a snippet with no file behind it has nowhere to save to, and offering
	// the button would write a stray file the compiler never reads.
	return bIsEditable && bHasUnsavedEdits && !bIsModelPreview ? EVisibility::Visible : EVisibility::Collapsed;
}

FReply SVerseTextEditor::OnSaveClicked()
{
	if (!Document.IsValid() || !ConfirmOverwriteIfChangedOnDisk())
	{
		return FReply::Handled();
	}

	// Asked before the save: once the text is the file's, a document says it is read whatever it was.
	const bool bWasReadByModel = IsTextReadByModel();

	// Deliberately not gated on the text compiling: this is a text editor, where saving work in progress that does
	// not yet compile is normal and refusing to save would lose work.
	if (!Document->Save())
	{
		FMessageDialog::Open(EAppMsgType::Ok,
			FText::Format(LOCTEXT("TextEditorSaveFailed", "Could not write {0}. The log has the reason."), FText::FromString(FilePath)),
			LOCTEXT("SaveFailedTitle", "Could not save Verse file"));
		return FReply::Handled();
	}

	UE_LOGF(LogVerseCodeModelDebugger, Log, "Saved '%ls' (%d characters).", *FilePath, Document->GetText().Len());

	// The document's state change has cleared the title and this button.
	OnVerseFileSaved.ExecuteIfBound(FilePath, bWasReadByModel);

	return FReply::Handled();
}

void SVerseTextEditor::OnSaveRequested()
{
	if (GetSaveButtonVisibility() == EVisibility::Visible)
	{
		OnSaveClicked();
	}
}

bool SVerseTextEditor::ConfirmOverwriteIfChangedOnDisk() const
{
	// The document's saved text is a snapshot from when it was opened or last saved, so anything that rewrote the
	// file since - a Verse rebuild, another tool, a Perforce sync - is invisible until we look again.
	FString CurrentOnDisk;
	if (!FFileHelper::LoadFileToString(CurrentOnDisk, *FilePath))
	{
		// Unreadable is not the same as changed: the save itself will report a real failure.
		return true;
	}

	if (FVerseSourceDocument::NormalizeText(CurrentOnDisk).Equals(Document->GetSavedText(), ESearchCase::CaseSensitive))
	{
		return true;
	}

	UE_LOGF(LogVerseCodeModelDebugger, Warning,
		"'%ls' changed on disk since it was loaded; asking before overwriting.", *FilePath);

	const FText Message = FText::Format(
		LOCTEXT("ChangedOnDisk", "{0} has changed on disk since it was opened here.\n\nSaving will overwrite those changes with the contents of this editor."),
		FText::FromString(FPaths::GetCleanFilename(FilePath)));

	return FMessageDialog::Open(EAppMsgType::YesNo, Message,
		LOCTEXT("ChangedOnDiskTitle", "Overwrite the file on disk?")) == EAppReturnType::Yes;
}

void SVerseTextEditor::SetOnVerseFileSaved(FOnVerseFileSaved InDelegate)
{
	OnVerseFileSaved = MoveTemp(InDelegate);
}

void SVerseTextEditor::SetOnUnsavedEditsChanged(FOnUnsavedEditsChanged InDelegate)
{
	OnUnsavedEditsChanged = MoveTemp(InDelegate);
}

void SVerseTextEditor::SetOnTextStateChanged(FOnTextStateChanged InDelegate)
{
	OnTextStateChanged = MoveTemp(InDelegate);
}

void SVerseTextEditor::SetModelPreview(const FString& InText, const FText& InNotice)
{
	if (!bIsModelPreview)
	{
		// A class without a file yet has no text to show otherwise; the preview is its text until then.
		LoadErrorBeforePreview = LoadError;
		LoadError = FText::GetEmpty();
	}

	bIsModelPreview = true;
	Notice = InNotice;
	CodeEditor->SetPreviewText(InText);
}

void SVerseTextEditor::ClearModelPreview()
{
	if (!bIsModelPreview)
	{
		return;
	}

	bIsModelPreview = false;
	Notice = FText::GetEmpty();
	LoadError = LoadErrorBeforePreview;
	if (!LoadError.IsEmpty())
	{
		CodeEditor->SetPreviewText(FString());
	}
	else if (Document.IsValid())
	{
		// The document kept the text while the preview was shown.
		ShowFile();
	}
	else
	{
		ReloadFromDisk();
	}
}

void SVerseTextEditor::SetNotice(const FText& InNotice)
{
	Notice = InNotice;
}

bool SVerseTextEditor::HasUnsavedEditsOutsideDocument() const
{
	return bHasUnsavedEdits && !Document.IsValid();
}

bool SVerseTextEditor::HasDocument() const
{
	return Document.IsValid();
}

bool SVerseTextEditor::IsTextReadByModel() const
{
	return !Document.IsValid() || Document->IsTextReadByHostModel();
}

FText SVerseTextEditor::GetTextProblem() const
{
	if (IsTextReadByModel())
	{
		return FText::GetEmpty();
	}

	const TSharedPtr<FVerseSourceWorkspace> Workspace = Document->GetWorkspace();
	if (!Workspace.IsValid())
	{
		return LOCTEXT("TextNotCompiled", "The text has edits that have not compiled yet.");
	}

	if (Workspace->IsCompilePending())
	{
		return LOCTEXT("TextCompiling", "The text is being compiled.");
	}

	if (const FVerseCodeModelDiagnostic* Error = Workspace->FindFirstError())
	{
		return FText::Format(LOCTEXT("TextDoesNotCompile", "The Verse text open in the editor does not compile: {0} ({1}, line {2})"), FText::FromString(Error->Message), FText::FromString(FPaths::GetCleanFilename(Error->Path)), Error->Range.StartLine + 1);
	}

	if (Workspace->IsLatestTextCompiled())
	{
		return LOCTEXT("TextNotTakenIn", "The text compiles, but the code model could not take it in: Verse is building, or its last build failed.");
	}

	return LOCTEXT("TextNotCompiled", "The text has edits that have not compiled yet.");
}

FText SVerseTextEditor::GetNoticeText() const
{
	return Notice;
}

EVisibility SVerseTextEditor::GetNoticeVisibility() const
{
	return Notice.IsEmpty() || FilePath.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
}

void SVerseTextEditor::SetUnsavedEdits(bool bInHasUnsavedEdits)
{
	if (bHasUnsavedEdits != bInHasUnsavedEdits)
	{
		bHasUnsavedEdits = bInHasUnsavedEdits;
		OnUnsavedEditsChanged.ExecuteIfBound();
	}
}

bool SVerseTextEditor::HasUnsavedEdits() const
{
	return bHasUnsavedEdits;
}

#undef LOCTEXT_NAMESPACE
