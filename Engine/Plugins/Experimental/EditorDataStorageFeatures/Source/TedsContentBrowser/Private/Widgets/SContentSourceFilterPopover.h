// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/Optional.h"
#include "Styling/SlateTypes.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/SListView.h"

class ITableRow;
class STableViewBase;

namespace TedsContentBrowser::Private
{
	class FContentSourceSearch;

	/**
	 * A filter popover of the search: a search text, the query keys of the content source on the left, and the values of the selected
	 * key on the right, each with a check box which adds or removes its badge, or its query of EditedQueries
	 */
	class SContentSourceFilterPopover final : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SContentSourceFilterPopover)
			: _bHidesRows(false)
		{}
			// The key selected first
			SLATE_ARGUMENT(FString, InitialKey)

			// True to add badges which hide their rows, such as "not(type:mesh)"
			SLATE_ARGUMENT(bool, bHidesRows)

			// When set, the check boxes add and remove the queries of this list, as for a pill, instead of the badges of the search
			SLATE_ARGUMENT(TSharedPtr<TArray<FString>>, EditedQueries)

			// When bound, Done and Enter call it instead of closing the menu
			SLATE_EVENT(FSimpleDelegate, OnDone)

			// The text of the Done button
			SLATE_ARGUMENT(FText, DoneText)
		SLATE_END_ARGS()

		// Returns the label of a key: "<access>" reads "Access"
		static FString MakeKeyLabel(const FString& Key);

		void Construct(const FArguments& InArgs, const TSharedRef<FContentSourceSearch>& InSearch);

		// SWidget
		virtual bool SupportsKeyboardFocus() const override { return true; }
		virtual FReply OnFocusReceived(const FGeometry& MyGeometry, const FFocusEvent& InFocusEvent) override;
		virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;
		// ~SWidget

		// Shows only the keys and the values which contain Text
		void SetFilterText(const FString& Text);

		void SelectKey(const FString& Key);

		// Returns the shown keys and the shown values of the selected key
		TArray<FString> GetShownKeys() const;
		TArray<FString> GetShownValues() const;

		// Returns Checked for a value whose badge is on, Undetermined for one whose badge is off
		ECheckBoxState GetValueState(const FString& Key, const FString& Value) const;

		// Adds the badge of the value, or turns it on, or removes it
		void SetValueChecked(const FString& Key, const FString& Value, bool bChecked);

		// The sign of a value: unset when off, false when it shows its items, true when it hides them
		TOptional<bool> GetValueSign(const FString& Key, const FString& Value) const;
		void SetValueSign(const FString& Key, const FString& Value, TOptional<bool> bHides);

		// A click: on with the sign of the popover, or off. With bExcludes, as Alt+click: on with the other sign, or off
		void ToggleValue(const FString& Key, const FString& Value, bool bExcludes);

		// Removes the values of the selected key, as the Clear button does
		void ClearSelectedKey();

		// Done: calls OnDone, or closes the menu of the popover
		void Close();

	private:
		// Returns the index of the badge of Key:Value with the sign of the popover, or INDEX_NONE
		int32 FindBadge(const FString& Key, const FString& Value) const;

		// Returns the number of the values of Key which are on
		int32 CountActiveValues(const FString& Key) const;

		// Returns the index in EditedQueries of the query of Key:Value with the sign bInHidesRows, or INDEX_NONE
		int32 FindEditedQuery(const FString& Key, const FString& Value, bool bInHidesRows) const;

		// Returns true if Query of EditedQueries has the key Key, with either sign
		bool IsEditedQueryOfKey(const FString& Query, const FString& Key) const;

		void UpdateKeys();
		void UpdateValues();

		// Space toggles the selected value, Alt+Space excludes it, Enter is Done
		FReply HandleValueListKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent);

		TSharedRef<ITableRow> MakeKeyRow(TSharedPtr<FString> Key, const TSharedRef<STableViewBase>& OwnerTable);
		TSharedRef<ITableRow> MakeValueRow(TSharedPtr<FString> Value, const TSharedRef<STableViewBase>& OwnerTable);

		// The check box of a value, with an X over it while the value hides its items, and Exclude on a right-click
		TSharedRef<SWidget> MakeValueCheckBox(const FString& Key, const FString& Value, const TSharedRef<SWidget>& Label);

		TWeakPtr<FContentSourceSearch> Search;
		bool bHidesRows = false;
		TSharedPtr<TArray<FString>> EditedQueries;
		FSimpleDelegate OnDone;
		FString FilterText;
		FString SelectedKey;

		TArray<TSharedPtr<FString>> KeyItems;
		TArray<TSharedPtr<FString>> ValueItems;

		TSharedPtr<SListView<TSharedPtr<FString>>> KeyList;
		TSharedPtr<SListView<TSharedPtr<FString>>> ValueList;
		TSharedPtr<SWidget> SearchBox;
	};
}
