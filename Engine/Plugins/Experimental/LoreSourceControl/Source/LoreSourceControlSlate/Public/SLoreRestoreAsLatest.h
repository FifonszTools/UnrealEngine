// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Layout/Visibility.h"
#include "Input/Reply.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SWidget.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"

#define UE_API LORESOURCECONTROLSLATE_API

class SButton;
class SWindow;
struct FLoreBranchExplorerRevisionData;

namespace ERestoreAsLatestResults
{
	enum Type
	{
		RESTOREASLATEST_CANCEL,	// Do nothing.
		RESTOREASLATEST_OK,		// Proceed with restore operation.
	};
}

class SLoreRestoreAsLatestWidget : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SLoreRestoreAsLatestWidget)
		: _RevisionNumber(0)
	{}

		SLATE_ARGUMENT(TSharedPtr<SWindow>, ParentWindow)
		/** The revisions promoting sets aside, newest first */
		SLATE_ARGUMENT(TArray<TSharedPtr<FLoreBranchExplorerRevisionData>>, Items)
		/** The revision being promoted */
		SLATE_ARGUMENT(uint64, RevisionNumber)

	SLATE_END_ARGS()

	UE_API virtual ~SLoreRestoreAsLatestWidget() override;

	/** Constructs the widget */
	UE_API void Construct(const FArguments& InArgs);

	/** Get dialog result */
	ERestoreAsLatestResults::Type GetResult() { return DialogResult; }

	/** The snapshot description user input */
	FText GetDescription() { return MultiLineTextBox->GetText(); }

private:
	/** Callback to generate ListBoxRows */
	UE_API TSharedRef<ITableRow> OnGenerateRowForList(TSharedPtr<FLoreBranchExplorerRevisionData> InItem, const TSharedRef<STableViewBase>& OwnerTable);

	/** Called when the Restore as Latest button is clicked */
	UE_API FReply RestoreClicked();

	/** Called when the Cancel button is clicked */
	UE_API FReply CancelClicked();

	/** Modal Tick method */
	UE_API void ModalTick(float InDeltaTime);

private:
	//~ Begin SWidget Interface
	UE_API virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;
	//~ End SWidget Interface

	/** Closing the window without using either button has to read as a cancellation, never as consent to promote */
	ERestoreAsLatestResults::Type DialogResult = ERestoreAsLatestResults::RESTOREASLATEST_CANCEL;

	/** Pointer to the parent modal window */
	TWeakPtr<SWindow> ParentFrame;

	/** The objects to display in the List View */
	TArray<TSharedPtr<FLoreBranchExplorerRevisionData>> Items;

	/** ListBox for displaying snapshots */
	TSharedPtr<SListView<TSharedPtr<FLoreBranchExplorerRevisionData>>> ListView;

	/** Description Text Box */
	TSharedPtr<SMultiLineEditableTextBox> MultiLineTextBox;

	/** The secondary button widget. */
	TSharedPtr<SButton> CancelButton;

	/** Delegate Handle for the modal Tick() */
	FDelegateHandle ModalTickHandle;
};

#undef UE_API
