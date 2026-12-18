// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseCodePanel.h"

#include "Misc/EnumClassFlags.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "SVerseTextEditor.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelBodyDump.h"
#include "VerseCodeModelSubsystem.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/SBoxPanel.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelDebugger"

void SVerseCodePanel::Construct(const FArguments& InArgs)
{
	ChildSlot
	[
		SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.HAlign(HAlign_Left)
		.Padding(0.0f, 0.0f, 0.0f, 4.0f)
		[
			SNew(SSegmentedControl<EVerseCodeTab>)
			.Value(this, &SVerseCodePanel::GetActiveTab)
			.OnValueChanged(this, &SVerseCodePanel::OnTabChanged)

			+ SSegmentedControl<EVerseCodeTab>::Slot(EVerseCodeTab::Text)
			.Text(LOCTEXT("TextTab", "Text"))
			.ToolTip(LOCTEXT("TextTabToolTip", "The Verse source, editable when it is backed by a file on disk"))

			+ SSegmentedControl<EVerseCodeTab>::Slot(EVerseCodeTab::Ast)
			.Text(LOCTEXT("AstTab", "AST"))
			.ToolTip(LOCTEXT("AstTabToolTip", "The semantic tree from the last Verse build"))

			+ SSegmentedControl<EVerseCodeTab>::Slot(EVerseCodeTab::Vst)
			.Text(LOCTEXT("VstTab", "VST"))
			.ToolTip(LOCTEXT("VstTabToolTip", "The syntax tree, including the aux clauses that carry attributes and comments"))

			+ SSegmentedControl<EVerseCodeTab>::Slot(EVerseCodeTab::Model)
			.Text(LOCTEXT("ModelTab", "Model"))
			.ToolTip(LOCTEXT("ModelTabToolTip", "The code model's expression tree for each function body of the class, read when the class was shown or last built"))
		]

		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SAssignNew(ViewSwitcher, SWidgetSwitcher)
			.WidgetIndex(this, &SVerseCodePanel::GetActiveTabIndex)

			+ SWidgetSwitcher::Slot()
			[
				SAssignNew(TextEditor, SVerseTextEditor)
			]

			+ SWidgetSwitcher::Slot()
			[
				MakeTreeView(AstTextBox)
			]

			+ SWidgetSwitcher::Slot()
			[
				MakeTreeView(VstTextBox)
			]

			+ SWidgetSwitcher::Slot()
			[
				MakeTreeView(ModelTextBox)
			]
		]
	];
}

TSharedRef<SMultiLineEditableTextBox> SVerseCodePanel::MakeTreeView(TSharedPtr<SMultiLineEditableTextBox>& OutTextBox)
{
	return SAssignNew(OutTextBox, SMultiLineEditableTextBox)
		.Font(FCoreStyle::GetDefaultFontStyle("Mono", 9))
		.IsReadOnly(true)
		.AlwaysShowScrollbars(true)
		// Off on purpose: tree indentation is the structure, and wrapping a deep line destroys it.
		.AutoWrapText(false);
}

void SVerseCodePanel::SetVersePath(const UE::Core::FVersePath& InVersePath, const FString& InFilePath)
{
	VersePath = InVersePath;

	FString SourceText;
	bool bIsEditable = false;
	if (UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get())
	{
		const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

		SourceText = CodeModel.Source().GetSourceText(InVersePath);
		bIsEditable = CodeModel.Source().IsSourceTextEditable(InVersePath);
	}

	TextEditor->SetVerseSource(InFilePath, SourceText, bIsEditable);

	ReloadTrees();
}

void SVerseCodePanel::RevealLocation(int32 Line, int32 Column)
{
	TextEditor->RevealLocation(Line, Column);
}

void SVerseCodePanel::ReloadSourceText()
{
	TextEditor->ReloadFromDisk();
}

void SVerseCodePanel::ReloadTrees()
{
	StaleTrees = EVerseCodeStaleTrees::All;
	ReloadShownTree();
}

void SVerseCodePanel::ReloadShownTree()
{
	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const FVerseCodeModel* CodeModel = CodeModelSubsystem != nullptr ? &CodeModelSubsystem->GetCodeModel() : nullptr;

	// No AST or VST for anything the last build did not produce from source (a digest-loaded definition has
	// none), and no Model text for a path the model has no class at: say so rather than show a blank pane.
	switch (ActiveTab)
	{
	case EVerseCodeTab::Text:
		return;
	case EVerseCodeTab::Ast:
		if (EnumHasAnyFlags(StaleTrees, EVerseCodeStaleTrees::Ast))
		{
			EnumRemoveFlags(StaleTrees, EVerseCodeStaleTrees::Ast);
			const FString AstText = CodeModel != nullptr ? CodeModel->Debug().PrintAst(VersePath) : FString();
			AstTextBox->SetText(AstText.IsEmpty() ? LOCTEXT("NoAst", "No AST for this Verse path.") : FText::FromString(AstText));
		}
		return;
	case EVerseCodeTab::Vst:
		if (EnumHasAnyFlags(StaleTrees, EVerseCodeStaleTrees::Vst))
		{
			EnumRemoveFlags(StaleTrees, EVerseCodeStaleTrees::Vst);
			const FString VstText = CodeModel != nullptr ? CodeModel->Debug().PrintVst(VersePath) : FString();
			VstTextBox->SetText(VstText.IsEmpty() ? LOCTEXT("NoVst", "No VST for this Verse path.") : FText::FromString(VstText));
		}
		return;
	case EVerseCodeTab::Model:
		if (EnumHasAnyFlags(StaleTrees, EVerseCodeStaleTrees::Model))
		{
			EnumRemoveFlags(StaleTrees, EVerseCodeStaleTrees::Model);
			const FString ModelText = CodeModel != nullptr ? UE::VerseCodeModelDebugger::PrintFunctionBodies(*CodeModel, VersePath) : FString();
			ModelTextBox->SetText(ModelText.IsEmpty() ? LOCTEXT("NoModel", "No class at this Verse path in the code model.") : FText::FromString(ModelText));
		}
		return;
	}

	checkf(false, TEXT("Unhandled EVerseCodeTab %d"), static_cast<int32>(ActiveTab));
}

void SVerseCodePanel::SetOnVerseFileSaved(FOnVerseFileSaved InDelegate)
{
	// Both names are typedefs of the same TDelegate, so this forwards rather than wraps.
	TextEditor->SetOnVerseFileSaved(MoveTemp(InDelegate));
}

bool SVerseCodePanel::HasUnsavedTextEdits() const
{
	return TextEditor->HasUnsavedEdits();
}

bool SVerseCodePanel::HasUnsavedTextEditsOutsideDocument() const
{
	return TextEditor->HasUnsavedEditsOutsideDocument();
}

bool SVerseCodePanel::HasTextDocument() const
{
	return TextEditor->HasDocument();
}

void SVerseCodePanel::SetOnUnsavedEditsChanged(FOnUnsavedEditsChanged InDelegate)
{
	TextEditor->SetOnUnsavedEditsChanged(MoveTemp(InDelegate));
}

void SVerseCodePanel::SetModelPreview(const FString& InText, const FText& InNotice)
{
	TextEditor->SetModelPreview(InText, InNotice);
}

void SVerseCodePanel::ClearModelPreview()
{
	TextEditor->ClearModelPreview();
}

void SVerseCodePanel::SetNotice(const FText& InNotice)
{
	TextEditor->SetNotice(InNotice);
}

bool SVerseCodePanel::IsTextReadByModel() const
{
	return TextEditor->IsTextReadByModel();
}

FText SVerseCodePanel::GetTextProblem() const
{
	return TextEditor->GetTextProblem();
}

void SVerseCodePanel::SetOnTextStateChanged(FOnTextStateChanged InDelegate)
{
	// Both names are typedefs of the same TDelegate, so this forwards rather than wraps.
	TextEditor->SetOnTextStateChanged(MoveTemp(InDelegate));
}

EVerseCodeTab SVerseCodePanel::GetActiveTab() const
{
	return ActiveTab;
}

int32 SVerseCodePanel::GetActiveTabIndex() const
{
	return static_cast<int32>(ActiveTab);
}

void SVerseCodePanel::OnTabChanged(EVerseCodeTab NewTab)
{
	ActiveTab = NewTab;
	ReloadShownTree();
}

#undef LOCTEXT_NAMESPACE
