// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"
#include "Math/Color.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"

#define UE_API VERSECODEMODELWIDGETS_API

class SWidget;

DECLARE_DELEGATE_OneParam(FOnVerseColorPreviewed, const TOptional<FLinearColor>& /*Color*/);
DECLARE_DELEGATE_OneParam(FOnVerseColorCommitted, FLinearColor /*Color*/);

/** What FVerseColorPicker::Open opens the colour picker on, and what it tells its caller. */
struct FVerseColorPickerArgs
{
	FLinearColor InitialColor = FLinearColor::White;

	bool bUseAlpha = true;

	/** The widget the picker's window is parented to. Null leaves the choice to the picker. */
	TSharedPtr<SWidget> ParentWidget;

	/**
	 * Each colour as it is picked, also while the pointer is dragged over the wheel, for showing it before it is
	 * kept. Then once with no colour when the picker closes on a colour that is not kept: after Cancel, or back on
	 * the initial colour.
	 */
	FOnVerseColorPreviewed OnPreviewed;

	/**
	 * Once, when the picker closes on a colour other than the initial one. Closed by OK or by its window's own
	 * button, the picker keeps its colour; only Cancel gives it up.
	 */
	FOnVerseColorCommitted OnCommitted;

	/** The picker closed, however it did. Raised last. */
	FSimpleDelegate OnClosed;
};

/** The editor's colour picker, for a value that is given its colour once and not at every step of a drag. */
class FVerseColorPicker
{
public:
	/**
	 * Opens the colour picker. The delegates are held until it closes, so they are raised even when the widget that
	 * opened it is gone by then: bind them to what should outlive the picker.
	 */
	UE_API static void Open(const FVerseColorPickerArgs& Args);
};

#undef UE_API
