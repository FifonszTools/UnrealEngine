// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/Handles.h"
#include "UObject/NameTypes.h"

namespace UE::Editor::DataStorage { class ICoreProvider; }

/** What other editor features, such as Universal Search, use of the Verse Content Browser. */
namespace VerseContentBrowser
{
	/**
	 * Returns the TEDS row of the asset shown for a Verse path row, or InvalidRowHandle if it has none.
	 * Finds the asset through rows made by other features:
	 * - TedsTypeInfo makes a type info row for each loaded UClass, such as the class of the entity prefab MyPrefab
	 * - The Verse module instance feature makes a value row for each object stored in a module-level constant, such as the
	 *   Verse texture object stored in MyTexture:texture
	 * - TedsAssetData makes an asset row for each asset, such as the MyPrefab Blueprint or the texture asset. A type info row
	 *   or a value row links to its asset row
	 * A class with no asset of its own takes the asset of its super class when that super class is a hidden generated base
	 */
	VERSETEDSCONTENTBROWSER_API UE::Editor::DataStorage::RowHandle FindVerseAssetRow(
		const UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle VersePathRow);

	/** The name of the Verse content source, for IContentBrowserSingleton::SyncBrowserToContentSourceRows */
	VERSETEDSCONTENTBROWSER_API FName GetContentSourceName();
}
