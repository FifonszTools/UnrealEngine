// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Framework/SlateDelegates.h"
#include "Internationalization/Text.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/SCompoundWidget.h"

class SSearchBox;

/** The search field SVerseCodeEditorTextBox shows above its text. */
class SVerseCodeTextSearchWidget : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseCodeTextSearchWidget) {}
		SLATE_EVENT(FOnTextChanged, OnTextChanged)
		SLATE_EVENT(FOnTextCommitted, OnTextCommitted)
		SLATE_EVENT(SSearchBox::FOnSearch, OnResultNavigationButtonClicked)
		/** The "n of m" the field shows beside the text. */
		SLATE_ATTRIBUTE(TOptional<SSearchBox::FSearchResultData>, SearchResultData)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	void FocusSearchBox() const;

	/** Focuses the field and searches InNewSearchText, or the last search when it is empty. Line breaks are dropped. */
	void TriggerSearch(const FText& InNewSearchText) const;

	void ClearSearchText();

private:
	TSharedPtr<SSearchBox> SearchBox;

	/** What the field held when it was last cleared, so a search opened with nothing selected resumes it. */
	FText LastSearchedText;
};
