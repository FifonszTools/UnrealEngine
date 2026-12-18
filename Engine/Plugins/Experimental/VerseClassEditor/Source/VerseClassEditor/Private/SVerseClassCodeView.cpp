// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseClassCodeView.h"

#include "Documents/VerseSourceDocument.h"
#include "Documents/VerseSourceDocumentCompileScheduler.h"
#include "Logging/LogMacros.h"
#include "Misc/Paths.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "Views/SVerseCodeEditor.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SVerseClassCodeView"

DEFINE_LOG_CATEGORY_STATIC(LogVerseClassCodeView, Log, All);

void SVerseClassCodeView::Construct(const FArguments& InArgs)
{
	Document = InArgs._Document;

	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(2.0f, 0.0f, 2.0f, 4.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(this, &SVerseClassCodeView::GetTitleText)
				.ToolTipText(Document.IsValid() ? FText::FromString(Document->GetFilePath()) : FText::GetEmpty())
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SButton)
				.Text(LOCTEXT("Save", "Save"))
				.ToolTipText(LOCTEXT("SaveToolTip", "Writes the text to the file (Alt+Enter)"))
				.Visibility(this, &SVerseClassCodeView::GetSaveVisibility)
				.OnClicked(this, &SVerseClassCodeView::OnSaveClicked)
			]
		]
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(2.0f, 0.0f, 2.0f, 4.0f)
		[
			SNew(STextBlock)
			.Text(LOCTEXT("NotCompiledNotice", "Unsaved text, which the code model has not seen: the other tabs show the class without it. Save, then compile Verse."))
			.Visibility(this, &SVerseClassCodeView::GetNoticeVisibility)
			.ColorAndOpacity(FStyleColors::Warning)
			.AutoWrapText(true)
		]
		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SAssignNew(CodeEditor, SVerseCodeEditor)
			.IsReadOnly(!Document.IsValid())
			.OnSaveRequested_Lambda([this]()
			{
				Save();
			})
		]
	];

	if (Document.IsValid())
	{
		CodeEditor->SetDocument(Document);
	}
	else
	{
		CodeEditor->SetPreviewText(InArgs._PreviewText);
	}
}

bool SVerseClassCodeView::Save()
{
	if (!Document.IsValid())
	{
		return false;
	}

	const bool bIsSaved = Document->Save();
	UE_LOGF(LogVerseClassCodeView, Log, "Save of '%ls' from the Code tab: %d.", *Document->GetFilePath(), bIsSaved ? 1 : 0);
	return bIsSaved;
}

FText SVerseClassCodeView::GetTitleText() const
{
	if (!Document.IsValid())
	{
		return LOCTEXT("NoFileTitle", "Declaration (no file to edit)");
	}

	const FText FileName = FText::FromString(FPaths::GetCleanFilename(Document->GetFilePath()));
	return Document->HasUnsavedText() ? FText::Format(LOCTEXT("UnsavedTitle", "{0} *"), FileName) : FileName;
}

EVisibility SVerseClassCodeView::GetNoticeVisibility() const
{
	// Only without compile as you type: with it the text is compiled by itself shortly after it is typed.
	return !FVerseSourceDocumentCompileScheduler::IsEnabled() && Document.IsValid() && Document->HasUnsavedText() && !Document->IsTextReadByHostModel()
		? EVisibility::Visible
		: EVisibility::Collapsed;
}

EVisibility SVerseClassCodeView::GetSaveVisibility() const
{
	return Document.IsValid() && Document->HasUnsavedText() ? EVisibility::Visible : EVisibility::Collapsed;
}

FReply SVerseClassCodeView::OnSaveClicked()
{
	Save();
	return FReply::Handled();
}

#undef LOCTEXT_NAMESPACE
