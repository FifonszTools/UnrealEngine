// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Views/SVerseCodeTextSearchWidget.h"

#include "Containers/UnrealString.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/SBoxPanel.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelTextEditor"

void SVerseCodeTextSearchWidget::Construct(const FArguments& InArgs)
{
	SearchBox = SNew(SSearchBox)
		.HintText(LOCTEXT("SearchHint", "Search For Text"))
		.OnTextChanged(InArgs._OnTextChanged)
		.OnTextCommitted(InArgs._OnTextCommitted)
		.SearchResultData(InArgs._SearchResultData)
		.SelectAllTextWhenFocused(true)
		.DelayChangeNotificationsWhileTyping(true)
		.MinDesiredWidth(200)
		.OnSearch(InArgs._OnResultNavigationButtonClicked);

	ChildSlot
	.Padding(6.0f)
	[
		SearchBox.ToSharedRef()
	];
}

void SVerseCodeTextSearchWidget::FocusSearchBox() const
{
	FSlateApplication::Get().SetKeyboardFocus(SearchBox, EFocusCause::SetDirectly);
}

void SVerseCodeTextSearchWidget::TriggerSearch(const FText& InNewSearchText) const
{
	FocusSearchBox();

	// The text layout searches one line at a time, so a multi-line selection is flattened first.
	FString SingleLineString = InNewSearchText.ToString();
	SingleLineString.GetCharArray().RemoveAll([](const TCHAR InChar)
	{
		return InChar != 0 && FChar::IsLinebreak(InChar);
	});

	// Cleared first so the same text searches again from the current position.
	SearchBox->SetText(FText::GetEmpty());
	SearchBox->SetText(InNewSearchText.IsEmpty() ? LastSearchedText : FText::FromString(SingleLineString));
	SearchBox->SelectAllText();
}

void SVerseCodeTextSearchWidget::ClearSearchText()
{
	LastSearchedText = SearchBox->GetText();
	SearchBox->SetText(FText::GetEmpty());
}

#undef LOCTEXT_NAMESPACE
