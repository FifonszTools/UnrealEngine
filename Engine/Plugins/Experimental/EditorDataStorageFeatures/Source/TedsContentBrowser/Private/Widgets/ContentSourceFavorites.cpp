// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ContentSourceFavorites.h"

#include "ContentBrowserItemPath.h"
#include "ContentBrowserItemWidgets.h"
#include "ContentSources/IContentSource.h"
#include "IContentBrowserSingleton.h"
#include "DataStorage/MapKey.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "NavigableContentViewSettings.h"
#include "TedsTableViewerUtils.h"
#include "Widgets/SRowToolTip.h"
#include "Palettes/ContentSourcePalettes.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ContentSourceFavorites)

namespace TedsContentBrowser::Private::Favorites
{
	using UE::Editor::DataStorage::FMapKey;
	using UE::Editor::DataStorage::ICoreProvider;
	using UE::Editor::DataStorage::RowHandle;

	namespace Local
	{
		const FName TableName(TEXT("Editor_ContentSourceFavoritesTable"));

		// The mapping domain of the favorite rows of a content source, keyed by their path key
		FName GetMappingDomain(FName ContentSourceName)
		{
			return FName(*FString::Printf(TEXT("ContentBrowser.Favorites.%s"), *ContentSourceName.ToString()));
		}

		RowHandle FindFavoriteRow(const ICoreProvider& Storage, FName ContentSourceName, const FString& PathKey)
		{
			const RowHandle Row = Storage.LookupMappedRow(GetMappingDomain(ContentSourceName), FMapKey(PathKey));
			return Storage.IsRowAvailable(Row) ? Row : UE::Editor::DataStorage::InvalidRowHandle;
		}

		void RemoveFavoriteRow(ICoreProvider& Storage, FName ContentSourceName, const FString& PathKey)
		{
			const RowHandle Row = FindFavoriteRow(Storage, ContentSourceName, PathKey);
			Storage.RemoveRowMapping(GetMappingDomain(ContentSourceName), FMapKey(PathKey));
			if (Row != UE::Editor::DataStorage::InvalidRowHandle)
			{
				Storage.RemoveRow(Row);
			}
		}
	} // namespace Local

	TArray<FString> GetPathKeys(FName ContentSourceName)
	{
		const FNavigableContentViewFavorites* Favorites = UNavigableContentViewSettings::Get()->Favorites.Find(ContentSourceName);
		return Favorites ? Favorites->PathKeys : TArray<FString>();
	}

	int32 FindPathKey(TConstArrayView<FString> PathKeys, FStringView PathKey)
	{
		// The names of a content source can differ by case only, as in Verse, and FString == ignores the case
		return PathKeys.IndexOfByPredicate([PathKey](const FString& Candidate)
		{
			return FStringView(Candidate).Equals(PathKey, ESearchCase::CaseSensitive);
		});
	}

	void SetPathKeys(FName ContentSourceName, TArray<FString> PathKeys)
	{
		UNavigableContentViewSettings* Settings = UNavigableContentViewSettings::Get();
		if (PathKeys.IsEmpty())
		{
			Settings->Favorites.Remove(ContentSourceName);
		}
		else
		{
			Settings->Favorites.FindOrAdd(ContentSourceName).PathKeys = MoveTemp(PathKeys);
		}
		Settings->SaveConfig();
		Settings->OnFavoritesChanged.Broadcast(ContentSourceName);
	}

	void AddFavorites(FName ContentSourceName, TConstArrayView<FString> PathKeys)
	{
		TArray<FString> Favorites = GetPathKeys(ContentSourceName);
		const int32 OldNum = Favorites.Num();
		for (const FString& PathKey : PathKeys)
		{
			if (!PathKey.IsEmpty() && FindPathKey(Favorites, PathKey) == INDEX_NONE)
			{
				Favorites.Add(PathKey);
			}
		}
		if (Favorites.Num() != OldNum)
		{
			SetPathKeys(ContentSourceName, MoveTemp(Favorites));
		}
		else
		{
			// A saved favorite can wait for the row of its path, such as an item made again after a delete, which shows no star. Each
			// view then gives it the row
			UNavigableContentViewSettings::Get()->OnFavoritesChanged.Broadcast(ContentSourceName);
		}
	}

	void ImportFolderFavorites(UE::Editor::ContentBrowser::IContentSource& ContentSource, TConstArrayView<FString> PackagePaths)
	{
		UNavigableContentViewSettings* Settings = UNavigableContentViewSettings::Get();
		const FName ContentSourceName = ContentSource.GetName();
		if (Settings->ImportedFolderFavorites.Contains(ContentSourceName))
		{
			return;
		}
		TArray<FString> PathKeys;
		for (const FString& PackagePath : PackagePaths)
		{
			FString PathKey = ContentSource.GetFolderPathKey(PackagePath);
			if (!PathKey.IsEmpty())
			{
				PathKeys.Add(MoveTemp(PathKey));
			}
		}
		// Until a folder of the content source is a favorite, a later favorite of the Content Browser still comes over
		if (PathKeys.IsEmpty())
		{
			return;
		}
		AddFavorites(ContentSourceName, PathKeys);
		// After the favorites, so they are saved before the import is done
		Settings->ImportedFolderFavorites.Add(ContentSourceName);
		Settings->SaveConfig();
	}

	void ImportContentBrowserFolderFavorites(UE::Editor::ContentBrowser::IContentSource& ContentSource)
	{
		if (UNavigableContentViewSettings::Get()->ImportedFolderFavorites.Contains(ContentSource.GetName()))
		{
			return;
		}
		TArray<FString> PackagePaths;
		IContentBrowserSingleton::Get().ForEachFavoriteFolder([&PackagePaths](const FContentBrowserItemPath& Folder)
		{
			PackagePaths.Add(Folder.GetInternalPathString());
		});
		ImportFolderFavorites(ContentSource, PackagePaths);
	}

	void RemoveFavorites(ICoreProvider& Storage, FName ContentSourceName, TConstArrayView<FString> PathKeys)
	{
		TArray<FString> Favorites = GetPathKeys(ContentSourceName);
		const int32 OldNum = Favorites.Num();
		for (const FString& PathKey : PathKeys)
		{
			const int32 Index = FindPathKey(Favorites, PathKey);
			if (Index != INDEX_NONE)
			{
				Favorites.RemoveAt(Index);
				Local::RemoveFavoriteRow(Storage, ContentSourceName, PathKey);
			}
		}
		if (Favorites.Num() != OldNum)
		{
			SetPathKeys(ContentSourceName, MoveTemp(Favorites));
		}
	}

	RowHandle FindOrAddFavoriteRow(ICoreProvider& Storage, FName ContentSourceName, const FString& PathKey)
	{
		const RowHandle FoundRow = Local::FindFavoriteRow(Storage, ContentSourceName, PathKey);
		if (FoundRow != UE::Editor::DataStorage::InvalidRowHandle)
		{
			return FoundRow;
		}
		const RowHandle Row = Storage.AddRow(Storage.FindTable(Local::TableName));
		Storage.ChangeColumns(Row)
			.AddData(
				FContentSourceFavoriteColumn{ .ContentSourceName = ContentSourceName, .PathKey = PathKey },
				FTypedElementRowReferenceColumn{ .Row = UE::Editor::DataStorage::InvalidRowHandle })
			.Commit();
		Storage.MapRow(Local::GetMappingDomain(ContentSourceName), FMapKey(PathKey), Row);
		return Row;
	}

	TArray<FString> ParsePathKey(FStringView PathKey, bool& bOutIsFolder)
	{
		bOutIsFolder = false;
		if (!PathKey.StartsWith(TEXT('/')))
		{
			return {};
		}
		TArray<FString> Names;
		FString(PathKey.RightChop(1)).ParseIntoArray(Names, TEXT("/"), /*InCullEmpty=*/ false);
		// MakeItemPathKey ends the key of a folder with a '/'
		if (Names.Num() > 1 && Names.Last().IsEmpty())
		{
			Names.Pop();
			bOutIsFolder = true;
		}
		return Names;
	}

	void SetFavoriteRowPathKey(ICoreProvider& Storage, FName ContentSourceName, const FString& OldPathKey, const FString& NewPathKey)
	{
		const RowHandle Row = Local::FindFavoriteRow(Storage, ContentSourceName, OldPathKey);
		Storage.RemoveRowMapping(Local::GetMappingDomain(ContentSourceName), FMapKey(OldPathKey));
		if (FContentSourceFavoriteColumn* FavoriteColumn = Storage.GetColumn<FContentSourceFavoriteColumn>(Row))
		{
			FavoriteColumn->PathKey = NewPathKey;
			Storage.MapRow(Local::GetMappingDomain(ContentSourceName), FMapKey(NewPathKey), Row);
		}
	}
} // namespace TedsContentBrowser::Private::Favorites

namespace UE::Editor::ContentBrowser
{
	void RenameFavorites(DataStorage::ICoreProvider& Storage, FName ContentSourceName, FStringView OldPathKey, FStringView NewPathKey)
	{
		namespace Favorites = TedsContentBrowser::Private::Favorites;

		// A folder and an item of one name each keep their own favorites
		bool bIsFolder = false;
		bool bIsNewFolder = false;
		const bool bAreKeysValid = !Favorites::ParsePathKey(OldPathKey, bIsFolder).IsEmpty() && !Favorites::ParsePathKey(NewPathKey, bIsNewFolder).IsEmpty();
		if (!bAreKeysValid || OldPathKey.Equals(NewPathKey, ESearchCase::CaseSensitive) || bIsFolder != bIsNewFolder)
		{
			return;
		}
		// The picked items of the palettes of the content source move with it
		TedsContentBrowser::Private::Palettes::RenamePathKeys(ContentSourceName, OldPathKey, NewPathKey);
		TArray<FString> PathKeys = Favorites::GetPathKeys(ContentSourceName);
		bool bIsChanged = false;
		for (int32 Index = PathKeys.Num() - 1; Index >= 0; --Index)
		{
			const FString FavoritePathKey = PathKeys[Index];
			// The favorite of the folder and of each row below it, or the favorite of the item
			const bool bIsBelow = bIsFolder
				? FStringView(FavoritePathKey).StartsWith(OldPathKey, ESearchCase::CaseSensitive)
				: FStringView(FavoritePathKey).Equals(OldPathKey, ESearchCase::CaseSensitive);
			if (!bIsBelow)
			{
				continue;
			}
			const FString MovedPathKey = FString(NewPathKey) + FavoritePathKey.RightChop(OldPathKey.Len());
			if (Favorites::FindPathKey(PathKeys, MovedPathKey) != INDEX_NONE)
			{
				// The new path is a favorite already, which keeps its own place
				PathKeys.RemoveAt(Index);
				Favorites::Local::RemoveFavoriteRow(Storage, ContentSourceName, FavoritePathKey);
			}
			else
			{
				PathKeys[Index] = MovedPathKey;
				Favorites::SetFavoriteRowPathKey(Storage, ContentSourceName, FavoritePathKey, MovedPathKey);
				// The item row of the old path keeps its old name until the content source removes it, and the view would take that name
				// back as a rename in place. The favorite waits for the row of the new path instead
				const DataStorage::RowHandle FavoriteRow = Favorites::Local::FindFavoriteRow(Storage, ContentSourceName, MovedPathKey);
				if (FTypedElementRowReferenceColumn* Reference = Storage.GetColumn<FTypedElementRowReferenceColumn>(FavoriteRow))
				{
					Reference->Row = DataStorage::InvalidRowHandle;
				}
			}
			bIsChanged = true;
		}
		if (bIsChanged)
		{
			Favorites::SetPathKeys(ContentSourceName, MoveTemp(PathKeys));
		}
	}
} // namespace UE::Editor::ContentBrowser

void UContentSourceFavoritesFactory::RegisterTables(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	DataStorage.RegisterTable(
		UE::Editor::DataStorage::TTypedElementColumnTypeList<FContentSourceFavoriteColumn, FTypedElementRowReferenceColumn>(),
		TedsContentBrowser::Private::Favorites::Local::TableName);
}

void UContentSourceFavoritesFactory::RegisterQueries(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::Queries;

	// Only a view knows the path of a row, so a view points a favorite at the new row of its path, such as after a compile which
	// replaces the rows of its content source, and tags it again. The removal of the tag tells the views
	DataStorage.RegisterQuery(
		Select(
			TEXT("TedsContentBrowser: Untag the favorites whose item row is gone"),
			FProcessor(EQueryTickPhase::FrameEnd, DataStorage.GetQueryTickGroupName(EQueryTickGroups::Default)),
			[](IQueryContext& Context, RowHandle Row, const FTypedElementRowReferenceColumn& ReferenceColumn)
			{
				if (!Context.IsRowAvailable(ReferenceColumn.Row))
				{
					Queries::FBuilderScope Scope = Context.CreateStagedBuilderScope(Row);
					Context.ChangeColumns(Scope).Remove<FFavoriteTag>().Commit();
				}
			})
		.Where()
			.All<FContentSourceFavoriteColumn, FFavoriteTag>()
		.Compile());
}

void UContentSourceFavoritesFactory::RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::Queries;

	DataStorageUi.RegisterWidgetFactory<FContentSourceFavoriteToolTipWidgetConstructor>(
		DataStorageUi.FindPurpose(SRowToolTip::RowToolTipPurposeID),
		TColumn<FContentSourceFavoriteColumn>() && TColumn<FTypedElementRowReferenceColumn>());
}

FContentSourceFavoriteToolTipWidgetConstructor::FContentSourceFavoriteToolTipWidgetConstructor()
	: FSimpleWidgetConstructor(StaticStruct())
{
}

TSharedPtr<SWidget> FContentSourceFavoriteToolTipWidgetConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	using namespace UE::Editor::DataStorage;

	const FTypedElementRowReferenceColumn* Reference = DataStorage->GetColumn<FTypedElementRowReferenceColumn>(TargetRow);
	if (!Reference || !DataStorage->IsRowAvailable(Reference->Row) || !DataStorageUi)
	{
		return nullptr;
	}
	// The widget row of the item tooltip is set up as SRowToolTip sets up its own, under this one
	return DataStorageUi->ConstructWidget(DataStorageUi->FindPurpose(SRowToolTip::RowToolTipPurposeID), IUiProvider::EMatchApproach::LongestMatch,
		Reference->Row, Arguments,
		[DataStorage, WidgetRow](const FTypedElementWidgetConstructor& Constructor, RowHandle ItemWidgetRow,
			TConstArrayView<TWeakObjectPtr<const UScriptStruct>> MatchedColumns)
		{
			if (MatchedColumns.Num() > 0 && Constructor.GetAdditionalColumnsList().Contains(FTypedElementScriptStructTypeInfoColumn::StaticStruct()))
			{
				DataStorage->AddColumn(ItemWidgetRow, FTypedElementScriptStructTypeInfoColumn{ .TypeInfo = MatchedColumns[0] });
			}
			DataStorage->SetParentRow(DataStorage->FindHierarchyByName(TableViewerUtils::GetWidgetHierarchyName()), ItemWidgetRow, WidgetRow);
		});
}
