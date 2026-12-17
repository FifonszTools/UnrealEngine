// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Types/SlateStructs.h"
#include "UObject/ObjectPtr.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/SListView.h"

class IDetailsView;
class ITableRow;
class STableViewBase;
class SWindow;
class UGaussianSplatImportOptions;

/** Lists the gaussian splat files of an import, with a details panel that edits the import options of the selected files. */
class SGaussianSplatImportDialog : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SGaussianSplatImportDialog) {}
		/** Full paths of the files to import, one row each. */
		SLATE_ARGUMENT(TArray<FString>, Filenames)
		/** Window closed by Import, Cancel or Escape. */
		SLATE_ARGUMENT(TWeakPtr<SWindow>, ParentWindow)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	/** Returns true if the dialog was closed with Import. */
	bool ShouldImport() const;

	/** Returns the import options of each file, keyed by the path passed in Filenames. */
	TMap<FString, TObjectPtr<UGaussianSplatImportOptions>> GetImportOptions() const;

	//~ Begin SWidget
	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;
	//~ End SWidget

private:
	// Splat file item displayed in the list view
	struct FImportItem
	{
		/** Full file path of the file being imported */
		FString Filename;
		
		/** The import options to use with the file */
		TStrongObjectPtr<UGaussianSplatImportOptions> Options;
		
		/** Stores the number of splats read from the file */
		TOptional<int64> NumSplats;
	};
	using FImportItemPtr = TSharedPtr<FImportItem>;

	// List view row widget for splat file items
	class SImportItemRow;

	/** Raised when the list view generates a row for a list item */
	TSharedRef<ITableRow> OnGenerateRow(FImportItemPtr Item, const TSharedRef<STableViewBase>& OwnerTable);
	
	/** Raised when the list view's selected items changes */
	void OnSelectionChanged(FImportItemPtr Item, ESelectInfo::Type SelectInfo);
	
	/** Raised when the 'Import' button is clicked. Flags the import as accepted and closes the dialog */
	FReply OnImportClicked();
	
	/** Raised when the 'Cancel' button is clicked. Flags the import as not accepted and closes the dialog */
	FReply OnCancelClicked();
	
	/** Closes the dialog */
	void CloseWindow();

	/** Returns the details panel height set by the user, or no override so the panel sizes to its content */
	FOptionalSize GetDetailsHeightOverride() const;

	/** Raised when the user drags the splitter above the details panel. Stores the new height */
	void OnDetailsSlotResized(float NewHeight);

	/** Returns the footer text below the list view, showing the number of files and how many are selected */
	FText GetFooterText() const;

	/** List of splat file items being imported */
	TArray<FImportItemPtr> Items;
	
	/** List view displaying the splat file items */
	TSharedPtr<SListView<FImportItemPtr>> ListView;
	
	/** Details view displaying the import options for the selected splat file items */
	TSharedPtr<IDetailsView> DetailsView;

	/** Height of the details panel set by the user. Unset until the splitter is first dragged */
	TOptional<float> DetailsHeight;
	
	/** Parent window of the dialog */
	TWeakPtr<SWindow> ParentWindow;
	
	/** Whether the user has clicked 'Import' or 'Cancel' when the dialog has been closed */
	bool bShouldImport = false;
};