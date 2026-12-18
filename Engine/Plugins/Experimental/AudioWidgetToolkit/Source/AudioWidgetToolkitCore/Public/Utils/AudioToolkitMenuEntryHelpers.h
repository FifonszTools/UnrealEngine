// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Delegates/Delegate.h"
#include "Framework/MultiBox/NewMenuDelegate.h"
#include "Framework/SlateDelegates.h"
#include "Internationalization/Text.h"
#include "Layout/Visibility.h"
#include "Math/Color.h"
#include "Misc/Attribute.h"
#include "Misc/Optional.h"
#include "Settings/AudioToolkitContextMenuLayoutSettings.h"
#include "Templates/SharedPointer.h"
#include "Widgets/Input/SSpinBox.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

class FMenuBuilder;
struct FPointerEvent;
class SWidget;

/**
 * Context-menu rows styled like the menu's own entries: a gutter holding the check box, then a label column and a control
 * column. The spin box rows of a menu section share the label column, as wide as their widest label, so their spin boxes
 * line up; the layout settings give the least widths. The control column stretches to the menu's width. Each row ends
 * with a reset button, shown while the value differs from its reset value; rows without a reset value keep the space so
 * the reset buttons still line up. Check-box rows highlight on hover and toggle when clicked anywhere. Choice submenu rows
 * open a submenu of options, and their reset button sits left of the submenu arrow. The menu's search finds a row by the
 * label it had when the menu was built.
 *
 * Rows pad and style themselves from FCoreStyle's "Menu" styles, so they line up with the menu's own entries only in a
 * menu built with FCoreStyle and the "Menu" style name.
 *
 * Values and reset values are attributes. A value passed unbound is kept by the row, which updates it on each change, so
 * the row still shows its own changes. Bind reset values with MakeResetValue so settings pushed while the menu is open
 * move them too.
 */
namespace UE::Audio::WidgetToolkit::MenuEntryHelpers
{
	// Construction parameters for a labelled spin-box row.
	struct FAudioToolkitSpinBoxMenuEntryParams
	{
		TAttribute<FText> Label;
		FText ToolTip;
		TAttribute<float> MinValue = 0.0f;
		TAttribute<float> MaxValue = 1.0f;
		TAttribute<float> Delta = 0.01f;

		// Most decimal places shown. Read once, when the row is built: the spin box does not follow a bound value.
		int32 FractionalDigits = 2;

		// Fewest decimal places shown, so trailing zeros past it are dropped. Unset always shows FractionalDigits. Read once,
		// when the row is built.
		TOptional<int32> MinFractionalDigits;

		TAttribute<float> Value = 0.0f;
		SSpinBox<float>::FOnValueChanged OnValueChanged;
		TAttribute<TOptional<float>> ResetValue;

		// Performs the reset in place of passing ResetValue to OnValueChanged, for a value whose reset can move other values.
		// While bound, the reset button compares with ResetValue as given rather than held to the current bounds.
		// Requires a bound Value, since the row reads the reset value back from it.
		FSimpleDelegate OnReset;

		// Fired once an edit is done (Enter, focus loss, the end of a drag, or a reset), after OnValueChanged has the value.
		// While bound, the spin box takes no mouse wheel, whose steps would end no edit.
		FSimpleDelegate OnEditFinished;
	};

	// Construction parameters for a color swatch row.
	struct FAudioToolkitColorMenuEntryParams
	{
		FText Label;
		FText ToolTip;
		TAttribute<FLinearColor> Color;
		FOnLinearColorValueChanged OnColorCommitted;

		// Fired once an edit is done: when the picker closes, or after a reset.
		FSimpleDelegate OnColorEditFinished;

		TAttribute<TOptional<FLinearColor>> ResetColor;

		// Commits the color on mouse release only, not on each move of a drag in the picker.
		bool bOnlyRefreshOnMouseUp = false;
	};

	// Construction parameters for a check-box row.
	struct FAudioToolkitCheckBoxMenuEntryParams
	{
		FText Label;
		FText ToolTip;
		TAttribute<bool> IsChecked = false;
		TDelegate<void(bool)> OnCheckedChanged;
		TAttribute<TOptional<bool>> ResetValue;
	};

	// Construction parameters for a choice of options, one of which is selected.
	struct FAudioToolkitChoiceMenuEntryParams
	{
		FText Label;
		FText ToolTip;
		TArray<FText> Options;
		TAttribute<int32> SelectedIndex = 0;
		TDelegate<void(int32)> OnSelected;
		TAttribute<TOptional<int32>> ResetIndex;
	};

	// Adds a color swatch row that opens the color picker when clicked.
	UE_API void AddColorMenuEntry(
		const FText& InLabel,
		const TAttribute<FLinearColor>& InColor,
		const FOnLinearColorValueChanged& InOnColorCommitted,
		const TSharedRef<SWidget>& InParentWidget,
		FMenuBuilder& OutMenuBuilder,
		const FAudioToolkitContextMenuLayoutSettings& InLayout = {},
		const TAttribute<TOptional<FLinearColor>>& InResetColor = {});

	// Adds a color swatch row from InParams, which also carry the edit-finished delegate and the mouse-up commit option.
	UE_API void AddColorMenuEntry(const FAudioToolkitColorMenuEntryParams& InParams, const TSharedRef<SWidget>& InParentWidget, FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout = {});

	// Adds a labelled spin-box row.
	UE_API void AddSpinBoxMenuEntry(const FAudioToolkitSpinBoxMenuEntryParams& InParams, FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout = {});

	// Adds a check-box row.
	UE_API void AddCheckBoxMenuEntry(const FAudioToolkitCheckBoxMenuEntryParams& InParams, FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout = {});

	// Adds a labelled row of segmented buttons, one per option.
	UE_API void AddChoiceMenuEntry(const FAudioToolkitChoiceMenuEntryParams& InParams, FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout = {});

	// Adds a labelled row that opens a submenu listing the options with a check on the selected one, as the AudioWidgets analyzers show their Analyzer Settings.
	// The submenu stays open after a pick when the menu does.
	// The row is hidden while InVisibility is not Visible, for a choice that only applies in some states.
	UE_API void AddChoiceSubMenuEntry(const FAudioToolkitChoiceMenuEntryParams& InParams, FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout = {}, const TAttribute<EVisibility>& InVisibility = EVisibility::Visible);

	// Adds an entry that opens InSubMenu, with its label lined up with the rows' labels. The submenu closes after a
	// selection when the menu does.
	UE_API void AddSubMenuEntry(const FText& InLabel, const FNewMenuDelegate& InSubMenu, FMenuBuilder& OutMenuBuilder);

	// Opens InMenu as InOwner's context menu at the mouse.
	UE_API void PushContextMenu(const TSharedRef<SWidget>& InOwner, const FPointerEvent& InMouseEvent, const TSharedRef<SWidget>& InMenu);

	// A reset value read each time the menu draws, from InGetter. InGetter only runs while InOwner is alive.
	template <typename ValueType, typename OwnerType, typename GetterType>
	TAttribute<TOptional<ValueType>> MakeResetValue(OwnerType* InOwner, GetterType InGetter)
	{
		return TAttribute<TOptional<ValueType>>::CreateSPLambda(InOwner, [InGetter]()
		{
			return TOptional<ValueType>(InGetter());
		});
	}
}

#undef UE_API
