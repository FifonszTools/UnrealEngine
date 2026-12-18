// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "A2UICatalog.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Input/DragAndDrop.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Layout/Margin.h"
#include "Misc/Attribute.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Types/SlateEnums.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/STreeView.h"

class FJsonObject;
class FJsonValue;
class ITableRow;
class STableViewBase;

namespace UE::A2UI
{

class FA2UICatalog;
class SA2UISurface;

/** NumberField, ErrorText, ReorderableList, Table and Tree: the components a panel over data needs beyond the basic set. */
void RegisterDataComponents(FA2UICatalog& Catalog);

/**
 * A row of a ReorderableList, a Table or a Tree being dragged. It names the widget the drag started on, which is the
 * only one that accepts it, and holds the rebuilds a model change brings until the drop or the cancel, so the rows
 * under the cursor stay the ones that were drawn. A layout set again during the drag still rebuilds at once.
 */
class FA2UIRowDragDropOp : public FDragAndDropVerticalBoxOp
{
public:
	DRAG_DROP_OPERATOR_TYPE(FA2UIRowDragDropOp, FDragAndDropVerticalBoxOp)

	struct FRow
	{
		FString ScopePath;
		/** The row's position in a list; INDEX_NONE for a tree row. */
		int32 Index = INDEX_NONE;
		/** The row's id in a tree; empty for a list row. */
		FString Id;
		FText Label;
	};

	static TSharedRef<FA2UIRowDragDropOp> New(SA2UISurface& Surface, const TSharedRef<const SWidget>& Source, FRow Row);

	virtual ~FA2UIRowDragDropOp() override;

	virtual void OnDrop(bool bDropWasHandled, const FPointerEvent& MouseEvent) override;
	virtual TSharedPtr<SWidget> GetDefaultDecorator() const override;

	/** True for the list or tree widget the row was pulled from: a component rebuilt since is another widget, with other rows. */
	bool StartedOn(const SWidget& Widget) const;

	const FRow& GetRow() const;

	/** What the drop under the cursor will do, or why it is refused. */
	void SetHoverText(const FText& Text, bool bInDropAllowed);

	/** Back to the row's label alone, for a cursor over nothing that takes the row. */
	void ResetHoverText();

	FText GetHoverText() const;

	bool IsDropAllowed() const;

private:
	void ReleaseSurface();
	const FSlateBrush* GetHoverIcon() const;

	TWeakPtr<SA2UISurface> Surface;
	TWeakPtr<const SWidget> Source;
	FRow Row;
	FText HoverText;
	bool bDropAllowed = false;
	bool bHoldsSurface = false;
};

/**
 * The rows of a ReorderableList or a Table. A row whose list has a move action is dragged by its grip, or by any part
 * of it that takes no input itself, to where its Up and Down buttons could bring it; the drop fires the move action as
 * the buttons do and leaves the rows as drawn, for the refresh that follows the action to redraw.
 */
class SA2UIRowList : public SDragAndDropVerticalBox
{
public:
	SLATE_BEGIN_ARGS(SA2UIRowList) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const FA2UIBuildContext& Context);

	struct FRow
	{
		FString ScopePath;
		bool bCanMoveUp = true;
		bool bCanMoveDown = true;
	};

	/** Adds a row as the next slot; rows come before any other slot. */
	void AddRow(FRow Row, const TSharedRef<SWidget>& Content, const FMargin& Padding);

	void SetRowContent(int32 Index, const TSharedRef<SWidget>& Content);

	int32 GetRowCount() const;

	/** True when the list is draggable and the row has somewhere to go. */
	bool CanDragRow(int32 Index) const;

	/**
	 * Where the row at DraggedIndex lands when dropped on Zone of the row at TargetIndex, counted after it is taken out:
	 * the "to" of the move action. Unset when the drop is not offered.
	 */
	TOptional<int32> CanDropRow(int32 DraggedIndex, int32 TargetIndex, EItemDropZone Zone) const;

	/** Drops as the mouse would: fires the move action in the dragged row's scope. False when the drop is not offered. */
	bool DropRow(int32 DraggedIndex, int32 TargetIndex, EItemDropZone Zone);

	virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnDragDetected(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnDrop(const FGeometry& MyGeometry, const FDragDropEvent& DragDropEvent) override;

private:
	TOptional<EItemDropZone> HandleCanAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone Zone, int32 SlotIndex, SVerticalBox::FSlot* Slot);
	FReply HandleAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone Zone, int32 SlotIndex, SVerticalBox::FSlot* Slot);
	void HandleDragLeave(const FDragDropEvent& DragDropEvent);
	FText GetRowLabel(int32 Index) const;
	/** True when the model no longer holds what the list or the row at Index was drawn from. */
	bool IsRowStale(int32 Index) const;

	SA2UISurface* Surface = nullptr;
	TSharedPtr<FJsonObject> Component;
	FString ComponentId;
	FString ScopePath;
	FString RowComponentId;
	TSharedPtr<FJsonValue> MoveAction;
	bool bDraggable = false;
	TArray<FRow> Rows;
	/** The row under the last press: the box looks the row up when the drag is detected, by when the cursor may have left it. */
	int32 PressedRowIndex = INDEX_NONE;
	bool bDropFired = false;
};

/**
 * The Tree component's widget: a flat list of rows, each naming its parent by id, drawn as an STreeView. Each row's
 * template is built while the surface builds the tree, as a template item of its own. Expansion is kept on the surface
 * per row id, so a rebuild keeps it; the selection is the bound value, written on a pick and followed when the model
 * changes it. With a move action a row is dragged onto another row, to become its last child, or beside one, to take
 * that place under the same parent; the drop fires the action and the tree is redrawn by the refresh that follows.
 */
class SA2UITree : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SA2UITree) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const FA2UIBuildContext& Context);

	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;

	/** The row ids in document order, for tests and tools. */
	TArray<FString> GetRowIds() const;

	/** How deep the row is: 0 for a row whose parent is no row; INDEX_NONE for an unknown id. */
	int32 GetRowDepth(const FString& RowId) const;

	bool IsRowExpanded(const FString& RowId) const;

	void SetRowExpanded(const FString& RowId, bool bExpanded);

	/** Selects the row as a click would: the selection is written and the action fired. False for an unknown id. */
	bool SelectRow(const FString& RowId);

	/** What a left click on the row does once the selection has followed it: the click action is fired. False for an unknown id. */
	bool ClickRow(const FString& RowId);

	FString GetSelectedRowId() const;

	/** True when the row DraggedId may be dropped on Zone of the row TargetId, as the tree answers the mouse during a drag. */
	bool CanDropRow(const FString& DraggedId, const FString& TargetId, EItemDropZone Zone) const;

	/** Drops as the mouse would: fires the move action in the dragged row's scope and expands the new parent. False when the drop is not offered. */
	bool DropRow(const FString& DraggedId, const FString& TargetId, EItemDropZone Zone);

private:
	struct FRow
	{
		FString Id;
		FString ScopePath;
		TSharedPtr<SWidget> Content;
		TArray<TSharedPtr<FRow>> Children;
		int32 Depth = 0;
		/** Empty for a root. */
		FString ParentId;
	};
	using FRowPtr = TSharedPtr<FRow>;

	struct FDrop
	{
		/** Null for a row that becomes a root. */
		FRowPtr Parent;
		/** Among the parent's children, the dragged row left out; INDEX_NONE for last. */
		int32 Index = INDEX_NONE;
		/** True for a drop onto the parent, or one that counts as such: the row goes last under it. */
		bool bUnderParent = false;
	};

	/** What a drop does, or false with the reason when the tree has one to give. */
	bool FindDrop(const FRowPtr& Dragged, const FRowPtr& Target, EItemDropZone Zone, FDrop& OutDrop, FText& OutRefusal) const;
	bool RowAllows(const TCHAR* Property, const FString& RowScopePath, bool bDefault) const;
	FText GetRowLabel(const FRow& Row) const;
	FReply OnRowDragDetected(const FGeometry& Geometry, const FPointerEvent& PointerEvent, FRowPtr Row);
	TOptional<EItemDropZone> OnRowCanAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone Zone, FRowPtr Target);
	FReply OnRowAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone Zone, FRowPtr Target);
	void OnRowDragLeave(const FDragDropEvent& DragDropEvent);
	/** The row the operation drags, when it started on this tree. */
	FRowPtr FindDraggedRow(const FDragDropEvent& DragDropEvent) const;
	TSharedRef<ITableRow> OnGenerateRow(FRowPtr Row, const TSharedRef<STableViewBase>& OwnerTable);
	void OnGetChildren(FRowPtr Row, TArray<FRowPtr>& OutChildren);
	void OnExpansionChanged(FRowPtr Row, bool bExpanded);
	void OnSelectionChanged(FRowPtr Row, ESelectInfo::Type SelectInfo);
	void OnRowClicked(FRowPtr Row);
	FString GetExpansionKey(const FString& RowId) const;

	/** Shows the bound selection without writing it back; bReveal expands its ancestors, for a selection that changed. */
	void FollowSelection(bool bReveal);

	SA2UISurface* Surface = nullptr;
	TSharedPtr<FJsonObject> Component;
	FString ComponentId;
	FString ScopePath;
	TSharedPtr<FJsonValue> MoveAction;
	bool bExpandedByDefault = true;
	TAttribute<FString> Selection;
	/** The bound selection as last followed: a pick that could not be written does not make the tree drop it again. */
	FString FollowedSelection;
	TArray<FRowPtr> RootRows;
	TArray<FRowPtr> RowsInOrder;
	TMap<FString, FRowPtr> RowsById;
	TSharedPtr<STreeView<FRowPtr>> TreeView;
};

} // namespace UE::A2UI
