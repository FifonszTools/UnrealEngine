// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "DataStorage/Handles.h"
#include "Elements/Framework/TypedElementMetaData.h"
#include "Framework/Views/ITypedTableView.h"
#include "ITedsTableViewer.h"
#include "TedsQueryStackInterfaces.h"
#include "TedsSpreadsheetCellWidget.h"
#include "Widgets/STedsTableViewer.h"
#include "Widgets/STedsTableViewerRow.h"

#define UE_API TEDSSPREADSHEET_API

class SBorder;

namespace UE::Editor::DataStorage
{
	class STedsSpreadsheetViewer;
	class STedsSpreadsheetViewerRow;
}

template <>
struct TWidgetTypeTraits<UE::Editor::DataStorage::STedsSpreadsheetViewerRow>
{
	static constexpr bool SupportsInvalidation() { return true; }
};

namespace UE::Editor::DataStorage
{
	class FTedsTableViewerColumn;
	class ICoreProvider;
	
	inline const FName SpreadsheetCellSelectableMetaDataName("bIsCellSelectable");
	inline const FName SpreadsheetCellPasteableMetaDataName("bIsCellPasteable");
	
	/**
	 * How to read and write a column's value on an arbitrary row. Columns with no registered accessor 
	 * fall back to the single-property TEDS-column path (FSpreadsheetCellValue)
	 *
	 * Cell widgets are virtualized, so the cells scrolled out of view do not exist, and would copy blanks 
	 * for everything off screen. Also the only way to reach a non-TEDS column/create custom ways to copy/paste data 
	 * specific to your spreadsheet viewer
	 */
	struct FSpreadsheetCellValueAccessor
	{
		/** The cell's value as text */
		TFunction<FString(ICoreProvider&, RowHandle)> GetText;

		/** Write text into the cell, returns false for a read-only or cell with no callback */
		TFunction<bool(ICoreProvider&, RowHandle, const FString&)> SetText;
	};

	/** The ID of a cell (Row X Column) */
	struct FCellKey
	{
		RowHandle Row = InvalidRowHandle;
		FName ColumnName = NAME_None;

		bool IsValid() const 
		{
			return Row != InvalidRowHandle && ColumnName != NAME_None;
		}

		bool operator==(const FCellKey& Other) const
		{
			return Row == Other.Row && ColumnName == Other.ColumnName;
		}

		friend uint32 GetTypeHash(const FCellKey& Key)
		{
			return HashCombine(GetTypeHash(Key.Row), GetTypeHash(Key.ColumnName));
		}
	};
	
	// Which kind of access a cell check is about
	enum class ECellAccess : uint8
	{
		Read,
		Write
	};
	
	struct FViewerRowCellInformation
	{
		bool bSelected = false;
		RowHandle WidgetRow = InvalidRowHandle;
		TWeakPtr<SBorder> CellBorder;
	};

	/**
	 * A table viewer row that draws its cells individually and each cell is wrapped in a border that shows
	 * the selection highlight and actions back to the spreadsheet (aka allows us to do spreadsheet editing UX)
	 */
	class STedsSpreadsheetViewerRow : public STedsTableViewerRow
	{
	public:
		using FArguments = STedsTableViewerRow::FArguments;

		UE_API void Construct(
			const FArguments& InArgs,
			TWeakPtr<STedsSpreadsheetViewer> InViewer,
			TSharedRef<STableViewBase> OwnerTableView,
			TSharedRef<FTedsTableViewerModel> InTableViewerModel,
			TWeakPtr<const ITableViewer> InTableViewer);

		UE_API virtual TSharedRef<SWidget> GenerateWidgetForColumn(const FName& ColumnName) override;
		UE_API RowHandle GetCellWidgetRowHandle(FName ColumnName) const;
		UE_API void SetCellSelectionVisual(FName ColumnName, bool bSelected);

	private:
		FReply HandleCellMouseDown(const FGeometry& Geometry, const FPointerEvent& MouseEvent, FName ColumnName);
		bool IsColumnSelected(FName ColumnName) const;
		bool IsColumnSelectedExclusively(FName ColumnName) const;
		static const FSlateBrush* GetSelectedCellBrush();

		TWeakPtr<STedsSpreadsheetViewer> Viewer;
		TMap<FName, FViewerRowCellInformation> CellInformation;
	};

	/**
	 * A spreadsheet view over TEDS data. Cells can be selected as a range, walked with the keyboard, edited in
	 * place, copied to and from the clipboard, etc..
	 *
	 *	SNew(STedsSpreadsheetViewer)
	 *		.QueryStack(MakeShared<UE::Editor::DataStorage::QueryStack::FRowArrayNode>(MoveTemp(Rows)))
	 *		.Columns({FTypedElementLabelColumn::StaticStruct()});
	 */
	class STedsSpreadsheetViewer : public STedsTableViewer
	{
	public:

		SLATE_BEGIN_ARGS(STedsSpreadsheetViewer)
			: _CellWidgetPurpose(UTedsSpreadsheetCellWidgetFactory::GetSpreadsheetCellPurposeID())
			, _CanSelectGeneratedColumn(true)
			, _ListSelectionMode(ESelectionMode::Type::Single)
			, _MinColumnWidth(120.f)
		{
		}

		// Unique name of this spreadsheet
		SLATE_ARGUMENT(FName, TableViewerIdentifier)

		// Query stack that will supply the rows to be displayed
		SLATE_ARGUMENT(TSharedPtr<QueryStack::IRowNode>, QueryStack)

		// TEDS column types to display
		SLATE_ARGUMENT(TArray<TWeakObjectPtr<const UScriptStruct>>, Columns)

		// Generic metadata about all widgets the spreadsheet is displaying
		SLATE_ARGUMENT(TSharedPtr<FMetaData>, GenericMetaData)

		// Metadata specific to the columns the spreadsheet is displaying
		SLATE_ARGUMENT(TArray<TSharedPtr<FColumnMetaData>>, ColumnMetaData)

		// The widget purpose to use to create the cell widgets
		SLATE_ARGUMENT(IUiProvider::FPurposeID, CellWidgetPurpose)
		
		// The widget purpose to use to create the header widgets
		SLATE_ARGUMENT(IUiProvider::FPurposeID, HeaderWidgetPurpose)

		// Whether the user can select the generated columns by right-clicking on the header menu
		SLATE_ARGUMENT(bool, CanSelectGeneratedColumn)

		// Delegate called when the row selection changes
		SLATE_EVENT(FOnSelectionChanged, OnSelectionChanged)

		// The row selection mode for the spreadsheet
		SLATE_ARGUMENT(ESelectionMode::Type, ListSelectionMode)

		// The message to show in place of the spreadsheet when the query stack provides no rows
		SLATE_ATTRIBUTE(FText, EmptyRowsMessage)

		// The primary column, which the spreadsheet is sorted by initially
		SLATE_ARGUMENT(TWeakObjectPtr<const UScriptStruct>, PrimaryColumn)

		// The width below which columns stop being shrunk to fit and a horizontal scrollbar appears
		SLATE_ARGUMENT(float, MinColumnWidth)

		SLATE_END_ARGS()

	public:
		UE_API void Construct(const FArguments& InArgs);

		// Clear the explicitly specified columns and set them to the given list
		UE_API virtual void SetColumns(const TArray<TWeakObjectPtr<const UScriptStruct>>& InColumns) override;

		// Add a column the spreadsheet doesn't derive from a TEDS column
		UE_API virtual void AddCustomRowWidget(const TSharedRef<FTedsTableViewerColumn>& InRowWidgetFactory) override;
		UE_API virtual void AddCustomRowWidget(const TSharedRef<FTedsTableViewerColumn>& InRowWidgetFactory, const bool bPlaceAtFront) override;

		// If the cell with the given key is selected
		UE_API bool IsCellSelected(const FCellKey& Cell) const;
		// If the column on a row is selectable
		UE_API bool IsColumnSelectable(FName ColumnName) const;
		// If the column on a row is editable
		UE_API bool IsColumnEditable(FName ColumnName) const;
		// If the column accepts paste
		UE_API bool IsColumnPasteable(FName ColumnName) const;
		// Whether a cell's content may be shown (ECellAccess::Read) or edited (ECellAccess::Write). Returning false gates whether a
		// cell widget is built, inline editing, clipboard copy/paste, GetSearchStringsForRow, etc.
		UE_API virtual bool IsCellAccessible(const FCellKey& Cell, ECellAccess Verb) const;

		// Apply a click action on a cell. Normal click replaces the selection, Ctrl toggles one cell, Shift extends from the anchor
		UE_API void HandleCellClicked(const FCellKey& Cell, const FPointerEvent& MouseEvent);
		// Select every cell in the rectangle spanned by two cells
		UE_API void SelectCellRange(const FCellKey& From, const FCellKey& To);
		// Select every cell of every row
		UE_API void SelectAllCells();
		// Clear the Cell Selection
		UE_API void ClearCellSelection();

		const TSet<FCellKey>& GetSelectedCells() const { return SelectedCells; }
		const FCellKey& GetFocusedCell() const { return FocusedCell; }

		// Make a cell the only selected cell, the anchor and the focus, scrolling its row into view
		UE_API void SelectCell(const FCellKey& Cell);

		// Begin inline edit mode registered for a cell. False when its widget isn't built yet or offers no edit mode
		UE_API bool BeginCellEdit(const FCellKey& Cell);

		// Copy the selection to the clipboard as tab-separated rows that external sheet editors can parse
		UE_API void CopySelectionToClipboard() const;
		// Paste tab-separated clipboard text over the selection. Out of range cells are dropped
		UE_API void PasteClipboardOverSelection();

		//Register how to read and write a column whose value the spreadsheet can't reach through a TEDS column
		UE_API void SetCellValueAccessor(FName ColumnName, FSpreadsheetCellValueAccessor Accessor);
		UE_API void RemoveCellValueAccessor(FName ColumnName);
		UE_API void ClearCellValueAccessors();

		// A cell's value as bare text, through the registered accessor or the TEDS column path
		UE_API FString GetCellText(const FCellKey& Cell) const;

		// Write to a cell's value from bare text
		UE_API bool SetCellText(const FCellKey& Cell, const FString& NewValue);

		// The list view the rows live in, for a row widget that needs to hand it focus
		TSharedPtr<SListView<TableViewerItemPtr>> GetListView() const { return ListView; }

		// Every visible column's combined searchable string for a given row
		UE_API void GetSearchStringsForRow(RowHandle Row, TArray<FString>& OutSearchStrings) const;

	protected:
		UE_API virtual TSharedRef<ITableRow> MakeTableRowWidget(TableViewerItemPtr InItem, const TSharedRef<STableViewBase>& OwnerTable) override;

		UE_API virtual FReply OnKeyDownHandler(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;

		// Rebuild the spreadsheet's column list from the explicit columns and the given custom row widgets
		UE_API virtual void ApplyColumns();

		// The TEDS column type behind a UI column, or null when the column isn't backed by a single TEDS column
		UE_API const UScriptStruct* ResolveColumnType(FName ColumnName) const;

	private:
		// The built row widget for a data row, if SListView currently has one generated for it
		TSharedPtr<STedsSpreadsheetViewerRow> FindRowWidget(RowHandle Row) const;

		void SetCellSelectionVisual(const FCellKey& Cell, bool bSelected);
		void SyncNewSelectedCells(const TSet<FCellKey>& OldSelection, const TSet<FCellKey>& NewSelection);

		// Point the list view's row selection at the rows the cell selection covers
		void SyncRowSelectionFromCells(ESelectInfo::Type SelectInfo);

		// Answer the list view's own selection changes, then pass them on to whoever asked for them
		void HandleListSelectionChanged(RowHandle Row, ESelectInfo::Type SelectInfo);

		// Move the focused cell by a step in rows and columns, extending the selection from the anchor when bExtend = true
		FReply MoveFocus(int32 RowDelta, int32 ColumnDelta, bool bExtend);

		/**
		 * The first selectable column at or after StartIndex, walking by Step. 
		 * INDEX_NONE if no valid columns and Step can be negative to go backwards
		 */
		int32 FindSelectableColumn(int32 StartIndex, int32 Step) const;

		// The rectangle bounding the selection as min/max row and column indices. Returns false when no selected cell maps to a current row and column
		bool GetSelectionBounds(int32& OutRowMin, int32& OutRowMax, int32& OutColumnMin, int32& OutColumnMax) const;
		
		// Helper to get a column's bool metadata flag, DefaultValue when the column has none, false when the column doesn't exist
		bool GetColumnFlag(FName ColumnName, FName MetaDataKey, bool bDefaultValue = true) const;
		
		// The index of the given handle in Model->GetItems()
		int32 GetRowIndex(RowHandle Row) const;
		
	protected:
		UE_API void HandleModelChanged();
		
	private:
		// Columns generated from TEDS Columns
		TArray<TWeakObjectPtr<const UScriptStruct>> Columns;
		// Custom Columns added through AddCustomRowWidget, held so they survive a column rebuild
		TArray<TSharedRef<FTedsTableViewerColumn>> CustomColumns;

		TSet<FCellKey> SelectedCells;

		// Local cache of Model->GetItems() index per row for faster lookup, rebuilt in HandleModelChanged
		TMap<RowHandle, int32> RowIndexByHandle;

		FOnSelectionChanged OnRowSelectionChanged;
		
		bool bSyncingRowSelection = false;
		
		// The last cell selected without extending
		FCellKey AnchorCell;
		// Where the keyboard acts from and what Enter opens for editing
		FCellKey FocusedCell;

		// Per-column value access for columns not backed by a TEDS column
		TMap<FName, FSpreadsheetCellValueAccessor> CellValueAccessors;

		// The list's selection mode
		ESelectionMode::Type ListSelectionMode = ESelectionMode::Single;
	};
}

#undef UE_API
