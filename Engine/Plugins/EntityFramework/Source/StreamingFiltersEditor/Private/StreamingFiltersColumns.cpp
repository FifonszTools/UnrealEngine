// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StreamingFiltersColumns.h"

#include "Editor.h"
#include "ISceneOutlinerTreeItem.h"
#include "Math/ColorList.h"
#include "SceneOutlinerStandaloneTypes.h"
#include "SortHelper.h"
#include "StreamingFiltersEditorSubsystem.h"
#include "StreamingFiltersTreeItems.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateColor.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/STableRow.h"
#include "Widgets/Views/STreeView.h"

#define LOCTEXT_NAMESPACE "StreamingFiltersEditor"

namespace UE::StreamingFiltersEditor::Private
{
	/** The eye of one filter row. Same look as the actor outliner's: shown on hover or when hidden, greyed out in play. */
	class SStreamingFilterVisibilityWidget : public SVisibilityWidget
	{
	protected:
		virtual bool IsEnabled() const override
		{
			return !(GEditor && GEditor->PlayWorld);
		}

		virtual FSlateColor GetForegroundColor() const override
		{
			if (!IsEnabled())
			{
				return FLinearColor(FColorList::DimGrey);
			}
			const TSharedPtr<ISceneOutliner> Outliner = WeakOutliner.Pin();
			const TSharedPtr<ISceneOutlinerTreeItem> TreeItem = WeakTreeItem.Pin();
			const bool bIsSelected = Outliner && TreeItem && Outliner->GetTree().IsItemSelected(TreeItem.ToSharedRef());
			if (IsVisible() && !Row->IsHovered() && !bIsSelected)
			{
				return FLinearColor::Transparent;
			}
			return FAppStyle::Get().GetSlateColor("Colors.ForegroundHover");
		}

		// A filter row's children are entity rows, whose visibility follows the filter: nothing to propagate.
		virtual bool ShouldPropagateVisibilityChangeOnChildren() const override
		{
			return false;
		}
	};

	/** The entity count of a filter row, INDEX_NONE for the other rows so they sort apart. */
	static int32 GetEntityCountForItem(const ISceneOutlinerTreeItem& Item)
	{
		const FStreamingFilterTreeItem* FilterItem = Item.CastTo<FStreamingFilterTreeItem>();
		const UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
		return (FilterItem && FilterItem->IsValid() && Subsystem) ? Subsystem->GetFilterEntityCount(FilterItem->GetFilterClass()) : INDEX_NONE;
	}
}

FName FStreamingFiltersVisibilityColumn::GetID()
{
	static const FName ColumnID(TEXT("Streaming Filter Visibility"));
	return ColumnID;
}

const TSharedRef<SWidget> FStreamingFiltersVisibilityColumn::ConstructRowWidget(FSceneOutlinerTreeItemRef TreeItem, const STableRow<FSceneOutlinerTreeItemPtr>& Row)
{
	if (TreeItem->IsA<FStreamingFilterTreeItem>())
	{
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(UE::StreamingFiltersEditor::Private::SStreamingFilterVisibilityWidget, SharedThis(this), WeakOutliner, TreeItem, &Row)
			];
	}
	return SNullWidget::NullWidget;
}

FName FStreamingFiltersEntityCountColumn::GetID()
{
	static const FName ColumnID(TEXT("Streaming Filter Entities"));
	return ColumnID;
}

SHeaderRow::FColumn::FArguments FStreamingFiltersEntityCountColumn::ConstructHeaderRowColumn()
{
	return SHeaderRow::Column(GetColumnID())
		.DefaultLabel(LOCTEXT("EntitiesColumnLabel", "Entities"))
		.DefaultTooltip(LOCTEXT("EntitiesColumnTooltip", "Entities in the level that list the streaming filter"))
		.FillSized(70.0f)
		.HAlignHeader(HAlign_Right)
		.HAlignCell(HAlign_Right);
}

const TSharedRef<SWidget> FStreamingFiltersEntityCountColumn::ConstructRowWidget(FSceneOutlinerTreeItemRef TreeItem, const STableRow<FSceneOutlinerTreeItemPtr>& Row)
{
	if (!TreeItem->IsA<FStreamingFilterTreeItem>())
	{
		return SNullWidget::NullWidget;
	}

	TWeakPtr<ISceneOutlinerTreeItem> WeakTreeItem = TreeItem;
	return SNew(STextBlock)
		.Margin(FMargin(0.0f, 0.0f, 6.0f, 0.0f))
		.Text_Lambda([WeakTreeItem]()
		{
			const TSharedPtr<ISceneOutlinerTreeItem> Item = WeakTreeItem.Pin();
			const int32 Count = Item ? UE::StreamingFiltersEditor::Private::GetEntityCountForItem(*Item) : INDEX_NONE;
			return Count == INDEX_NONE ? FText::GetEmpty() : FText::AsNumber(Count);
		});
}

void FStreamingFiltersEntityCountColumn::SortItems(TArray<FSceneOutlinerTreeItemPtr>& RootItems, const EColumnSortMode::Type SortMode) const
{
	FSceneOutlinerSortHelper<int32, FString>()
		.Primary([](const ISceneOutlinerTreeItem& Item) { return UE::StreamingFiltersEditor::Private::GetEntityCountForItem(Item); }, SortMode)
		.Secondary([](const ISceneOutlinerTreeItem& Item) { return Item.GetDisplayString(); }, EColumnSortMode::Ascending)
		.Sort(RootItems);
}

FName FStreamingFiltersRemoveButtonColumn::GetID()
{
	static const FName ColumnID(TEXT("Remove Entity"));
	return ColumnID;
}

SHeaderRow::FColumn::FArguments FStreamingFiltersRemoveButtonColumn::ConstructHeaderRowColumn()
{
	return SHeaderRow::Column(GetColumnID())
		.FixedWidth(40.0f)
		.DefaultTooltip(LOCTEXT("RemoveEntityColumnTooltip", "Remove Entity"))
		[
			SNew(SSpacer)
		];
}

const TSharedRef<SWidget> FStreamingFiltersRemoveButtonColumn::ConstructRowWidget(FSceneOutlinerTreeItemRef TreeItem, const STableRow<FSceneOutlinerTreeItemPtr>& Row)
{
	if (!TreeItem->IsA<FStreamingFilterEntityTreeItem>())
	{
		return SNullWidget::NullWidget;
	}

	TWeakPtr<ISceneOutlinerTreeItem> WeakTreeItem = TreeItem;
	return SNew(SButton)
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Center)
		.ButtonStyle(FAppStyle::Get(), "DataLayerBrowserButton")
		.ContentPadding(0)
		.Visibility_Lambda([WeakTreeItem]()
		{
			const TSharedPtr<ISceneOutlinerTreeItem> Item = WeakTreeItem.Pin();
			return (Item && Item->CanInteract()) ? EVisibility::Visible : EVisibility::Collapsed;
		})
		.OnClicked_Lambda([WeakOutliner = WeakSceneOutliner, WeakTreeItem]()
		{
			const TSharedPtr<ISceneOutliner> SceneOutliner = WeakOutliner.Pin();
			const TSharedPtr<ISceneOutlinerTreeItem> Item = WeakTreeItem.Pin();
			if (!SceneOutliner || !Item || !SceneOutliner->GetSharedData().CustomDelete.IsBound())
			{
				return FReply::Handled();
			}

			// As in the actor outliner: the button of a selected row removes every selected entity row.
			TArray<TWeakPtr<ISceneOutlinerTreeItem>> ItemsToRemove;
			const STreeView<FSceneOutlinerTreeItemPtr>& Tree = SceneOutliner->GetTree();
			if (Tree.IsItemSelected(Item))
			{
				for (const FSceneOutlinerTreeItemPtr& SelectedItem : Tree.GetSelectedItems())
				{
					if (SelectedItem && SelectedItem->IsA<FStreamingFilterEntityTreeItem>())
					{
						ItemsToRemove.Add(SelectedItem);
					}
				}
			}
			else
			{
				ItemsToRemove.Add(Item);
			}
			SceneOutliner->GetSharedData().CustomDelete.Execute(ItemsToRemove);
			return FReply::Handled();
		})
		.ToolTipText(LOCTEXT("RemoveFromFilterButtonTooltip", "Remove from Streaming Filter"))
		[
			SNew(SImage)
			.Image(FAppStyle::GetBrush(TEXT("DataLayerBrowser.Actor.RemoveFromDataLayer")))
		];
}

#undef LOCTEXT_NAMESPACE
