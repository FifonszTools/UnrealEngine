// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Delegates/IDelegateInstance.h"
#include "Templates/SharedPointer.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class IDetailsView;
class SStreamingFiltersOutliner;
class UClass;
class UStreamingFilterDetails;

/**
 * Content of the Streaming Filters tab: the outliner of streaming filters and the entities that list them, above a
 * read-only details panel for the selected filters (as the actor Data Layers Outliner shows its selected layers).
 */
class SStreamingFiltersBrowser : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SStreamingFiltersBrowser) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SStreamingFiltersBrowser() override;

	/** Selects and reveals the row of a filter class. */
	void SyncToFilter(const UClass* FilterClass);

	/** Shows the selected filters in the details panel. Called by the outliner mode when its selection changes. */
	void OnFilterSelectionChanged(TConstArrayView<UClass*> SelectedFilterClasses);

	TSharedPtr<SStreamingFiltersOutliner> GetOutliner() const
	{
		return Outliner;
	}

	/** The objects the details panel shows, one per selected filter. */
	TArray<UStreamingFilterDetails*> GetDisplayedDetails() const;

private:
	bool TrySyncToFilter(const UClass* FilterClass);

	/** Rebuilds the details of the selected filters: entity counts change, and a Verse compile replaces classes. */
	void RefreshDetails();

	TSharedPtr<SStreamingFiltersOutliner> Outliner;
	TSharedPtr<IDetailsView> DetailsView;
	TArray<TWeakObjectPtr<UClass>> SelectedFilterClasses;
	TArray<TStrongObjectPtr<UStreamingFilterDetails>> DisplayedDetails;
	FDelegateHandle FiltersChangedHandle;
};
