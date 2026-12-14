// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GlobalShaderCache.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "GlobalShader.h"
#include "GlobalShaderMapCompiling.h"
#include "HAL/FileManager.h"
#include "Misc/App.h"
#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/PreLoadFile.h"
#include "RHI.h"
#include "Serialization/LargeMemoryReader.h"
#include "Serialization/MemoryReader.h"
#include "ShaderCore.h"

static FPreLoadFile GGlobalShaderPreLoadFile(*(FString("../../../Engine") / TEXT("GlobalShaderCache-SP_") + FPlatformProperties::IniPlatformName() + TEXT(".bin")));

static FString GGlobalShaderCacheOverrideDirectory;

static FString GetGlobalShaderCacheOverrideFilename(EShaderPlatform Platform)
{
	FString DirectoryPrefix = FPaths::EngineDir() / TEXT("OverrideGlobalShaderCache-");

	if (!GGlobalShaderCacheOverrideDirectory.IsEmpty())
	{
		DirectoryPrefix = GGlobalShaderCacheOverrideDirectory / TEXT("GlobalShaderCache-");
	}

	return DirectoryPrefix + FDataDrivenShaderPlatformInfo::GetName(Platform).ToString() + TEXT(".bin");
}

// Reads the cooked global shader cache of Platform and passes it to Use. False if there is none.
static bool ReadCookedGlobalShaderMap(EShaderPlatform Platform, TFunctionRef<void(FArchive&)> Use)
{
	bool bLoadedFromCacheFile = false;

	// Load from the override global shaders first, this allows us to hot reload in cooked / pak builds
	TArray<uint8> GlobalShaderData;
	const bool bAllowOverrideGlobalShaders = !WITH_EDITOR && !UE_BUILD_SHIPPING;
	if (bAllowOverrideGlobalShaders)
	{
		FString OverrideGlobalShaderCacheFilename = GetGlobalShaderCacheOverrideFilename(Platform);
		FPaths::MakeStandardFilename(OverrideGlobalShaderCacheFilename);

		bool bFileExist = IFileManager::Get().FileExists(*OverrideGlobalShaderCacheFilename);

		if (!bFileExist)
		{
			UE_LOGF(LogShaders, Display, "%ls doesn't exists", *OverrideGlobalShaderCacheFilename);
		}
		else
		{
			bLoadedFromCacheFile = FFileHelper::LoadFileToArray(GlobalShaderData, *OverrideGlobalShaderCacheFilename, FILEREAD_Silent);

			if (bLoadedFromCacheFile)
			{
				UE_LOGF(LogShaders, Display, "%ls has been loaded successfully", *OverrideGlobalShaderCacheFilename);
			}
			else
			{
				UE_LOGF(LogShaders, Error, "%ls failed to load", *OverrideGlobalShaderCacheFilename);
			}
		}
	}

	// is the data already loaded?
	int64 PreloadedSize = 0;
	void* PreloadedData = nullptr;
	if (!bLoadedFromCacheFile)
	{
		PreloadedData = GGlobalShaderPreLoadFile.TakeOwnershipOfLoadedData(&PreloadedSize);
	}

	if (PreloadedData != nullptr)
	{
		FLargeMemoryReader MemoryReader((uint8*)PreloadedData, PreloadedSize, ELargeMemoryReaderFlags::TakeOwnership);
		Use(MemoryReader);
		bLoadedFromCacheFile = true;
	}
	else
	{
		FString GlobalShaderCacheFilename = FPaths::GetRelativePathToRoot() / GetGlobalShaderCacheFilename(Platform);
		FPaths::MakeStandardFilename(GlobalShaderCacheFilename);
		if (!bLoadedFromCacheFile)
		{
			bLoadedFromCacheFile = FFileHelper::LoadFileToArray(GlobalShaderData, *GlobalShaderCacheFilename, FILEREAD_Silent);
		}

		if (bLoadedFromCacheFile)
		{
			FMemoryReader MemoryReader(GlobalShaderData);
			Use(MemoryReader);
		}
	}

	return bLoadedFromCacheFile;
}

bool TryLoadCookedGlobalShaderMap(EShaderPlatform Platform)
{
	return ReadCookedGlobalShaderMap(Platform, [Platform](FArchive& Ar) { GGlobalShaderMap[Platform]->LoadFromGlobalArchive(Ar); });
}

namespace UE::EngineRuntime
{
	void LoadGlobalShaderMap(EShaderPlatform Platform, bool bRefreshShaderMap)
	{
		// The file is read only for a platform that still has no map: not one that keeps its map, or that ODSC filled
		if (!BeginLoadGlobalShaderMap(Platform, bRefreshShaderMap))
		{
			return;
		}
		// Only a process that renders loads cooked shaders: CompileGlobalShaderMap compiles the others' (commandlets, the
		// cooker)
		const bool bLoadedFromCacheFile = !FPlatformProperties::IsServerOnly() && FApp::CanEverRender()
			&& ReadCookedGlobalShaderMap(Platform, [Platform](FArchive& Ar) { LoadGlobalShaderMapFromArchive(Platform, Ar); });
		if (!bLoadedFromCacheFile)
		{
			CompileGlobalShaderMap(Platform, nullptr, /*bRefreshShaderMap*/ false);
		}
	}

	void LoadGlobalShaderMap(ERHIFeatureLevel::Type FeatureLevel, bool bRefreshShaderMap)
	{
		LoadGlobalShaderMap(GShaderPlatformForFeatureLevel[FeatureLevel], bRefreshShaderMap);
	}
}

static void SetGlobalShaderCacheOverrideDirectory(const TArray<FString>& Args)
{
	if (Args.Num() == 0)
	{
		UE_LOGF(LogShaders, Error, "Failed to set GGlobalShaderCacheOverrideDirectory without any arguments");
		return;
	}

	GGlobalShaderCacheOverrideDirectory = Args[0];
	UE_LOGF(LogShaders, Log, "GGlobalShaderCacheOverrideDirectory = %ls", *GGlobalShaderCacheOverrideDirectory);
}

static FAutoConsoleCommand CCmdSetGlobalShaderCacheOverrideDirectory = FAutoConsoleCommand(
	TEXT("SetGlobalShaderCacheOverrideDirectory"),
	TEXT("Set the directory to read the override global shader map file from."),
	FConsoleCommandWithArgsDelegate::CreateStatic(SetGlobalShaderCacheOverrideDirectory));
