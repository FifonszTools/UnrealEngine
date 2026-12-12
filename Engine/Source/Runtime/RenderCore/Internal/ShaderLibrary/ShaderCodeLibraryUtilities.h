// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	ShaderCodeLibraryUtilities.h: Shared utility functions for the shader code library
=============================================================================*/

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Serialization/Archive.h"
#include "ShaderLibrary/ShaderCodeArchiveInternal.h"
#include "UObject/NameTypes.h"

#define UE_API RENDERCORE_API

namespace UE::Cook { class ICookArtifactView; }

namespace UE::ShaderLibrary::Private
{
	// Compile time switch to enable the new feature of pruning stale shader data from incremental cooks.
	// Remove this switch once the feature is stable enough not to need an off switch.
	constexpr bool bIncrementalCookPruningEnabled = true;

	// Shader library constants:
	extern UE_API const uint32 GShaderCodeArchiveVersion;

	extern UE_API const FString ShaderExtension;
	extern UE_API const FString CookCacheShaderExtension;
	extern const FString ShaderAssetInfoExtension;
	extern const FString ShaderTypeInfoExtension;
	extern UE_API const FString StableExtension;
	extern const FString PipelineExtension;

	extern UE_API const FString ShaderCodePatternStr;
	extern UE_API const FString ShaderArchivePatternStr;
	extern UE_API const FString StableInfoPatternStr;
	extern UE_API const FString ShaderFileForChunkPatternStr;

	// Shader library CVars:
	extern UE_API int32 GProduceExtendedStats;
	extern int32 GShaderCodeLibrarySeparateLoadingCache;
	extern int32 GPreloadShaderMaps;
	extern bool GShaderMapResourceRef;
	extern bool GUploadShaderDebugArtifacts;

	// Shader library intermediates:
#if WITH_EDITOR
	extern UE::Cook::ICookArtifactView* CookArtifactReader;
#endif // WITH_EDITOR

	// Shader library utility functions:
	UE_API FString GetShaderCodeIntermediatePath();
	UE_API FString GetCodeArchiveFilename(const FString& BaseDir, const FString& LibraryName, FName Platform, ShaderCodeArchive::ESaveToDiskTarget Target);
	UE_API FString GetStableInfoArchiveFilename(const FString& BaseDir, const FString& LibraryName, FName Platform);
	UE_API FString GetShaderCodeFilename(const FString& BaseDir, const FString& LibraryName, FName Platform, ShaderCodeArchive::ESaveToDiskTarget Target);
	UE_API FString GetShaderAssetInfoFilename(const FString& BaseDir, const FString& LibraryName, FName Platform, ShaderCodeArchive::ESaveToDiskTarget Target);
	UE_API FString GetShaderTypeInfoFilename(const FString& BaseDir, const FString& LibraryName, FName Platform, ShaderCodeArchive::ESaveToDiskTarget Target);
	UE_API FString GetShaderDebugFolder(const FString& BaseDir, const FString& LibraryName, FName Platform);

	/** Helper function shared between the cooker and runtime */
	UE_API FString GetShaderLibraryNameForChunk(FString const& BaseName, int32 ChunkId);

	UE_API FArchive* CreateShaderFileReader(const TCHAR* Filename);
	UE_API void ShaderFindFiles(TArray<FString>& FoundFiles, const TCHAR* Directory, const TCHAR* FileExtension);
	void ShaderFindFiles(TArray<FString>& Result, const TCHAR* Filename, bool Files, bool Directories);
	UE_API bool ShaderDeleteFile(const TCHAR* Filename, bool bRequireExists = false, bool bEvenReadOnly = false, bool bQuiet = false);
	UE_API bool ShaderDeleteDirectory(const TCHAR* Directory, bool bRequireExists = false, bool bTree = false);

	bool IsRunningWithPakFile();
	bool IsRunningWithIoStore();
	bool IsRunningWithZenStore();
	bool ShouldLookForLooseCookedChunks();

} // UE::ShaderLibrary::Private

#undef UE_API
