// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#include "Widgets/STedsTableViewerRow.h"

#include "Columns/SlateDelegateColumns.h"
#include "Editor.h"
#include "Elements/Columns/TypedElementHiearchyColumns.h"
#include "DragAndDrop/TedsDragDropOp.h"
#include "TedsTableViewerColumn.h"
#include "TedsTableViewerUtils.h"
#include "TedsTableViewerWidgetColumns.h"
#include "Styling/AppStyle.h"
#include "Widgets/STedsTableViewer.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Views/SExpanderArrow.h"

#define LOCTEXT_NAMESPACE "TedsTableViewerRow"

namespace UE::Editor::DataStorage
{
	void STedsTableViewerRow::Construct(const FArguments& InArgs, TSharedRef<STableViewBase> OwnerTableView, TSharedRef<FTedsTableViewerModel> InTableViewerModel, TWeakPtr<const ITableViewer> InTableViewer)
	{
		Item = InArgs._Item;
		TableViewerModel = MoveTemp(InTableViewerModel);
		WeakTableViewer = MoveTemp(InTableViewer);
		WidgetRowHandle = InArgs._WidgetRowHandle;
		TableViewerWidgetRowHandle = InArgs._TableViewerWidgetRowHandle;
		ItemHeight = InArgs._ItemHeight;
		bShowWires = InArgs._ShowWires;
		bShowDropIndicator = InArgs._ShowDropIndicator;
		bIsReadOnly = InArgs._IsReadOnly;
		// Set before the base Construct, which calls ConstructChildren.
		OnWrapRowContent = InArgs._OnWrapRowContent;
		ExpanderPlacement = InArgs._ExpanderPlacement;
		ExpanderIndentAmount = InArgs._ExpanderIndentAmount;
		ExpanderPadding = InArgs._ExpanderPadding;
		ExpanderForegroundColor = InArgs._ExpanderForegroundColor;
		OnSetupCellWidgetRow = InArgs._OnSetupCellWidgetRow;

		const auto Args = FSuperRowType::FArguments()
		.Padding(InArgs._Padding)
		.ShowWires(bShowWires)
		.OnDragDetected(this, &STedsTableViewerRow::HandleOnDragDetected)
		.OnDragEnter(this, &STedsTableViewerRow::HandleOnDragEnter)
		.OnDragLeave(this, &STedsTableViewerRow::HandleOnDragLeave)
		.OnDrop(this, &STedsTableViewerRow::HandleOnDrop)
		.Style(InArgs._Style ? InArgs._Style : &FAppStyle::Get().GetWidgetStyle<FTableRowStyle>("SceneOutliner.TableViewRow"));

		bHasRowToolTip = InArgs._GenerateToolTip && Item != InvalidRowHandle;

		SMultiColumnTableRow<TableViewerItemPtr>::Construct(Args, MoveTemp(OwnerTableView));

		if (bHasRowToolTip)
		{
			TableViewerUtils::AssignRowToolTip(SharedThis(this), Item, WidgetRowHandle);
		}
	}

	TSharedRef<SWidget> STedsTableViewerRow::GenerateWidgetForColumn(const FName& ColumnName)
	{
		if(TSharedPtr<FTedsTableViewerColumn> Column = TableViewerModel->GetColumn(ColumnName))
		{
			// Lambda so we can access member function (capturing this is safe since this lambda is run immediately and discarded)
			auto WidgetRowSetupDelegate = [this] (ICoreProvider& InStorage, const RowHandle& InUIRowHandle)
			{
				SetupWidgetColumns(InStorage, InUIRowHandle);
			};

			if (TSharedPtr<SWidget> RowWidget = Column->ConstructRowWidget(Item, WidgetRowSetupDelegate))
			{
				// Apply read only gating to block interaction with cell content unless the column opts out via IsReadOnlyExemptName
				bool bCellEnabled = !bIsReadOnly;
				if (!bCellEnabled)
				{
					FMetaDataEntryView ExemptEntry = Column->GetMetaData().FindForColumnsOrGeneric(Column->GetMatchedColumns(), IsReadOnlyExemptName);
					if (const bool* bExempt = ExemptEntry.TryGetExact<bool>())
					{
						bCellEnabled = *bExempt;
					}
				}

				// Bound rather than fixed so the cell follows FTedsTableViewerUnselectableRowTag being added to or removed from the row's UI row.
				// The expander arrow (SHierarchyViewerRow) sits outside this box, so unselectable rows can still be expanded and collapsed.
				return SNew(SBox)
						.HeightOverride(this, &STedsTableViewerRow::GetCurrentItemHeight)
						.MinDesiredHeight(20.f)
						.VAlign(VAlign_Center)
						.IsEnabled(TAttribute<bool>::CreateSP(this, &STedsTableViewerRow::IsCellEnabled, bCellEnabled))
						[
							RowWidget.ToSharedRef()
						];
			}
		}

		return SNullWidget::NullWidget;
	}

	int32 STedsTableViewerRow::OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect,
		FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
	{
		// Apply the ReadOnly state to show widgets in a disabled state (e.g. ESlateDrawEffect::DisabledEffect) without full disabled gating
		return SMultiColumnTableRow<TableViewerItemPtr>::OnPaint(
			Args, AllottedGeometry, MyCullingRect, OutDrawElements, LayerId, InWidgetStyle, bParentEnabled && !bIsReadOnly);
	}

	void STedsTableViewerRow::ConstructChildren(ETableViewMode::Type InOwnerTableMode, const TAttribute<FMargin>& InPadding,
		const TSharedRef<SWidget>& InContent)
	{
		TSharedRef<SWidget> WrappedContent = OnWrapRowContent.IsBound()
			? OnWrapRowContent.Execute(Item, SharedThis(this), InContent)
			: InContent;
		if (const TSharedPtr<SWidget> LeadingContent = MakeLeadingRowContent())
		{
			WrappedContent = SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				// Fill, as STableRow's own expander slot does: SExpanderArrow sizes its wires from its allotted height and
				// centers the arrow itself.
				.VAlign(VAlign_Fill)
				[
					LeadingContent.ToSharedRef()
				]
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				[
					WrappedContent
				];
		}
		// Decorators go around the row's content, never around the row itself, since the list needs the ITableRow back.
		// The UI row persists while the row is virtualized away, so a regenerated row is decorated again from the same tags.
		if (IUiProvider* StorageUi = TableViewerModel->GetDataStorageUiProvider())
		{
			WrappedContent = StorageUi->DecorateWidget(WidgetRowHandle, StorageUi->FindPurpose(TableViewerUtils::GetRowWidgetPurposeID()),
				WrappedContent, FMetaDataView());
		}
		SMultiColumnTableRow<TableViewerItemPtr>::ConstructChildren(InOwnerTableMode, InPadding, WrappedContent);
	}

	TSharedPtr<SWidget> STedsTableViewerRow::MakeLeadingRowContent()
	{
		return nullptr;
	}

	ESelectionMode::Type STedsTableViewerRow::GetSelectionMode() const
	{
		return IsSelectable() ? SMultiColumnTableRow<TableViewerItemPtr>::GetSelectionMode() : ESelectionMode::None;
	}

	FReply STedsTableViewerRow::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
	{
		if (!IsSelectable() && (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton || MouseEvent.GetEffectingButton() == EKeys::RightMouseButton))
		{
			return FReply::Handled();
		}
		return SMultiColumnTableRow<TableViewerItemPtr>::OnMouseButtonDown(MyGeometry, MouseEvent);
	}

	FReply STedsTableViewerRow::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
	{
		if (!IsSelectable() && (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton || MouseEvent.GetEffectingButton() == EKeys::RightMouseButton))
		{
			return FReply::Handled();
		}
		return SMultiColumnTableRow<TableViewerItemPtr>::OnMouseButtonUp(MyGeometry, MouseEvent);
	}

	bool STedsTableViewerRow::IsSelectable() const
	{
		const ICoreProvider* Storage = TableViewerModel ? TableViewerModel->GetDataStorageInterface() : nullptr;
		return !Storage || TableViewerUtils::IsTableViewerUIRowSelectable(*Storage, WidgetRowHandle);
	}

	bool STedsTableViewerRow::IsCellEnabled(bool bReadOnlyCellEnabled) const
	{
		return bReadOnlyCellEnabled && IsSelectable();
	}

	void STedsTableViewerRow::SetupWidgetColumns(ICoreProvider& InStorage, const RowHandle& InUIRowHandle)
	{
		const FHierarchyHandle WidgetHierarchy = InStorage.FindHierarchyByName(TableViewerUtils::GetWidgetHierarchyName());
		InStorage.SetParentRow(WidgetHierarchy, InUIRowHandle, WidgetRowHandle);

		InStorage.ChangeColumns(InUIRowHandle)
			.AddData(FExternalWidgetSelectionColumn { .IsSelected = MakeShared<FIsSelected>(FIsSelected::CreateSP(this, &STedsTableViewerRow::IsSelected))})
			.AddData(FExternalWidgetExclusiveSelectionColumn { .IsSelectedExclusively = MakeShared<FIsSelected>(FIsSelected::CreateSP(this, &STedsTableViewerRow::IsSelectedExclusively))})
			.Commit();

		if (bHasRowToolTip)
		{
			TableViewerUtils::MarkAsHasRowTooltip(InStorage, InUIRowHandle);
		}

		// Tag the cell so queries can find this table viewer's cells
		const FTedsTableViewerIdentifierColumn* IdentifierColumn = InStorage.GetColumn<FTedsTableViewerIdentifierColumn>(TableViewerWidgetRowHandle);
		if (IdentifierColumn)
		{
			if (const UScriptStruct* CellWidgetTag = TableViewerUtils::GetTableViewerCellWidgetTag(InStorage, IdentifierColumn->Identifier))
			{
				InStorage.AddColumn(InUIRowHandle, CellWidgetTag);
			}
		}

		OnSetupCellWidgetRow.ExecuteIfBound(InStorage, InUIRowHandle);
	}

	FOptionalSize STedsTableViewerRow::GetCurrentItemHeight() const
	{
		return ItemHeight.IsSet() ? ItemHeight.Get() : FOptionalSize();
	}

	FReply STedsTableViewerRow::HandleOnDragDetected(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
	{
		if (!bIsReadOnly && MouseEvent.IsMouseButtonDown(EKeys::LeftMouseButton))
		{
			if (TSharedPtr<const ITableViewer> Viewer = WeakTableViewer.Pin())
			{
				// Add a column noting that a drop event is currently in progress
				if (ICoreProvider* Storage = TableViewerModel->GetDataStorageInterface())
				{
					Storage->AddColumn(TableViewerWidgetRowHandle, FTableViewerDropInfoColumn{.DropTarget = InvalidRowHandle});
				}

				FRowHandleArray Rows;
				Viewer->ForEachSelectedRow([&Rows](RowHandle Row)
				{
					Rows.Add(Row);
				});
			
				TSharedRef<Widgets::FTedsDragDropOp> Operation = Widgets::FTedsDragDropOp::New(MoveTemp(Rows));
				return FReply::Handled().BeginDragDrop(Operation);
			}
			
		}

		return FReply::Unhandled();
	}

	void STedsTableViewerRow::HandleOnDragEnter(const FDragDropEvent& DragDropEvent)
	{
		// A read-only row can't accept a drop, so don't show drop-target affordances for it
		if (bIsReadOnly)
		{
			return;
		}

		// If the drag enters this widget, the row handle corresponding to it is the drop target
		// The actual drop logic is handled in the table viewer widget itself
		if (ICoreProvider* Storage = TableViewerModel->GetDataStorageInterface())
		{
			Storage->AddColumn(TableViewerWidgetRowHandle, FTableViewerDropInfoColumn{.DropTarget = Item});
		}

		if (bShowDropIndicator)
		{
			SetItemDropZone(EItemDropZone::BelowItem);
		}
	}

	void STedsTableViewerRow::HandleOnDragLeave(const FDragDropEvent& DragDropEvent)
	{
		if (bIsReadOnly)
		{
			return;
		}

		// If the drag exits this widget, remove the corresponding row handle as the drop target
		// The actual drop logic is handled in the table viewer widget itself
		if (ICoreProvider* Storage = TableViewerModel->GetDataStorageInterface())
		{
			if (FTableViewerDropInfoColumn* DropInfoColumn = Storage->GetColumn<FTableViewerDropInfoColumn>(TableViewerWidgetRowHandle))
			{
				DropInfoColumn->DropTarget = InvalidRowHandle;
			}
		}

		if (bShowDropIndicator)
		{
			SetItemDropZone(TOptional<EItemDropZone>());
		}
	}

	FReply STedsTableViewerRow::HandleOnDrop(const FDragDropEvent& DragDropEvent)
	{
		if (bShowDropIndicator)
		{
			SetItemDropZone(TOptional<EItemDropZone>());
		}

		// Return Unhandled so the event bubbles to SHierarchyViewer's OnDrop.
		return FReply::Unhandled();
	}

	TSharedRef<SWidget> SHierarchyViewerRow::GenerateWidgetForColumn(const FName& ColumnName)
	{
		TSharedRef<SWidget> ActualWidget = STedsTableViewerRow::GenerateWidgetForColumn(ColumnName);

		FName PrimaryColumName = TableViewerModel->GetPrimaryColumnName();
		
		bool bShowExpanderArrow =
			PrimaryColumName.IsNone()
			? TableViewerModel->GetColumnIndex(ColumnName) == 0 // If there was no primary column specified, the expander shows up on the leftmost column
			: PrimaryColumName == ColumnName; // Otherwise it shows up on the primary column only
			
		if (bShowExpanderArrow && ExpanderPlacement == EHierarchyViewerExpanderPlacement::InPrimaryColumn)
		{
			return SNew(SBox)
				.HeightOverride_Lambda([this]() { return GetCurrentItemHeight(); })
				.MinDesiredHeight(20.0f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					[
						MakeExpander()
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					[
						ActualWidget
					]
				];
		}

		return ActualWidget;
	}

	TSharedPtr<SWidget> SHierarchyViewerRow::MakeLeadingRowContent()
	{
		return ExpanderPlacement == EHierarchyViewerExpanderPlacement::BeforeRowContent ? TSharedPtr<SWidget>(MakeExpander()) : nullptr;
	}

	TSharedRef<SWidget> SHierarchyViewerRow::MakeExpander()
	{
		TSharedRef<SWidget> Expander = SNew(SExpanderArrow, SharedThis(this))
			.IndentAmount(ExpanderIndentAmount)
			.ShouldDrawWires(bShowWires);
		if (ExpanderForegroundColor.IsSet())
		{
			Expander = SNew(SBorder)
				.BorderImage(FAppStyle::GetNoBrush())
				.Padding(0.0f)
				.ForegroundColor(ExpanderForegroundColor)
				[
					Expander
				];
		}
		return SNew(SBox)
			.Padding(ExpanderPadding)
			[
				Expander
			];
	}
} // namespace UE::Editor::DataStorage

#undef LOCTEXT_NAMESPACE
