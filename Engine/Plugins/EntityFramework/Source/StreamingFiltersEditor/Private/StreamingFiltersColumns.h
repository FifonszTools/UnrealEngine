// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ISceneOutliner.h"
#include "ISceneOutlinerColumn.h"
#include "SceneOutlinerFwd.h"
#include "SceneOutlinerGutter.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "Widgets/Views/SHeaderRow.h"

class SWidget;
template <typename ItemType> class STableRow;

/** The visibility eye of filter rows: hides the filter's entities in the editor viewports. */
class FStreamingFiltersVisibilityColumn : public FSceneOutlinerGutter
{
public:
	explicit FStreamingFiltersVisibilityColumn(ISceneOutliner& SceneOutliner)
		: FSceneOutlinerGutter(SceneOutliner)
	{
	}
	static FName GetID();

	virtual FName GetColumnID() override
	{
		return GetID();
	}
	virtual const TSharedRef<SWidget> ConstructRowWidget(FSceneOutlinerTreeItemRef TreeItem, const STableRow<FSceneOutlinerTreeItemPtr>& Row) override;
	virtual bool SupportsSorting() const override
	{
		return false;
	}
};

/** How many entities of the level list the filter of each filter row. Shown by default; the header menu hides it. */
class FStreamingFiltersEntityCountColumn : public ISceneOutlinerColumn
{
public:
	explicit FStreamingFiltersEntityCountColumn(ISceneOutliner&)
	{
	}
	static FName GetID();

	virtual FName GetColumnID() override
	{
		return GetID();
	}
	virtual SHeaderRow::FColumn::FArguments ConstructHeaderRowColumn() override;
	virtual const TSharedRef<SWidget> ConstructRowWidget(FSceneOutlinerTreeItemRef TreeItem, const STableRow<FSceneOutlinerTreeItemPtr>& Row) override;
	virtual bool SupportsSorting() const override
	{
		return true;
	}
	virtual void SortItems(TArray<FSceneOutlinerTreeItemPtr>& RootItems, const EColumnSortMode::Type SortMode) const override;
};

/** A button on entity rows that removes the entity from the row's filter. */
class FStreamingFiltersRemoveButtonColumn : public ISceneOutlinerColumn
{
public:
	explicit FStreamingFiltersRemoveButtonColumn(ISceneOutliner& SceneOutliner)
		: WeakSceneOutliner(StaticCastSharedRef<ISceneOutliner>(SceneOutliner.AsShared()))
	{
	}
	static FName GetID();

	virtual FName GetColumnID() override
	{
		return GetID();
	}
	virtual SHeaderRow::FColumn::FArguments ConstructHeaderRowColumn() override;
	virtual const TSharedRef<SWidget> ConstructRowWidget(FSceneOutlinerTreeItemRef TreeItem, const STableRow<FSceneOutlinerTreeItemPtr>& Row) override;
	virtual bool SupportsSorting() const override
	{
		return false;
	}

private:
	TWeakPtr<ISceneOutliner> WeakSceneOutliner;
};
