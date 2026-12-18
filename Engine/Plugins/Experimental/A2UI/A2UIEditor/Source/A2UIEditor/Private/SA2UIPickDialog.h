// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class ITableRow;
class SSearchBox;
class STableViewBase;
class SWindow;
struct FGeometry;
struct FKeyEvent;
template <typename ItemType> class SListView;

namespace UE::A2UI
{

struct FA2UIPickItem
{
	FString Label;
	FString Detail;
	FString Value;
};

/** A modal window with a search box over the items; the picked item's value, empty when dismissed. */
FString PickFromList(const FText& Title, TArray<FA2UIPickItem> Items);

class SA2UIPickDialog : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SA2UIPickDialog) {}
		SLATE_ARGUMENT(TArray<FA2UIPickItem>, Items)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<SWindow>& InWindow);

	const FString& GetPickedValue() const;

	TSharedPtr<SWidget> GetWidgetToFocus() const;

	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;

	virtual bool SupportsKeyboardFocus() const override;

private:
	void Filter(const FText& Text);
	void Pick(TSharedPtr<FA2UIPickItem> Item);
	void PickSelectedOrFirst();
	TSharedRef<ITableRow> MakeRow(TSharedPtr<FA2UIPickItem> Item, const TSharedRef<STableViewBase>& Owner);

	TArray<TSharedPtr<FA2UIPickItem>> AllItems;
	TArray<TSharedPtr<FA2UIPickItem>> FilteredItems;
	TSharedPtr<SSearchBox> SearchBox;
	TSharedPtr<SListView<TSharedPtr<FA2UIPickItem>>> ListView;
	TWeakPtr<SWindow> Window;
	FString PickedValue;
};

} // namespace UE::A2UI
