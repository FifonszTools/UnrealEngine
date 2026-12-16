// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "RHIShaderPlatform.h"
#include "ShaderMapAssetAssociation.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"

#define UE_API RENDERCOOKER_API

class FCbFieldView;
class FCbWriter;
class FShaderMapResourceCode;
class ITargetPlatform;
struct FStableShaderKeyAndValue;
namespace UE::Cook { class ICookArtifactView; }
namespace UE::Cook::Artifact { struct FUpdateOplogPackagesContext; }

namespace UE::Cook
{

enum class EPackagingSystem
{
	IoStore,
	Loose,
};

} // namespace UE::Cook

/** Cook-side shader library: collects shader code and stable keys during a cook and writes the shader archives */
struct FShaderLibraryCooker
{
	// Initialize the library cooker. Exported for RenderCooker's low-level tests, which link the module as a DLL.
	static UE_API void InitForCooking(bool bNativeFormat, UE::Cook::ICookArtifactView* CookArtifactReader);
	// Shutdown the library cooker
	static UE_API void Shutdown();

	// Clean the cook directories
	static void CleanDirectories(TArray<FName> const& ShaderFormats);

	struct FShaderFormatDescriptor
	{
		FName ShaderFormat;
		bool bNeedsStableKeys;
		bool bNeedsDeterministicOrder;
	};

	/**
	 * Opens a named library for cooking and sets it as the default.
	 *
	 * This will place all added shaders & pipelines into the library file with this name.
	 * @param Name is a high level description of the library (usually a project name or "Global")
	 * @return true if successful
	 */
	static UE_API bool BeginCookingLibrary(FString const& Name);

	/**
	 * Close a named library.
	 *  For cooking, after this point any AddShaderCode/AddShaderPipeline calls will be invalid until OpenLibrary is called again.
	 */
	static UE_API void EndCookingLibrary(FString const& Name);

	/**
	 * Whether storing shaders in the shader library is enabled
	 */
	static UE_API bool IsShaderLibraryEnabled();

	// Specify the shader formats to cook and which ones needs stable keys. Provide an array of FShaderFormatDescriptors
	static UE_API void CookShaderFormats(TArray<FShaderFormatDescriptor> const& ShaderFormats);

	// At cook time, add shader code to collection
	static bool AddShaderCode(EShaderPlatform ShaderPlatform, const FShaderMapResourceCode* Code, const FShaderMapAssetPaths& AssociatedAssets);

	/** Called from a CookWorker to send all contents of the ShaderLibrary to the CookCoordinator */
	static void CopyToCompactBinaryAndClear(FCbWriter& Writer, bool& bOutHasData, bool& bOutRanOutOfRoom, int64 MaxShaderSize);

	/** Called On the CookCoordinator to receive ShaderLibrary contents from a CookWorker */
	static bool AppendFromCompactBinary(FCbFieldView Field);

	// We check this early in the callstack to avoid creating a bunch of FName and keys and things we will never save anyway.
	// Pass the shader platform to check or EShaderPlatform::SP_NumPlatforms to check if any of the registered types require
	// stable keys.
	static bool NeedsShaderStableKeys(EShaderPlatform ShaderPlatform);

	// At cook time, add the human readable key value information
	static void AddShaderStableKeyValue(EShaderPlatform ShaderPlatform, FStableShaderKeyAndValue& StableKeyValue);

	/** Finishes collection of data that should be in the named code library. This includes loading data from a previous iterative cook. Returns false if a previously cooked library could not be read. */
	static bool FinishPopulateShaderLibrary(const ITargetPlatform* TargetPlatform, FString const& Name, FString const& SandboxDestinationPath,
		FString const& SandboxMetadataPath, bool bInitializeReferenceTracking = false);

	/** Called by the cooker to report which assets are referenced in the current cook or in incrementalcook oplog. */
	static void UpdateOplogPackages(UE::Cook::Artifact::FUpdateOplogPackagesContext& Context);

	/**
	 * Called by the cooker to ask the library to prune the no-longer referenced shaders from its incremental cook library,
	 * called only after UpdateOplogPackages has been called on every platform.
	 */
	static void PruneShaderLibrary(const ITargetPlatform* TargetPlatform, const FString& Name);

	/**
	 * Given multiple Cooked Metadata directories will attempt to merge the ShaderByteCode and the ShaderStableInfo into the given OutputDir.
	 * It would be expected that the OutputDir is another MetaData directory but this can be any dir.
	 * Sub directories for ShaderLibrarySource and PipelineCaches will be automatically generated.
	 *
	 * @param CookedMetadataDirs - the cooked metadata directories to merge the shader archives from
	 * @param OutputDir - where to place the union of the shader archives
	 * @param OutWrittenFiles - full path to all the files written
	 */
	static bool MergeShaderCodeArchive(const TArray<FString>& CookedMetadataDirs, const FString& OutputDir, TArray<FString>& OutWrittenFiles);

	/**
	 * Saves collected shader code to a single file per shader platform
	 * When chunking is enabled, this call will not write the shader code, only the SCL.CSV file with the stable shader info.
	 *
	 * @param TargetPlatform target platform
	 * @param Name shader library name
	 * @param SandboxDestinationPath where to put the .ushaderbytecode file(s)
	 * @param SandboxMetadataPath path for the metadata (not a part of the build itself, but produced together with the build)
	 * @param PlatformSCLCSVPaths path for where to put the information about the shader hashes
	 * @param PackagingSystem Which packaging system is being used by the project's data build. This impacts
	 *        some internal format storage decisions for ShaderLibraries due to runtime performance requirements.
	 * @param OutErrorMessage used to return the details of the failure (if failed)
	 * @param bOutHasData Reports whether any files were written to PlatformSCLCSVPaths
	 * @return true if successful
	 */
	static UE_API bool SaveShaderLibraryWithoutChunking(const ITargetPlatform* TargetPlatform,
		FString const& Name, FString const& SandboxDestinationPath, FString const& SandboxMetadataPath,
		TArray<FString>& PlatformSCLCSVPaths, UE::Cook::EPackagingSystem PackagingSystem,
		FString& OutErrorMessage, bool& bOutHasData);

	/**
	 * Saves a single chunk of the collected shader code (per shader platform). Does not save SCL.CSV info.
	 * This code path is only called if we're chunking.
	 * FIXME: this function does not write build metadata
	 *
	 * @param ChunkId the chunk id
	 * @param InPackagesInChunk packages that belong to the chunk
	 * @param TargetPlatform target platform
	 * @param SandboxDestinationPath where to put the .ushaderbytecode file(s)
	 * @param SandboxMetadataPath path for the metadata (not a part of the build itself, but produced together with the build)
	 * @param PackagingSystem Which packaging system is being used by the project's data build. This impacts
	 *        some internal format storage decisions for ShaderLibraries due to runtime performance requirements.
	 * @param OutChunkFilenames array where the function will append the full paths of the written files
	 * @param bOutHasData Reports whether any files were written to OutChunkFilenames
	 * @return true if successful
	 */
	static UE_API bool SaveShaderLibraryChunk(int32 ChunkId, const TSet<FName>& InPackagesInChunk,
		const ITargetPlatform* TargetPlatform, const FString& SandboxDestinationPath,
		const FString& SandboxMetadataPath, UE::Cook::EPackagingSystem PackagingSystem,
		TArray<FString>& OutChunkFilenames, bool& bOutHasData);

	/**
	 * Delete the chunk-specific shaderlibrary files that are still present on disk from a previous incremental cook.
	 * They will be rewritten by SaveShaderLibraryChunk calls.
	 */
	static UE_API void DeleteShaderLibraryChunks(const ITargetPlatform* TargetPlatform,
		const FString& SandboxDestinationPath, const FString& SandboxMetadataPath);

	static void DumpShaderTypeStats(const FString& DebugInfoPath, const FString& MetaDataPath,
		TFunctionRef<void(FName AssetName, bool& bImplemented, bool& bOutReferenced, bool& bOutRecooked)> GetCookStatus);

	// Create a smaller 'patch' library that only contains data from 'NewMetaDataDir' not contained in any of 'OldMetaDataDirs'
	static UE_API bool CreatePatchLibrary(TArray<FString> const& OldMetaDataDirs, FString const& NewMetaDataDir, FString const& OutDir, bool bNativeFormat, bool bNeedsDeterministicOrder);
};

#undef UE_API
