// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIDataComponents.h"

#include "A2UICatalog.h"
#include "A2UIDataModel.h"
#include "A2UIRowDrag.h"
#include "Containers/Set.h"
#include "Dom/JsonObject.h"
#include "Templates/Function.h"
#include "Dom/JsonValue.h"
#include "Framework/Application/SlateApplication.h"
#include "Input/DragAndDrop.h"
#include "Input/Events.h"
#include "Internationalization/Text.h"
#include "Layout/ArrangedChildren.h"
#include "SA2UISurface.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateTypes.h"
#include "Styling/StyleColors.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "A2UIDataComponents"

namespace UE::A2UI
{

namespace DataComponentsPrivate
{

// A number entry: the value follows the bound path, bounded by min and max when given, an int when integer is true, with
// a slider between the bounds when slider is true; "action" fires on commit when the value changed.
static TSharedRef<SWidget> MakeNumberField(const FA2UIBuildContext& Context)
{
	const bool bInteger = Context.GetBool(TEXT("integer"), false);
	const bool bHasMin = Context.HasProperty(TEXT("min")) && Context.GetBool(TEXT("hasMin"), true);
	const bool bHasMax = Context.HasProperty(TEXT("max")) && Context.GetBool(TEXT("hasMax"), true);
	const TOptional<double> Min = bHasMin ? TOptional<double>(Context.GetNumber(TEXT("min"), 0.0)) : TOptional<double>();
	const TOptional<double> Max = bHasMax ? TOptional<double>(Context.GetNumber(TEXT("max"), 0.0)) : TOptional<double>();
	const double Step = Context.GetNumber(TEXT("step"), 0.0);
	const bool bSlider = Context.GetBool(TEXT("slider"), false) && Min.IsSet() && Max.IsSet();
	const TAttribute<double> Value = Context.NumberAttribute(TEXT("value"), 0.0);
	const auto Commit = [Context, bInteger, Min, Max](double NewValue)
	{
		double Committed = bInteger ? FMath::RoundToDouble(NewValue) : NewValue;
		Committed = Min.IsSet() ? FMath::Max(Committed, Min.GetValue()) : Committed;
		Committed = Max.IsSet() ? FMath::Min(Committed, Max.GetValue()) : Committed;
		if (Committed == Context.GetNumber(TEXT("value"), Committed + 1.0))
		{
			return;
		}
		Context.SetProperty(TEXT("value"), MakeShared<FJsonValueNumber>(Committed));
		Context.FireAction(TEXT("action"));
	};

	return SNew(SNumericEntryBox<double>)
		.Value_Lambda([Value]() { return TOptional<double>(Value.Get()); })
		.MinValue(Min)
		.MaxValue(Max)
		.MinSliderValue(bSlider ? Min : TOptional<double>())
		.MaxSliderValue(bSlider ? Max : TOptional<double>())
		.AllowSpin(bSlider)
		.Delta(Step > 0.0 ? Step : (bInteger ? 1.0 : 0.0))
		.MinFractionalDigits(bInteger ? TOptional<int32>(0) : TOptional<int32>())
		.MaxFractionalDigits(bInteger ? TOptional<int32>(0) : TOptional<int32>())
		.IsEnabled(Context.BoolAttribute(TEXT("editable"), true))
		.ToolTipText(Context.TextAttribute(TEXT("tooltip")))
		.OnValueCommitted_Lambda([Commit](double NewValue, ETextCommit::Type)
		{
			Commit(NewValue);
		});
}

// A refusal or a check result: red, wrapped, and taking no room while its text is empty.
static TSharedRef<SWidget> MakeErrorText(const FA2UIBuildContext& Context)
{
	const TAttribute<FText> Text = Context.TextAttribute(TEXT("text"));
	return SNew(STextBlock)
		.Text(Text)
		.AutoWrapText(true)
		.ColorAndOpacity(FStyleColors::Error)
		.Visibility_Lambda([Text]()
		{
			return Text.Get().IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
		});
}

static TSharedRef<SWidget> MakeRowButton(const TCHAR* Icon, const FText& ToolTip, bool bEnabled, TFunction<void()> OnClick)
{
	return SNew(SButton)
		.ButtonStyle(FAppStyle::Get(), "SimpleButton")
		.ContentPadding(FMargin(2.0f, 1.0f))
		.ToolTipText(ToolTip)
		.IsEnabled(bEnabled)
		.OnClicked_Lambda([OnClick = MoveTemp(OnClick)]()
		{
			OnClick();
			return FReply::Handled();
		})
		[
			SNew(SImage)
				.Image(FAppStyle::GetBrush(Icon))
				.ColorAndOpacity(FSlateColor::UseForeground())
		];
}

static TSharedPtr<FJsonValue> MakeNumber(int32 Number)
{
	return MakeShared<FJsonValueNumber>(Number);
}

/**
 * The rows of a children template, each behind a grip and followed by Up, Down and Remove buttons: "moveAction" fires
 * with {from, to} added to its context (to counted after the row is taken out), "removeAction" with {index}. A row's
 * position in the array is its index. "reorderable" turns the grip and the move buttons off for the whole list and
 * "moveButtons" the buttons alone; "canMoveUp", "canMoveDown" and "canRemove", resolved in each row's scope, turn one
 * button off for one row, and the first two bound how far the row is dragged. DecorateRow wraps a row for its slot.
 */
static TSharedRef<SA2UIRowList> BuildControlledRows(const FA2UIBuildContext& Context, const FMargin& RowPadding, TFunctionRef<TSharedRef<SWidget>(int32, const TSharedRef<SWidget>&)> DecorateRow)
{
	const TSharedRef<SA2UIRowList> List = SNew(SA2UIRowList, Context);
	const TSharedPtr<FJsonObject>* Template = nullptr;
	FString Path;
	FString ComponentId;
	if (!Context.Component->TryGetObjectField(TEXT("children"), Template) || !(*Template)->TryGetStringField(TEXT("path"), Path) || !(*Template)->TryGetStringField(TEXT("componentId"), ComponentId))
	{
		TArray<TSharedRef<SWidget>> Children;
		Context.BuildChildren(TEXT("children"), Children);
		for (int32 Index = 0; Index < Children.Num(); ++Index)
		{
			List->AddRow(SA2UIRowList::FRow{ FString(), false, false }, DecorateRow(Index, Children[Index]), RowPadding);
		}
		return List;
	}

	FString KeyField;
	(*Template)->TryGetStringField(TEXT("key"), KeyField);
	TArray<FString> ItemScopes;
	Context.Surface.RecordTemplate(FA2UIDataModel::JoinPath(Context.ScopePath, Path), KeyField, ItemScopes);

	const bool bReorderable = Context.GetBool(TEXT("reorderable"), true) && Context.HasProperty(TEXT("moveAction"));
	const bool bMoveButtons = bReorderable && Context.GetBool(TEXT("moveButtons"), true);
	const bool bRemovable = Context.HasProperty(TEXT("removeAction"));
	const TSharedPtr<FJsonValue> MoveAction = Context.Component->TryGetField(TEXT("moveAction"));
	const TSharedPtr<FJsonValue> RemoveAction = Context.Component->TryGetField(TEXT("removeAction"));
	SA2UISurface* Surface = &Context.Surface;
	const auto RowAllows = [&Context](const TCHAR* Property, const FString& ItemScope)
	{
		const TSharedPtr<FJsonValue> Allows = Context.Component->TryGetField(Property);
		return !Allows.IsValid() || ValueToBool(Context.Model->ResolveProperty(Allows, ItemScope), true);
	};
	TArray<SA2UIRowList::FRow> RowInfos;
	for (int32 Index = 0; Index < ItemScopes.Num(); ++Index)
	{
		const FString& ItemScope = ItemScopes[Index];
		RowInfos.Add(SA2UIRowList::FRow{ ItemScope, Index > 0 && RowAllows(TEXT("canMoveUp"), ItemScope), Index + 1 < ItemScopes.Num() && RowAllows(TEXT("canMoveDown"), ItemScope) });
	}
	// Every row first: how far one row is dragged depends on the rows around it.
	for (const SA2UIRowList::FRow& RowInfo : RowInfos)
	{
		List->AddRow(RowInfo, SNullWidget::NullWidget, RowPadding);
	}

	for (int32 Index = 0; Index < ItemScopes.Num(); ++Index)
	{
		const FString& ItemScope = ItemScopes[Index];
		const auto Move = [Surface, MoveAction, ItemScope, Index](int32 To)
		{
			Surface->DispatchAction(MoveAction, ItemScope, { { TEXT("from"), MakeNumber(Index) }, { TEXT("to"), MakeNumber(To) } });
		};

		const TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);
		if (bReorderable)
		{
			// The grip takes no input, so a press on it reaches the list, which starts the drag.
			Row->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(SImage)
					.Image(FAppStyle::GetBrush("Icons.DragHandle"))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					.Cursor(EMouseCursor::GrabHand)
					.ToolTipText(LOCTEXT("DragRow", "Drag to move"))
					.Visibility(List->CanDragRow(Index) ? EVisibility::Visible : EVisibility::Hidden)
			];
		}
		Row->AddSlot().FillWidth(1.0f).VAlign(VAlign_Center)
		[
			Surface->BuildTemplateItem(ComponentId, ItemScope)
		];
		if (bMoveButtons)
		{
			Row->AddSlot().AutoWidth().VAlign(VAlign_Center)[MakeRowButton(TEXT("Icons.ChevronUp"), LOCTEXT("MoveUp", "Move up"), RowInfos[Index].bCanMoveUp, [Move, Index]() { Move(Index - 1); })];
			Row->AddSlot().AutoWidth().VAlign(VAlign_Center)[MakeRowButton(TEXT("Icons.ChevronDown"), LOCTEXT("MoveDown", "Move down"), RowInfos[Index].bCanMoveDown, [Move, Index]() { Move(Index + 1); })];
		}
		if (bRemovable)
		{
			Row->AddSlot().AutoWidth().VAlign(VAlign_Center)[MakeRowButton(TEXT("Icons.Delete"), LOCTEXT("Remove", "Remove"), RowAllows(TEXT("canRemove"), ItemScope), [Surface, RemoveAction, ItemScope, Index]()
			{
				Surface->DispatchAction(RemoveAction, ItemScope, { { TEXT("index"), MakeNumber(Index) } });
			})];
		}
		List->SetRowContent(Index, DecorateRow(Index, Row));
	}
	return List;
}

static TSharedRef<SWidget> MakeReorderableList(const FA2UIBuildContext& Context)
{
	// The space between two rows is inside each row's widget: the box finds no row under a slot's padding, so a
	// release there would drop nothing.
	const TSharedRef<SA2UIRowList> List = BuildControlledRows(Context, FMargin(0.0f), [](int32, const TSharedRef<SWidget>& Row) -> TSharedRef<SWidget>
	{
		return SNew(SBox).Padding(FMargin(0.0f, 1.0f))[Row];
	});
	if (List->GetRowCount() == 0 && Context.HasProperty(TEXT("empty")))
	{
		List->AddSlot().AutoHeight()[SNew(STextBlock).Text(Context.TextAttribute(TEXT("empty"))).ColorAndOpacity(FSlateColor::UseSubduedForeground())];
	}
	return List;
}

/**
 * A ReorderableList under a header row: "columns" [{header, weight | width}] titles the cells a row component lays out
 * with the same weights or widths; rows alternate their background.
 */
static TSharedRef<SWidget> MakeTable(const FA2UIBuildContext& Context)
{
	const TSharedRef<SHorizontalBox> Header = SNew(SHorizontalBox);
	const TArray<TSharedPtr<FJsonValue>>* Columns = nullptr;
	if (Context.Component->TryGetArrayField(TEXT("columns"), Columns))
	{
		for (const TSharedPtr<FJsonValue>& ColumnValue : *Columns)
		{
			const TSharedPtr<FJsonObject>* Column = nullptr;
			if (!ColumnValue.IsValid() || !ColumnValue->TryGetObject(Column))
			{
				continue;
			}
			double Weight = 1.0;
			double Width = 0.0;
			(*Column)->TryGetNumberField(TEXT("weight"), Weight);
			const bool bFixed = (*Column)->TryGetNumberField(TEXT("width"), Width);
			const FString HeaderText = ValueToString(Context.Model->ResolveProperty((*Column)->TryGetField(TEXT("header")), Context.ScopePath), FString());
			const TSharedRef<SWidget> Title = SNew(STextBlock)
				.Text(FText::FromString(HeaderText))
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9));
			if (bFixed)
			{
				Header->AddSlot().AutoWidth().Padding(4.0f, 2.0f)[SNew(SBox).WidthOverride(static_cast<float>(Width))[Title]];
			}
			else
			{
				Header->AddSlot().FillWidth(static_cast<float>(Weight)).Padding(4.0f, 2.0f)[Title];
			}
		}
	}

	const TSharedRef<SA2UIRowList> List = BuildControlledRows(Context, FMargin(0.0f), [](int32 Index, const TSharedRef<SWidget>& Row) -> TSharedRef<SWidget>
	{
		return SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush(Index % 2 == 0 ? "Brushes.Recessed" : "Brushes.Panel"))
			.Padding(2.0f)
			[
				Row
			];
	});
	const TSharedRef<SVerticalBox> Box = SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SBorder).BorderImage(FAppStyle::GetBrush("DetailsView.CategoryTop")).Padding(2.0f)[Header]
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			List
		];
	if (List->GetRowCount() == 0 && Context.HasProperty(TEXT("empty")))
	{
		Box->AddSlot().AutoHeight().Padding(4.0f)[SNew(STextBlock).Text(Context.TextAttribute(TEXT("empty"))).ColorAndOpacity(FSlateColor::UseSubduedForeground())];
	}
	return Box;
}

// A tree over a flat children template: see SA2UITree and the Tree entry of the authoring guide.
static TSharedRef<SWidget> MakeTree(const FA2UIBuildContext& Context)
{
	const TSharedRef<SA2UITree> Tree = SNew(SA2UITree, Context);
	const double Height = Context.GetNumber(TEXT("height"), 0.0);
	return SNew(SBox)
		.MaxDesiredHeight(Height > 0.0 ? FOptionalSize(static_cast<float>(Height)) : FOptionalSize())
		[
			Tree
		];
}

static TSharedPtr<FA2UIRowDragDropOp> GetRowDrag()
{
	const TSharedPtr<FDragDropOperation> Operation = FSlateApplication::Get().GetDragDroppingContent();
	return Operation.IsValid() && Operation->IsOfType<FA2UIRowDragDropOp>() ? StaticCastSharedPtr<FA2UIRowDragDropOp>(Operation) : nullptr;
}

} // namespace DataComponentsPrivate

FString GetRowDragTooltip()
{
	const TSharedPtr<FA2UIRowDragDropOp> Drag = DataComponentsPrivate::GetRowDrag();
	return Drag.IsValid() ? Drag->GetHoverText().ToString() : FString();
}

bool IsRowDropOffered()
{
	const TSharedPtr<FA2UIRowDragDropOp> Drag = DataComponentsPrivate::GetRowDrag();
	return Drag.IsValid() && Drag->IsDropAllowed();
}

TSharedRef<FA2UIRowDragDropOp> FA2UIRowDragDropOp::New(SA2UISurface& Surface, const TSharedRef<const SWidget>& Source, FRow Row)
{
	const TSharedRef<FA2UIRowDragDropOp> Operation = MakeShared<FA2UIRowDragDropOp>();
	Operation->Surface = StaticCastSharedRef<SA2UISurface>(Surface.AsShared());
	Operation->Source = Source;
	Operation->SlotIndexBeingDragged = Row.Index;
	Operation->SlotBeingDragged = nullptr;
	Operation->Row = MoveTemp(Row);
	Operation->ResetHoverText();
	Surface.BeginExternalEdit();
	Operation->bHoldsSurface = true;
	Operation->Construct();
	return Operation;
}

FA2UIRowDragDropOp::~FA2UIRowDragDropOp()
{
	ReleaseSurface();
}

void FA2UIRowDragDropOp::OnDrop(bool bDropWasHandled, const FPointerEvent& MouseEvent)
{
	FDragAndDropVerticalBoxOp::OnDrop(bDropWasHandled, MouseEvent);
	ReleaseSurface();
}

TSharedPtr<SWidget> FA2UIRowDragDropOp::GetDefaultDecorator() const
{
	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("Graph.ConnectorFeedback.Border"))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 3.0f, 0.0f).VAlign(VAlign_Center)
			[
				SNew(SImage).Image(this, &FA2UIRowDragDropOp::GetHoverIcon)
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(STextBlock).Text(this, &FA2UIRowDragDropOp::GetHoverText)
			]
		];
}

bool FA2UIRowDragDropOp::StartedOn(const SWidget& Widget) const
{
	return Source.HasSameObject(&Widget);
}

const FA2UIRowDragDropOp::FRow& FA2UIRowDragDropOp::GetRow() const
{
	return Row;
}

void FA2UIRowDragDropOp::SetHoverText(const FText& Text, bool bInDropAllowed)
{
	HoverText = Text;
	bDropAllowed = bInDropAllowed;
}

void FA2UIRowDragDropOp::ResetHoverText()
{
	HoverText = Row.Label;
	bDropAllowed = false;
}

FText FA2UIRowDragDropOp::GetHoverText() const
{
	return HoverText;
}

bool FA2UIRowDragDropOp::IsDropAllowed() const
{
	return bDropAllowed;
}

void FA2UIRowDragDropOp::ReleaseSurface()
{
	if (!bHoldsSurface)
	{
		return;
	}

	bHoldsSurface = false;
	if (const TSharedPtr<SA2UISurface> PinnedSurface = Surface.Pin())
	{
		PinnedSurface->EndExternalEdit();
	}
}

const FSlateBrush* FA2UIRowDragDropOp::GetHoverIcon() const
{
	return FAppStyle::GetBrush(bDropAllowed ? "Graph.ConnectorFeedback.OK" : "Graph.ConnectorFeedback.Error");
}

void SA2UIRowList::Construct(const FArguments& InArgs, const FA2UIBuildContext& Context)
{
	Surface = &Context.Surface;
	Component = Context.Component;
	ComponentId = Context.GetId();
	ScopePath = Context.ScopePath;
	MoveAction = Component->TryGetField(TEXT("moveAction"));
	bDraggable = MoveAction.IsValid() && Context.GetBool(TEXT("reorderable"), true);
	const TSharedPtr<FJsonObject>* Template = nullptr;
	if (Component->TryGetObjectField(TEXT("children"), Template))
	{
		(*Template)->TryGetStringField(TEXT("componentId"), RowComponentId);
	}

	SDragAndDropVerticalBox::Construct(SDragAndDropVerticalBox::FArguments()
		.OnCanAcceptDropAdvanced(this, &SA2UIRowList::HandleCanAcceptDrop)
		.OnAcceptDrop(this, &SA2UIRowList::HandleAcceptDrop)
		.OnDragLeave(this, &SA2UIRowList::HandleDragLeave));

	const FTableRowStyle& RowStyle = FAppStyle::Get().GetWidgetStyle<FTableRowStyle>("TableView.Row");
	SetDropIndicator_Above(RowStyle.DropIndicator_Above);
	SetDropIndicator_Below(RowStyle.DropIndicator_Below);
}

void SA2UIRowList::AddRow(FRow Row, const TSharedRef<SWidget>& Content, const FMargin& Padding)
{
	Rows.Add(MoveTemp(Row));
	AddSlot().AutoHeight().Padding(Padding)[Content];
}

void SA2UIRowList::SetRowContent(int32 Index, const TSharedRef<SWidget>& Content)
{
	GetSlot(Index)[Content];
}

int32 SA2UIRowList::GetRowCount() const
{
	return Rows.Num();
}

bool SA2UIRowList::CanDragRow(int32 Index) const
{
	return bDraggable && Rows.IsValidIndex(Index) && (Rows[Index].bCanMoveUp || Rows[Index].bCanMoveDown);
}

bool SA2UIRowList::IsRowStale(int32 Index) const
{
	return Surface->IsBuiltStale(ComponentId, ScopePath) || !Rows.IsValidIndex(Index) || Surface->IsBuiltStale(RowComponentId, Rows[Index].ScopePath);
}

TOptional<int32> SA2UIRowList::CanDropRow(int32 DraggedIndex, int32 TargetIndex, EItemDropZone Zone) const
{
	// Positions are those of the rows as drawn: against a model that moved on, they would name other rows.
	if (!CanDragRow(DraggedIndex) || !Rows.IsValidIndex(TargetIndex) || IsRowStale(DraggedIndex))
	{
		return TOptional<int32>();
	}

	// A row goes where its Up or Down button, pressed again and again, would take it: each row tells whether the one
	// beside it can be passed.
	int32 First = DraggedIndex;
	while (First > 0 && Rows[First].bCanMoveUp)
	{
		--First;
	}
	int32 Last = DraggedIndex;
	while (Last + 1 < Rows.Num() && Rows[Last].bCanMoveDown)
	{
		++Last;
	}

	const int32 InsertIndex = Zone == EItemDropZone::AboveItem ? TargetIndex : TargetIndex + 1;
	const int32 To = InsertIndex > DraggedIndex ? InsertIndex - 1 : InsertIndex;
	return To != DraggedIndex && To >= First && To <= Last ? TOptional<int32>(To) : TOptional<int32>();
}

bool SA2UIRowList::DropRow(int32 DraggedIndex, int32 TargetIndex, EItemDropZone Zone)
{
	using namespace DataComponentsPrivate;

	const TOptional<int32> To = CanDropRow(DraggedIndex, TargetIndex, Zone);
	if (!To.IsSet())
	{
		return false;
	}

	Surface->DispatchAction(MoveAction, Rows[DraggedIndex].ScopePath, { { TEXT("from"), MakeNumber(DraggedIndex) }, { TEXT("to"), MakeNumber(To.GetValue()) } });
	return true;
}

FReply SA2UIRowList::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	PressedRowIndex = INDEX_NONE;
	if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
	{
		return FReply::Unhandled();
	}

	FArrangedChildren ArrangedChildren(EVisibility::Visible);
	ArrangeChildren(MyGeometry, ArrangedChildren);
	const int32 RowIndex = SWidget::FindChildUnderMouse(ArrangedChildren, MouseEvent);
	if (!CanDragRow(RowIndex))
	{
		return FReply::Unhandled();
	}

	PressedRowIndex = RowIndex;
	// The surface takes focus on a press that nothing else handles; this press is handled here, so the list gives it.
	return FReply::Handled().DetectDrag(SharedThis(this), EKeys::LeftMouseButton).SetUserFocus(Surface->AsShared(), EFocusCause::Mouse);
}

FReply SA2UIRowList::OnDragDetected(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	const int32 RowIndex = PressedRowIndex;
	PressedRowIndex = INDEX_NONE;
	if (!MouseEvent.IsMouseButtonDown(EKeys::LeftMouseButton) || !CanDragRow(RowIndex))
	{
		return FReply::Unhandled();
	}

	return FReply::Handled().BeginDragDrop(FA2UIRowDragDropOp::New(*Surface, AsShared(), FA2UIRowDragDropOp::FRow{ Rows[RowIndex].ScopePath, RowIndex, FString(), GetRowLabel(RowIndex) }));
}

FReply SA2UIRowList::OnDrop(const FGeometry& MyGeometry, const FDragDropEvent& DragDropEvent)
{
	bDropFired = false;
	const FReply Reply = SDragAndDropVerticalBox::OnDrop(MyGeometry, DragDropEvent);
	return bDropFired ? FReply::Handled() : Reply;
}

TOptional<SA2UIRowList::EItemDropZone> SA2UIRowList::HandleCanAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone Zone, int32 SlotIndex, SVerticalBox::FSlot* Slot)
{
	const TSharedPtr<FA2UIRowDragDropOp> Operation = DragDropEvent.GetOperationAs<FA2UIRowDragDropOp>();
	if (!Operation.IsValid() || !Operation->StartedOn(*this))
	{
		return TOptional<EItemDropZone>();
	}

	if (!CanDropRow(Operation->GetRow().Index, SlotIndex, Zone).IsSet())
	{
		Operation->ResetHoverText();
		if (IsRowStale(Operation->GetRow().Index))
		{
			Operation->SetHoverText(LOCTEXT("RowsChanged", "The rows changed during the drag."), false);
		}
		return TOptional<EItemDropZone>();
	}

	Operation->SetHoverText(FText::Format(Zone == EItemDropZone::AboveItem ? LOCTEXT("MoveRowBefore", "Move {0} before {1}") : LOCTEXT("MoveRowAfter", "Move {0} after {1}"), Operation->GetRow().Label, GetRowLabel(SlotIndex)), true);
	return Zone;
}

FReply SA2UIRowList::HandleAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone Zone, int32 SlotIndex, SVerticalBox::FSlot* Slot)
{
	const TSharedPtr<FA2UIRowDragDropOp> Operation = DragDropEvent.GetOperationAs<FA2UIRowDragDropOp>();
	bDropFired = Operation.IsValid() && Operation->StartedOn(*this) && DropRow(Operation->GetRow().Index, SlotIndex, Zone);
	// Not handled, so the box leaves its slots in place: the rows are redrawn by the refresh the action brings, and stay as they are when the move is refused.
	return FReply::Unhandled();
}

void SA2UIRowList::HandleDragLeave(const FDragDropEvent& DragDropEvent)
{
	if (const TSharedPtr<FA2UIRowDragDropOp> Operation = DragDropEvent.GetOperationAs<FA2UIRowDragDropOp>())
	{
		Operation->ResetHoverText();
	}
}

FText SA2UIRowList::GetRowLabel(int32 Index) const
{
	const FString Label = ValueToString(Surface->GetModel()->ResolveProperty(Component->TryGetField(TEXT("dragLabel")), Rows[Index].ScopePath), FString());
	return Label.IsEmpty() ? FText::Format(LOCTEXT("RowNumber", "Row {0}"), FText::AsNumber(Index + 1)) : FText::FromString(Label);
}

void SA2UITree::Construct(const FArguments& InArgs, const FA2UIBuildContext& Context)
{
	Surface = &Context.Surface;
	Component = Context.Component;
	ComponentId = Context.GetId();
	ScopePath = Context.ScopePath;
	MoveAction = Component->TryGetField(TEXT("moveAction"));
	bExpandedByDefault = Context.GetBool(TEXT("expanded"), true);
	// Read live rather than at build: a pick rewrites the selection, and the tree follows it without being rebuilt.
	Selection = Context.StringAttribute(TEXT("selection"));

	const TSharedPtr<FJsonObject>* Template = nullptr;
	FString Path;
	FString RowComponentId;
	if (Component->TryGetObjectField(TEXT("children"), Template) && (*Template)->TryGetStringField(TEXT("path"), Path) && (*Template)->TryGetStringField(TEXT("componentId"), RowComponentId))
	{
		FString KeyField;
		(*Template)->TryGetStringField(TEXT("key"), KeyField);
		const FString IdField = Context.GetString(TEXT("idField"), TEXT("id"));
		const FString ParentField = Context.GetString(TEXT("parentField"), TEXT("parentId"));
		TArray<FString> ItemScopes;
		Surface->RecordTemplate(FA2UIDataModel::JoinPath(ScopePath, Path), KeyField, ItemScopes);

		TArray<FString> ParentIds;
		for (const FString& ItemScope : ItemScopes)
		{
			// Recorded, so a row that moves to another parent rebuilds the tree even when the item list keeps its keys.
			const FString IdPath = ItemScope + TEXT("/") + IdField;
			const FString ParentPath = ItemScope + TEXT("/") + ParentField;
			const TSharedPtr<FJsonValue> IdValue = Context.Model->Resolve(IdPath);
			const TSharedPtr<FJsonValue> ParentValue = Context.Model->Resolve(ParentPath);
			Surface->RecordBuildRead(IdPath, IdValue);
			Surface->RecordBuildRead(ParentPath, ParentValue);

			const FString Id = ValueToString(IdValue, FString());
			if (Id.IsEmpty() || RowsById.Contains(Id))
			{
				continue;
			}

			const FRowPtr Row = MakeShared<FRow>();
			Row->Id = Id;
			Row->ScopePath = ItemScope;
			Row->Content = Surface->BuildTemplateItem(RowComponentId, ItemScope);
			RowsById.Add(Id, Row);
			RowsInOrder.Add(Row);
			ParentIds.Add(ValueToString(ParentValue, FString()));
		}

		for (int32 Index = 0; Index < RowsInOrder.Num(); ++Index)
		{
			const FRowPtr* Parent = RowsById.Find(ParentIds[Index]);
			if (Parent != nullptr && *Parent != RowsInOrder[Index])
			{
				(*Parent)->Children.Add(RowsInOrder[Index]);
				RowsInOrder[Index]->ParentId = ParentIds[Index];
			}
			else
			{
				RootRows.Add(RowsInOrder[Index]);
			}
		}

		// A parent id cycle leaves its rows unreachable from a root: they are shown as roots rather than dropped.
		const auto Walk = [this](TFunctionRef<void(FRow&, int32)> Visit)
		{
			TSet<const FRow*> Reached;
			TArray<TPair<FRow*, int32>> Pending;
			for (const FRowPtr& Root : RootRows)
			{
				Pending.Add({ Root.Get(), 0 });
			}
			while (!Pending.IsEmpty())
			{
				const TPair<FRow*, int32> Entry = Pending.Pop();
				if (Reached.Contains(Entry.Key))
				{
					continue;
				}
				Reached.Add(Entry.Key);
				Visit(*Entry.Key, Entry.Value);
				for (const FRowPtr& Child : Entry.Key->Children)
				{
					Pending.Add({ Child.Get(), Entry.Value + 1 });
				}
			}
			return Reached;
		};
		const TSet<const FRow*> Reached = Walk([](FRow&, int32) {});
		for (const FRowPtr& Row : RowsInOrder)
		{
			if (!Reached.Contains(Row.Get()))
			{
				for (const FRowPtr& Other : RowsInOrder)
				{
					Other->Children.Remove(Row);
				}
				Row->ParentId.Reset();
				RootRows.Add(Row);
			}
		}
		Walk([](FRow& Row, int32 Depth) { Row.Depth = Depth; });
	}

	TreeView = SNew(STreeView<FRowPtr>)
		.TreeItemsSource(&RootRows)
		.SelectionMode(ESelectionMode::Single)
		.OnGenerateRow(this, &SA2UITree::OnGenerateRow)
		.OnGetChildren(this, &SA2UITree::OnGetChildren)
		.OnExpansionChanged(this, &SA2UITree::OnExpansionChanged)
		.OnSelectionChanged(this, &SA2UITree::OnSelectionChanged)
		.OnMouseButtonClick(this, &SA2UITree::OnRowClicked);
	for (const FRowPtr& Row : RowsInOrder)
	{
		if (!Row->Children.IsEmpty())
		{
			TreeView->SetItemExpansion(Row, Surface->FindOrAddExpandedState(GetExpansionKey(Row->Id), ScopePath, bExpandedByDefault));
		}
	}
	FollowSelection(false);

	if (RowsInOrder.IsEmpty() && Context.HasProperty(TEXT("empty")))
	{
		ChildSlot
		[
			SNew(STextBlock).Text(Context.TextAttribute(TEXT("empty"))).ColorAndOpacity(FSlateColor::UseSubduedForeground())
		];
		return;
	}

	ChildSlot
	[
		TreeView.ToSharedRef()
	];
}

void SA2UITree::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
	if (Selection.Get() != FollowedSelection)
	{
		FollowSelection(true);
	}
}

TArray<FString> SA2UITree::GetRowIds() const
{
	TArray<FString> Ids;
	TArray<const FRow*> Pending;
	for (int32 Index = RootRows.Num() - 1; Index >= 0; --Index)
	{
		Pending.Add(RootRows[Index].Get());
	}
	while (!Pending.IsEmpty())
	{
		const FRow* Row = Pending.Pop();
		Ids.Add(Row->Id);
		for (int32 Index = Row->Children.Num() - 1; Index >= 0; --Index)
		{
			Pending.Add(Row->Children[Index].Get());
		}
	}
	return Ids;
}

int32 SA2UITree::GetRowDepth(const FString& RowId) const
{
	const FRowPtr* Row = RowsById.Find(RowId);
	return Row != nullptr ? (*Row)->Depth : INDEX_NONE;
}

bool SA2UITree::IsRowExpanded(const FString& RowId) const
{
	const FRowPtr* Row = RowsById.Find(RowId);
	return Row != nullptr && TreeView->IsItemExpanded(*Row);
}

void SA2UITree::SetRowExpanded(const FString& RowId, bool bExpanded)
{
	if (const FRowPtr* Row = RowsById.Find(RowId))
	{
		TreeView->SetItemExpansion(*Row, bExpanded);
	}
}

bool SA2UITree::SelectRow(const FString& RowId)
{
	const FRowPtr* Row = RowsById.Find(RowId);
	if (Row == nullptr)
	{
		return false;
	}

	TreeView->SetSelection(*Row, ESelectInfo::OnMouseClick);
	return true;
}

bool SA2UITree::ClickRow(const FString& RowId)
{
	const FRowPtr* Row = RowsById.Find(RowId);
	if (Row == nullptr)
	{
		return false;
	}

	OnRowClicked(*Row);
	return true;
}

FString SA2UITree::GetSelectedRowId() const
{
	const TArray<FRowPtr> Selected = TreeView->GetSelectedItems();
	return Selected.IsEmpty() ? FString() : Selected[0]->Id;
}

bool SA2UITree::CanDropRow(const FString& DraggedId, const FString& TargetId, EItemDropZone Zone) const
{
	const FRowPtr* Dragged = RowsById.Find(DraggedId);
	const FRowPtr* Target = RowsById.Find(TargetId);
	FDrop Drop;
	FText Refusal;
	return Dragged != nullptr && Target != nullptr && FindDrop(*Dragged, *Target, Zone, Drop, Refusal);
}

bool SA2UITree::DropRow(const FString& DraggedId, const FString& TargetId, EItemDropZone Zone)
{
	const FRowPtr* Dragged = RowsById.Find(DraggedId);
	const FRowPtr* Target = RowsById.Find(TargetId);
	FDrop Drop;
	FText Refusal;
	if (Dragged == nullptr || Target == nullptr || !FindDrop(*Dragged, *Target, Zone, Drop, Refusal))
	{
		return false;
	}

	// The parent's own fields first: what the tree knows about the drop wins over a binding of the same name.
	TMap<FString, TSharedPtr<FJsonValue>> Extra;
	const TSharedPtr<FJsonObject>* DropContext = nullptr;
	if (Component->TryGetObjectField(TEXT("dropContext"), DropContext))
	{
		const TSharedRef<FJsonObject> ParentContext = Surface->ResolveContext(**DropContext, Drop.Parent.IsValid() ? Drop.Parent->ScopePath : ScopePath);
		for (const auto& Entry : ParentContext->Values)
		{
			Extra.Add(FString(Entry.Key), Entry.Value);
		}
	}
	Extra.Add(TEXT("id"), MakeShared<FJsonValueString>((*Dragged)->Id));
	Extra.Add(TEXT("targetId"), MakeShared<FJsonValueString>((*Target)->Id));
	Extra.Add(TEXT("zone"), MakeShared<FJsonValueString>(Zone == EItemDropZone::OntoItem ? TEXT("onto") : Zone == EItemDropZone::AboveItem ? TEXT("before") : TEXT("after")));
	Extra.Add(TEXT("parentId"), MakeShared<FJsonValueString>(Drop.Parent.IsValid() ? Drop.Parent->Id : FString()));
	Extra.Add(TEXT("index"), MakeShared<FJsonValueNumber>(Drop.Index));

	if (Drop.Parent.IsValid())
	{
		Surface->FindOrAddExpandedState(GetExpansionKey(Drop.Parent->Id), ScopePath, bExpandedByDefault) = true;
		TreeView->SetItemExpansion(Drop.Parent, true);
	}
	Surface->DispatchAction(MoveAction, (*Dragged)->ScopePath, Extra);
	return true;
}

bool SA2UITree::FindDrop(const FRowPtr& Dragged, const FRowPtr& Target, EItemDropZone Zone, FDrop& OutDrop, FText& OutRefusal) const
{
	OutRefusal = FText::GetEmpty();
	if (!MoveAction.IsValid() || !RowAllows(TEXT("canDrag"), Dragged->ScopePath, true))
	{
		return false;
	}
	// Parents and places are those of the rows as drawn: against a model that moved on, they would name other rows.
	if (Surface->IsBuiltStale(ComponentId, ScopePath))
	{
		OutRefusal = LOCTEXT("TreeRowsChanged", "The rows changed during the drag.");
		return false;
	}

	TArray<const FRow*> Subtree;
	Subtree.Add(Dragged.Get());
	while (!Subtree.IsEmpty())
	{
		const FRow* Member = Subtree.Pop();
		if (Member == Target.Get())
		{
			OutRefusal = LOCTEXT("DropIntoOwnSubtree", "A row cannot move under itself.");
			return false;
		}
		for (const FRowPtr& Child : Member->Children)
		{
			Subtree.Add(Child.Get());
		}
	}

	bool bBeside = Zone != EItemDropZone::OntoItem;
	FRowPtr Parent = Target;
	if (bBeside)
	{
		const FRowPtr* TargetParent = RowsById.Find(Target->ParentId);
		Parent = TargetParent != nullptr ? *TargetParent : nullptr;
		if (!Parent.IsValid() && !RowAllows(TEXT("canDropAtRoot"), ScopePath, false))
		{
			return false;
		}
	}

	const bool bSameParent = Dragged->ParentId == (Parent.IsValid() ? Parent->Id : FString());
	const bool bOrdered = !Parent.IsValid() || RowAllows(TEXT("canReorderChildren"), Parent->ScopePath, true);
	if (bSameParent && !bOrdered)
	{
		return false;
	}
	if (!bSameParent && Parent.IsValid() && !RowAllows(TEXT("canDropOnto"), Parent->ScopePath, true))
	{
		return false;
	}
	// Beside a child of a parent whose children have no order is onto that parent.
	bBeside = bBeside && bOrdered;

	const TArray<FRowPtr>& Siblings = Parent.IsValid() ? Parent->Children : RootRows;
	int32 Index = INDEX_NONE;
	if (bBeside)
	{
		Index = 0;
		for (const FRowPtr& Sibling : Siblings)
		{
			if (Sibling == Target)
			{
				break;
			}
			if (Sibling != Dragged)
			{
				++Index;
			}
		}
		if (Zone == EItemDropZone::BelowItem)
		{
			++Index;
		}
	}

	if (bSameParent)
	{
		// Last under the parent the row already has is given as a place: an edit may take "last" there as "leave it".
		if (Index == INDEX_NONE)
		{
			Index = Siblings.Num() - 1;
		}
		if (Index == Siblings.IndexOfByKey(Dragged))
		{
			return false;
		}
	}

	OutDrop.Parent = Parent;
	OutDrop.Index = Index;
	OutDrop.bUnderParent = !bBeside;
	return true;
}

bool SA2UITree::RowAllows(const TCHAR* Property, const FString& RowScopePath, bool bDefault) const
{
	const TSharedPtr<FJsonValue> Allows = Component->TryGetField(Property);
	return Allows.IsValid() ? ValueToBool(Surface->GetModel()->ResolveProperty(Allows, RowScopePath), bDefault) : bDefault;
}

FText SA2UITree::GetRowLabel(const FRow& Row) const
{
	const FString Label = ValueToString(Surface->GetModel()->ResolveProperty(Component->TryGetField(TEXT("dragLabel")), Row.ScopePath), FString());
	return FText::FromString(Label.IsEmpty() ? Row.Id : Label);
}

SA2UITree::FRowPtr SA2UITree::FindDraggedRow(const FDragDropEvent& DragDropEvent) const
{
	const TSharedPtr<FA2UIRowDragDropOp> Operation = DragDropEvent.GetOperationAs<FA2UIRowDragDropOp>();
	const FRowPtr* Row = Operation.IsValid() && Operation->StartedOn(*this) ? RowsById.Find(Operation->GetRow().Id) : nullptr;
	return Row != nullptr ? *Row : nullptr;
}

FReply SA2UITree::OnRowDragDetected(const FGeometry& Geometry, const FPointerEvent& PointerEvent, FRowPtr Row)
{
	if (!RowAllows(TEXT("canDrag"), Row->ScopePath, true))
	{
		return FReply::Unhandled();
	}

	return FReply::Handled().BeginDragDrop(FA2UIRowDragDropOp::New(*Surface, AsShared(), FA2UIRowDragDropOp::FRow{ Row->ScopePath, INDEX_NONE, Row->Id, GetRowLabel(*Row) }));
}

TOptional<EItemDropZone> SA2UITree::OnRowCanAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone Zone, FRowPtr Target)
{
	const FRowPtr Dragged = FindDraggedRow(DragDropEvent);
	if (!Dragged.IsValid())
	{
		return TOptional<EItemDropZone>();
	}

	const TSharedPtr<FA2UIRowDragDropOp> Operation = DragDropEvent.GetOperationAs<FA2UIRowDragDropOp>();
	FDrop Drop;
	FText Refusal;
	if (!FindDrop(Dragged, Target, Zone, Drop, Refusal))
	{
		Operation->ResetHoverText();
		if (!Refusal.IsEmpty())
		{
			Operation->SetHoverText(Refusal, false);
		}
		return TOptional<EItemDropZone>();
	}

	const FText DraggedLabel = Operation->GetRow().Label;
	if (Drop.bUnderParent)
	{
		Operation->SetHoverText(FText::Format(LOCTEXT("MoveRowUnder", "Move {0} under {1}"), DraggedLabel, GetRowLabel(*Drop.Parent)), true);
	}
	else
	{
		Operation->SetHoverText(FText::Format(Zone == EItemDropZone::AboveItem ? LOCTEXT("MoveTreeRowBefore", "Move {0} before {1}") : LOCTEXT("MoveTreeRowAfter", "Move {0} after {1}"), DraggedLabel, GetRowLabel(*Target)), true);
	}
	return Zone;
}

FReply SA2UITree::OnRowAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone Zone, FRowPtr Target)
{
	const FRowPtr Dragged = FindDraggedRow(DragDropEvent);
	return Dragged.IsValid() && DropRow(Dragged->Id, Target->Id, Zone) ? FReply::Handled() : FReply::Unhandled();
}

void SA2UITree::OnRowDragLeave(const FDragDropEvent& DragDropEvent)
{
	if (const TSharedPtr<FA2UIRowDragDropOp> Operation = DragDropEvent.GetOperationAs<FA2UIRowDragDropOp>())
	{
		Operation->ResetHoverText();
	}
}

TSharedRef<ITableRow> SA2UITree::OnGenerateRow(FRowPtr Row, const TSharedRef<STableViewBase>& OwnerTable)
{
	const TSharedRef<SWidget> Content = Row->Content.IsValid() ? Row->Content.ToSharedRef() : SNullWidget::NullWidget;
	if (!MoveAction.IsValid())
	{
		return SNew(STableRow<FRowPtr>, OwnerTable)
		[
			Content
		];
	}

	return SNew(STableRow<FRowPtr>, OwnerTable)
		.OnDragDetected(this, &SA2UITree::OnRowDragDetected, Row)
		.OnCanAcceptDrop(this, &SA2UITree::OnRowCanAcceptDrop)
		.OnAcceptDrop(this, &SA2UITree::OnRowAcceptDrop)
		.OnDragLeave(this, &SA2UITree::OnRowDragLeave)
	[
		Content
	];
}

void SA2UITree::OnGetChildren(FRowPtr Row, TArray<FRowPtr>& OutChildren)
{
	OutChildren = Row->Children;
}

void SA2UITree::OnExpansionChanged(FRowPtr Row, bool bExpanded)
{
	if (Row.IsValid())
	{
		Surface->FindOrAddExpandedState(GetExpansionKey(Row->Id), ScopePath, bExpandedByDefault) = bExpanded;
	}
}

void SA2UITree::OnSelectionChanged(FRowPtr Row, ESelectInfo::Type SelectInfo)
{
	if (SelectInfo == ESelectInfo::Direct)
	{
		return;
	}

	const FA2UIBuildContext Context{ Component.ToSharedRef(), ScopePath, Surface->GetModel(), *Surface };
	Context.SetProperty(TEXT("selection"), MakeShared<FJsonValueString>(Row.IsValid() ? Row->Id : FString()));
	FollowedSelection = Selection.Get();
	if (Row.IsValid())
	{
		Surface->DispatchAction(Component->TryGetField(TEXT("action")), Row->ScopePath);
	}
}

void SA2UITree::OnRowClicked(FRowPtr Row)
{
	if (Row.IsValid())
	{
		Surface->DispatchAction(Component->TryGetField(TEXT("clickAction")), Row->ScopePath);
	}
}

FString SA2UITree::GetExpansionKey(const FString& RowId) const
{
	return ComponentId + TEXT("#") + RowId;
}

void SA2UITree::FollowSelection(bool bReveal)
{
	FollowedSelection = Selection.Get();
	const FRowPtr* Row = RowsById.Find(FollowedSelection);
	if (Row == nullptr)
	{
		TreeView->ClearSelection();
		return;
	}

	for (const FRowPtr* Ancestor = bReveal ? RowsById.Find((*Row)->ParentId) : nullptr; Ancestor != nullptr; Ancestor = RowsById.Find((*Ancestor)->ParentId))
	{
		TreeView->SetItemExpansion(*Ancestor, true);
	}
	TreeView->SetSelection(*Row, ESelectInfo::Direct);
	TreeView->RequestScrollIntoView(*Row);
}

void RegisterDataComponents(FA2UICatalog& Catalog)
{
	using namespace DataComponentsPrivate;
	Catalog.Register(TEXT("NumberField"), &MakeNumberField);
	Catalog.Register(TEXT("ErrorText"), &MakeErrorText);
	Catalog.Register(TEXT("ReorderableList"), &MakeReorderableList);
	Catalog.Register(TEXT("Table"), &MakeTable);
	Catalog.Register(TEXT("Tree"), &MakeTree);
}

} // namespace UE::A2UI

#undef LOCTEXT_NAMESPACE
