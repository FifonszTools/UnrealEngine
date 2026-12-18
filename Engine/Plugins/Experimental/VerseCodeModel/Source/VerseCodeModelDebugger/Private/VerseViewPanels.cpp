// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseViewPanels.h"

#include "Containers/Set.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/Text.h"
#include "Layout/Margin.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateTypes.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelDebugger"

namespace VerseViewPanelsPrivate
{

static TSet<FName> HiddenPanelNames;

} // namespace VerseViewPanelsPrivate

namespace UE::VerseCodeModelDebugger
{

const FName ModulePanelName("VerseClassView.Module");
const FName CodePanelName("VerseClassView.Code");
const FName DetailsPanelName("VerseClassView.Details");

bool IsViewPanelHidden(FName PanelName)
{
	return VerseViewPanelsPrivate::HiddenPanelNames.Contains(PanelName);
}

void SetViewPanelHidden(FName PanelName, bool bIsHidden)
{
	if (bIsHidden)
	{
		VerseViewPanelsPrivate::HiddenPanelNames.Add(PanelName);
	}
	else
	{
		VerseViewPanelsPrivate::HiddenPanelNames.Remove(PanelName);
	}
}

EVisibility GetViewPanelVisibility(FName PanelName)
{
	return IsViewPanelHidden(PanelName) ? EVisibility::Collapsed : EVisibility::Visible;
}

TSharedRef<SWidget> MakeViewPanelToggle(FName PanelName, const FText& Label, FSimpleDelegate OnToggled)
{
	return SNew(SCheckBox)
		.Style(FAppStyle::Get(), "ToggleButtonCheckbox")
		.IsChecked_Lambda([PanelName]()
			{
				return IsViewPanelHidden(PanelName) ? ECheckBoxState::Unchecked : ECheckBoxState::Checked;
			})
		.OnCheckStateChanged_Lambda([PanelName, OnToggled](ECheckBoxState NewState)
			{
				SetViewPanelHidden(PanelName, NewState != ECheckBoxState::Checked);
				OnToggled.ExecuteIfBound();
			})
		.ToolTipText(FText::Format(LOCTEXT("PanelToggleToolTip", "Show or hide the {0} panel. The choice is kept for the paths shown next."), Label))
		[
			SNew(STextBlock)
			.Margin(FMargin(6.0f, 1.0f))
			.Text(Label)
		];
}

TSharedRef<SWidget> MakeCodePanelToggle()
{
	return MakeViewPanelToggle(CodePanelName, LOCTEXT("CodePanelToggle", "Code"));
}

TSharedRef<SWidget> MakeDetailsPanelToggle()
{
	return MakeViewPanelToggle(DetailsPanelName, LOCTEXT("DetailsPanelToggle", "Details"));
}

} // namespace UE::VerseCodeModelDebugger

#undef LOCTEXT_NAMESPACE
