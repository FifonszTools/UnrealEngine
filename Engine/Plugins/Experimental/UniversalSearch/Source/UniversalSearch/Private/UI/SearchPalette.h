// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "DataStorage/Handles.h"
#include "Input/Reply.h"
#include "Misc/AutomationTest.h"
#include "SearchProviderFactory.h"
#include "TypedElementUITypes.h"
#include "UI/ResultActions.h"
#include "UObject/WeakObjectPtr.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/SListView.h"

class IMenu;
class SSearchBox;

namespace UE::UniversalSearch::UI
{
	/**
	 * A popup that searches every group and runs TEDS actions on the results.
	 * Up/Down picks a result, Enter runs its default action, Tab moves to its actions and Esc closes.
	 */
	class SSearchPalette : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SSearchPalette) {}
			SLATE_EVENT(FSimpleDelegate, OnRequestClose)
			/** After OnRequestClose, when the palette closes to run an action. */
			SLATE_EVENT(FSimpleDelegate, OnActionRun)
		SLATE_END_ARGS()

		~SSearchPalette() override;

		void Construct(const FArguments& InArgs, TConstArrayView<TObjectPtr<UUniversalSearchProviderFactory>> InProviders);

		/** Opens the palette over the active window, or closes it if it's already open. Returns false if it couldn't be opened. */
		static bool Toggle(TConstArrayView<TObjectPtr<UUniversalSearchProviderFactory>> Providers);
		/** Opens the palette centered over the active window, closing an open one first. Returns false if it couldn't be opened. */
		static bool Open(TConstArrayView<TObjectPtr<UUniversalSearchProviderFactory>> Providers);
		static bool IsOpen();

		void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;
		FReply OnPreviewKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;

#if WITH_AUTOMATION_TESTS
		void SetSearchTextForTesting(const FText& Text);
		void UpdateForTesting() { UpdateResults(); }
		bool IsSearchingForTesting() const;
		TConstArrayView<UE::Editor::DataStorage::RowHandle> GetResultsForTesting() const { return Results; }
		UE::Editor::DataStorage::RowHandle GetHighlightedResultForTesting() const { return GetHighlightedResult(); }
		TArray<ResultActions::FEntry> GetActionsForTesting() const;
		bool AreActionsFocusedForTesting() const { return bActionsFocused; }
		bool HandleKeyForTesting(const FKey& Key, bool bShift = false);
		/** Whether the result's row is painted whole inside the list. */
		bool IsResultShownForTesting(UE::Editor::DataStorage::RowHandle Row) const;
		/** The height of the result's row as painted, 0 if it has none. */
		float GetResultHeightForTesting(UE::Editor::DataStorage::RowHandle Row) const;
		/** Sets the groups whose pill is on and returns the previous ones. */
		static TSet<FName> SwapPillGroupsForTesting(TSet<FName> Groups) { Swap(PillGroups, Groups); return Groups; }
#endif

	private:
		using FActionItem = TSharedPtr<ResultActions::FEntry>;

		void OnSearchTextChanged(const FText& Text);
		/** Returns true if the key was handled. */
		bool HandleKey(const FKey& Key, bool bShift);
		TSharedRef<SWidget> MakeGroupPills();
		/** The keys, and what Enter runs, under the results. */
		TSharedRef<SWidget> MakeFooter();
		/** Whether the group is searched: every group but on-demand ones when no pill is on, otherwise those whose pill is on. */
		bool IsGroupSearched(FName GroupId) const;
		void ToggleGroupPill(FName GroupId);
		void ExecuteSearch();
		void ClearSearch();
		/** After a click, which moves focus off the search box. */
		void FocusSearchBox();
		/** bForce shows the current search's results even while the previous ones are held. */
		void UpdateResults(bool bForce = false);
		void RefreshActions();

		void MoveHighlight(int32 Delta);
		/** Scrolls the highlighted result's row fully into view when it's cut off at the list's edge. True once it's fully shown. */
		bool RevealHighlightedRow();
		void SetActionsFocused(bool bFocused);
		void RunHighlighted();
		void RunAction(const ResultActions::FEntry& Entry);
		/** The action Enter runs: the highlighted one in the action list, otherwise the default one. */
		FActionItem GetEnterAction() const;

		UE::Editor::DataStorage::RowHandle GetHighlightedResult() const;
		FActionItem GetHighlightedAction() const;

		TSharedRef<ITableRow> MakeResultRow(UE::Editor::DataStorage::RowHandle Row, const TSharedRef<STableViewBase>& Owner);
		TSharedRef<ITableRow> MakeActionRow(FActionItem Item, const TSharedRef<STableViewBase>& Owner);

		struct FProviderInfo
		{
			TWeakObjectPtr<UUniversalSearchProviderFactory> Provider;
			TArray<FName> Groups;
		};
		TArray<FProviderInfo> Providers;
		/** The searched groups, in display order. */
		TArray<FGroupDescription> Groups;

		TSharedPtr<FSearchResults> SearchResults;
		uint32 ResultsRevision = 0;
		/** The search the shown results are from. */
		TWeakPtr<FSearchResults> ShownResults;
		/** Groups that only search when their pill is on, such as online documentation. */
		TSet<FName> OnDemandGroups;
		/** When the current search started, in FPlatformTime seconds. */
		double SearchStartTime = 0.0;
		FString SearchText;

		TArray<UE::Editor::DataStorage::RowHandle> Results;
		TMap<UE::Editor::DataStorage::RowHandle, FName> ResultGroups;
		TArray<FActionItem> Actions;

		TSharedPtr<SSearchBox> SearchBox;
		/** In Slate units: the palette's width and full height, made smaller in a small window. */
		FVector2D Size;
		TSharedPtr<SListView<UE::Editor::DataStorage::RowHandle>> ResultList;
		TSharedPtr<SListView<FActionItem>> ActionList;

		FSimpleDelegate OnRequestClose;
		FSimpleDelegate OnActionRun;
		bool bActionsFocused = false;
		/** Set once the user picks a result; until then the highlight follows the first result as results come in. */
		bool bUserPickedResult = false;
		/** Frames left to keep the highlighted row fully shown after a keyboard move. */
		int32 RevealFramesLeft = 0;

		static TWeakPtr<IMenu> OpenMenu;
		/** The groups whose pill is on, kept between openings. */
		static TSet<FName> PillGroups;
	};
} // namespace UE::UniversalSearch::UI
