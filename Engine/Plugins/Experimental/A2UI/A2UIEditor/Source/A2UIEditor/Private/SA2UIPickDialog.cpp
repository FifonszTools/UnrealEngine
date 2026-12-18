// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SA2UIPickDialog.h"

#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Layout/Geometry.h"
#include "Layout/Margin.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateColor.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

namespace UE::A2UI
{

FString PickFromList(const FText& Title, TArray<FA2UIPickItem> Items)
{
	if (!FSlateApplication::IsInitialized())
	{
		return FString();
	}

	const TSharedRef<SWindow> Window = SNew(SWindow)
		.Title(Title)
		.ClientSize(FVector2f(560.0f, 520.0f))
		.SizingRule(ESizingRule::UserSized)
		.SupportsMinimize(false)
		.SupportsMaximize(false);
	const TSharedRef<SA2UIPickDialog> Dialog = SNew(SA2UIPickDialog, Window).Items(MoveTemp(Items));
	Window->SetContent(Dialog);
	Window->SetWidgetToFocusOnActivate(Dialog->GetWidgetToFocus());

	TSharedPtr<SWindow> Parent = FSlateApplication::Get().GetActiveTopLevelWindow();
	if (!Parent.IsValid())
	{
		Parent = FGlobalTabmanager::Get()->GetRootWindow();
	}
	FSlateApplication::Get().AddModalWindow(Window, Parent);
	return Dialog->GetPickedValue();
}

void SA2UIPickDialog::Construct(const FArguments& InArgs, const TSharedRef<SWindow>& InWindow)
{
	Window = InWindow;
	for (const FA2UIPickItem& Item : InArgs._Items)
	{
		AllItems.Add(MakeShared<FA2UIPickItem>(Item));
	}
	FilteredItems = AllItems;

	ChildSlot
	[
		SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("Brushes.Panel"))
			.Padding(8.0f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 6.0f)
			[
				SAssignNew(SearchBox, SSearchBox)
					.OnTextChanged(this, &SA2UIPickDialog::Filter)
					.OnTextCommitted_Lambda([this](const FText&, ETextCommit::Type CommitType)
					{
						if (CommitType == ETextCommit::OnEnter)
						{
							PickSelectedOrFirst();
						}
					})
			]
			+ SVerticalBox::Slot().FillHeight(1.0f)
			[
				SAssignNew(ListView, SListView<TSharedPtr<FA2UIPickItem>>)
					.ListItemsSource(&FilteredItems)
					.OnGenerateRow(this, &SA2UIPickDialog::MakeRow)
					.OnMouseButtonDoubleClick(this, &SA2UIPickDialog::Pick)
					.SelectionMode(ESelectionMode::Single)
			]
		]
	];
}

const FString& SA2UIPickDialog::GetPickedValue() const
{
	return PickedValue;
}

TSharedPtr<SWidget> SA2UIPickDialog::GetWidgetToFocus() const
{
	return SearchBox;
}

bool SA2UIPickDialog::SupportsKeyboardFocus() const
{
	return true;
}

FReply SA2UIPickDialog::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() == EKeys::Escape)
	{
		if (const TSharedPtr<SWindow> PinnedWindow = Window.Pin())
		{
			PinnedWindow->RequestDestroyWindow();
		}
		return FReply::Handled();
	}
	if (InKeyEvent.GetKey() == EKeys::Enter)
	{
		PickSelectedOrFirst();
		return FReply::Handled();
	}
	return FReply::Unhandled();
}

void SA2UIPickDialog::Filter(const FText& Text)
{
	const FString Search = Text.ToString().TrimStartAndEnd();
	FilteredItems.Reset();
	for (const TSharedPtr<FA2UIPickItem>& Item : AllItems)
	{
		if (Search.IsEmpty() || Item->Label.Contains(Search) || Item->Detail.Contains(Search) || Item->Value.Contains(Search))
		{
			FilteredItems.Add(Item);
		}
	}
	if (ListView.IsValid())
	{
		ListView->RequestListRefresh();
		if (!FilteredItems.IsEmpty())
		{
			ListView->SetSelection(FilteredItems[0]);
		}
	}
}

void SA2UIPickDialog::Pick(TSharedPtr<FA2UIPickItem> Item)
{
	if (!Item.IsValid())
	{
		return;
	}

	PickedValue = Item->Value;
	if (const TSharedPtr<SWindow> PinnedWindow = Window.Pin())
	{
		PinnedWindow->RequestDestroyWindow();
	}
}

void SA2UIPickDialog::PickSelectedOrFirst()
{
	TArray<TSharedPtr<FA2UIPickItem>> Selected;
	if (ListView.IsValid())
	{
		ListView->GetSelectedItems(Selected);
	}
	Pick(!Selected.IsEmpty() ? Selected[0] : (FilteredItems.IsEmpty() ? nullptr : FilteredItems[0]));
}

TSharedRef<ITableRow> SA2UIPickDialog::MakeRow(TSharedPtr<FA2UIPickItem> Item, const TSharedRef<STableViewBase>& Owner)
{
	return SNew(STableRow<TSharedPtr<FA2UIPickItem>>, Owner)
		.Padding(FMargin(4.0f, 3.0f))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(STextBlock).Text(FText::FromString(Item->Label))
			]
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(10.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(STextBlock)
					.Text(FText::FromString(Item->Detail))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
		];
}

} // namespace UE::A2UI
