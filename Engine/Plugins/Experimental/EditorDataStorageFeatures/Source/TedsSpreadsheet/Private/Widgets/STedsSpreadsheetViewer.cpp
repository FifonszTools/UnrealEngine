// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/STedsSpreadsheetViewer.h"

#include "Columns/SlateDelegateColumns.h"
#include "Columns/TedsSpreadsheetColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "HAL/PlatformApplicationMisc.h"
#include "ITedsTableViewer.h"
#include "InputCoreTypes.h"
#include "ScopedTransaction.h"
#include "TedsSpreadsheetCellWidget.h"
#include "TedsTableViewerColumn.h"
#include "TedsTableViewerWidgetColumns.h"
#include "Elements/Framework/TypedElementMetaData.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SNullWidget.h"

#define LOCTEXT_NAMESPACE "STedsSpreadsheetViewer"

namespace UE::Editor::DataStorage::SpreadsheetViewer::Private
{
	// Column separator and row separator so we can copy/paste to other spreadsheet systems
	const TCHAR* ColumnDelimiter = TEXT("\t");
	const TCHAR* RowDelimiter = TEXT("\r\n");
}

namespace UE::Editor::DataStorage
{
	//
	// STedsSpreadsheetViewerRow
	//

	void STedsSpreadsheetViewerRow::Construct(
		const FArguments& InArgs,
		TWeakPtr<STedsSpreadsheetViewer> InViewer,
		TSharedRef<STableViewBase> OwnerTableView,
		TSharedRef<FTedsTableViewerModel> InTableViewerModel,
		TWeakPtr<const ITableViewer> InTableViewer)
	{
		Viewer = MoveTemp(InViewer);
		STedsTableViewerRow::Construct(InArgs, MoveTemp(OwnerTableView), MoveTemp(InTableViewerModel), MoveTemp(InTableViewer));
		bShowSelection = false;
	}

	TSharedRef<SWidget> STedsSpreadsheetViewerRow::GenerateWidgetForColumn(const FName& ColumnName)
	{
		const TSharedPtr<STedsSpreadsheetViewer> PinnedViewer = Viewer.Pin();
		const TSharedPtr<FTedsTableViewerColumn> Column = TableViewerModel->GetColumn(ColumnName);
		if (Column && PinnedViewer)
		{
			const FCellKey Cell{ Item, ColumnName };
			const bool bReadable = PinnedViewer->IsCellAccessible(Cell, ECellAccess::Read);
			const bool bWritable = PinnedViewer->IsCellAccessible(Cell, ECellAccess::Write);
			const bool bSelected = PinnedViewer->IsCellSelected(Cell);
			
			TSharedPtr<SWidget> CellWidget;
			RowHandle CreatedWidgetRowHandle = InvalidRowHandle;
			if (bReadable)
			{
				auto WidgetRowSetupDelegate = [this, ColumnName, &CreatedWidgetRowHandle, bWritable](ICoreProvider& InStorage, const RowHandle& InUIRowHandle)
				{
					SetupWidgetColumns(InStorage, InUIRowHandle);
					CreatedWidgetRowHandle = InUIRowHandle;
					
					// Rebind both so they get attached to the cell rather than the entire row
					InStorage.ChangeColumns(InUIRowHandle)
						.AddData(FExternalWidgetSelectionColumn{
							.IsSelected = MakeShared<FIsSelected>(
								FIsSelected::CreateSP(this, &STedsSpreadsheetViewerRow::IsColumnSelected, ColumnName))
							})
						.AddData(FExternalWidgetExclusiveSelectionColumn{
							.IsSelectedExclusively = MakeShared<FIsSelected>(
								FIsSelected::CreateSP(this, &STedsSpreadsheetViewerRow::IsColumnSelectedExclusively, ColumnName))
							})
						.Commit();
					
					if (!bWritable)
					{
						InStorage.AddColumn<FSpreadsheetCellReadOnlyTag>(InUIRowHandle);
					}
				};
				
				CellWidget = Column->ConstructRowWidget(Item, WidgetRowSetupDelegate);
				if (!CellWidget)
				{
					return SNullWidget::NullWidget;
				}
			}
			else
			{
				CellWidget = SNullWidget::NullWidget;
			}
			
			TSharedRef<SBorder> Border = SNew(SBorder)
				.Padding(0.f)
				.OnMouseButtonDown(this, &STedsSpreadsheetViewerRow::HandleCellMouseDown, ColumnName)
				.BorderImage(bSelected ? GetSelectedCellBrush() : FStyleDefaults::GetNoBrush())
				[
					SNew(SBox)
						.HeightOverride(this, &STedsSpreadsheetViewerRow::GetCurrentItemHeight)
						.MinDesiredHeight(20.f)
						.VAlign(VAlign_Center)
						.HAlign(HAlign_Left)
						[
							CellWidget.ToSharedRef()
						]
				];

			CellInformation.Add(ColumnName, 
			{
				.bSelected = bSelected,
				.WidgetRow = CreatedWidgetRowHandle,
				.CellBorder = Border
			});
			return Border;
		}
		return SNullWidget::NullWidget;
	}

	void STedsSpreadsheetViewerRow::SetCellSelectionVisual(FName ColumnName, bool bSelected)
	{
		if (FViewerRowCellInformation* CellInfo = CellInformation.Find(ColumnName))
		{
			CellInfo->bSelected = bSelected;
			if (const TSharedPtr<SBorder> Border = CellInfo->CellBorder.Pin())
			{
				const FSlateBrush* const BorderBrush = bSelected ? GetSelectedCellBrush() : FStyleDefaults::GetNoBrush();
				if (Border->GetBorderImage() != BorderBrush)
				{
					Border->SetBorderImage(BorderBrush);
				}
			}
		}
	}

	RowHandle STedsSpreadsheetViewerRow::GetCellWidgetRowHandle(const FName ColumnName) const
	{
		if (const FViewerRowCellInformation* CellInfo = CellInformation.Find(ColumnName))
		{
			return CellInfo->WidgetRow;
		}
		return InvalidRowHandle;
	}

	FReply STedsSpreadsheetViewerRow::HandleCellMouseDown(const FGeometry&, const FPointerEvent& MouseEvent, const FName ColumnName)
	{
		if (const TSharedPtr<STedsSpreadsheetViewer> PinnedViewer = Viewer.Pin())
		{
			const FCellKey Cell{ Item, ColumnName };

			if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
			{
				if (!PinnedViewer->IsCellSelected(Cell))
				{
					PinnedViewer->HandleCellClicked(Cell, MouseEvent);
				}
				return FReply::Unhandled();
			}

			PinnedViewer->HandleCellClicked(Cell, MouseEvent);

			FReply Reply = FReply::Handled();
			if (const TSharedPtr<SListView<TableViewerItemPtr>> ListView = PinnedViewer->GetListView())
			{
				Reply.SetUserFocus(ListView.ToSharedRef(), EFocusCause::Mouse);
			}
			return Reply.DetectDrag(SharedThis(this), EKeys::LeftMouseButton);
		}
		return FReply::Unhandled();
	}
	
	bool STedsSpreadsheetViewerRow::IsColumnSelected(FName ColumnName) const
	{
		if (const FViewerRowCellInformation* CellInfo = CellInformation.Find(ColumnName))
		{
			return CellInfo->bSelected;
		}
		return false;
	}
	
	bool STedsSpreadsheetViewerRow::IsColumnSelectedExclusively(FName ColumnName) const
	{
		const TSharedPtr<STedsSpreadsheetViewer> PinnedViewer = Viewer.Pin();
		return PinnedViewer && PinnedViewer->GetSelectedCells().Num() == 1 && IsColumnSelected(ColumnName);
	}
	
	const FSlateBrush* STedsSpreadsheetViewerRow::GetSelectedCellBrush()
	{
		return &FAppStyle::Get().GetWidgetStyle<FTableRowStyle>("TableView.Row").ActiveBrush;
	}

	//
	// STedsSpreadsheetViewer
	//

	void STedsSpreadsheetViewer::Construct(const FArguments& InArgs)
	{
		Columns = InArgs._Columns;
		OnRowSelectionChanged = InArgs._OnSelectionChanged;
		ListSelectionMode = InArgs._ListSelectionMode;
		
		STedsTableViewer::FArguments BaseArgs;
		BaseArgs.TableViewerIdentifier(InArgs._TableViewerIdentifier)
			.QueryStack(InArgs._QueryStack)
			.Columns(Columns)
			.GenericMetaData(InArgs._GenericMetaData)
			.ColumnMetaData(InArgs._ColumnMetaData)
			.HeaderWidgetPurpose(InArgs._HeaderWidgetPurpose)
			.CellWidgetPurpose(InArgs._CellWidgetPurpose)
			.CanSelectGeneratedColumn(InArgs._CanSelectGeneratedColumn)
			.OnSelectionChanged(this, &STedsSpreadsheetViewer::HandleListSelectionChanged)
			.ListSelectionMode(InArgs._ListSelectionMode)
			.EmptyRowsMessage(InArgs._EmptyRowsMessage)
			.PrimaryColumn(InArgs._PrimaryColumn)
			.AllowHorizontalScrolling(true)
			.MinColumnWidth(InArgs._MinColumnWidth);

		STedsTableViewer::Construct(BaseArgs);

		if (Model)
		{
			Model->GetOnModelChanged().AddSP(this, &STedsSpreadsheetViewer::HandleModelChanged);
			HandleModelChanged();
		}
	}

	void STedsSpreadsheetViewer::ApplyColumns()
	{
		STedsTableViewer::SetColumns(Columns);

		//TODO: when we have sophisticated ordering, replace this so all custom columns don't just go behind any TEDS columns
		for (const TSharedRef<FTedsTableViewerColumn>& Column : CustomColumns)
		{
			STedsTableViewer::AddCustomRowWidget(Column, /*bPlaceAtFront*/ false);
		}
	}

	void STedsSpreadsheetViewer::AddCustomRowWidget(const TSharedRef<FTedsTableViewerColumn>& InRowWidgetFactory)
	{
		AddCustomRowWidget(InRowWidgetFactory, true);
	}
	
	void STedsSpreadsheetViewer::AddCustomRowWidget(const TSharedRef<FTedsTableViewerColumn>& InRowWidgetFactory, const bool bPlaceAtFront)
	{
		if (bPlaceAtFront)
		{
			CustomColumns.Insert(InRowWidgetFactory, 0);
		}
		else
		{
			CustomColumns.Add(InRowWidgetFactory);
		}
		
		STedsTableViewer::AddCustomRowWidget(InRowWidgetFactory, bPlaceAtFront);
	}

	void STedsSpreadsheetViewer::HandleModelChanged()
	{
		if (!Model)
		{
			return;
		}

		const TArray<TableViewerItemPtr>& Items = Model->GetItems();
		RowIndexByHandle.Reset();
		RowIndexByHandle.Reserve(Items.Num());
		for (int32 ItemIndex = 0; ItemIndex < Items.Num(); ++ItemIndex)
		{
			RowIndexByHandle.Add(Items[ItemIndex], ItemIndex);
		}

		auto IsCellValid = [this](const FCellKey& Cell)
		{
			return GetRowIndex(Cell.Row) != INDEX_NONE && Model->GetColumnIndex(Cell.ColumnName) != INDEX_NONE;
		};

		if (AnchorCell.IsValid() && !IsCellValid(AnchorCell))
		{
			AnchorCell = FCellKey();
		}
		if (FocusedCell.IsValid() && !IsCellValid(FocusedCell))
		{
			FocusedCell = FCellKey();
		}

		if (SelectedCells.IsEmpty())
		{
			return;
		}

		const TSet<FCellKey> OldSelection = MoveTemp(SelectedCells);
		SelectedCells.Reset();

		for (const FCellKey& Cell : OldSelection)
		{
			if (IsCellValid(Cell))
			{
				SelectedCells.Add(Cell);
			}
		}

		if (SelectedCells.Num() != OldSelection.Num())
		{
			SyncNewSelectedCells(OldSelection, SelectedCells);
			SyncRowSelectionFromCells(ESelectInfo::Direct);
		}
	}
	
	void STedsSpreadsheetViewer::SetColumns(const TArray<TWeakObjectPtr<const UScriptStruct>>& InColumns)
	{
		Columns = InColumns;
		ApplyColumns();
		HandleModelChanged();
	}

	TSharedRef<ITableRow> STedsSpreadsheetViewer::MakeTableRowWidget(TableViewerItemPtr InItem, const TSharedRef<STableViewBase>& OwnerTable)
	{
		const RowHandle TableViewerRowUIRow = AddOrFindTableViewerUIRow(InItem);

		TSharedRef<STedsSpreadsheetViewerRow> Row = SNew(STedsSpreadsheetViewerRow, SharedThis(this), 
			OwnerTable, Model.ToSharedRef(), TWeakPtr<const ITableViewer>(SharedThis(this)))
			.ItemHeight(ItemHeight)
			.Padding(ItemPadding)
			.WidgetRowHandle(TableViewerRowUIRow)
			.TableViewerWidgetRowHandle(GetWidgetRowHandle())
			.Item(InItem)
			.GenerateToolTip(bGenerateRowToolTip)
			.OnSetupCellWidgetRow(OnSetupCellWidgetRow);

		return Row;
	}

	TSharedPtr<STedsSpreadsheetViewerRow> STedsSpreadsheetViewer::FindRowWidget(const RowHandle Row) const
	{
		if (ListView)
		{
			if (const TSharedPtr<ITableRow> TableRow = ListView->WidgetFromItem(TableViewerItemPtr{ .RowHandle = Row.AsNumber() }))
			{
				return StaticCastSharedRef<STedsSpreadsheetViewerRow>(TableRow->AsWidget());
			}
		}
		return nullptr;
	}

	bool STedsSpreadsheetViewer::IsCellSelected(const FCellKey& Cell) const
	{
		return SelectedCells.Contains(Cell);
	}

	bool STedsSpreadsheetViewer::GetColumnFlag(const FName ColumnName, const FName MetaDataKey, const bool bDefaultValue) const
	{
		if (Model)
		{
			if (const TSharedPtr<FTedsTableViewerColumn> Column = Model->GetColumn(ColumnName))
			{
				const FMetaDataEntryView Entry = Column->GetMetaData().FindForColumnsOrGeneric(Column->GetMatchedColumns(), MetaDataKey);
				const bool* bFlag = Entry.TryGetExact<bool>();
				return bFlag ? *bFlag : bDefaultValue;
			}
		}
		return false;
	}

	bool STedsSpreadsheetViewer::IsColumnSelectable(const FName ColumnName) const
	{
		return GetColumnFlag(ColumnName, SpreadsheetCellSelectableMetaDataName);
	}

	bool STedsSpreadsheetViewer::IsColumnEditable(const FName ColumnName) const
	{
		return GetColumnFlag(ColumnName, IsEditableName);
	}

	bool STedsSpreadsheetViewer::IsColumnPasteable(const FName ColumnName) const
	{
		return GetColumnFlag(ColumnName, SpreadsheetCellPasteableMetaDataName);
	}

	bool STedsSpreadsheetViewer::IsCellAccessible(const FCellKey& Cell, const ECellAccess Verb) const
	{
		return true;
	}

	void STedsSpreadsheetViewer::GetSearchStringsForRow(const RowHandle Row, TArray<FString>& OutSearchStrings) const
	{
		if (Model)
		{
			Model->ForEachColumn([this, Row, &OutSearchStrings](const TSharedRef<FTedsTableViewerColumn>& Column)
			{
				if (IsCellAccessible(FCellKey{ Row, Column->GetColumnName() }, ECellAccess::Read))
				{
					Column->OnGetSearchStringCallback(Row, OutSearchStrings);
				}
			});
		}
	}

	int32 STedsSpreadsheetViewer::FindSelectableColumn(const int32 StartIndex, const int32 Step) const
	{
		if (Model)
		{
			const int32 ColumnCount = static_cast<int32>(Model->GetColumnCount());
			for (int32 Index = StartIndex; Index >= 0 && Index < ColumnCount; Index += Step)
			{
				if (IsColumnSelectable(Model->GetColumnName(Index)))
				{
					return Index;
				}

				if (Step == 0)
				{
					break;
				}
			}
		}

		return INDEX_NONE;
	}

	void STedsSpreadsheetViewer::HandleCellClicked(const FCellKey& Cell, const FPointerEvent& MouseEvent)
	{
		if (!IsColumnSelectable(Cell.ColumnName))
		{
			return;
		}

		const bool bExtend = MouseEvent.IsShiftDown();
		const bool bToggle = MouseEvent.IsControlDown() || MouseEvent.IsCommandDown();

		if (bExtend && AnchorCell.IsValid())
		{
			const TSet<FCellKey> OldSelection = MoveTemp(SelectedCells);
			SelectedCells.Reset();
			SelectCellRange(AnchorCell, Cell);
			SyncNewSelectedCells(OldSelection, SelectedCells);
		}
		else if (bToggle)
		{
			const bool bNowSelected = !SelectedCells.Contains(Cell);
			if (bNowSelected)
			{
				SelectedCells.Add(Cell);
			}
			else
			{
				SelectedCells.Remove(Cell);
			}
			SetCellSelectionVisual(Cell, bNowSelected);

			if (SelectedCells.IsEmpty())
			{
				AnchorCell = FCellKey();
				FocusedCell = FCellKey();
			}
			else
			{
				AnchorCell = Cell;
				FocusedCell = Cell;
			}
		}
		else
		{
			const TSet<FCellKey> OldSelection = MoveTemp(SelectedCells);
			SelectedCells.Reset();
			SelectedCells.Add(Cell);

			SyncNewSelectedCells(OldSelection, SelectedCells);
			AnchorCell = Cell;
			FocusedCell = Cell;
		}

		SyncRowSelectionFromCells(ESelectInfo::OnMouseClick);
	}

	void STedsSpreadsheetViewer::SelectCellRange(const FCellKey& From, const FCellKey& To)
	{
		if (Model)
		{
			const TArray<TableViewerItemPtr>& Items = Model->GetItems();

			const int32 FromRow = GetRowIndex(From.Row);
			const int32 ToRow = GetRowIndex(To.Row);
			const int32 FromColumn = Model->GetColumnIndex(From.ColumnName);
			const int32 ToColumn = Model->GetColumnIndex(To.ColumnName);

			if (FromRow == INDEX_NONE || ToRow == INDEX_NONE || FromColumn == INDEX_NONE || ToColumn == INDEX_NONE)
			{
				return;
			}

			const int32 RowMin = FMath::Min(FromRow, ToRow);
			const int32 RowMax = FMath::Max(FromRow, ToRow);
			const int32 ColumnMin = FMath::Min(FromColumn, ToColumn);
			const int32 ColumnMax = FMath::Max(FromColumn, ToColumn);

			for (int32 ColumnIndex = ColumnMin; ColumnIndex <= ColumnMax; ++ColumnIndex)
			{
				const FName ColumnName = Model->GetColumnName(ColumnIndex);

				if (!IsColumnSelectable(ColumnName))
				{
					continue;
				}

				for (int32 RowIndex = RowMin; RowIndex <= RowMax; ++RowIndex)
				{
					SelectedCells.Add(FCellKey{ Items[RowIndex], ColumnName });
				}
			}

			FocusedCell = To;
		}
	}

	void STedsSpreadsheetViewer::SelectAllCells()
	{
		if (Model)
		{
			const TSet<FCellKey> OldSelection = MoveTemp(SelectedCells);
			SelectedCells.Reset();

			const TArray<TableViewerItemPtr>& Items = Model->GetItems();
			const int32 ColumnCount = static_cast<int32>(Model->GetColumnCount());

			SelectedCells.Reserve(Items.Num() * ColumnCount);
			for (int32 ColumnIndex = 0; ColumnIndex < ColumnCount; ++ColumnIndex)
			{
				const FName ColumnName = Model->GetColumnName(ColumnIndex);
				if (!IsColumnSelectable(ColumnName))
				{
					continue;
				}

				for (const TableViewerItemPtr& Item : Items)
				{
					SelectedCells.Add(FCellKey{ Item, ColumnName });
				}
			}

			const int32 FirstColumn = FindSelectableColumn(0, 1);
			const int32 LastColumn = FindSelectableColumn(ColumnCount - 1, -1);
			if (!Items.IsEmpty() && FirstColumn != INDEX_NONE && LastColumn != INDEX_NONE)
			{
				AnchorCell = FCellKey{ Items[0], Model->GetColumnName(FirstColumn) };
				FocusedCell = FCellKey{ Items.Last(), Model->GetColumnName(LastColumn) };
			}

			SyncNewSelectedCells(OldSelection, SelectedCells);
			SyncRowSelectionFromCells(ESelectInfo::Direct);
		}
	}

	void STedsSpreadsheetViewer::ClearCellSelection()
	{
		const TSet<FCellKey> OldSelection = MoveTemp(SelectedCells);
		SelectedCells.Reset();
		AnchorCell = FCellKey();
		FocusedCell = FCellKey();

		SyncNewSelectedCells(OldSelection, SelectedCells);
		SyncRowSelectionFromCells(ESelectInfo::Direct);
	}
	
	void STedsSpreadsheetViewer::SyncNewSelectedCells(const TSet<FCellKey>& OldSelection, const TSet<FCellKey>& NewSelection)
	{
		TSet<FCellKey> CellsToSelect = NewSelection;
		for (const FCellKey& Cell : OldSelection)
		{
			if (const FSetElementId CellId = CellsToSelect.FindId(Cell); CellId.IsValidId())
			{
				CellsToSelect.Remove(CellId);
			}
			else
			{
				SetCellSelectionVisual(Cell, false);
			}
		}

		for (const FCellKey& Cell : CellsToSelect)
		{
			SetCellSelectionVisual(Cell, true);
		}
	}

	void STedsSpreadsheetViewer::SetCellSelectionVisual(const FCellKey& Cell, bool bSelected)
	{
		if (const TSharedPtr<STedsSpreadsheetViewerRow> Row = FindRowWidget(Cell.Row))
		{
			Row->SetCellSelectionVisual(Cell.ColumnName, bSelected);
		}
	}

	void STedsSpreadsheetViewer::HandleListSelectionChanged(const RowHandle Row, const ESelectInfo::Type SelectInfo)
	{
		if (bSyncingRowSelection)
		{
			return;
		}

		if (!SelectedCells.IsEmpty() && ListView && ListView->GetNumItemsSelected() == 0)
		{
			ClearCellSelection();
		}

		OnRowSelectionChanged.ExecuteIfBound(Row, SelectInfo);
	}

	void STedsSpreadsheetViewer::SyncRowSelectionFromCells(const ESelectInfo::Type SelectInfo)
	{
		if (!ListView || !Model)
		{
			return;
		}

		{
			TGuardValue<bool> SyncGuard(bSyncingRowSelection, true);

			if (ListSelectionMode != ESelectionMode::Multi)
			{
				ListView->ClearSelection();
				if (FocusedCell.IsValid())
				{
					ListView->SetItemSelection(TableViewerItemPtr{ .RowHandle = FocusedCell.Row.AsNumber() }, true, SelectInfo);
				}
			}
			else
			{
				TSet<RowHandle> Rows;
				Rows.Reserve(SelectedCells.Num());
				for (const FCellKey& Cell : SelectedCells)
				{
					Rows.Add(Cell.Row);
				}

				TArray<TableViewerItemPtr> Items;
				Items.Reserve(Rows.Num());
				for (const RowHandle Row : Rows)
				{
					Items.Add(TableViewerItemPtr{ .RowHandle = Row.AsNumber() });
				}

				// Cleared and set in one pass rather than row by row, so listeners see one selection change
				ListView->ClearSelection();
				if (!Items.IsEmpty())
				{
					ListView->SetItemSelection(Items, true, SelectInfo);
				}
			}
		}

		OnRowSelectionChanged.ExecuteIfBound(FocusedCell.Row, SelectInfo);
	}

	FReply STedsSpreadsheetViewer::OnKeyDownHandler(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
	{
		const FKey Key = InKeyEvent.GetKey();
		const bool bControl = InKeyEvent.IsControlDown() || InKeyEvent.IsCommandDown();
		const bool bShift = InKeyEvent.IsShiftDown();

		if (bControl)
		{
			if (Key == EKeys::C)
			{
				CopySelectionToClipboard();
				return FReply::Handled();
			}
			if (Key == EKeys::V)
			{
				PasteClipboardOverSelection();
				return FReply::Handled();
			}
			if (Key == EKeys::A)
			{
				SelectAllCells();
				return FReply::Handled();
			}
		}

		if (Key == EKeys::Enter || Key == EKeys::F2)
		{
			if (FocusedCell.IsValid())
			{
				BeginCellEdit(FocusedCell);
				return FReply::Handled();
			}
			return FReply::Unhandled();
		}

		if (Key == EKeys::Escape && !SelectedCells.IsEmpty())
		{
			ClearCellSelection();
			return FReply::Handled();
		}

		if (Key == EKeys::Up)		{ return MoveFocus(-1, 0, bShift); }
		if (Key == EKeys::Down)		{ return MoveFocus(1, 0, bShift); }
		if (Key == EKeys::Left)		{ return MoveFocus(0, -1, bShift); }
		if (Key == EKeys::Right)	{ return MoveFocus(0, 1, bShift); }
		if (Key == EKeys::Tab)		{ return MoveFocus(0, bShift ? -1 : 1, false); }

		return STedsTableViewer::OnKeyDownHandler(MyGeometry, InKeyEvent);
	}

	FReply STedsSpreadsheetViewer::MoveFocus(const int32 RowDelta, const int32 ColumnDelta, const bool bExtend)
	{
		if (!Model || !FocusedCell.IsValid())
		{
			return FReply::Unhandled();
		}

		const TArray<TableViewerItemPtr>& Items = Model->GetItems();
		const int32 ColumnCount = static_cast<int32>(Model->GetColumnCount());

		const int32 CurrentRow = GetRowIndex(FocusedCell.Row);
		const int32 CurrentColumn = Model->GetColumnIndex(FocusedCell.ColumnName);
		if (CurrentRow == INDEX_NONE || CurrentColumn == INDEX_NONE || Items.IsEmpty() || ColumnCount == 0)
		{
			return FReply::Unhandled();
		}
		
		const int32 NextRow = FMath::Clamp(CurrentRow + RowDelta, 0, Items.Num() - 1);

		int32 NextColumn = CurrentColumn;
		if (ColumnDelta != 0)
		{
			const int32 Found = FindSelectableColumn(
				FMath::Clamp(CurrentColumn + ColumnDelta, 0, ColumnCount - 1), ColumnDelta > 0 ? 1 : -1);

			if (Found == INDEX_NONE)
			{
				return FReply::Handled();
			}

			NextColumn = Found;
		}

		const FCellKey NextCell{ Items[NextRow], Model->GetColumnName(NextColumn) };

		const TSet<FCellKey> OldSelection = MoveTemp(SelectedCells);

		if (bExtend && AnchorCell.IsValid())
		{
			SelectedCells.Reset();
			SelectCellRange(AnchorCell, NextCell);
		}
		else
		{
			SelectedCells.Reset();
			SelectedCells.Add(NextCell);
			AnchorCell = NextCell;
			FocusedCell = NextCell;
		}

		if (ListView)
		{
			ListView->RequestScrollIntoView(Items[NextRow]);
		}

		SyncNewSelectedCells(OldSelection, SelectedCells);
		SyncRowSelectionFromCells(ESelectInfo::OnKeyPress);

		return FReply::Handled();
	}

	void STedsSpreadsheetViewer::SelectCell(const FCellKey& Cell)
	{
		if (Model)
		{
			const int32 RowIndex = GetRowIndex(Cell.Row);
			if (RowIndex != INDEX_NONE && Model->GetColumnIndex(Cell.ColumnName) != INDEX_NONE && IsColumnSelectable(Cell.ColumnName))
			{
				const TSet<FCellKey> OldSelection = MoveTemp(SelectedCells);
				SelectedCells.Reset();
				SelectedCells.Add(Cell);
				AnchorCell = Cell;
				FocusedCell = Cell;

				if (ListView)
				{
					ListView->RequestScrollIntoView(Model->GetItems()[RowIndex]);
				}
				SyncNewSelectedCells(OldSelection, SelectedCells);
				SyncRowSelectionFromCells(ESelectInfo::Direct);
			}
		}
	}

	bool STedsSpreadsheetViewer::BeginCellEdit(const FCellKey& Cell)
	{
		if (Model && IsColumnEditable(Cell.ColumnName))
		{
			if (const ICoreProvider* Storage = Model->GetDataStorageInterface())
			{
				const TSharedPtr<STedsSpreadsheetViewerRow> Row = FindRowWidget(Cell.Row);
				if (!Row)
				{
					return false;
				}

				const RowHandle CellWidgetRow = Row->GetCellWidgetRowHandle(Cell.ColumnName);
				if (Storage->IsRowAvailable(CellWidgetRow) && !Storage->HasColumns<FSpreadsheetCellReadOnlyTag>(CellWidgetRow)
					&& IsCellAccessible(Cell, ECellAccess::Write))
				{
					// The TEDS widgets can define what they want to do when entering edit mode
					if (const FWidgetEnterEditModeColumn* EnterEditMode = Storage->GetColumn<FWidgetEnterEditModeColumn>(CellWidgetRow))
					{
						if (EnterEditMode->OnEnterEditMode && EnterEditMode->OnEnterEditMode->IsBound())
						{
							EnterEditMode->OnEnterEditMode->Execute();
							return true;
						}
					}
				}
			}
		}
		return false;
		// TODO: allow binding a default edit action if no specific one is defined for the widget
		// ex: cannot edit an array property inline, so have it focus on the property in the details panel
	}

	void STedsSpreadsheetViewer::SetCellValueAccessor(const FName ColumnName, FSpreadsheetCellValueAccessor Accessor)
	{
		CellValueAccessors.Add(ColumnName, MoveTemp(Accessor));
	}

	void STedsSpreadsheetViewer::RemoveCellValueAccessor(const FName ColumnName)
	{
		CellValueAccessors.Remove(ColumnName);
	}

	void STedsSpreadsheetViewer::ClearCellValueAccessors()
	{
		CellValueAccessors.Reset();
	}

	const UScriptStruct* STedsSpreadsheetViewer::ResolveColumnType(const FName ColumnName) const
	{
		if (!Model)
		{
			return nullptr;
		}

		if (const TSharedPtr<FTedsTableViewerColumn> Column = Model->GetColumn(ColumnName))
		{
			for (const TWeakObjectPtr<const UScriptStruct>& Matched : Column->GetMatchedColumns())
			{
				if (const UScriptStruct* MatchedType = Matched.Get(); MatchedType && FSpreadsheetCellValue::GetSingleProperty(MatchedType))
				{
					return MatchedType;
				}
			}
		}

		return nullptr;
	}

	FString STedsSpreadsheetViewer::GetCellText(const FCellKey& Cell) const
	{
		ICoreProvider* Storage = Model ? Model->GetDataStorageInterface() : nullptr;
		if (!Storage)
		{
			return FString();
		}

		if (const FSpreadsheetCellValueAccessor* Accessor = CellValueAccessors.Find(Cell.ColumnName))
		{
			return Accessor->GetText ? Accessor->GetText(*Storage, Cell.Row) : FString();
		}

		return FSpreadsheetCellValue::GetText(Storage, Cell.Row, ResolveColumnType(Cell.ColumnName));
	}

	bool STedsSpreadsheetViewer::SetCellText(const FCellKey& Cell, const FString& NewValue)
	{
		ICoreProvider* Storage = Model ? Model->GetDataStorageInterface() : nullptr;
		if (!Storage)
		{
			return false;
		}

		if (const FSpreadsheetCellValueAccessor* Accessor = CellValueAccessors.Find(Cell.ColumnName))
		{
			return Accessor->SetText ? Accessor->SetText(*Storage, Cell.Row, NewValue) : false;
		}

		const UScriptStruct* ColumnType = ResolveColumnType(Cell.ColumnName);
		return ColumnType && FSpreadsheetCellValue::SetText(Storage, Cell.Row, ColumnType, NewValue);
	}

	bool STedsSpreadsheetViewer::GetSelectionBounds(int32& OutRowMin, int32& OutRowMax, int32& OutColumnMin, int32& OutColumnMax) const
	{
		if (!Model)
		{
			return false;
		}

		OutRowMin = MAX_int32;
		OutRowMax = INDEX_NONE;
		OutColumnMin = MAX_int32;
		OutColumnMax = INDEX_NONE;

		for (const FCellKey& Cell : SelectedCells)
		{
			const int32 RowIndex = GetRowIndex(Cell.Row);
			const int32 ColumnIndex = Model->GetColumnIndex(Cell.ColumnName);
			if (RowIndex == INDEX_NONE || ColumnIndex == INDEX_NONE)
			{
				continue;
			}

			OutRowMin = FMath::Min(OutRowMin, RowIndex);
			OutRowMax = FMath::Max(OutRowMax, RowIndex);
			OutColumnMin = FMath::Min(OutColumnMin, ColumnIndex);
			OutColumnMax = FMath::Max(OutColumnMax, ColumnIndex);
		}

		return OutRowMax != INDEX_NONE;
	}

	int32 STedsSpreadsheetViewer::GetRowIndex(const RowHandle Row) const
	{
		return RowIndexByHandle.FindRef(Row, INDEX_NONE);
	}

	void STedsSpreadsheetViewer::CopySelectionToClipboard() const
	{
		using namespace SpreadsheetViewer::Private;

		int32 RowMin = 0, RowMax = 0, ColumnMin = 0, ColumnMax = 0;
		if (!GetSelectionBounds(RowMin, RowMax, ColumnMin, ColumnMax))
		{
			return;
		}

		const TArray<TableViewerItemPtr>& Items = Model->GetItems();
		
		FString Text;
		for (int32 RowIndex = RowMin; RowIndex <= RowMax; ++RowIndex)
		{
			if (RowIndex > RowMin)
			{
				Text += RowDelimiter;
			}

			for (int32 ColumnIndex = ColumnMin; ColumnIndex <= ColumnMax; ++ColumnIndex)
			{
				if (ColumnIndex > ColumnMin)
				{
					Text += ColumnDelimiter;
				}

				const FCellKey Cell{ Items[RowIndex], Model->GetColumnName(ColumnIndex) };
				if (SelectedCells.Contains(Cell) && IsCellAccessible(Cell, ECellAccess::Read))
				{
					Text += GetCellText(Cell);
				}
			}
		}

		FPlatformApplicationMisc::ClipboardCopy(*Text);
	}

	void STedsSpreadsheetViewer::PasteClipboardOverSelection()
	{
		using namespace SpreadsheetViewer::Private;

		if (!Model)
		{
			return;
		}

		FString Clipboard;
		FPlatformApplicationMisc::ClipboardPaste(Clipboard);
		if (Clipboard.IsEmpty())
		{
			return;
		}

		Clipboard.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
		Clipboard.ReplaceInline(TEXT("\r"), TEXT("\n"));

		while (Clipboard.EndsWith(TEXT("\n"), ESearchCase::CaseSensitive))
		{
			Clipboard.LeftChopInline(1);
		}

		TArray<FString> Lines;
		Clipboard.ParseIntoArray(Lines, TEXT("\n"), /*InCullEmpty*/ false);
		if (Lines.IsEmpty())
		{
			return;
		}

		int32 RowMin = 0, RowMax = 0, ColumnMin = 0, ColumnMax = 0;
		if (!GetSelectionBounds(RowMin, RowMax, ColumnMin, ColumnMax))
		{
			return;
		}

		const TArray<TableViewerItemPtr>& Items = Model->GetItems();
		const int32 ColumnCount = static_cast<int32>(Model->GetColumnCount());

		FScopedTransaction Transaction(LOCTEXT("PasteCells", "Paste Cells"));
		bool bWroteAnything = false;

		TArray<FString> Values;
		Lines[0].ParseIntoArray(Values, ColumnDelimiter, /*InCullEmpty*/ false);

		if (Lines.Num() == 1 && Values.Num() == 1 && SelectedCells.Num() > 1)
		{
			const FString& Value = Values[0];

			// Sort by the row so that cells can be grouped together by them
			TArray<FCellKey> SortedCells = SelectedCells.Array();
			SortedCells.Sort([this](const FCellKey& LHS, const FCellKey& RHS) { return GetRowIndex(LHS.Row) < GetRowIndex(RHS.Row); });

			for (const FCellKey& Cell : SortedCells)
			{
				if (!IsColumnSelectable(Cell.ColumnName) || !IsColumnEditable(Cell.ColumnName) || !IsColumnPasteable(Cell.ColumnName)
					|| !IsCellAccessible(Cell, ECellAccess::Read) || !IsCellAccessible(Cell, ECellAccess::Write))
				{
					continue;
				}
				bWroteAnything |= SetCellText(Cell, Value);
			}
		}
		else
		{
			for (int32 LineIndex = 0; LineIndex < Lines.Num(); ++LineIndex)
			{
				const int32 TargetRow = RowMin + LineIndex;
				if (!Items.IsValidIndex(TargetRow))
				{
					break;
				}

				Lines[LineIndex].ParseIntoArray(Values, ColumnDelimiter, /*InCullEmpty*/ false);

				for (int32 ValueIndex = 0; ValueIndex < Values.Num(); ++ValueIndex)
				{
					const int32 TargetColumn = ColumnMin + ValueIndex;
					if (TargetColumn >= ColumnCount)
					{
						break;
					}

					const FName TargetColumnName = Model->GetColumnName(TargetColumn);
					const FCellKey TargetCell{ Items[TargetRow], TargetColumnName };
					
					if (!IsColumnSelectable(TargetColumnName) || !IsColumnEditable(TargetColumnName)
						|| !IsColumnPasteable(TargetColumnName) || !IsCellAccessible(TargetCell, ECellAccess::Read)
						|| !IsCellAccessible(TargetCell, ECellAccess::Write))
					{
						continue;
					}

					bWroteAnything |= SetCellText(TargetCell, Values[ValueIndex]);
				}
			}
		}

		if (!bWroteAnything)
		{
			Transaction.Cancel();
		}
	}
	
} // namespace UE::Editor::DataStorage

#undef LOCTEXT_NAMESPACE
