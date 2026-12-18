// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/Optional.h"
#include "Serialization/JsonSerializable.h"
#include "Serialization/JsonSerializerMacros.h"

namespace UE::AIAssistant
{
	// Reference to an Unreal asset passed across the engine/web boundary (e.g. a dropped asset, or an asset link in a chat message).
	struct FAssistantAssetRef : public FJsonSerializable
	{
		// Human-readable display name of the asset (e.g. "MyMaterial").
		FString Name;
		// Object path that identifies the asset (the FSoftObjectPath string, e.g. "/Game/Foo/Bar.Bar"); used to resolve and open it and to build unreal-asset: links.
		FString Path;
		// The asset's type, i.e. its class name (e.g. "Material"), so the UI can tell asset types apart. Named for the wire field rather than the engine concept because the frontend's AssetReference reads it as assetType.
		FString AssetType;

		BEGIN_JSON_SERIALIZER
			JSON_SERIALIZE("name", Name);
			JSON_SERIALIZE("path", Path);
			JSON_SERIALIZE("assetType", AssetType);
		END_JSON_SERIALIZER
	};

	// A reference to a file on disk, sent from the host to the frontend.
	struct FAssistantFileRef : public FJsonSerializable
	{
		// Absolute path of the file, as the platform reported it.
		FString FullPath;

		BEGIN_JSON_SERIALIZER
			JSON_SERIALIZE("fullPath", FullPath);
		END_JSON_SERIALIZER
	};

	// Dropped assets and file references sent to the frontend.
	struct FDragAndDropPayload : public FJsonSerializable
	{
		// The dropped assets, in the order the drag-drop operation supplied them. Dropped items that carry no asset data are omitted.
		TArray<FAssistantAssetRef> Assets;
		// File references in drag order. The browser's native File objects do not expose absolute paths.
		TArray<FAssistantFileRef> Files;

		// The serializer includes an empty assets array for pages that require assets and ignore files.
		BEGIN_JSON_SERIALIZER
			JSON_SERIALIZE_ARRAY_SERIALIZABLE("assets", Assets, FAssistantAssetRef);
			JSON_SERIALIZE_ARRAY_SERIALIZABLE("files", Files, FAssistantFileRef);
		END_JSON_SERIALIZER
	};

	// Details of an asset the frontend shows as a chip, so the chip can show the asset's type, its thumbnail, and where opening it goes.
	struct FAssistantAssetInfo : public FJsonSerializable
	{
		// The path the frontend asked about, unchanged, so the frontend can match the answer to its chips.
		FString FullPath;
		// The asset's class name (e.g. "Material").
		FString AssetType;
		// The asset's package thumbnail as a data:image/png;base64 URL, or empty when the asset has none.
		FString Thumbnail;
		// Whether opening the path shows it in the Content Browser rather than opening an editor or selecting an actor,
		// so the chip can show where a click takes the user before it is clicked.
		bool bOpensInContentBrowser = false;
		// Whether a click would show the asset in the Content Browser, which hides it, as UEFN's does for content other
		// than the project's, so the frontend can show its name as text instead of a link.
		bool bHiddenInContentBrowser = false;
		// The name of the editor that the path's ?open link opens, such as "Canvas", set only for a path that opens in the
		// Content Browser; empty when that editor has no name. Unset otherwise, such as for a map, a Blueprint, or a link
		// that already holds ?open.
		TOptional<FString> EditorName;

		BEGIN_JSON_SERIALIZER
			JSON_SERIALIZE("fullPath", FullPath);
			JSON_SERIALIZE("assetType", AssetType);
			JSON_SERIALIZE("thumbnail", Thumbnail);
			JSON_SERIALIZE("opensInContentBrowser", bOpensInContentBrowser);
			JSON_SERIALIZE("hiddenInContentBrowser", bHiddenInContentBrowser);
			JSON_SERIALIZE_OPTIONAL("editorName", EditorName);
		END_JSON_SERIALIZER
	};

	// Asset details handed to the frontend in answer to its request for them.
	struct FAssetInfoPayload : public FJsonSerializable
	{
		// Details of the requested assets that exist. Paths that name no asset are omitted.
		TArray<FAssistantAssetInfo> Assets;

		BEGIN_JSON_SERIALIZER
			JSON_SERIALIZE_ARRAY_SERIALIZABLE("assets", Assets, FAssistantAssetInfo);
		END_JSON_SERIALIZER
	};
}
