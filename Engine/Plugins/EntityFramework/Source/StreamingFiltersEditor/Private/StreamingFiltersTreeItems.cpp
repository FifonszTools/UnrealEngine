// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StreamingFiltersTreeItems.h"

#include "Editor.h"
#include "Engine/World.h"
#include "Entity.h"
#include "ISceneOutliner.h"
#include "Misc/ArchiveMD5.h"
#include "Operations/DragAndDrop/EntityUtilities.h"
#include "StreamingFiltersEditorSubsystem.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateColor.h"
#include "UObject/ObjectKey.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "StreamingFiltersEditor"

const FSceneOutlinerTreeItemType FStreamingFilterTreeItem::Type(&ISceneOutlinerTreeItem::Type);
const FSceneOutlinerTreeItemType FStreamingFilterEntityTreeItem::Type(&ISceneOutlinerTreeItem::Type);
const FSceneOutlinerTreeItemType FStreamingFilterMemberTreeItem::Type(&ISceneOutlinerTreeItem::Type);

namespace UE::StreamingFiltersEditor::Private
{
	static FSceneOutlinerTreeItemID HashObjects(const UObject* First, const UObject* Second)
	{
		FObjectKey FirstKey(First);
		FObjectKey SecondKey(Second);
		FArchiveMD5 Archive;
		Archive << FirstKey << SecondKey;
		return FSceneOutlinerTreeItemID(Archive.GetGuidFromHash());
	}

	static const UWorld* GetPlayWorld()
	{
		return GEditor ? GEditor->PlayWorld.Get() : nullptr;
	}

	static FSlateColor GetRuntimeStateColor(EStreamingFilterRuntimeState State)
	{
		// Same colours as the actor Data Layers Outliner: active in lime, loaded in blue, unloaded in grey.
		switch (State)
		{
		case EStreamingFilterRuntimeState::Activated:
		case EStreamingFilterRuntimeState::Included:
			return FSlateColor(FLinearColor(FColorList::LimeGreen));
		case EStreamingFilterRuntimeState::Loaded:
		case EStreamingFilterRuntimeState::LoadOnly:
			return FSlateColor(FLinearColor(FColorList::NeonBlue));
		case EStreamingFilterRuntimeState::None:
			return FSlateColor::UseForeground();
		default:
			return FSlateColor(FLinearColor(FColorList::DimGrey));
		}
	}

	static bool IsFilterCurrent(const UClass* FilterClass)
	{
		const UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
		return Subsystem && Subsystem->IsFilterCurrent(FilterClass);
	}

	static FText GetFilterKindText(const UClass* FilterClass)
	{
		switch (UStreamingFiltersEditorSubsystem::GetFilterKind(FilterClass))
		{
		case EStreamingFilterKind::GameplayDataLayer:
			return LOCTEXT("KindGameplay", "Gameplay data layer: its state is set by gameplay (SetDataLayerState)");
		case EStreamingFilterKind::AnyDataLayer:
			return LOCTEXT("KindAny", "Data layer active when any of its layers is");
		case EStreamingFilterKind::AllDataLayer:
			return LOCTEXT("KindAll", "Data layer active when all of its layers are");
		case EStreamingFilterKind::ComputedDataLayer:
			return LOCTEXT("KindComputed", "Data layer whose state its Verse code computes");
		default:
			return LOCTEXT("KindOther", "Streaming filter: whoever defines it sets its state, and nothing allows its entities until then");
		}
	}
}

//////////////////////////////////////////////////////////////////////////
// FStreamingFilterTreeItem

FStreamingFilterTreeItem::FStreamingFilterTreeItem(UClass* InFilterClass)
	: ISceneOutlinerTreeItem(Type)
	, FilterClass(InFilterClass)
	, ID(ComputeTreeItemID(InFilterClass))
{
}

FSceneOutlinerTreeItemID FStreamingFilterTreeItem::ComputeTreeItemID(const UClass* InFilterClass)
{
	return FSceneOutlinerTreeItemID(FObjectKey(InFilterClass));
}

bool FStreamingFilterTreeItem::IsValid() const
{
	return FilterClass.IsValid();
}

FString FStreamingFilterTreeItem::GetDisplayString() const
{
	return UStreamingFiltersEditorSubsystem::GetFilterDisplayName(FilterClass.Get());
}

bool FStreamingFilterTreeItem::ShouldBeHighlighted() const
{
	const UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
	return bHighlightIfSelected && Subsystem && Subsystem->DoesFilterContainSelectedEntities(FilterClass.Get());
}

bool FStreamingFilterTreeItem::GetVisibility() const
{
	const UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
	return !Subsystem || Subsystem->IsFilterVisible(FilterClass.Get());
}

void FStreamingFilterTreeItem::OnVisibilityChanged(const bool bNewVisibility)
{
	if (UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get())
	{
		Subsystem->SetFiltersVisible({ FilterClass.Get() }, bNewVisibility);
	}
}

TSharedRef<SWidget> FStreamingFilterTreeItem::GenerateLabelWidget(ISceneOutliner& Outliner, const STableRow<FSceneOutlinerTreeItemPtr>& InRow)
{
	using namespace UE::StreamingFiltersEditor::Private;

	TWeakPtr<FStreamingFilterTreeItem> WeakItem = StaticCastSharedRef<FStreamingFilterTreeItem>(AsShared());
	auto GetRuntimeState = [WeakItem]()
	{
		const TSharedPtr<FStreamingFilterTreeItem> Item = WeakItem.Pin();
		const UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
		return (Item && Subsystem) ? Subsystem->GetRuntimeState(Item->GetFilterClass(), GetPlayWorld()) : EStreamingFilterRuntimeState::None;
	};

	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(0.0f, 0.0f, 4.0f, 0.0f)
		[
			SNew(SImage)
			.ColorAndOpacity(FSlateColor::UseForeground())
			.Image(FAppStyle::Get().GetBrush("DataLayer.Runtime"))
		]
		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text_Lambda([WeakItem, GetRuntimeState]()
			{
				const TSharedPtr<FStreamingFilterTreeItem> Item = WeakItem.Pin();
				if (!Item || !Item->IsValid())
				{
					return LOCTEXT("MissingFilter", "(Missing Filter)");
				}
				const FText StateText = UStreamingFiltersEditorSubsystem::GetRuntimeStateText(GetRuntimeState());
				const FText Name = FText::FromString(Item->GetDisplayString());
				if (!StateText.IsEmpty())
				{
					return FText::Format(LOCTEXT("FilterWithState", "{0} ({1})"), Name, StateText);
				}
				return IsFilterCurrent(Item->GetFilterClass()) ? FText::Format(LOCTEXT("FilterIsCurrent", "{0} (Current)"), Name) : Name;
			})
			.Font_Lambda([WeakItem]()
			{
				const TSharedPtr<FStreamingFilterTreeItem> Item = WeakItem.Pin();
				return FAppStyle::Get().GetFontStyle((Item && Item->ShouldBeHighlighted()) ? "DataLayerBrowser.LabelFontBold" : "DataLayerBrowser.LabelFont");
			})
			.ColorAndOpacity_Lambda([WeakItem, GetRuntimeState]()
			{
				const EStreamingFilterRuntimeState State = GetRuntimeState();
				const TSharedPtr<FStreamingFilterTreeItem> Item = WeakItem.Pin();
				if (State == EStreamingFilterRuntimeState::None && Item && IsFilterCurrent(Item->GetFilterClass()))
				{
					return FAppStyle::Get().GetSlateColor("Colors.AccentGreen");
				}
				return GetRuntimeStateColor(State);
			})
			.HighlightText(Outliner.GetFilterHighlightText())
			.ToolTipText_Lambda([WeakItem]()
			{
				const TSharedPtr<FStreamingFilterTreeItem> Item = WeakItem.Pin();
				const UClass* Class = Item ? Item->GetFilterClass() : nullptr;
				if (!Class)
				{
					return FText::GetEmpty();
				}
				const FText Tooltip = FText::Format(LOCTEXT("FilterTooltip", "{0}\n{1}"), FText::FromString(UStreamingFiltersEditorSubsystem::GetFilterPath(Class)), GetFilterKindText(Class));
				return IsFilterCurrent(Class)
					? FText::Format(LOCTEXT("CurrentFilterTooltip", "{0}\nThis filter is current: entities created in the level are added to it."), Tooltip)
					: Tooltip;
			})
		];
}

//////////////////////////////////////////////////////////////////////////
// FStreamingFilterEntityTreeItem

FStreamingFilterEntityTreeItemData::FStreamingFilterEntityTreeItemData(verse::entity* InEntity, UClass* InFilterClass)
	: Entity(InEntity)
	, FilterClass(InFilterClass)
{
}

FStreamingFilterEntityTreeItem::FStreamingFilterEntityTreeItem(const FStreamingFilterEntityTreeItemData& InData)
	: ISceneOutlinerTreeItem(Type)
	, Entity(InData.Entity)
	, FilterClass(InData.FilterClass)
	, ID(ComputeTreeItemID(InData.Entity.Get(), InData.FilterClass.Get()))
{
}

FSceneOutlinerTreeItemID FStreamingFilterEntityTreeItem::ComputeTreeItemID(const verse::entity* InEntity, const UClass* InFilterClass)
{
	return UE::StreamingFiltersEditor::Private::HashObjects(InEntity, InFilterClass);
}

bool FStreamingFilterEntityTreeItem::IsValid() const
{
	return Entity.IsValid() && FilterClass.IsValid();
}

FString FStreamingFilterEntityTreeItem::GetDisplayString() const
{
	const verse::entity* EntityPtr = Entity.Get();
	return EntityPtr ? UE::Editor::DataStorage::Operations::Utilities::GetPlainEntityName(EntityPtr).ToString() : FString();
}

bool FStreamingFilterEntityTreeItem::CanInteract() const
{
	const verse::entity* EntityPtr = Entity.Get();
	return EntityPtr && UStreamingFiltersEditorSubsystem::CanEditEntityFilters(*EntityPtr);
}

TSharedRef<SWidget> FStreamingFilterEntityTreeItem::GenerateLabelWidget(ISceneOutliner& Outliner, const STableRow<FSceneOutlinerTreeItemPtr>& InRow)
{
	TWeakPtr<FStreamingFilterEntityTreeItem> WeakItem = StaticCastSharedRef<FStreamingFilterEntityTreeItem>(AsShared());
	return SNew(STextBlock)
		.Text_Lambda([WeakItem]()
		{
			const TSharedPtr<FStreamingFilterEntityTreeItem> Item = WeakItem.Pin();
			return Item ? FText::FromString(Item->GetDisplayString()) : FText::GetEmpty();
		})
		.Font(FAppStyle::Get().GetFontStyle("DataLayerBrowser.LabelFont"))
		.HighlightText(Outliner.GetFilterHighlightText())
		.ToolTipText_Lambda([WeakItem]()
		{
			const TSharedPtr<FStreamingFilterEntityTreeItem> Item = WeakItem.Pin();
			if (!Item || Item->CanInteract())
			{
				return FText::GetEmpty();
			}
			return LOCTEXT("EntityNotEditable", "This entity's filters come from its prefab: edit the prefab to change them.");
		});
}

//////////////////////////////////////////////////////////////////////////
// FStreamingFilterMemberTreeItem

FStreamingFilterMemberTreeItem::FStreamingFilterMemberTreeItem(const FStreamingFilterMemberTreeItemData& InData)
	: ISceneOutlinerTreeItem(Type)
	, MemberClass(InData.MemberClass)
	, OwnerClass(InData.OwnerClass)
	, ID(ComputeTreeItemID(InData.MemberClass.Get(), InData.OwnerClass.Get()))
{
}

FSceneOutlinerTreeItemID FStreamingFilterMemberTreeItem::ComputeTreeItemID(const UClass* InMemberClass, const UClass* InOwnerClass)
{
	return UE::StreamingFiltersEditor::Private::HashObjects(InMemberClass, InOwnerClass);
}

bool FStreamingFilterMemberTreeItem::IsValid() const
{
	return MemberClass.IsValid() && OwnerClass.IsValid();
}

FString FStreamingFilterMemberTreeItem::GetDisplayString() const
{
	return UStreamingFiltersEditorSubsystem::GetFilterDisplayName(MemberClass.Get());
}

TSharedRef<SWidget> FStreamingFilterMemberTreeItem::GenerateLabelWidget(ISceneOutliner& Outliner, const STableRow<FSceneOutlinerTreeItemPtr>& InRow)
{
	return SNew(STextBlock)
		.Text(FText::FromString(GetDisplayString()))
		.Font(FAppStyle::Get().GetFontStyle("PropertyWindow.ItalicFont"))
		.ColorAndOpacity(FSlateColor::UseSubduedForeground())
		.HighlightText(Outliner.GetFilterHighlightText())
		.ToolTipText(LOCTEXT("MemberTooltip", "Listed by the parent layer in its Verse code (read-only)"));
}

#undef LOCTEXT_NAMESPACE
