// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
 
#pragma once

#include "Widgets/Views/STreeView.h"
#include "Widgets/TedsTableViewBase.h"
#include "TedsTableViewerModel.h"

namespace UE::Editor::DataStorage
{
	class STedsTreeView;
}

template <>
struct TWidgetTypeTraits<UE::Editor::DataStorage::STedsTreeView>
{
	static constexpr bool SupportsInvalidation() { return true; }
};

namespace UE::Editor::DataStorage
{
	/**
	 * A tree view widget specialized for TableViewerItemPtr to support constructing the widget using a bottom up hierarchy (FOnGetParent)
	 */
	class STedsTreeView : public TTedsTableViewBase<STreeView<TableViewerItemPtr>>
	{
	public:

		/** Delegate that gets the parent row handle for a given row */
		DECLARE_DELEGATE_RetVal_OneParam(TableViewerItemPtr /** OutParent */, FOnGetParent, TableViewerItemPtr /** InChild */)

		/** Delegate that expands a collapsed row if it should be expanded, for a row whose expansion the tree does not hold */
		DECLARE_DELEGATE_OneParam(FOnRestoreExpansion, TableViewerItemPtr /** InItem */)

		SLATE_BEGIN_ARGS(STedsTreeView)
			: _HighlightParentNodesForSelection(false)
			{}

			/** All the rows that can be displayed by the widget */
			SLATE_ARGUMENT( const TArray<TableViewerItemPtr>*, RowsSource )

			/** Only the top level rows being displayed by the widget */
			SLATE_ARGUMENT( const TArray<TableViewerItemPtr>*, TopLevelRowsSource )

			/** Delegate to generate the actual row widget */
			SLATE_EVENT( FOnGenerateRow, OnGenerateRow )

			/** Delegate fired on selection change */
			SLATE_EVENT( FOnSelectionChanged, OnSelectionChanged )
			
			/** Delegate fired on expansion change */
			SLATE_EVENT( FOnExpansionChanged, OnExpansionChanged )

			/** Delegate fired on a request to change expansion on an item and it's children */
			SLATE_EVENT( FOnSetExpansionRecursive, OnSetExpansionRecursive )

			/** Delegate fired for each collapsed row with children when the tree builds its list of rows to show */
			SLATE_EVENT( FOnRestoreExpansion, OnRestoreExpansion )

			/** Delegate that decides whether an item can be selected or navigated to (forwarded to the STreeView). Unbound means every item can. */
			SLATE_EVENT( FIsSelectableOrNavigable, OnIsSelectableOrNavigable )

			/** Delegate that determines the selection mode */
			SLATE_ATTRIBUTE( ESelectionMode::Type, SelectionMode )

			/** The header row widget to use */
			SLATE_ARGUMENT( TSharedPtr<SHeaderRow>, HeaderRow )

			/** Allows collapsed or temporarily hidden items to still be selected */
			SLATE_ARGUMENT(bool, AllowInvisibleItemSelection);

			/** Whether dragging over the tree scrolls it (forwarded to the STreeView) */
			SLATE_ARGUMENT(bool, AllowDragToScroll);

			// Highlights the parents of the selected rows, as STreeView
			SLATE_ARGUMENT(bool, HighlightParentNodesForSelection);

			/** Scrollbar owned by the caller, used instead of the tree's own (forwarded to the STreeView) */
			SLATE_ARGUMENT(TSharedPtr<SScrollBar>, ExternalScrollbar);

		SLATE_END_ARGS()
		
		void Construct( const FArguments& InArgs, const FOnGetParent& InOnGetParent, RowHandle InWidgetRow );

		virtual void Tick( const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime ) override;
		virtual void RequestListRefresh() override;

	protected:

		// Update the internal tree map used to contain the hierarchy
		void UpdateTreeMap();

		// For a given row, get all the children
		void GetChildren_Internal(TableViewerItemPtr InParent, TArray<TableViewerItemPtr>& OutChildren);

		protected:
		
		FOnGetParent OnGetParent;

		FOnRestoreExpansion OnRestoreExpansion;
		
		RowHandle WidgetRow = InvalidRowHandle;

		// All rows that can be shown in this tree, including the full hierarchy regardless of whether it is currently expanded
		const TArray<TableViewerItemPtr>* RowsSource = nullptr;

		// The internal tree map used to contain the hierarchy
		TMap<TableViewerItemPtr, TArray<TableViewerItemPtr>> TreeMap;

		// Whether the TreeMap needs to be re-calculated
		bool bDirty = false;
	};
}


