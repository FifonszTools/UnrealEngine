// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseNamedColorComboButton.h"

#include "Styling/SlateColor.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "VerseNamedColorComboButton"

void SVerseNamedColorComboButton::Construct(const FArguments& InArgs)
{
	CurrentName = InArgs._CurrentName;
	OnGetSwatchColor = InArgs._OnGetSwatchColor;
	OnHovered = InArgs._OnHovered;
	OnPicked = InArgs._OnPicked;
	OnClosedWithoutPick = InArgs._OnClosedWithoutPick;

	ChildSlot
	[
		SAssignNew(ComboButton, SComboButton)
		.OnGetMenuContent(this, &SVerseNamedColorComboButton::MakeMenu)
		.OnMenuOpenChanged(this, &SVerseNamedColorComboButton::HandleMenuOpenChanged)
		.ButtonContent()
		[
			SNew(STextBlock)
			.Text(CurrentName.IsEmpty() ? LOCTEXT("NoNamedColor", "named colour") : FText::FromString(CurrentName))
			.ColorAndOpacity(CurrentName.IsEmpty() ? FSlateColor::UseSubduedForeground() : FSlateColor::UseForeground())
		]
	];
}

TSharedRef<SWidget> SVerseNamedColorComboButton::MakeMenu()
{
	const TSharedRef<SVerseNamedColorMenu> Menu = SNew(SVerseNamedColorMenu)
		.CurrentName(CurrentName)
		.OnGetSwatchColor(OnGetSwatchColor)
		.OnHovered(OnHovered)
		.OnPicked(this, &SVerseNamedColorComboButton::HandlePicked);
	ComboButton->SetMenuContentWidgetToFocus(Menu->GetWidgetToFocus());
	return Menu;
}

void SVerseNamedColorComboButton::HandlePicked(const FVerseNamedColor& Color)
{
	// The pick may end in this button being replaced, and the list still has to close.
	const TSharedRef<SWidget> KeepAlive = AsShared();
	if (Color.Name != CurrentName)
	{
		bIsPicked = true;
		OnPicked.ExecuteIfBound(Color);
	}
	ComboButton->SetIsOpen(false);
}

void SVerseNamedColorComboButton::HandleMenuOpenChanged(bool bIsOpen)
{
	if (!bIsOpen && !bIsPicked)
	{
		OnClosedWithoutPick.ExecuteIfBound();
	}
	bIsPicked = false;
}

#undef LOCTEXT_NAMESPACE
