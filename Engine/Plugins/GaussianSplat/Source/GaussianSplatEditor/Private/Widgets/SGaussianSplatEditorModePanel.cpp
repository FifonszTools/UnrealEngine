// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/SGaussianSplatEditorModePanel.h"

#include "GaussianSplatEditSession.h"
#include "GaussianSplatEditorEdMode.h"

#include "ScopedTransaction.h"
#include "Styling/AppStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SGaussianSplatEditorModePanel"

namespace GaussianSplatEditorModePanelPrivate
{
	const FMargin StandardPadding(5.0f, 2.0f);
	const FMargin SectionPadding(0.0f, 0.0f, 0.0f, 1.0f);

	TSharedRef<SWidget> MakeSection(const FText& Title, const TSharedRef<SWidget>& Body)
	{
		return SNew(SExpandableArea)
			.AreaTitle(Title)
			.AreaTitleFont(FAppStyle::GetFontStyle("DetailsView.CategoryFontStyle"))
			.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryTop"))
			.BodyBorderImage(FAppStyle::GetNoBrush())
			.HeaderPadding(FMargin(4.0f, 5.0f))
			.Padding(FMargin(0.0f, 2.0f))
			.BodyContent()
			[
				Body
			];
	}

	TSharedRef<SWidget> MakeButton(const FText& Text, const FText& ToolTip, FOnClicked OnClicked, TAttribute<bool> IsEnabled)
	{
		return SNew(SButton)
			.HAlign(HAlign_Center)
			.Text(Text)
			.ToolTipText(ToolTip)
			.OnClicked(MoveTemp(OnClicked))
			.IsEnabled(MoveTemp(IsEnabled));
	}

	TSharedRef<SWidget> MakeCheckBox(const FText& Text, const FText& ToolTip, TAttribute<ECheckBoxState> IsChecked, FOnCheckStateChanged OnCheckStateChanged)
	{
		return SNew(SCheckBox)
			.ToolTipText(ToolTip)
			.IsChecked(MoveTemp(IsChecked))
			.OnCheckStateChanged(MoveTemp(OnCheckStateChanged))
			[
				SNew(STextBlock)
				.Text(Text)
			];
	}

	ECheckBoxState ToCheckBoxState(bool bChecked)
	{
		return bChecked ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
	}
}

void SGaussianSplatEditorModePanel::Construct(const FArguments& InArgs)
{
	using namespace GaussianSplatEditorModePanelPrivate;

	WeakMode = InArgs._Mode;

	ChildSlot
	[
		SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(StandardPadding)
		[
			SNew(STextBlock)
			.AutoWrapText(true)
			.Text(this, &SGaussianSplatEditorModePanel::GetCannotEditText)
			.Visibility(this, &SGaussianSplatEditorModePanel::GetCannotEditVisibility)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(SectionPadding)
		[
			SNew(SBox)
			.Visibility(this, &SGaussianSplatEditorModePanel::GetBrushVisibility)
			[
				MakeSection(
					LOCTEXT("BrushHeader", "Brush"),
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.FillWidth(0.5f)
					.Padding(StandardPadding)
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("BrushRadius", "Brush Radius"))
					]
					+ SHorizontalBox::Slot()
					.FillWidth(0.5f)
					.Padding(StandardPadding)
					[
						SNew(SNumericEntryBox<float>)
						.AllowSpin(true)
						.MinValue(0.0f)
						.MaxValue(65536.0f)
						.MaxSliderValue(4096.0f)
						.MinDesiredValueWidth(50.0f)
						.SliderExponent(3.0f)
						.Value(this, &SGaussianSplatEditorModePanel::GetBrushRadius)
						.OnValueChanged(this, &SGaussianSplatEditorModePanel::SetBrushRadius)
					])
			]
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(SectionPadding)
		[
			MakeSection(
				LOCTEXT("VisibilityHeader", "Visibility"),
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(0.5f)
				.Padding(StandardPadding)
				[
					MakeButton(
						LOCTEXT("ResetVisibility", "Reset Visibility"),
						LOCTEXT("ResetVisibilityTooltip", "Shows every hidden splat. Takes effect on the asset when applied."),
						FOnClicked::CreateSP(this, &SGaussianSplatEditorModePanel::ResetVisibility),
						TAttribute<bool>::CreateSP(this, &SGaussianSplatEditorModePanel::HasWorkingHiddenSplats))
				]
				+ SHorizontalBox::Slot()
				.FillWidth(0.5f)
				.Padding(StandardPadding)
				[
					MakeButton(
						LOCTEXT("CropToSelection", "Crop To Selection"),
						LOCTEXT("CropToSelectionTooltip", "Hides every splat that is not selected. Takes effect on the asset when applied."),
						FOnClicked::CreateSP(this, &SGaussianSplatEditorModePanel::CropToSelection),
						TAttribute<bool>::CreateSP(this, &SGaussianSplatEditorModePanel::HasSelectedVisibleSplats))
				])
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(SectionPadding)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(0.5f)
			.Padding(StandardPadding)
			[
				SNew(SButton)
				.HAlign(HAlign_Center)
				.Text(this, &SGaussianSplatEditorModePanel::GetApplyText)
				.ToolTipText(LOCTEXT("ApplyTooltip", "Writes the pending visibility changes to the asset, which rebuilds its runtime data without the hidden splats."))
				.OnClicked(this, &SGaussianSplatEditorModePanel::Apply)
				.IsEnabled(TAttribute<bool>::CreateSP(this, &SGaussianSplatEditorModePanel::HasPendingChanges))
			]
			+ SHorizontalBox::Slot()
			.FillWidth(0.5f)
			.Padding(StandardPadding)
			[
				MakeButton(
					LOCTEXT("Revert", "Revert"),
					LOCTEXT("RevertTooltip", "Discards the pending visibility changes."),
					FOnClicked::CreateSP(this, &SGaussianSplatEditorModePanel::Revert),
					TAttribute<bool>::CreateSP(this, &SGaussianSplatEditorModePanel::HasPendingChanges))
			]
		]
	];
}

UGaussianSplatEditSession* SGaussianSplatEditorModePanel::GetEditSession() const
{
	const UGaussianSplatEditorEdMode* Mode = WeakMode.Get();
	return Mode ? Mode->GetEditSession() : nullptr;
}

bool SGaussianSplatEditorModePanel::CanEditSplats() const
{
	const UGaussianSplatEditorEdMode* Mode = WeakMode.Get();
	return Mode && Mode->CanEditSplats();
}

bool SGaussianSplatEditorModePanel::HasSelectedVisibleSplats() const
{
	const UGaussianSplatEditSession* EditSession = GetEditSession();
	return EditSession && EditSession->HasSelectedVisibleSplats();
}

bool SGaussianSplatEditorModePanel::HasWorkingHiddenSplats() const
{
	const UGaussianSplatEditSession* EditSession = GetEditSession();
	return EditSession && EditSession->HasWorkingHiddenSplats();
}

bool SGaussianSplatEditorModePanel::HasPendingChanges() const
{
	const UGaussianSplatEditSession* EditSession = GetEditSession();
	return EditSession && EditSession->HasPendingChanges();
}

FText SGaussianSplatEditorModePanel::GetCannotEditText() const
{
	FText Reason;
	if (const UGaussianSplatEditorEdMode* Mode = WeakMode.Get())
	{
		Mode->CanEditSplats(&Reason);
	}
	return Reason;
}

EVisibility SGaussianSplatEditorModePanel::GetCannotEditVisibility() const
{
	return CanEditSplats() ? EVisibility::Collapsed : EVisibility::Visible;
}

EVisibility SGaussianSplatEditorModePanel::GetBrushVisibility() const
{
	const UGaussianSplatEditorEdMode* Mode = WeakMode.Get();
	return Mode && Mode->IsPaintToolActive() ? EVisibility::Visible : EVisibility::Collapsed;
}

FText SGaussianSplatEditorModePanel::GetApplyText() const
{
	const UGaussianSplatEditSession* EditSession = GetEditSession();
	const int64 NumHides = EditSession ? EditSession->GetNumPendingHides() : 0;
	const int64 NumUnhides = EditSession ? EditSession->GetNumPendingUnhides() : 0;
	return (NumHides > 0 || NumUnhides > 0)
		? FText::Format(LOCTEXT("ApplyCount", "Apply ({0} to hide, {1} to show)"), FText::AsNumber(NumHides), FText::AsNumber(NumUnhides))
		: LOCTEXT("Apply", "Apply");
}

EVisibility SGaussianSplatEditorModePanel::GetPreviewResultNoteVisibility() const
{
	const UGaussianSplatEditSession* EditSession = GetEditSession();
	return EditSession && EditSession->IsPreviewingResult() && EditSession->HasPendingChanges() ? EVisibility::Visible : EVisibility::Collapsed;
}

TOptional<float> SGaussianSplatEditorModePanel::GetBrushRadius() const
{
	const UGaussianSplatEditorEdMode* Mode = WeakMode.Get();
	return Mode ? TOptional<float>(Mode->GetBrushRadius()) : TOptional<float>();
}

void SGaussianSplatEditorModePanel::SetBrushRadius(float Value)
{
	if (UGaussianSplatEditorEdMode* Mode = WeakMode.Get())
	{
		Mode->SetBrushRadius(Value);
	}
}

FReply SGaussianSplatEditorModePanel::ResetVisibility()
{
	if (UGaussianSplatEditSession* EditSession = GetEditSession())
	{
		const FScopedTransaction Transaction(LOCTEXT("ResetVisibilityTransaction", "Reset Splat Visibility"));
		EditSession->ResetVisibility();
	}
	return FReply::Handled();
}

FReply SGaussianSplatEditorModePanel::CropToSelection()
{
	if (UGaussianSplatEditSession* EditSession = GetEditSession())
	{
		const FScopedTransaction Transaction(LOCTEXT("CropToSelectionTransaction", "Crop To Selected Splats"));
		EditSession->InvertSelection();
		EditSession->HideSelected();
	}
	return FReply::Handled();
}

FReply SGaussianSplatEditorModePanel::Apply()
{
	if (UGaussianSplatEditorEdMode* Mode = WeakMode.Get())
	{
		Mode->ApplyPendingChanges();
	}
	return FReply::Handled();
}

FReply SGaussianSplatEditorModePanel::Revert()
{
	if (UGaussianSplatEditSession* EditSession = GetEditSession())
	{
		const FScopedTransaction Transaction(LOCTEXT("RevertTransaction", "Revert Splat Visibility"));
		EditSession->Revert();
	}
	return FReply::Handled();
}

#undef LOCTEXT_NAMESPACE
