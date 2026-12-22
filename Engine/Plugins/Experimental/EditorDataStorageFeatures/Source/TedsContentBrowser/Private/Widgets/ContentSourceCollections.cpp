// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ContentSourceCollections.h"

#include "Containers/Set.h"
#include "ContentSources/IContentSource.h"
#include "ICollectionContainer.h"
#include "ISourceControlModule.h"
#include "ISourceControlState.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateTypes.h"

namespace TedsContentBrowser::Private::Collections
{
	namespace Local
	{
		// Returns the given collection, then its child collections at every level
		TArray<FCollectionNameType> GetSelfAndChildren(const ICollectionContainer& Container, const FCollectionNameType& Collection)
		{
			TArray<FCollectionNameType> Collections({ Collection });
			// A collection file edited by hand can name a child as its parent, so each collection is read once
			TSet<FCollectionNameType> ListedCollections({ Collection });
			for (int32 Index = 0; Index < Collections.Num(); ++Index)
			{
				TArray<FCollectionNameType> Children;
				Container.GetChildCollections(Collections[Index].Name, Collections[Index].Type, Children);
				for (const FCollectionNameType& Child : Children)
				{
					bool bIsAlreadyListed = false;
					ListedCollections.Add(Child, &bIsAlreadyListed);
					if (!bIsAlreadyListed)
					{
						Collections.Add(Child);
					}
				}
			}
			return Collections;
		}
	} // namespace Local

	TArray<FCollectionNameType> GetListedCollections(const FCollectionRef& Collection, ECollectionRecursionFlags::Flags RecursionMode)
	{
		if (!Collection.Container)
		{
			return {};
		}
		const FCollectionNameType Self(Collection.Name, Collection.Type);
		return (RecursionMode & ECollectionRecursionFlags::Children) ? Local::GetSelfAndChildren(*Collection.Container, Self) : TArray<FCollectionNameType>({ Self });
	}

	TArray<UE::Editor::DataStorage::RowHandle> GetRows(
		const UE::Editor::ContentBrowser::IContentSource& ContentSource,
		const FCollectionRef& Collection,
		ECollectionRecursionFlags::Flags RecursionMode)
	{
		if (!Collection.Container)
		{
			return {};
		}
		// Two lines of one asset give its row twice
		TArray<UE::Editor::DataStorage::RowHandle> Rows;
		TSet<UE::Editor::DataStorage::RowHandle> AddedRows;
		for (const FCollectionNameType& ListedCollection : GetListedCollections(Collection, RecursionMode))
		{
			for (const UE::Editor::DataStorage::RowHandle Row : ContentSource.GetRowsInCollection(FCollectionRef(Collection.Container, ListedCollection)))
			{
				bool bIsAlreadyAdded = false;
				AddedRows.Add(Row, &bIsAlreadyAdded);
				if (!bIsAlreadyAdded)
				{
					Rows.Add(Row);
				}
			}
		}
		return Rows;
	}

	TArray<FCollectionNameType> GetShownCollections(const ICollectionContainer& Container)
	{
		TArray<FCollectionNameType> Collections;
		Container.GetCollections(Collections);
		// SCollectionView shows no system collection
		Collections.RemoveAll([](const FCollectionNameType& Collection)
		{
			return Collection.Type == ECollectionShareType::CST_System;
		});
		Collections.Sort([](const FCollectionNameType& Left, const FCollectionNameType& Right)
		{
			return Left.Name.LexicalLess(Right.Name);
		});
		return Collections;
	}

	bool IsSelfOrChild(const FCollectionRef& ParentCollection, const ICollectionContainer& Container, const FCollectionNameType& Collection)
	{
		return ParentCollection.Container.Get() == &Container && Local::GetSelfAndChildren(Container, FCollectionNameType(ParentCollection.Name, ParentCollection.Type)).Contains(Collection);
	}

	EStatus GetStatus(const FCollectionRef& Collection)
	{
		FCollectionStatusInfo StatusInfo;
		if (!Collection.Container || !Collection.Container->GetCollectionStatusInfo(Collection.Name, Collection.Type, StatusInfo))
		{
			return EStatus::UpToDate;
		}
		// Checks the revision control state before the unsaved changes, as SCollectionView does
		if (StatusInfo.bUseSCC)
		{
			if (!StatusInfo.SCCState.IsValid() || !StatusInfo.SCCState->IsSourceControlled())
			{
				return EStatus::MissingSourceControl;
			}
			if (StatusInfo.SCCState->IsCheckedOutOther())
			{
				return EStatus::CheckedOutByAnotherUser;
			}
			if (StatusInfo.SCCState->IsConflicted())
			{
				return EStatus::Conflicted;
			}
			if (!StatusInfo.SCCState->IsCurrent())
			{
				return EStatus::OutOfDate;
			}
			if (StatusInfo.SCCState->IsModified())
			{
				return EStatus::HasLocalChanges;
			}
		}
		return StatusInfo.bIsDirty ? EStatus::HasLocalChanges : EStatus::UpToDate;
	}

	void QueueStatusUpdate(TConstArrayView<FCollectionRef> Collections)
	{
		if (!ISourceControlModule::Get().IsEnabled())
		{
			return;
		}
		TArray<FString> Filenames;
		for (const FCollectionRef& Collection : Collections)
		{
			FCollectionStatusInfo StatusInfo;
			if (Collection.Container && Collection.Container->GetCollectionStatusInfo(Collection.Name, Collection.Type, StatusInfo) && StatusInfo.bUseSCC
				&& StatusInfo.SCCState.IsValid())
			{
				Filenames.Add(StatusInfo.SCCState->GetFilename());
			}
		}
		if (!Filenames.IsEmpty())
		{
			ISourceControlModule::Get().QueueStatusUpdate(Filenames);
		}
	}

	FText GetStatusWarning(EStatus Status)
	{
		// The texts and the localization keys of SCollectionTreeItem
		switch (Status)
		{
		case EStatus::OutOfDate:
			return NSLOCTEXT("ContentBrowser", "CollectionStatus_IsOutOfDate", "Collection is not at the latest revision");
		case EStatus::CheckedOutByAnotherUser:
			return NSLOCTEXT("ContentBrowser", "CollectionStatus_IsCheckedOutByAnotherUser", "Collection is checked out by another user");
		case EStatus::Conflicted:
			return NSLOCTEXT("ContentBrowser", "CollectionStatus_IsConflicted",
				"Collection is conflicted - please use your external revision control provider to resolve this conflict");
		case EStatus::MissingSourceControl:
			return NSLOCTEXT("ContentBrowser", "CollectionStatus_IsMissingSCCProvider",
				"Collection is missing its revision control provider - please check your revision control settings");
		case EStatus::HasLocalChanges:
			return NSLOCTEXT("ContentBrowser", "CollectionStatus_HasLocalChanges", "Collection has local unsaved or uncomitted changes");
		case EStatus::UpToDate:
			break;
		}
		return FText::GetEmpty();
	}

	FLinearColor GetColor(const FCollectionRef& Collection)
	{
		TOptional<FLinearColor> Color;
		if (Collection.Container && Collection.Container->GetCollectionColor(Collection.Name, Collection.Type, Color) && Color.IsSet())
		{
			return Color.GetValue();
		}
		// The same default as CollectionViewUtils::GetDefaultColor. Its legacy colors, kept in the editor settings before UE 4.24, are
		// left out
		const FSlateColor DefaultColor = FAppStyle::GetSlateColor("SelectionColor");
		return DefaultColor.IsColorSpecified() ? DefaultColor.GetSpecifiedColor() : FLinearColor::White;
	}
}

