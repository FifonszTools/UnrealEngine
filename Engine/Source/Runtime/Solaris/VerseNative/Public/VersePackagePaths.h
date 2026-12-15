// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"

#define UE_API VERSENATIVE_API

/**
 * Package paths
 */
class FVersePackagePaths
{
public:

	// Analogous to `IPlugin:GetBaseDir` for cached module version content.
	static UE_API FString GetVersionsDir(const FString& BaseDir);

	// Analogous to `IPlugin:GetBaseDir` for published content
	static UE_API FString GetPublishedDir(const FString& BaseDir);

	// Analogous to `IPlugin::GetContentDir` for published content
	static UE_API FString GetPublishedContentDir(const FString& BaseDir);

	// Analogous to `IPlugin::GetContentDir` for published assets
	static UE_API FString GetPublishedAssetsDir(const FString& BaseDir);

	static UE_API FString GetDefaultVerseProjectSavedDir(const TCHAR* ProjectName);
	static UE_API FString GetDefaultVerseSnapshotSavedDir(const TCHAR* ProjectName);
	static UE_API FString GetDefaultVerseDigestsDir(const TCHAR* ProjectName);
	static UE_API FString GetDefaultBuiltInVerseDigestsDir(const TCHAR* ProjectName);
	static UE_API FString GetDefaultPrivateVerseDigestsDir(const TCHAR* ProjectName);
	static UE_API FString GetDefaultVerseDigestFilePath(const TOptional<FString> AmalgamatedPath, const TCHAR* ProjectName, const FString& VersePackageName);
	
	static UE_API FString GetDefaultVerseAssetManifestFilePath(const TCHAR* ProjectName, const FString& PluginName);
	static UE_API FString GetDefaultVerseProjectFilePath(const TCHAR* ProjectName);
	static UE_API FString GetDefaultVSCodeWorkspaceFilePath(const TCHAR* ProjectName);

	static constexpr TCHAR const* const VersionsSubPath = TEXT("sys/versions");
	static constexpr TCHAR const* const PublishedSubPath = TEXT("sys/published");
	static constexpr TCHAR const* const PublishedContentSubPath = TEXT("sys/published/Content");
	static constexpr TCHAR const* const PublishedAssetsSubPath = TEXT("sys/published/Assets");
};

#undef UE_API
