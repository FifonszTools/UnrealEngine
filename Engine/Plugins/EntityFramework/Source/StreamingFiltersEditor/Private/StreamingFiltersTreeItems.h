// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "ISceneOutlinerTreeItem.h"
#include "SceneOutlinerFwd.h"
#include "SceneOutlinerStandaloneTypes.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtrTemplates.h"

class ISceneOutliner;
class SWidget;
template <typename ItemType> class STableRow;
namespace verse { class entity; }

/** A row for one streaming filter class. */
struct FStreamingFilterTreeItem : ISceneOutlinerTreeItem
{
public:
	explicit FStreamingFilterTreeItem(UClass* InFilterClass);

	UClass* GetFilterClass() const
	{
		return FilterClass.Get();
	}

	static FSceneOutlinerTreeItemID ComputeTreeItemID(const UClass* InFilterClass);

	virtual bool IsValid() const override;
	virtual FSceneOutlinerTreeItemID GetID() const override
	{
		return ID;
	}
	virtual FString GetDisplayString() const override;
	virtual bool CanInteract() const override
	{
		return true;
	}
	virtual TSharedRef<SWidget> GenerateLabelWidget(ISceneOutliner& Outliner, const STableRow<FSceneOutlinerTreeItemPtr>& InRow) override;
	virtual bool HasVisibilityInfo() const override
	{
		return true;
	}
	virtual bool ShouldShowVisibilityState() const override
	{
		return true;
	}
	virtual bool GetVisibility() const override;
	virtual void OnVisibilityChanged(const bool bNewVisibility) override;

	/** Whether the label is drawn bold because a selected entity lists this filter (Highlight Selected). */
	bool ShouldBeHighlighted() const;
	void SetHighlightIfSelected(bool bInHighlightIfSelected)
	{
		bHighlightIfSelected = bInHighlightIfSelected;
	}

	static const FSceneOutlinerTreeItemType Type;

private:
	TWeakObjectPtr<UClass> FilterClass;
	const FSceneOutlinerTreeItemID ID;
	bool bHighlightIfSelected = false;
};

/** Data to create an entity row under a filter row. */
struct FStreamingFilterEntityTreeItemData
{
	FStreamingFilterEntityTreeItemData(verse::entity* InEntity, UClass* InFilterClass);

	TWeakObjectPtr<verse::entity> Entity;
	TWeakObjectPtr<UClass> FilterClass;
};

/** A row for an entity that lists the parent filter in its streaming_component. One entity has one row per filter it lists. */
struct FStreamingFilterEntityTreeItem : ISceneOutlinerTreeItem
{
public:
	explicit FStreamingFilterEntityTreeItem(const FStreamingFilterEntityTreeItemData& InData);

	verse::entity* GetEntity() const
	{
		return Entity.Get();
	}
	UClass* GetFilterClass() const
	{
		return FilterClass.Get();
	}

	static FSceneOutlinerTreeItemID ComputeTreeItemID(const verse::entity* InEntity, const UClass* InFilterClass);

	virtual bool IsValid() const override;
	virtual FSceneOutlinerTreeItemID GetID() const override
	{
		return ID;
	}
	virtual FString GetDisplayString() const override;
	virtual bool CanInteract() const override;
	virtual TSharedRef<SWidget> GenerateLabelWidget(ISceneOutliner& Outliner, const STableRow<FSceneOutlinerTreeItemPtr>& InRow) override;
	virtual bool ShouldShowVisibilityState() const override
	{
		return false;
	}

	static const FSceneOutlinerTreeItemType Type;

private:
	TWeakObjectPtr<verse::entity> Entity;
	TWeakObjectPtr<UClass> FilterClass;
	const FSceneOutlinerTreeItemID ID;
};

/** Data to create a read-only member row under an any_data_layer or all_data_layer row. */
struct FStreamingFilterMemberTreeItemData
{
	FStreamingFilterMemberTreeItemData(UClass* InMemberClass, UClass* InOwnerClass)
		: MemberClass(InMemberClass)
		, OwnerClass(InOwnerClass)
	{
	}

	TWeakObjectPtr<UClass> MemberClass;
	TWeakObjectPtr<UClass> OwnerClass;
};

/** A read-only row for a layer listed by an any_data_layer or all_data_layer (the list is defined in Verse). */
struct FStreamingFilterMemberTreeItem : ISceneOutlinerTreeItem
{
public:
	explicit FStreamingFilterMemberTreeItem(const FStreamingFilterMemberTreeItemData& InData);

	UClass* GetMemberClass() const
	{
		return MemberClass.Get();
	}
	UClass* GetOwnerClass() const
	{
		return OwnerClass.Get();
	}

	static FSceneOutlinerTreeItemID ComputeTreeItemID(const UClass* InMemberClass, const UClass* InOwnerClass);

	virtual bool IsValid() const override;
	virtual FSceneOutlinerTreeItemID GetID() const override
	{
		return ID;
	}
	virtual FString GetDisplayString() const override;
	virtual bool CanInteract() const override
	{
		return false;
	}
	virtual TSharedRef<SWidget> GenerateLabelWidget(ISceneOutliner& Outliner, const STableRow<FSceneOutlinerTreeItemPtr>& InRow) override;
	virtual bool ShouldShowVisibilityState() const override
	{
		return false;
	}

	static const FSceneOutlinerTreeItemType Type;

private:
	TWeakObjectPtr<UClass> MemberClass;
	TWeakObjectPtr<UClass> OwnerClass;
	const FSceneOutlinerTreeItemID ID;
};
