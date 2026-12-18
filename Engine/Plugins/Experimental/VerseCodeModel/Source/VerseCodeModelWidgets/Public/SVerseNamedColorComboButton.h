// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "SVerseNamedColorMenu.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class SComboButton;
class SWidget;

/**
 * A button that reads the named colour a value holds and opens SVerseNamedColorMenu to pick another.
 *
 * A hovered row can be shown ahead of a pick: OnHovered says which, and OnClosedWithoutPick says to give it up.
 */
class VERSECODEMODELWIDGETS_API SVerseNamedColorComboButton : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseNamedColorComboButton) {}
		/** The name the value holds now. Empty when the value is no named colour. */
		SLATE_ARGUMENT(FString, CurrentName)

		/** What a row's swatch draws for its colour. Unbound draws the sRGB colour the name stands for. */
		SLATE_EVENT(FOnGetVerseNamedColorSwatch, OnGetSwatchColor)

		/** The pointer came over a row of the open list. */
		SLATE_EVENT(FOnVerseNamedColor, OnHovered)

		/** A colour other than the current one was picked. The list closes after it. */
		SLATE_EVENT(FOnVerseNamedColor, OnPicked)

		/** The list closed with OnPicked not raised: by Escape, by a click elsewhere, or on the current colour. */
		SLATE_EVENT(FSimpleDelegate, OnClosedWithoutPick)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

private:
	TSharedRef<SWidget> MakeMenu();
	void HandlePicked(const FVerseNamedColor& Color);
	void HandleMenuOpenChanged(bool bIsOpen);

	FString CurrentName;
	FOnGetVerseNamedColorSwatch OnGetSwatchColor;
	FOnVerseNamedColor OnHovered;
	FOnVerseNamedColor OnPicked;
	FSimpleDelegate OnClosedWithoutPick;

	TSharedPtr<SComboButton> ComboButton;

	/** Whether the open list raised OnPicked, so that its closing is not taken for a pick given up. */
	bool bIsPicked = false;
};
