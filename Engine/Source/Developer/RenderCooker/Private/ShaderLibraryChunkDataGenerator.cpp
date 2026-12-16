// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShaderLibraryChunkDataGenerator.h"

#include "Cooker/CookDirector.h"
#include "RenderCooker/ShaderLibraryCookData.h"
#include "RenderCooker/ShaderLibraryCooker.h"
#include "RenderCooker/ShaderLibraryCooking.h"
#include "CookOnTheSide/CookLog.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "Interfaces/ITargetPlatform.h"
#include "IPlatformFileSandboxWrapper.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "ShaderCodeLibrary.h"

class FName;

FShaderLibraryChunkDataGenerator::FShaderLibraryChunkDataGenerator(UE::Cook::FCookDirector& InCooker, const ITargetPlatform* TargetPlatform)
	: Cooker(InCooker)
{
	// Find out if this platform requires stable shader keys, by reading the platform setting file.
	bOptedOut = false;
	PlatformNameUsedForIni = TargetPlatform->IniPlatformName();

	bool bChunkShadersWhenCookingDLC = false;

	FConfigFile PlatformIniFile;
	FConfigCacheIni::LoadLocalIniFile(PlatformIniFile, TEXT("Engine"), true, *PlatformNameUsedForIni);
	PlatformIniFile.GetBool(TEXT("DevOptions.Shaders"), TEXT("bDoNotChunkShaderLib"), bOptedOut);
	PlatformIniFile.GetBool(TEXT("DevOptions.Shaders"), TEXT("bChunkShaderWhenCookingDLC"), bChunkShadersWhenCookingDLC);

	// Make sure that chunking DLC plugins is only allowed when -OverrideShaderLibraryName is set. As of Oct 2023 chunking DLC shader libraries is used as a part of bespoke build process
	// that splits a monolithic cook into a number of "fake" DLC cooks, but overrides the library name to match the game in the end. This flow is not intended to be supported for true DLC plugins
	// and as such shader code library is not atm prepared to look for chunked parts when trying to open a DLC plugin library
	if (bChunkShadersWhenCookingDLC)
	{
		FString OverrideShaderLibraryName;
		if (!FParse::Value(FCommandLine::Get(), TEXT("OverrideShaderLibraryName="), OverrideShaderLibraryName))
		{
			UE_LOGF(LogCook, Error, "bChunkShaderWhenCookingDLC is true, but -OverrideShaderLibraryName is not set. Chunk a real DLC plugin content isn't currently supported. bChunkShaderWhenCookingDLC is only usable in conjuction with -OverrideShaderLibraryName for a bespoke build process.");
		}
	}

	// Disable chunking for DLC - this causes problems as the main game can be optionally (for faster iteration) cooked with -fastcook. Fastcook disables chunking,
	// so the game has no idea about ChunkIDs and cannot find DLC's chunked libs. If DLC lib is monolithic, both monolithic and chunked games will try to open it.
	if (!bChunkShadersWhenCookingDLC && Cooker.IsCookingDLC())
	{
		bOptedOut = true;
	}
}

void FShaderLibraryChunkDataGenerator::BeginGenerateChunkDataFiles(FBeginGenerateContext& Context)
{
	AdditionalGeneratedBytes.Reset();
	const ITargetPlatform* TargetPlatform = Context.GetTargetPlatform();
	// The previous cook's Stages, whose chunk files are deleted below, are part of the library state.
	if (!UE::Cook::FShaderCooker::Get(Cooker).PrepareZenShaderLibraryState(TargetPlatform))
	{
		return; // The cook reported why there is no state.
	}
	FString ShaderCodeDir;
	FString MetaDataPath;
	UE::Cook::FShaderCooker::Get(Cooker).GetShaderLibraryPaths(TargetPlatform, ShaderCodeDir, MetaDataPath, true /* bUseProjectDirForDLC */);
	FShaderLibraryCooker::DeleteShaderLibraryChunks(TargetPlatform, ShaderCodeDir, MetaDataPath);
}

int64 FShaderLibraryChunkDataGenerator::GetAdditionalGeneratedBytes(int32 ChunkId,
	const ITargetPlatform* TargetPlatform) const
{
	return UE::Cook::FShaderCooker::Get(Cooker).IsZenShaderTarget(TargetPlatform) && PlatformNameUsedForIni == TargetPlatform->IniPlatformName()
		? AdditionalGeneratedBytes.FindRef(ChunkId) : 0;
}

void FShaderLibraryChunkDataGenerator::GenerateChunkDataFiles(const int32 InChunkId, const TSet<FName>& InPackagesInChunk,
	const ITargetPlatform* TargetPlatform, FSandboxPlatformFile* InSandboxFile, TArray<FString>& OutChunkFilenames)
{
	if (!bOptedOut && InPackagesInChunk.Num() > 0)
	{
		checkf(PlatformNameUsedForIni == TargetPlatform->IniPlatformName(),
			TEXT("Mismatch between platform names in shaderlib chunk generator. Ini settings might have been applied incorrectly."));

		// get the sandbox content directory here, to relieve shaderlib from including the wrapper
		FString ShaderCodeDir;
		FString MetaDataPath;
		UE::Cook::FShaderCooker::Get(Cooker).GetShaderLibraryPaths(TargetPlatform, ShaderCodeDir, MetaDataPath, true /* bUseProjectDirForDLC */);

		if (!UE::Cook::FShaderCooker::Get(Cooker).PrepareZenShaderLibraryState(TargetPlatform))
		{
			return; // The cook reported why there is no state to save chunks from.
		}
		bool bHasData;
		UE::Cook::EPackagingSystem PackagingSystem = Cooker.IsUsingIoStore() ? UE::Cook::EPackagingSystem::IoStore
			: UE::Cook::EPackagingSystem::Loose;
		const bool bSaved = FShaderLibraryCooker::SaveShaderLibraryChunk(InChunkId, InPackagesInChunk,
			TargetPlatform, ShaderCodeDir, MetaDataPath, PackagingSystem, OutChunkFilenames, bHasData);
		if (!bSaved)
		{
			UE_LOGF(LogCook, Error, "Cannot save shader library chunk %d for target %ls",
				InChunkId, *TargetPlatform->PlatformName());
			return;
		}
		if (UE::Cook::FShaderCooker::Get(Cooker).IsZenShaderTarget(TargetPlatform))
		{
			FString LibraryName = UE::Cook::FShaderCooker::Get(Cooker).GetProjectShaderLibraryName();
			TArray<FName> ShaderFormats;
			TargetPlatform->GetAllTargetedShaderFormats(ShaderFormats);
			int64& AdditionalBytes = AdditionalGeneratedBytes.FindOrAdd(InChunkId);
			AdditionalBytes = 0; // Repeated generation replaces this chunk's reservation.
			for (FName ShaderFormat : ShaderFormats)
			{
				const EShaderPlatform Platform = ShaderFormatToLegacyShaderPlatform(ShaderFormat);
				const FName FormatAndPlatform(FDataDrivenShaderPlatformInfo::GetShaderFormat(Platform).ToString()
					+ TEXT("-") + FDataDrivenShaderPlatformInfo::GetName(Platform).ToString());
				FShaderLibraryPreparedOutput Output;
				if (TakePreparedShaderLibraryOutput(LibraryName, FormatAndPlatform, Output))
				{
					if (Output.GeneratedChunkId == InChunkId)
					{
						AdditionalBytes += Output.GeneratedChunkBytes;
					}
				}
			}
		}
	}
}
	
