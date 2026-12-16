// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Hash/ShaderHash.h"
#include "IO/IoHash.h"
#include "Memory/CompositeBuffer.h"
#include "RHIDefinitions.h"
#include "ShaderLibrary/ShaderLibraryMetadata.h"
#include "ShaderMapAssetAssociation.h"
#include "UObject/NameTypes.h"

#define UE_API RENDERCOOKER_API

class FShaderCodeResource;
class ITargetPlatform;
struct FArchiveCookContext;
namespace UE::Cook { class ICookArtifactView; enum class EPackagingSystem; enum class EPackageReferenceType : uint8; }

/** How one shader map uses one of its shaders. */
struct FShaderLibraryShaderUse
{
	EShaderPipelineUsageFlags PipelineUsage = EShaderPipelineUsageFlags::None;
	/** Shader type hashes, sorted and without duplicates. */
	TArray<uint64> Types;
	/** A property of the stored form of the shader: two uses of one stored form differ only when one does not know it. */
	FShaderLibraryPlatformHash PlatformHash;
};

/** First authoritative save: map identity in both modes, resource descriptions only for code-file-free output. */
struct FShaderLibraryCapturedMap
{
	FString LibraryName;
	FName FormatName;
	FShaderHash ResourceHash;
	TArray<FShaderLibraryResourceDescriptor> Shaders;
	/** One per shader, in the order of Shaders. */
	TArray<FShaderLibraryShaderUse> Uses;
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

/**
 * Adds to InOutCombinedShaders what the shader maps of FormatName in Members say about their shaders. Members are
 * selected by format only: the caller passes the packages whose shaders are to be combined.
 */
UE_API void CombineShaderLibraryDescriptions(TConstArrayView<const FShaderLibraryCaptureOutput*> Members,
	FName FormatName, TMap<FShaderHash, FShaderLibraryCombinedShader>& InOutCombinedShaders);

/**
 * Builds the piece that holds the shader maps of FormatName in Members, each associated with the packages that
 * describe it. Members are selected by format only: the caller passes the packages of one library. The result depends
 * on the set of members and on CombinedShaders, not on the order of Members. Fails, leaving OutPiece unspecified, when
 * two members give one shader map different shaders or when a shader is missing from CombinedShaders.
 */
UE_API bool BuildShaderLibraryPiece(TConstArrayView<const FShaderLibraryCaptureOutput*> Members, FName FormatName,
	const TMap<FShaderHash, FShaderLibraryCombinedShader>& CombinedShaders, FShaderLibraryMetadataState& OutPiece, FString& OutError);

/**
 * A package whose shader description is part of a library's cook state, and how the cook references the package.
 * The packages of one state have distinct names.
 */
struct FShaderLibraryDescribedPackage
{
	const FShaderLibraryCaptureOutput* Description = nullptr;
	UE::Cook::EPackageReferenceType ReferenceType = {};
};

/**
 * Builds the cook state of one format of a library from the shader descriptions of its packages: what chunk
 * generation and the save of the library select the Stages from. Replaces an earlier state of that format.
 * PublishedStages are the Stages of TargetPlatform's previous publication, by name, format and chunk.
 */
UE_API bool PopulateShaderLibraryFromDescriptions(const ITargetPlatform* TargetPlatform, const FString& LibraryName,
	FName FormatName, const FString& StableInfoDir, uint32 PublishedResourceHeaderSize,
	TConstArrayView<FShaderLibraryDescribedPackage> Packages, TArray<FShaderLibraryStageMetadata>&& PublishedStages, FString& OutError);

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

/**
 * Deletes the type and asset sidecar files of one Stage of a library: of chunk ChunkId, or with INDEX_NONE of a cook
 * without chunks. They are in ShaderCodeDir and in the ShaderLibrarySource directory beside MetaDataPath.
 * Returns false when a file that exists could not be deleted.
 */
UE_API bool TryDeleteShaderLibraryStageSidecars(const FString& LibraryName, int32 ChunkId, FName FormatName,
	const FString& ShaderCodeDir, const FString& MetaDataPath);

/**
 * Merges the metadata and Stages of TargetPlatform's previous publication into the cook state of a library that has
 * no packages to describe it. Returns false when the published input of a format is missing or does not fit the state.
 */
UE_API bool FinishPopulateShaderLibraryFromMetadata(const ITargetPlatform* TargetPlatform,
	const FString& LibraryName, const FString& StableInfoDir, TArray<FShaderLibraryPublishedInput>&& PublishedInputs);
UE_API bool TakePreparedShaderLibraryOutput(const FString& LibraryName, FName FormatName, FShaderLibraryPreparedOutput& Out);

/** Borrowed only for synchronous, quiescent end-cook publication; invalidated by library mutation. */
struct FShaderLibraryPublicationSource
{
	FString LibraryName;
	FName FormatName;
	uint32 ResourceHeaderSize = 0;
	const FShaderLibraryMetadataState* Reusable = nullptr;
	TConstArrayView<FShaderLibraryStageMetadata> StageViews;
	TConstArrayView<FShaderHash> CurrentGlobalMaps;
};

UE_API bool PrepareShaderLibraryPublicationSources(const ITargetPlatform* TargetPlatform,
	const FString& LibraryName, const FString& CodeDir, const FString& MetadataDir,
	UE::Cook::EPackagingSystem PackagingSystem, TArray<FString>& OutStableFiles,
	TArray<FShaderLibraryPublicationSource>& OutSources, FString& OutError);
/** The identity of everything in Source that a publication of the whole library is made from. */
UE_API FIoHash HashShaderLibraryPublicationMetadata(const FShaderLibraryPublicationSource& Source);
UE_API bool PrepareShaderLibraryPublication(const ITargetPlatform* TargetPlatform,
	const FString& LibraryName, FName FormatName, FShaderLibraryPreparedOutput& OutOutput, FString& OutError);
/** Every stored form of a shader that this cook holds for the library, by raw hash. False when the library is not open. */
UE_API bool GetShaderLibraryStoredResources(const FString& LibraryName, FName FormatName, TMap<FIoHash, FCompositeBuffer>& OutResources);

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
