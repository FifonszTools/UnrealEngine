// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Views/SVerseCodeEditor.h"

#include "Documents/VerseSourceDocument.h"
#include "Documents/VerseSourceWorkspace.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/PlatformTime.h"
#include "InputCoreTypes.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Paths.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/StyleColors.h"
#include "Templates/UnrealTemplate.h"
#include "Views/VerseCodeEditorMarshaller.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Images/SThrobber.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelTextEditor"

namespace UE::VerseCodeModelTextEditor::Private
{
	/** Enough rows to show a few errors without hiding the text. */
	constexpr float DiagnosticsMaxHeight = 110.0f;
}

void SVerseCodeEditor::Construct(const FArguments& InArgs)
{
	OnTextChanged = InArgs._OnTextChanged;
	Marshaller = FVerseCodeEditorMarshaller::Create();

	ChildSlot
	[
		SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SNew(SOverlay)

			+ SOverlay::Slot()
			[
				SAssignNew(TextBox, SVerseCodeEditorTextBox)
				.Font(InArgs._Font.IsSet() ? InArgs._Font : TOptional<FSlateFontInfo>(FCoreStyle::GetDefaultFontStyle("Mono", 10)))
				.Marshaller(Marshaller)
				.IsReadOnly(InArgs._IsReadOnly)
				.OnTextChanged(this, &SVerseCodeEditor::OnTextBoxChanged)
				.OnSaveRequested(InArgs._OnSaveRequested)
				.ToolTipText(this, &SVerseCodeEditor::GetHoveredDiagnosticText)
				.HasErrors(this, &SVerseCodeEditor::HasErrors)
			]

			// Top right, clear of the vertical scrollbar: small enough not to cover text that matters.
			+ SOverlay::Slot()
			.HAlign(HAlign_Right)
			.VAlign(VAlign_Top)
			.Padding(0.0f, 6.0f, 22.0f, 0.0f)
			[
				SNew(SCircularThrobber)
				.Radius(6.0f)
				.NumPieces(6)
				.Visibility(this, &SVerseCodeEditor::GetCompilingVisibility)
			]
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 4.0f, 0.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text(this, &SVerseCodeEditor::GetStatusText)
			.ColorAndOpacity(FStyleColors::Foreground)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBox)
			.MaxDesiredHeight(UE::VerseCodeModelTextEditor::Private::DiagnosticsMaxHeight)
			.Visibility(this, &SVerseCodeEditor::GetDiagnosticsVisibility)
			[
				SAssignNew(DiagnosticsList, SListView<TSharedPtr<FDiagnosticRow>>)
				.ListItemsSource(&DiagnosticRows)
				.SelectionMode(ESelectionMode::Single)
				.OnGenerateRow(this, &SVerseCodeEditor::OnGenerateDiagnosticRow)
				.OnMouseButtonClick(this, &SVerseCodeEditor::OnDiagnosticClicked)
			]
		]
	];
}

SVerseCodeEditor::~SVerseCodeEditor()
{
	ReleaseDocument();
}

void SVerseCodeEditor::SetDocument(const TSharedPtr<FVerseSourceDocument>& InDocument)
{
	ReleaseDocument();
	ClearDiagnostics();

	Document = InDocument;
	if (Document.IsValid())
	{
		Document->OnTextChanged().AddSP(this, &SVerseCodeEditor::OnDocumentTextChanged);
		Document->OnTextUpdatedFromHostModel().AddSP(this, &SVerseCodeEditor::OnDocumentTextUpdatedFromHostModel);
		Document->OnCompiled().AddSP(this, &SVerseCodeEditor::OnDocumentCompiled);
	}

	{
		TGuardValue<bool> SettingText(bIsSettingText, true);
		TextBox->SetText(Document.IsValid() ? FText::FromString(Document->GetText()) : FText::GetEmpty());
	}

	// A document opened before may have text already compiled.
	RefreshDiagnostics();
}

void SVerseCodeEditor::SetPreviewText(const FString& Text)
{
	ReleaseDocument();
	ClearDiagnostics();

	TGuardValue<bool> SettingText(bIsSettingText, true);
	TextBox->SetText(FText::FromString(Text));
}

FText SVerseCodeEditor::GetText() const
{
	return TextBox->GetText();
}

void SVerseCodeEditor::ReplaceText(const FString& Text)
{
	TextBox->ReplaceText(Text);
}

void SVerseCodeEditor::RevealLocation(int32 Line, int32 Column)
{
	TextBox->RevealLocation(Line, Column);
}

void SVerseCodeEditor::GoToLocation(int32 StartLine, int32 StartColumn, int32 EndLine, int32 EndColumn)
{
	TextBox->GoToLocation(StartLine, StartColumn, EndLine, EndColumn);
}

void SVerseCodeEditor::ReleaseDocument()
{
	if (Document.IsValid())
	{
		Document->OnTextChanged().RemoveAll(this);
		Document->OnTextUpdatedFromHostModel().RemoveAll(this);
		Document->OnCompiled().RemoveAll(this);
		Document.Reset();
	}
}

void SVerseCodeEditor::OnTextBoxChanged(const FText& InText)
{
	if (!bIsSettingText && Document.IsValid())
	{
		// The document's clock is the platform's, which is what its subsystem ticks it with.
		Document->SetText(InText.ToString(), FPlatformTime::Seconds(), this);
	}

	OnTextChanged.ExecuteIfBound(InText);
}

void SVerseCodeEditor::OnDocumentTextChanged(const void* Source)
{
	// Typed here: the text box has it already.
	if (Source != this)
	{
		ShowDocumentText();
	}
}

void SVerseCodeEditor::OnDocumentTextUpdatedFromHostModel()
{
	ShowDocumentText();
}

void SVerseCodeEditor::ShowDocumentText()
{
	if (!FVerseSourceDocument::NormalizeText(TextBox->GetText().ToString()).Equals(Document->GetText(), ESearchCase::CaseSensitive))
	{
		TGuardValue<bool> SettingText(bIsSettingText, true);
		TextBox->ReplaceText(Document->GetText());
	}
}

void SVerseCodeEditor::OnDocumentCompiled()
{
	RefreshDiagnostics();
}

FReply SVerseCodeEditor::OnPreviewKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	// F8 and Shift+F8 step through the diagnostics of this file, from the cursor, as other code editors do.
	if (InKeyEvent.GetKey() == EKeys::F8 && GoToNextDiagnostic(/*bBackward*/ InKeyEvent.IsShiftDown()))
	{
		return FReply::Handled();
	}

	return SCompoundWidget::OnPreviewKeyDown(MyGeometry, InKeyEvent);
}

FText SVerseCodeEditor::GetHoveredDiagnosticText() const
{
	if (DiagnosticRows.IsEmpty() || !FSlateApplication::IsInitialized())
	{
		return FText::GetEmpty();
	}

	const TOptional<FTextLocation> Hovered = TextBox->FindLocationAt(FSlateApplication::Get().GetCursorPos());
	if (!Hovered.IsSet())
	{
		return FText::GetEmpty();
	}

	// Every diagnostic under the mouse, errors first as the list has them.
	FString Messages;
	for (const TSharedPtr<FDiagnosticRow>& Row : DiagnosticRows)
	{
		if (Row->Span.IsSet() && Row->Span->Line == Hovered->GetLineIndex()
			&& Hovered->GetOffset() >= Row->Span->BeginIndex && Hovered->GetOffset() < Row->Span->EndIndex)
		{
			Messages += Messages.IsEmpty() ? Row->Diagnostic.Message : TEXT("\n") + Row->Diagnostic.Message;
		}
	}
	return FText::FromString(Messages);
}

void SVerseCodeEditor::SelectSpan(const FVerseCodeModelLineSpan& Span)
{
	// The span is of the text compiled, which may have lost lines or characters since.
	const int32 Line = FMath::Clamp(Span.Line, 0, FMath::Max(TextBox->GetLineCount() - 1, 0));
	const int32 LineLength = TextBox->GetLineText(Line).Len();
	const int32 BeginIndex = FMath::Clamp(Span.BeginIndex, 0, LineLength);
	const int32 EndIndex = FMath::Clamp(Span.EndIndex, BeginIndex, LineLength);
	TextBox->GoToLocation(Line, BeginIndex, Line, EndIndex);
}

bool SVerseCodeEditor::GoToNextDiagnostic(bool bBackward)
{
	// The spans of this file, in text order; the rows are sorted errors first.
	TArray<FVerseCodeModelLineSpan> Spans;
	for (const TSharedPtr<FDiagnosticRow>& Row : DiagnosticRows)
	{
		if (Row->Span.IsSet())
		{
			Spans.Add(Row->Span.GetValue());
		}
	}
	if (Spans.IsEmpty())
	{
		return false;
	}

	Spans.Sort(
		[](const FVerseCodeModelLineSpan& A, const FVerseCodeModelLineSpan& B)
		{
			return A.Line < B.Line || (A.Line == B.Line && A.BeginIndex < B.BeginIndex);
		});

	// Past the last, the first again; before the first, the last.
	const FTextLocation Cursor = TextBox->GetCursorLocation();
	const auto IsAfterCursor = [&Cursor](const FVerseCodeModelLineSpan& Span)
	{
		return Span.Line > Cursor.GetLineIndex() || (Span.Line == Cursor.GetLineIndex() && Span.BeginIndex > Cursor.GetOffset());
	};
	const auto IsBeforeCursor = [&Cursor](const FVerseCodeModelLineSpan& Span)
	{
		// By its end: after a jump the cursor sits at the end of the span it selected, which is not the one before it.
		return Span.Line < Cursor.GetLineIndex() || (Span.Line == Cursor.GetLineIndex() && Span.EndIndex < Cursor.GetOffset());
	};

	const FVerseCodeModelLineSpan* Target = nullptr;
	if (bBackward)
	{
		for (int32 Index = Spans.Num() - 1; Index >= 0 && Target == nullptr; --Index)
		{
			Target = IsBeforeCursor(Spans[Index]) ? &Spans[Index] : nullptr;
		}
		Target = Target != nullptr ? Target : &Spans.Last();
	}
	else
	{
		Target = Spans.FindByPredicate(IsAfterCursor);
		Target = Target != nullptr ? Target : &Spans[0];
	}

	SelectSpan(*Target);
	return true;
}

void SVerseCodeEditor::RefreshDiagnostics()
{
	using namespace UE::VerseCodeModel;

	ClearDiagnostics();

	const TSharedPtr<FVerseSourceWorkspace> Workspace = Document.IsValid() ? Document->GetWorkspace() : nullptr;
	if (!Workspace.IsValid())
	{
		return;
	}

	// Placed in the text that was compiled, which may have lost lines or characters since.
	TArray<FString> Lines;
	Document->GetLastCompileText().Get(Document->GetText()).ParseIntoArrayLines(Lines, /*InCullEmpty*/ false);

	TArray<FVerseCodeModelLineSpan> ErrorSpans;
	TArray<FVerseCodeModelLineSpan> WarningSpans;
	const FString FullFilePath = FPaths::ConvertRelativePathToFull(Document->GetFilePath());
	for (const FVerseCodeModelDiagnostic& Diagnostic : Workspace->GetDiagnostics())
	{
		const TSharedRef<FDiagnosticRow> Row = MakeShared<FDiagnosticRow>();
		Row->Diagnostic = Diagnostic;

		// The compile names a file as its inputs do, which may be relative where the document's path is full.
		if (FPaths::IsSamePath(FPaths::ConvertRelativePathToFull(Diagnostic.Path), FullFilePath))
		{
			TArray<FVerseCodeModelLineSpan> Spans;
			GatherLineSpans(Diagnostic.Range, Lines, Spans);
			if (!Spans.IsEmpty())
			{
				Row->Span = Spans[0];
			}
			(Diagnostic.bIsError ? ErrorSpans : WarningSpans).Append(MoveTemp(Spans));
		}

		DiagnosticRows.Add(Row);
	}

	// Errors first, then by place: the list reads top down like the text.
	DiagnosticRows.StableSort(
		[](const TSharedPtr<FDiagnosticRow>& A, const TSharedPtr<FDiagnosticRow>& B)
		{
			if (A->Diagnostic.bIsError != B->Diagnostic.bIsError)
			{
				return A->Diagnostic.bIsError;
			}
			if (A->Span.IsSet() != B->Span.IsSet())
			{
				return A->Span.IsSet();
			}
			return A->Span.IsSet() && (A->Span->Line < B->Span->Line || (A->Span->Line == B->Span->Line && A->Span->BeginIndex < B->Span->BeginIndex));
		});

	Marshaller->SetSquiggles(MoveTemp(ErrorSpans), MoveTemp(WarningSpans));
	DiagnosticsList->RequestListRefresh();
}

void SVerseCodeEditor::ClearDiagnostics()
{
	DiagnosticRows.Reset();
	Marshaller->SetSquiggles(TArray<FVerseCodeModelLineSpan>(), TArray<FVerseCodeModelLineSpan>());
	if (DiagnosticsList.IsValid())
	{
		DiagnosticsList->RequestListRefresh();
	}
}

TSharedRef<ITableRow> SVerseCodeEditor::OnGenerateDiagnosticRow(TSharedPtr<FDiagnosticRow> Row, const TSharedRef<STableViewBase>& OwnerTable)
{
	const FVerseCodeModelDiagnostic& Diagnostic = Row->Diagnostic;

	// Line and column as an editor's status bar counts them: from one, in characters.
	const FText Where = Row->Span.IsSet()
		? FText::Format(LOCTEXT("DiagnosticPlace", "Ln {0}, Col {1}"), Row->Span->Line + 1, Row->Span->BeginIndex + 1)
		: FText::Format(LOCTEXT("DiagnosticOtherFile", "{0} ({1})"), FText::FromString(FPaths::GetCleanFilename(Diagnostic.Path)), Diagnostic.Line);

	return SNew(STableRow<TSharedPtr<FDiagnosticRow>>, OwnerTable)
		.ToolTipText(FText::FromString(Diagnostic.Message))
		[
			SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(2.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(SImage)
				.Image(FAppStyle::GetBrush(Diagnostic.bIsError ? "Icons.ErrorWithColor" : "Icons.WarningWithColor"))
				.DesiredSizeOverride(FVector2D(14.0f, 14.0f))
			]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 8.0f, 0.0f)
			[
				SNew(STextBlock)
				.Text(Where)
				.ColorAndOpacity(FStyleColors::Foreground)
			]

			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(Diagnostic.Message.Replace(TEXT("\n"), TEXT(" "))))
			]
		];
}

void SVerseCodeEditor::OnDiagnosticClicked(TSharedPtr<FDiagnosticRow> Row)
{
	if (Row.IsValid() && Row->Span.IsSet())
	{
		SelectSpan(Row->Span.GetValue());
	}
}

bool SVerseCodeEditor::HasErrors() const
{
	const TSharedPtr<FVerseSourceWorkspace> Workspace = Document.IsValid() ? Document->GetWorkspace() : nullptr;
	return Workspace.IsValid() && Workspace->GetLastCompileSucceeded().IsSet() && !Workspace->GetLastCompileSucceeded().GetValue();
}

FText SVerseCodeEditor::GetStatusText() const
{
	const TSharedPtr<FVerseSourceWorkspace> Workspace = Document.IsValid() ? Document->GetWorkspace() : nullptr;
	if (!Workspace.IsValid())
	{
		return FText::GetEmpty();
	}

	if (Workspace->IsCompileDueOrRunning())
	{
		return LOCTEXT("StatusCompiling", "Compiling...");
	}

	if (Workspace->HadNoProgramToCompileAgainst())
	{
		return LOCTEXT("StatusNoProgram", "Not compiled: Verse has not been built yet, or a build is running.");
	}

	const TOptional<bool> bSucceeded = Workspace->GetLastCompileSucceeded();
	if (!bSucceeded.IsSet())
	{
		return FText::GetEmpty();
	}

	const TArray<FVerseCodeModelDiagnostic>& Diagnostics = Workspace->GetDiagnostics();
	int32 ErrorNum = 0;
	for (const FVerseCodeModelDiagnostic& Diagnostic : Diagnostics)
	{
		ErrorNum += Diagnostic.bIsError ? 1 : 0;
	}

	if (bSucceeded.GetValue())
	{
		return Diagnostics.IsEmpty()
			? LOCTEXT("StatusCompiled", "Compiles")
			: FText::Format(LOCTEXT("StatusCompiledWithWarnings", "Compiles, {0} {0}|plural(one=warning,other=warnings)"), Diagnostics.Num() - ErrorNum);
	}

	return FText::Format(LOCTEXT("StatusFailed", "{0} {0}|plural(one=error,other=errors)"), ErrorNum);
}

EVisibility SVerseCodeEditor::GetCompilingVisibility() const
{
	const TSharedPtr<FVerseSourceWorkspace> Workspace = Document.IsValid() ? Document->GetWorkspace() : nullptr;
	return Workspace.IsValid() && Workspace->IsCompileDueOrRunning() ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
}

EVisibility SVerseCodeEditor::GetDiagnosticsVisibility() const
{
	return DiagnosticRows.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
}

#undef LOCTEXT_NAMESPACE
