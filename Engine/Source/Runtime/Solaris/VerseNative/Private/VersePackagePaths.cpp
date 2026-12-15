// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VersePackagePaths.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/App.h"
#include "Misc/Paths.h"

FString FVersePackagePaths::GetVersionsDir(const FString& BaseDir)
{
	return BaseDir / VersionsSubPath;
}

FString FVersePackagePaths::GetPublishedDir(const FString& BaseDir)
{
	return BaseDir / PublishedSubPath;
}

FString FVersePackagePaths::GetPublishedContentDir(const FString& BaseDir)
{
	return BaseDir / PublishedContentSubPath;
}

FString FVersePackagePaths::GetPublishedAssetsDir(const FString& BaseDir)
{
	return BaseDir / PublishedAssetsSubPath;
}

FString FVersePackagePaths::GetDefaultVerseProjectSavedDir(const TCHAR* ProjectName)
{
	return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("VerseProject"), ProjectName);
}

FString FVersePackagePaths::GetDefaultVerseSnapshotSavedDir(const TCHAR* ProjectName)
{
	return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("VerseSnapshot"), ProjectName);
}

FString FVersePackagePaths::GetDefaultVerseDigestsDir(const TCHAR* ProjectName)
{
	return GetDefaultVerseProjectSavedDir(ProjectName) / TEXT("Digests");
}

FString FVersePackagePaths::GetDefaultBuiltInVerseDigestsDir(const TCHAR* ProjectName)
{
	return GetDefaultVerseDigestsDir(ProjectName) / TEXT("BuiltIn");
}

FString FVersePackagePaths::GetDefaultPrivateVerseDigestsDir(const TCHAR* ProjectName)
{
	return GetDefaultVerseDigestsDir(ProjectName) / TEXT("Private");
}

FString FVersePackagePaths::GetDefaultVerseDigestFilePath(const TOptional<FString> BaseName, const TCHAR* ProjectName, const FString& VersePackageName)
{
	// NOTE: (yiliang.siew) For built-in digests - don't have an extra intermediate folder that nests between the digests folder and the individual digest files.
	// For non built-in digests - we need that extra folder since that helps distinguish multi-plugin workflow source/digest switching.
	if (BaseName.IsSet() && !BaseName->IsEmpty())
	{
		return GetDefaultBuiltInVerseDigestsDir(ProjectName) / FPaths::GetCleanFilename(*BaseName) / VersePackageName + TEXT(".digest.verse");
	}
	else
	{
		const FString DirectoryName = VersePackageName.Replace(TEXT("/"), TEXT("-"));
		return GetDefaultVerseDigestsDir(ProjectName) / DirectoryName / VersePackageName + TEXT(".digest.verse");
	}
}

FString FVersePackagePaths::GetDefaultVerseAssetManifestFilePath(const TCHAR* ProjectName, const FString& PluginName)
{
	return GetDefaultVerseProjectSavedDir(ProjectName) / TEXT("Assets") / PluginName / PluginName + TEXT(".assets.verse");
}

FString FVersePackagePaths::GetDefaultVerseProjectFilePath(const TCHAR* ProjectName)
{
	return GetDefaultVerseProjectSavedDir(ProjectName) / TEXT("vproject") / ProjectName + TEXT(".vproject");
}

FString FVersePackagePaths::GetDefaultVSCodeWorkspaceFilePath(const TCHAR* ProjectName)
{
	// We create the .code-workspace in our plugin folder if possible to avoid issues when users have multiple copies of a project locally.
	// The problem was it is possible to have .uefnproject's with the same name but at different locations, and these were pointing
	// to the same location for their .code-workspace causing VSCode to have session-caching issues as it thought the workspace was the same for all.
	if (const TSharedPtr<IPlugin> ProjectPlugin = IPluginManager::Get().FindPlugin(ProjectName))
	{
		const FString VSCodeWorkspaceName = FString(ProjectName) + TEXT(".code-workspace");
		return FPaths::Combine(ProjectPlugin->GetBaseDir(), VSCodeWorkspaceName);
	}

	// If this is the default UE project, use existing UBT-generated workspace file if it exists
	if (FCString::Strcmp(ProjectName, FApp::GetProjectName()) == 0)
	{
		const FString UbtVSCodeWorkspaceFilePath = FPaths::GetProjectFilePath().Replace(TEXT(".uproject"), TEXT("-Verse.code-workspace"));
		if (FPaths::FileExists(UbtVSCodeWorkspaceFilePath))
		{
			return UbtVSCodeWorkspaceFilePath;
		}
	}

	return GetDefaultVerseProjectSavedDir(ProjectName) + TEXT(".code-workspace");
}
