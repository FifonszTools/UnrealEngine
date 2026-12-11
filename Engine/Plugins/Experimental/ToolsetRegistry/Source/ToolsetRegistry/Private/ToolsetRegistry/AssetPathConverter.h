// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ToolsetRegistry/ToolsetJsonConverter.h"

namespace UE::ToolsetRegistry
{
	/**
	 * Converts FTopLevelAssetPath to and from a JSON object holding its path, {"assetPath": "/Path/To/Package.Asset"}.
	 *
	 * The path names an asset, or a package alone. On output the object also says which, in "kind":
	 *   "asset"   for a path with an asset name, {"assetPath": "/Path/To/Package.Asset", "kind": "asset"}
	 *   "package" for a path without one, {"assetPath": "/Path/To/Package", "kind": "package"}
	 * An empty path names neither, so it has no "kind": {"assetPath": ""}.
	 * "kind" is derived from the path, so it is ignored on input.
	 *
	 * On input a bare path string is taken as well, which is also how the key of a map arrives. A path that is not a
	 * full asset or package path is rejected: a short name, the path of an object inside an asset, or one with a name
	 * too long to parse. Its root does not have to be mounted.
	 */
	class FToolsetAssetPathConverter : public FToolsetJsonConverter
	{
	public:
		virtual FString GetName() const override;

		virtual bool CanConvertProperty(TNotNull<const FProperty*> Property) override;

		virtual TSharedPtr<FJsonObject> PropertyToJsonSchema(
			TNotNull<const FProperty*> Property) override;

		virtual TSharedPtr<FJsonValue> PropertyToDefault(
			TNotNull<const FProperty*> Property, const FString& DefaultString) override;

		virtual TSharedPtr<FJsonValue> PropertyToJsonData(
			TNotNull<FProperty*> Property, const void* Value) override;

		virtual FToolsetJsonImportResult JsonDataToProperty(
			const TSharedPtr<FJsonValue>& JsonValue, TNotNull<FProperty*> Property,
			void* OutValue, const FToolsetJsonImportContext& Context) override;
	};
}
