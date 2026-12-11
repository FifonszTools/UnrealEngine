// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetVisibilityFilter.h"

#include "AssetRegistry/AssetData.h"
#include "ContentBrowserDataSubsystem.h"
#include "CoreGlobals.h"
#include "Containers/Map.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "IAssetTools.h"
#include "IContentBrowserDataModule.h"
#include "IContentBrowserSingleton.h"

namespace UE::SemanticSearch
{

TSharedRef<const FAssetVisibilityFilter> FAssetVisibilityFilter::Capture()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FAssetVisibilityFilter::Capture);
	check(IsInGameThread());

	TSharedRef<FAssetVisibilityFilter> Filter = MakeShared<FAssetVisibilityFilter>();

	// Commandlets, such as the DDC-populating index commandlet, have no editor user to restrict.
	if (IsRunningCommandlet())
	{
		return Filter;
	}

	// The copies keep any enable-filter delegates registered on these lists, and IsVisible would run
	// them on the caller's thread. None of these lists has one; hosts register them on CreateAsset.
	IAssetTools& AssetTools = IAssetTools::Get();
	IContentBrowserSingleton& ContentBrowser = IContentBrowserSingleton::Get();
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(SemanticSearch_CopyPermissions);
		Filter->ClassPermissions = *AssetTools.GetAssetClassPathPermissionList(EAssetClassAction::ViewAsset);
		// Append copies the rules without the live list's OnFilterChanged bindings.
		Filter->AssetPermissions.Append(*AssetTools.GetAssetPermissionList());
		Filter->FolderPermissions = *AssetTools.GetFolderPermissionList();
		Filter->ShowPrivateContent = *ContentBrowser.GetShowPrivateContentPermissionList();
		Filter->ShowEpicInternalContent = *ContentBrowser.GetShowEpicInternalContentPermissionList();
	}

	Filter->bUnrestricted = !Filter->ClassPermissions.HasFiltering()
		&& !Filter->AssetPermissions.HasFiltering()
		&& !Filter->FolderPermissions.HasFiltering()
		&& !Filter->ShowPrivateContent.HasFiltering()
		&& !Filter->ShowEpicInternalContent.HasFiltering();

	if (Filter->FolderPermissions.HasFiltering())
	{
		// Same test as IAssetTools::IsAssetVisible: an asset is visible if an alias's folder is.
		if (UContentBrowserDataSubsystem* ContentBrowserData = IContentBrowserDataModule::Get().GetSubsystem())
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(SemanticSearch_CaptureVisibleAliases);
			TMap<FString, bool> AliasFolderVisibility;
			AliasFolderVisibility.Reserve(4096);
			PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
			ContentBrowserData->EnumerateAliases(
				[&Filter, &AliasFolderVisibility](const FSoftObjectPath& SourcePath, const FContentBrowserItemPath& Alias)
				{
					FNameBuilder AliasPath(Alias.GetInternalPathName());
					FStringView AliasPackagePath = AliasPath.ToView();
					int32 LastSlashIndex = INDEX_NONE;
					if (AliasPackagePath.FindLastChar(TEXT('/'), LastSlashIndex))
					{
						AliasPackagePath.LeftInline(LastSlashIndex);
						const uint32 PathHash = GetTypeHash(AliasPackagePath);
						const bool* Cached = AliasFolderVisibility.FindByHash(PathHash, AliasPackagePath);
						const bool bVisible = Cached ? *Cached : Filter->FolderPermissions.PassesStartsWithFilter(AliasPackagePath);
						if (!Cached && AliasFolderVisibility.Num() < 4096)
						{
							AliasFolderVisibility.AddByHash(PathHash, FString(AliasPackagePath), bVisible);
						}
						if (bVisible)
						{
							Filter->VisibleThroughAlias.Add(SourcePath);
						}
					}
				});
			PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS
		}
	}

	return Filter;
}

bool FAssetVisibilityFilter::IsVisible(const FAssetData& AssetData) const
{
	return IsVisible(AssetData, nullptr);
}

bool FAssetVisibilityFilter::IsVisible(const FAssetData& AssetData, FQueryCache* Cache) const
{
	if (bUnrestricted)
	{
		return true;
	}

	bool bClassVisible = true;
	if (ClassPermissions.HasFiltering())
	{
		const bool* Cached = Cache ? Cache->Classes.Find(AssetData.AssetClassPath) : nullptr;
		if (Cached)
		{
			bClassVisible = *Cached;
		}
		else
		{
			TStringBuilder<256> ClassPath;
			AssetData.AssetClassPath.AppendString(ClassPath);
			bClassVisible = ClassPermissions.PassesFilter(ClassPath.ToView());
			if (Cache && Cache->Classes.Num() < 1024)
			{
				Cache->Classes.Add(AssetData.AssetClassPath, bClassVisible);
			}
		}
	}
	if (!bClassVisible)
	{
		return false;
	}
	if (AssetPermissions.HasFiltering() && !AssetPermissions.PassesFilter(AssetData.PackageName))
	{
		return false;
	}

	bool bFolderVisible = true;
	if (FolderPermissions.HasFiltering())
	{
		const bool* Cached = Cache ? Cache->Folders.Find(AssetData.PackagePath) : nullptr;
		if (Cached)
		{
			bFolderVisible = *Cached;
		}
		else
		{
			bFolderVisible = FolderPermissions.PassesStartsWithFilter(AssetData.PackagePath);
			if (Cache && Cache->Folders.Num() < 4096)
			{
				Cache->Folders.Add(AssetData.PackagePath, bFolderVisible);
			}
		}
	}
	if (!bFolderVisible && (VisibleThroughAlias.IsEmpty() || !VisibleThroughAlias.Contains(AssetData.GetSoftObjectPath())))
	{
		return false;
	}

	// IAssetTools::IsAssetVisible ignores access specifiers, so apply the same rules as
	// IContentBrowserSingleton::IsAssetAccessible.
	const EAssetAccessSpecifier AccessSpecifier = AssetData.GetAssetAccessSpecifier();
	if (AccessSpecifier == EAssetAccessSpecifier::Public)
	{
		return true;
	}

	FNameBuilder PackageName(AssetData.PackageName);
	const bool bPassesPrivate = ShowPrivateContent.PassesStartsWithFilter(PackageName);
	if (AccessSpecifier == EAssetAccessSpecifier::EpicInternal)
	{
		return (ShowPrivateContent.HasFiltering() && bPassesPrivate)
			|| ShowEpicInternalContent.PassesStartsWithFilter(PackageName);
	}
	return bPassesPrivate;
}

}
