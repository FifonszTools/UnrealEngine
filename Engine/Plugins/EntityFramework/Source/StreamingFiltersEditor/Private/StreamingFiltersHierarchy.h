// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "ISceneOutlinerHierarchy.h"
#include "SceneOutlinerFwd.h"
#include "Templates/UniquePtr.h"

class FStreamingFiltersMode;
struct FSceneOutlinerTreeItemID;

/** Builds the Streaming Filters rows: one per filter class, with entity rows and any/all member rows under it. */
class FStreamingFiltersHierarchy : public ISceneOutlinerHierarchy
{
public:
	static TUniquePtr<FStreamingFiltersHierarchy> Create(FStreamingFiltersMode* InMode);
	virtual ~FStreamingFiltersHierarchy();

	virtual void CreateItems(TArray<FSceneOutlinerTreeItemPtr>& OutItems) const override;
	virtual void CreateChildren(const FSceneOutlinerTreeItemPtr& Item, TArray<FSceneOutlinerTreeItemPtr>& OutChildren) const override
	{
	}
	virtual FSceneOutlinerTreeItemPtr FindOrCreateParentItem(const ISceneOutlinerTreeItem& Item, const TMap<FSceneOutlinerTreeItemID, FSceneOutlinerTreeItemPtr>& Items, bool bCreate = false) override;

	void SetShowEntities(bool bInShowEntities)
	{
		bShowEntities = bInShowEntities;
	}
	void SetShowOnlySelected(bool bInShowOnlySelected)
	{
		bShowOnlySelected = bInShowOnlySelected;
	}
	void SetHighlightSelected(bool bInHighlightSelected)
	{
		bHighlightSelected = bInHighlightSelected;
	}

private:
	explicit FStreamingFiltersHierarchy(FStreamingFiltersMode* InMode);
	FStreamingFiltersHierarchy(const FStreamingFiltersHierarchy&) = delete;
	FStreamingFiltersHierarchy& operator=(const FStreamingFiltersHierarchy&) = delete;

	FSceneOutlinerTreeItemPtr CreateFilterItem(UClass* FilterClass, bool bForce) const;
	void OnFiltersChanged();

	bool bShowEntities = true;
	bool bShowOnlySelected = false;
	bool bHighlightSelected = false;
};
