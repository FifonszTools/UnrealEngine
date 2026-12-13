// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetRegistry/AssetData.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "DataStorage/Handles.h"
#include "Internationalization/Text.h"
#include "Styling/SlateColor.h"
#include "VerseContentBrowser.h"

namespace UE::Editor::DataStorage { class ICoreProvider; }

namespace VerseContentBrowser
{
	/**
	 * Returns the TEDS row of the asset shown for a field row, or InvalidRowHandle if it has none. For a caller which
	 * already knows that the row is a field row
	 */
	UE::Editor::DataStorage::RowHandle FindFieldAssetRow(
		const UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle FieldRow);

	/** Opens the asset editor for the Verse asset of each row which has one */
	void OpenAssetEditorForRows(TConstArrayView<UE::Editor::DataStorage::RowHandle> VersePathRows);

	/** Returns the asset data of the Verse asset of a Verse path row, or empty asset data if it has none */
	FAssetData FindVerseAssetData(
		const UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle VersePathRow);

	/** Returns the color of the asset type of the Verse asset of a Verse path row, or the foreground color if it has none */
	FSlateColor FindVerseAssetColor(
		const UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle VersePathRow);

	/**
	 * Returns true for a Verse path row which the Verse content source shows: not a function or an alias, a field only with a
	 * Verse asset, and a class unless it is the generated base of the class of an asset
	 */
	bool IsShownVersePathRow(
		const UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle VersePathRow);

	/**
	 * Returns the row of the Verse type of a Verse path row. For a class or an interface, the type is its first shown super
	 * class, such as mesh for the class of a static mesh. For a constant or a variable, the type is the first shown class of
	 * its value object, such as texture. InvalidRowHandle for a folder, or for a field with no value object yet
	 */
	UE::Editor::DataStorage::RowHandle FindVerseTypeRow(
		const UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle VersePathRow);

	/** Returns the TedsTypeInfo row of the class of the value object of a field row, or InvalidRowHandle for a field with no value yet */
	UE::Editor::DataStorage::RowHandle FindFieldValueTypeInfoRow(
		const UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle FieldRow);

	/**
	 * Returns the row of the Verse type of a field whose value has the class of TypeInfoRow, as FindVerseTypeRow. Many fields share a
	 * class, so a caller can keep the result for each type info row
	 */
	UE::Editor::DataStorage::RowHandle FindVerseTypeRowOfTypeInfo(
		const UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle TypeInfoRow);

	/** Returns the name of the Verse type of a Verse path row, else its kind, such as "module" or "constant" */
	FText GetVersePathTypeText(
		const UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle VersePathRow);

	/**
	 * Returns the words of the Verse specifiers of a Verse path row, such as "public" and "abstract": the access level, the abstract
	 * and final flags of the registry, and the concrete, castable, native and final_super flags of the class once it is
	 * loaded
	 */
	TArray<FString> FindVerseSpecifiers(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle VersePathRow);
	/**
	 * Returns the Verse specifiers of a Verse path row, as written in Verse, such as "<public> <abstract>", with the modules of a
	 * scoped access, such as "<scoped{/a, /b}>"
	 */
	FString MakeVerseSpecifiersText(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle VersePathRow);
} // namespace VerseContentBrowser
