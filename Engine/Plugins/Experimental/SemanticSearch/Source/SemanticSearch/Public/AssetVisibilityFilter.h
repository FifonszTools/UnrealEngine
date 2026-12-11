// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Misc/NamePermissionList.h"
#include "UObject/SoftObjectPath.h"

struct FAssetData;

namespace UE::SemanticSearch
{
	namespace Private { class FSemanticSearchModule; }

	/**
	 * A copy of the editor's asset visibility rules, taken on the game thread and safe to query from
	 * any thread. Applies the same rules as the Content Browser: the AssetTools class and folder
	 * permission lists, the package-name list, aliases in visible folders, and the private and
	 * more content lists.
	 * Hosts such as UEFN fill these lists; when nothing is registered every asset passes.
	 *
	 * Get the current copy with ISemanticSearchModule::GetAssetVisibilityFilter().
	 */
	class FAssetVisibilityFilter
	{
	public:
		/** Returns true if the editor user may see the asset. Any thread. */
		SEMANTICSEARCH_API bool IsVisible(const FAssetData& AssetData) const;

	private:
		friend class Private::FSemanticSearchModule;
		friend class FHybridSearchIndex;

		// Scoped to one scan and one immutable permission snapshot.
		struct FQueryCache
		{
			TMap<FTopLevelAssetPath, bool> Classes;
			TMap<FName, bool> Folders;
		};

		bool IsVisible(const FAssetData& AssetData, FQueryCache* Cache) const;

		/** Copy the current rules. Game thread only. */
		static TSharedRef<const FAssetVisibilityFilter> Capture();

		/** True when no rule restricts anything, e.g. in commandlets or plain UE. */
		bool bUnrestricted = true;

		FPathPermissionList ClassPermissions;
		/** Packages denied by name (IAssetTools::GetAssetPermissionList). An alias doesn't make them visible. */
		FNamePermissionList AssetPermissions;
		FPathPermissionList FolderPermissions;
		FPathPermissionList ShowPrivateContent;
		FPathPermissionList ShowEpicInternalContent;

		/** Assets outside the visible folders that have an alias inside one. */
		TSet<FSoftObjectPath> VisibleThroughAlias;
	};
}
