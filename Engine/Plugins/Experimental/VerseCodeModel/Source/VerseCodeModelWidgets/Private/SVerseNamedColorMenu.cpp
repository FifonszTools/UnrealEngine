// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseNamedColorMenu.h"

#include "Containers/Array.h"
#include "Framework/Application/SlateApplication.h"
#include "InputCoreTypes.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Colors/SColorBlock.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "VerseNamedColorMenu"

void SVerseNamedColorMenu::Construct(const FArguments& InArgs)
{
	CurrentName = InArgs._CurrentName;
	OnGetSwatchColor = InArgs._OnGetSwatchColor;
	OnHovered = InArgs._OnHovered;
	OnPicked = InArgs._OnPicked;

	ChildSlot
	[
		SNew(SBox)
		.WidthOverride(240.0f)
		.MaxDesiredHeight(320.0f)
		.Padding(4.0f)
		[
			SNew(SVerticalBox)

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 4.0f)
			[
				SAssignNew(SearchBox, SSearchBox)
				.HintText(LOCTEXT("SearchHint", "Search named colours"))
				// The box waits a quarter of a second by default, and Enter picks the first row: it has to be the first that matches.
				.DelayChangeNotificationsWhileTyping(false)
				.OnTextChanged_Lambda([this](const FText& Text)
					{
						ShowRows(Text.ToString());
					})
				.OnTextCommitted(this, &SVerseNamedColorMenu::HandleSearchCommitted)
				// The box takes Escape for itself and only gives up the keyboard, so the menu never sees the key.
				.OnKeyDownHandler_Lambda([this](const FGeometry& Geometry, const FKeyEvent& KeyEvent)
					{
						return OnKeyDown(Geometry, KeyEvent);
					})
			]

			+ SVerticalBox::Slot()
			.FillHeight(1.0f)
			[
				SNew(SScrollBox)

				+ SScrollBox::Slot()
				[
					SAssignNew(Rows, SVerticalBox)
				]
			]
		]
	];

	ShowRows(FString());
}

FReply SVerseNamedColorMenu::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() == EKeys::Escape)
	{
		FSlateApplication::Get().DismissMenuByWidget(AsShared());
		return FReply::Handled();
	}
	return FReply::Unhandled();
}

TSharedPtr<SWidget> SVerseNamedColorMenu::GetWidgetToFocus() const
{
	return SearchBox;
}

void SVerseNamedColorMenu::ShowRows(const FString& Filter)
{
	const TArray<const FVerseNamedColor*> Shown = FVerseNamedColors::Filter(FVerseNamedColors::List(), Filter);

	FirstShown = Shown.IsEmpty() ? nullptr : Shown[0];

	Rows->ClearChildren();
	for (const FVerseNamedColor* Color : Shown)
	{
		Rows->AddSlot()
			.AutoHeight()
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.ContentPadding(FMargin(4.0f, 2.0f))
				.OnHovered_Lambda([this, Color]()
					{
						OnHovered.ExecuteIfBound(*Color);
					})
				.OnClicked_Lambda([this, Color]()
					{
						OnPicked.ExecuteIfBound(*Color);
						return FReply::Handled();
					})
				[
					SNew(SHorizontalBox)

					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0.0f, 0.0f, 6.0f, 0.0f)
					[
						SNew(SColorBlock)
						.Color(OnGetSwatchColor.IsBound() ? OnGetSwatchColor.Execute(*Color) : FLinearColor(Color->Hex))
						.Size(FVector2D(16.0, 16.0))
					]

					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.Text(FText::FromString(Color->Name))
						.Font(Color->Name == CurrentName ? FAppStyle::GetFontStyle("BoldFont") : FAppStyle::GetFontStyle("NormalFont"))
					]
				]
			];
	}

	if (Shown.IsEmpty())
	{
		Rows->AddSlot()
			.AutoHeight()
			.Padding(4.0f)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("NoMatch", "No named colour has that in its name."))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.AutoWrapText(true)
			];
	}
}

void SVerseNamedColorMenu::HandleSearchCommitted(const FText& Text, ETextCommit::Type CommitType)
{
	if (CommitType == ETextCommit::OnEnter && FirstShown)
	{
		OnPicked.ExecuteIfBound(*FirstShown);
	}
}

#undef LOCTEXT_NAMESPACE
