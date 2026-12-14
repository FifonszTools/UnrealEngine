// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Set.h"
#include "DataStorage/Handles.h"
#include "SNavigableContentView.h"
#include "Templates/SharedPointer.h"
#include "Types/SlateEnums.h"
#include "UObject/NameTypes.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FNavigableContentViewSpec;
class SBox;
class SScrollBar;
class SSearchBox;
class SVerticalBox;

namespace UE::Editor::DataStorage
{
	class ICoreProvider;
	class SHierarchyViewer;

	namespace QueryStack
	{
		class FRowArrayNode;
		class IRowNode;
	}
}

namespace TedsContentBrowser::Private
{
	class FSourcesTreeHierarchyData;

	/**
	 * The navigation tree of SNavigableContentView, in the sources panel: one tree with a heading for each section, the favorites, the
	 * navigable rows below the root of the view, as the path view of SContentBrowser, and the rows below a navigable row with
	 * FReadOnlyNavigableRowTag. A click on a folder goes to it, and a Ctrl+click goes to several folders. A search above the tree
	 * shows the rows whose names match it in every section, with their parents
	 */
	class SContentSourceNavigationTree final : public SCompoundWidget
	{
	public:
		using ESourcesSection = SNavigableContentView::ESourcesSection;

		SLATE_BEGIN_ARGS(SContentSourceNavigationTree) {}
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs, const TSharedRef<SNavigableContentView>& InView);

		virtual ~SContentSourceNavigationTree() override;

		// SWidget
		virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;
		// ~SWidget

		// Shows only the rows whose names contain Text, with their parents, expanded. An empty text shows every row, with the expansion
		// from before the search
		void SetSearchText(const FString& Text);

		// Returns the section whose heading is above Row, or unset for a row with no heading above it
		TOptional<ESourcesSection> GetSection(UE::Editor::DataStorage::RowHandle Row) const;

	private:
		// The tests read the tree and click its rows
		friend class ::FNavigableContentViewSpec;

		// Makes NavigationTree, which shows the rows of MakeNavigationTreeQueryStack
		TSharedRef<SWidget> MakeNavigationTree();

		// Returns a new query stack for the tree: the headings, the favorites and the navigable rows below the root of InView, or the
		// rows which match the search with their parents
		TSharedRef<UE::Editor::DataStorage::QueryStack::IRowNode> MakeNavigationTreeQueryStack(const SNavigableContentView& InView);

		// Replaces the tree by a new tree with the same expanded rows
		void RebuildNavigationTree();

		bool HasTreeRows() const;

		// Returns true for a heading row, the spacer row or a favorite row, which only this tree has
		bool IsSourcesRow(UE::Editor::DataStorage::RowHandle Row) const;

		// Returns the item row of a favorite row, and Row for another row
		UE::Editor::DataStorage::RowHandle GetTargetRow(UE::Editor::DataStorage::RowHandle Row) const;

		// Returns the heading of Section, with the number of rows which match the search
		FText GetSectionTitle(ESourcesSection Section) const;

		// Updates the favorite rows and the headings which the tree shows
		void UpdateFavoriteRows();
		void UpdateSectionRows();

		// Rebuilds the tree when the view shows or hides its root as the All folder, and shows or hides the favorites
		void OnShowSettingChanged();

		// Returns the paths of the rows of NavigationTree which are expanded, including the rows below a collapsed row, and each path of
		// PendingExpandedTreePaths
		TArray<FString> FindExpandedTreePaths(const SNavigableContentView& InView) const;

		// Keeps the paths of the expanded rows for the next view of the settings name of the view
		void SaveExpandedTreePaths(const SNavigableContentView& InView);

		// Expands the rows of PendingExpandedTreePaths once the tree has its rows, and tells the view that the navigable rows changed
		void OnNavigableRowsChanged();

		// Goes to the rows selected in the tree. A selected heading collapses or expands its section instead
		void OnNavigationTreeSelectionChanged(UE::Editor::DataStorage::RowHandle Row, ESelectInfo::Type SelectInfo);

		void SelectCurrentFoldersInTree();

		// Pins each heading scrolled above the tree to its top, and each heading below it to its bottom
		void UpdatePinnedHeadings();

		// The copy of a heading which stays above or below the rows. A click opens or closes the section and scrolls to its heading
		TSharedRef<SWidget> MakePinnedHeading(int32 SectionIndex);

		TWeakPtr<SNavigableContentView> View;

		UE::Editor::DataStorage::ICoreProvider* Storage = nullptr;

		TSharedPtr<UE::Editor::DataStorage::SHierarchyViewer> NavigationTree;

		// The rows of NavigationTree, from MakeNavigationTreeQueryStack
		TSharedPtr<UE::Editor::DataStorage::QueryStack::IRowNode> NavigationTreeRows;

		// The parents of the rows of the tree, with the headings above the rows of their sections
		TSharedPtr<FSourcesTreeHierarchyData> HierarchyData;

		// The heading row of each section, in the order of ESourcesSection
		UE::Editor::DataStorage::RowHandle SectionRows[3] = {};
		// The headings and the favorite rows which the tree shows
		TSharedPtr<UE::Editor::DataStorage::QueryStack::FRowArrayNode> SectionRowsNode;
		TSharedPtr<UE::Editor::DataStorage::QueryStack::FRowArrayNode> FavoriteRowsNode;

		// The favorite rows in the order of the user, which sorts them
		TSharedRef<TArray<UE::Editor::DataStorage::RowHandle>> FavoriteOrder = MakeShared<TArray<UE::Editor::DataStorage::RowHandle>>();

		// The rows which match the search, before their parents are added
		TSharedPtr<UE::Editor::DataStorage::QueryStack::IRowNode> SearchMatchRows;

		// The number of rows which match the search in each section
		int32 SectionMatchCounts[3] = {};

		// True for a section with a row below the root, from UpdateSectionRows. Favorites are counted by FavoriteOrder
		bool bSectionHasRows[3] = {};

		// Holds NavigationTree, which RebuildNavigationTree replaces
		TSharedPtr<SBox> NavigationTreeBox;

		// The scroll bar of the tree, which places the pinned headings
		TSharedPtr<SScrollBar> TreeScrollBar;

		// The headings pinned above and below the rows, by section index
		TSharedPtr<SVerticalBox> TopHeadingStack;
		TSharedPtr<SVerticalBox> BottomHeadingStack;
		TArray<int32> TopPinnedSections;
		TArray<int32> BottomPinnedSections;

		TSharedPtr<SSearchBox> SearchBox;
		FString SearchText;

		// The rows which the search expanded, which it collapses again once it is cleared
		TSet<UE::Editor::DataStorage::RowHandle> SearchExpandedRows;

		// The expansion of each heading which the view saved, as the tree last showed it
		TOptional<bool> SyncedSectionExpansion[3];

		// The paths of the rows which OnNavigableRowsChanged expands once NavigationTree has its rows
		TArray<FString> PendingExpandedTreePaths;

		// The current folders of the view, and their paths, when SelectCurrentFoldersInTree last opened their parents in a tree with rows
		TArray<UE::Editor::DataStorage::RowHandle> ParentsExpandedFolders;
		TArray<FString> ParentsExpandedFolderPaths;

		// True while NavigationTree shows the root of the view as the All folder
		bool bShowsAllFolder = false;

		// The Dependencies setting of the view when the tree was made, which hides the read-only rows
		bool bShowsDependencies = true;

		// True while this widget sets the tree selection itself, so the selection change does not navigate again
		bool bSuppressTreeSelectionNavigation = false;

		// True while a selection in the tree changes the current folders
		bool bIsNavigatingFromTree = false;
	};
}

template <>
struct TWidgetTypeTraits<TedsContentBrowser::Private::SContentSourceNavigationTree>
{
	static constexpr bool SupportsInvalidation() { return true; }
};
