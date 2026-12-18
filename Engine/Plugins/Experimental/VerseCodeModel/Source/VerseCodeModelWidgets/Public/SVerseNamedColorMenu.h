// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Math/Color.h"
#include "Templates/SharedPointer.h"
#include "Types/SlateEnums.h"
#include "VerseNamedColors.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class SVerticalBox;
class SWidget;

DECLARE_DELEGATE_OneParam(FOnVerseNamedColor, const FVerseNamedColor& /*Color*/);
DECLARE_DELEGATE_RetVal_OneParam(FLinearColor, FOnGetVerseNamedColorSwatch, const FVerseNamedColor& /*Color*/);

/**
 * The colours `/Verse.org/Colors/NamedColors` declares, as a list to pick one from: a search box over rows of a
 * swatch and a name. The rows are the names that hold what is typed, an exact match first, then the names that
 * start with it.
 */
class VERSECODEMODELWIDGETS_API SVerseNamedColorMenu : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseNamedColorMenu) {}
		/** The name the value holds now, shown in bold. Empty when the value is no named colour. */
		SLATE_ARGUMENT(FString, CurrentName)

		/**
		 * What a row's swatch draws for its colour. Unbound draws the sRGB colour the name stands for; bind it where
		 * the value the list is picked for shows the colour another way.
		 */
		SLATE_EVENT(FOnGetVerseNamedColorSwatch, OnGetSwatchColor)

		/** The pointer came over a row. */
		SLATE_EVENT(FOnVerseNamedColor, OnHovered)

		/** A row was clicked, or Enter was pressed in the search box, which picks the first row. */
		SLATE_EVENT(FOnVerseNamedColor, OnPicked)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	/** Escape closes the menu, from the search box or from a row. */
	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;

	/** The search box, which takes the keyboard when the menu opens. */
	TSharedPtr<SWidget> GetWidgetToFocus() const;

private:
	void ShowRows(const FString& Filter);

	void HandleSearchCommitted(const FText& Text, ETextCommit::Type CommitType);

	FString CurrentName;
	FOnGetVerseNamedColorSwatch OnGetSwatchColor;
	FOnVerseNamedColor OnHovered;
	FOnVerseNamedColor OnPicked;

	TSharedPtr<SWidget> SearchBox;
	TSharedPtr<SVerticalBox> Rows;

	/** The row Enter picks: the first one shown. Null when the filter leaves none. */
	const FVerseNamedColor* FirstShown = nullptr;
};
