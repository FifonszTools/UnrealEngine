// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "DataStorage/Handles.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "ContentSourceFavorites.generated.h"

namespace UE::Editor::ContentBrowser { class IContentSource; }

/** The favorite of a content source on a row of the favorites table, with the FTypedElementRowReferenceColumn of its item row */
USTRUCT(meta = (DisplayName = "Content Source Favorite"))
struct FContentSourceFavoriteColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	/** The name of the content source of the favorite, from IContentSource::GetName */
	FName ContentSourceName;

	/** The path of the favorite in the view of the content source, with a '/' at the end for a folder, such as "/Verse.org/Colors/" */
	FString PathKey;
};

/**
 * Registers the favorites table, with one row for each favorite of each content source, and the processor which removes the
 * FFavoriteTag of a favorite row once its item row is gone. The view of the content source points each favorite row at its item row
 */
UCLASS()
class UContentSourceFavoritesFactory : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	~UContentSourceFavoritesFactory() override = default;

	virtual void RegisterTables(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;

	virtual void RegisterQueries(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;

	virtual void RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
		UE::Editor::DataStorage::IUiProvider& DataStorageUi) const override;
};

/** The row tooltip of a favorite row: the row tooltip of its item, as the favorite row has none of the columns of its item */
USTRUCT()
struct FContentSourceFavoriteToolTipWidgetConstructor : public FSimpleWidgetConstructor
{
	GENERATED_BODY()

public:
	FContentSourceFavoriteToolTipWidgetConstructor();
	~FContentSourceFavoriteToolTipWidgetConstructor() override = default;

	virtual TSharedPtr<SWidget> CreateWidget(
		UE::Editor::DataStorage::ICoreProvider* DataStorage,
		UE::Editor::DataStorage::IUiProvider* DataStorageUi,
		UE::Editor::DataStorage::RowHandle TargetRow,
		UE::Editor::DataStorage::RowHandle WidgetRow,
		const UE::Editor::DataStorage::FMetaDataView& Arguments) override;
};

/**
 * The favorites of the content sources, shared by every view of a content source. UNavigableContentViewSettings saves the path keys of
 * the favorites of each content source in the order of the user. An open view of the content source adds a row of the favorites table
 * for each of them
 */
namespace TedsContentBrowser::Private::Favorites
{
	/** Returns the path keys of the favorites of the content source, in the order of the user */
	TArray<FString> GetPathKeys(FName ContentSourceName);

	/** Returns the index of PathKey in PathKeys, with the same case, or INDEX_NONE */
	int32 FindPathKey(TConstArrayView<FString> PathKeys, FStringView PathKey);

	/** Saves PathKeys as the favorites of the content source, in their order, and tells every view of the content source */
	void SetPathKeys(FName ContentSourceName, TArray<FString> PathKeys);

	/** Adds each of PathKeys which is not a favorite of the content source yet, after its other favorites */
	void AddFavorites(FName ContentSourceName, TConstArrayView<FString> PathKeys);

	/**
	 * Adds the favorites of the content source at the path keys of PackagePaths, the folder favorites of the Content Browser, such as
	 * "/Game/Maps". Only once for each content source, once one of PackagePaths has a path key
	 */
	void ImportFolderFavorites(UE::Editor::ContentBrowser::IContentSource& ContentSource, TConstArrayView<FString> PackagePaths);

	/** ImportFolderFavorites with the folder favorites of the Content Browser */
	void ImportContentBrowserFolderFavorites(UE::Editor::ContentBrowser::IContentSource& ContentSource);

	/** Removes each of PathKeys from the favorites of the content source, with its favorite row */
	void RemoveFavorites(UE::Editor::DataStorage::ICoreProvider& Storage, FName ContentSourceName, TConstArrayView<FString> PathKeys);

	/** Returns the favorite row of PathKey, and adds one, with no item row, when the content source has none */
	UE::Editor::DataStorage::RowHandle FindOrAddFavoriteRow(UE::Editor::DataStorage::ICoreProvider& Storage, FName ContentSourceName, const FString& PathKey);

	/** Gives the favorite row of OldPathKey the path key NewPathKey */
	void SetFavoriteRowPathKey(UE::Editor::DataStorage::ICoreProvider& Storage, FName ContentSourceName, const FString& OldPathKey, const FString& NewPathKey);

	/**
	 * Returns the names of PathKey, a key from MakeItemPathKey, from the root, and sets bOutIsFolder for the key of a folder. Empty for a
	 * text which is no path key
	 */
	TArray<FString> ParsePathKey(FStringView PathKey, bool& bOutIsFolder);
} // namespace TedsContentBrowser::Private::Favorites
