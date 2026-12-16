// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StreamingFiltersHierarchy.h"

#include "Containers/Set.h"
#include "Entity.h"
#include "ISceneOutlinerMode.h"
#include "SceneOutlinerStandaloneTypes.h"
#include "StreamingFiltersEditorSubsystem.h"
#include "StreamingFiltersMode.h"
#include "StreamingFiltersTreeItems.h"

TUniquePtr<FStreamingFiltersHierarchy> FStreamingFiltersHierarchy::Create(FStreamingFiltersMode* InMode)
{
	return TUniquePtr<FStreamingFiltersHierarchy>(new FStreamingFiltersHierarchy(InMode));
}

FStreamingFiltersHierarchy::FStreamingFiltersHierarchy(FStreamingFiltersMode* InMode)
	: ISceneOutlinerHierarchy(InMode)
{
	if (UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get())
	{
		Subsystem->OnFiltersChanged().AddRaw(this, &FStreamingFiltersHierarchy::OnFiltersChanged);
	}
}

FStreamingFiltersHierarchy::~FStreamingFiltersHierarchy()
{
	if (UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get())
	{
		Subsystem->OnFiltersChanged().RemoveAll(this);
	}
}

FSceneOutlinerTreeItemPtr FStreamingFiltersHierarchy::CreateFilterItem(UClass* FilterClass, bool bForce) const
{
	FSceneOutlinerTreeItemPtr Item = Mode->CreateItemFor<FStreamingFilterTreeItem>(FilterClass, bForce);
	if (FStreamingFilterTreeItem* FilterItem = Item ? Item->CastTo<FStreamingFilterTreeItem>() : nullptr)
	{
		FilterItem->SetHighlightIfSelected(bHighlightSelected);
	}
	return Item;
}

void FStreamingFiltersHierarchy::CreateItems(TArray<FSceneOutlinerTreeItemPtr>& OutItems) const
{
	const UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
	if (!Subsystem)
	{
		return;
	}

	TSet<const verse::entity*> SelectedEntities;
	if (bShowOnlySelected)
	{
		for (const verse::entity* Entity : Subsystem->GetSelectedEntities())
		{
			SelectedEntities.Add(Entity);
		}
	}

	const TArray<UClass*> FilterClasses(Subsystem->GetFilterClasses());
	for (UClass* FilterClass : FilterClasses)
	{
		if (bShowOnlySelected && !Subsystem->DoesFilterContainSelectedEntities(FilterClass))
		{
			continue;
		}
		if (FSceneOutlinerTreeItemPtr FilterItem = CreateFilterItem(FilterClass, /*bForce*/ false))
		{
			OutItems.Add(FilterItem);
		}
		for (UClass* MemberClass : UStreamingFiltersEditorSubsystem::GetMemberLayers(FilterClass))
		{
			if (FSceneOutlinerTreeItemPtr MemberItem = Mode->CreateItemFor<FStreamingFilterMemberTreeItem>(FStreamingFilterMemberTreeItemData(MemberClass, FilterClass)))
			{
				OutItems.Add(MemberItem);
			}
		}
	}

	if (!bShowEntities)
	{
		return;
	}

	Subsystem->ForEachFilteredEntity(Subsystem->GetEditorWorld(), [this, &OutItems, &FilterClasses, &SelectedEntities](verse::entity& Entity, TConstArrayView<UClass*> EntityFilters)
	{
		if (bShowOnlySelected && !SelectedEntities.Contains(&Entity))
		{
			return;
		}
		for (UClass* FilterClass : EntityFilters)
		{
			// An entity can list a filter class that is not listed itself (abstract, or not concrete anymore): skip it.
			if (!FilterClasses.Contains(FilterClass))
			{
				continue;
			}
			if (FSceneOutlinerTreeItemPtr EntityItem = Mode->CreateItemFor<FStreamingFilterEntityTreeItem>(FStreamingFilterEntityTreeItemData(&Entity, FilterClass)))
			{
				OutItems.Add(EntityItem);
			}
		}
	});
}

FSceneOutlinerTreeItemPtr FStreamingFiltersHierarchy::FindOrCreateParentItem(const ISceneOutlinerTreeItem& Item, const TMap<FSceneOutlinerTreeItemID, FSceneOutlinerTreeItemPtr>& Items, bool bCreate)
{
	UClass* ParentClass = nullptr;
	if (const FStreamingFilterEntityTreeItem* EntityItem = Item.CastTo<FStreamingFilterEntityTreeItem>())
	{
		ParentClass = EntityItem->GetFilterClass();
	}
	else if (const FStreamingFilterMemberTreeItem* MemberItem = Item.CastTo<FStreamingFilterMemberTreeItem>())
	{
		ParentClass = MemberItem->GetOwnerClass();
	}

	if (!ParentClass)
	{
		return nullptr;
	}
	if (const FSceneOutlinerTreeItemPtr* ParentItem = Items.Find(FStreamingFilterTreeItem::ComputeTreeItemID(ParentClass)))
	{
		return *ParentItem;
	}
	return bCreate ? CreateFilterItem(ParentClass, /*bForce*/ true) : nullptr;
}

void FStreamingFiltersHierarchy::OnFiltersChanged()
{
	FSceneOutlinerHierarchyChangedData EventData;
	EventData.Type = FSceneOutlinerHierarchyChangedData::FullRefresh;
	HierarchyChangedEvent.Broadcast(EventData);
}
