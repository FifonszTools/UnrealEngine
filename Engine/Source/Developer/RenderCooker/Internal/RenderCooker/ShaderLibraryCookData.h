// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Hash/ShaderHash.h"
#include "IO/IoHash.h"
#include "Memory/CompositeBuffer.h"
#include "ShaderLibrary/ShaderLibraryMetadata.h"
#include "ShaderMapAssetAssociation.h"
#include "UObject/NameTypes.h"

#define UE_API RENDERCOOKER_API

class FShaderCodeResource;
class ITargetPlatform;
struct FArchiveCookContext;
namespace UE::Cook { class ICookArtifactView; enum class EPackagingSystem; }

/** First authoritative save: map identity in both modes, resource descriptions only for code-file-free output. */
struct FShaderLibraryCapturedMap
{
	FString LibraryName;
	FName FormatName;
	FShaderHash ResourceHash;
	TArray<FShaderLibraryResourceDescriptor> Shaders;
};

struct FShaderLibraryCaptureOutput
{
	FName PackageName;
	TArray<FShaderLibraryCapturedMap> Maps;
};

/** Exact published reusable state for one format; Stage views are retained, not merged as incremental input. */
struct FShaderLibraryPublishedInput
{
	FName FormatName;
	uint32 ResourceHeaderSize = 0;
	FShaderLibraryMetadataState Reusable;
	TArray<FShaderLibraryStageMetadata> StageViews;
};

/** One completed cook output, without a whole-library shader-body buffer. */
struct FShaderLibraryPreparedOutput
{
	FString LibraryName;
	FName FormatName;
	uint32 ResourceHeaderSize = 0;
	FShaderLibraryMetadataState Reusable;
	TArray<FShaderLibraryStageMetadata> StageViews;
	/** Chunk-generation sizing handoff; final publication uses StageViews instead. */
	int32 GeneratedChunkId = INDEX_NONE;
	int64 GeneratedChunkBytes = 0;
	TArray<FShaderHash> CurrentGlobalMaps;
	TMap<FIoHash, FCompositeBuffer> ReadyResources;
};

UE_API bool FinishPopulateShaderLibraryFromMetadata(const ITargetPlatform* TargetPlatform,
	const FString& LibraryName, const FString& StableInfoDir, bool bInitializeReferenceTracking,
	TArray<FShaderLibraryPublishedInput>&& PublishedInputs);
UE_API bool TakePreparedShaderLibraryOutput(const FString& LibraryName, FName FormatName, FShaderLibraryPreparedOutput& Out);

/** Borrowed only for synchronous, quiescent end-cook publication; invalidated by library mutation. */
struct FShaderLibraryPublicationSource
{
	FString LibraryName;
	FName FormatName;
	uint32 ResourceHeaderSize = 0;
	FIoHash MetadataInputHash;
	const FShaderLibraryMetadataState* Reusable = nullptr;
	TConstArrayView<FShaderLibraryStageMetadata> StageViews;
	TConstArrayView<FShaderHash> CurrentGlobalMaps;
};

UE_API bool PrepareShaderLibraryPublicationSources(const ITargetPlatform* TargetPlatform,
	const FString& LibraryName, const FString& CodeDir, const FString& MetadataDir,
	UE::Cook::EPackagingSystem PackagingSystem, TArray<FString>& OutStableFiles,
	TArray<FShaderLibraryPublicationSource>& OutSources, FString& OutError);
UE_API bool PrepareShaderLibraryPublication(const ITargetPlatform* TargetPlatform,
	const FString& LibraryName, FName FormatName, FShaderLibraryPreparedOutput& OutOutput, FString& OutError);

UE_API void InitShaderLibraryCookingWithoutCodeFiles(UE::Cook::ICookArtifactView* CookArtifactReader);
void BeginShaderLibraryCapture(FArchiveCookContext* Context, FName PackageName, const ITargetPlatform* TargetPlatform, TConstArrayView<FName> ShaderFormats);
bool TakeShaderLibraryCapture(FArchiveCookContext* Context, FShaderLibraryCaptureOutput& Out);

namespace UE::ShaderLibrary::Private
{
	/**
	 * The resource as a shader library hashes and stores it: header and code, with the pipeline usage cleared in the header.
	 * Exported for RenderCooker's low-level tests, which link the module as a DLL.
	 */
	UE_API FCompositeBuffer MakeShaderLibraryResourceBuffer(const FShaderCodeResource& Resource);
}

#undef UE_API
