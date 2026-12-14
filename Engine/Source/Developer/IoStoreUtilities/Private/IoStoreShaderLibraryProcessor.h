// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CookMetadata.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "IoStoreUtilitiesCore.h"
#include "RHIShaderPlatform.h"
#include "IO/IoChunkId.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/Guid.h"
#include "Hash/ShaderHash.h"
#include "ShaderMapAssetAssociation.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"

struct FShaderLibraryNameInfo;
struct FShaderRuntimeCanonicalTable;
class IShaderRuntimeMaterializer;
class IShaderMaterializerBuilderDXIL;
class IIoStoreWriter;
struct FIoStoreShaderCodeArchiveHeader;
#if WITH_EDITORONLY_DATA
class FEditorShaderCodeArchive;
#endif

namespace UE::IoStore::Private
{

struct FContainerTargetSpec;
struct FContainerTargetFile;
struct FCookedPackage;
struct FIoStoreArguments;
struct FShaderInfo;

// Carries association between shaders and packages from shader processing to size assignment.
struct FShaderAssociationInfo
{
	struct FShaderChunkInfo
	{
		enum EType
		{
			// This shader is referenced by one or more packages and can assign its size to
			// those packages
			Package,
			// This shader is needed by the baseline engine in some manner and is a flat
			// size cost.
			Global,
			// This shader isn't global or referenced by packages - theoretically shouldn't
			// exist.
			Orphan
		};

		EType Type;
		TArray<FName> ReferencedByPackages;
		uint32 CompressedSize = 0;
		UE::Cook::EPluginSizeTypes SizeType;

		// If we are shared across plugins, this is our pseudo plugin name. This is generated during size assignment.
		FString SharedPluginName;
	};

	struct FShaderChunkInfoKey
	{
		FName PakChunkName;
		FIoChunkId IoChunkId;

		friend uint32 GetTypeHash(const FShaderChunkInfoKey& Key)
		{
			return GetTypeHash(Key.IoChunkId);
		}
		friend bool operator == (const FShaderChunkInfoKey& LHS, const FShaderChunkInfoKey& RHS)
		{
			return LHS.PakChunkName == RHS.PakChunkName && LHS.IoChunkId == RHS.IoChunkId;
		}
	};

	TMap<FShaderChunkInfoKey, FShaderChunkInfo> ShaderChunkInfos;

	// The list of shaders referenced by each package. This can be used to look up in to ContainerShaderInfos.
	TMap<FName /* PackageName */, TArray<FShaderChunkInfoKey>> PackageShaderMap;

	// Adds a shader chunk info key to the PackageShaderMap for the specified package name.
	FORCEINLINE void AddPackageShaderInfoKey(const FName& PackageName, const FShaderChunkInfoKey& InfoKey)
	{
		TArray<FShaderAssociationInfo::FShaderChunkInfoKey>& PackageShaders = PackageShaderMap.FindOrAdd(PackageName);
		PackageShaders.Add(InfoKey);
	}
};

struct FSharedMaterializationContext
{
	IShaderRuntimeMaterializer* Materializer = nullptr;

	/** Build-time half of the materializer, writes what Materializer reads back */
	TUniquePtr<IShaderMaterializerBuilderDXIL> Builder;
	
	/** The canonical table used for dematerialization, may be frozen */
	FShaderRuntimeCanonicalTable* CanonicalTable = nullptr;
	
	/** The locally built canonical table */
	FShaderRuntimeCanonicalTable* LocalCanonicalTable = nullptr;
	
	/** If true, CanonicalTable is frozen */
	bool bUsingFrozenTable = false;

	/** Group dictionary in whole Oodle blocks */
	TArray<uint8> Dictionary;

	FShaderGroupIoChunk TableChunk;
};

// IAD-ness is flagged by the chunk assigner and carried on FContainerSourceSpec/FContainerTargetSpec::bIsIAD
// (see IsIADContainer). The remaining name-derived flags below should follow the same treatment: determine them
// when the source containers are built and transfer them to the target containers in
// `InitializeContainerTargetsAndPackages()`, rather than parsing the filename later.
// Same goes for `IsTargetFileGlobalShaderLibrary()`, which should be determined as soon as the source container is
// generated instead of parsing the filename later on to extract those flags.
struct FContainerChunkDependency
{
	int32 ChunkId = INDEX_NONE;
	bool bIsExternalContainer = false; // Is the container loaded externally? IAD (flagged) or "optional"/"ondemand".
	TSet<int32> ChunkDependencies;
};

struct FIoStoreShaderLibraryOutput
{
	TArray<FShaderInfo*> ShaderInfos;
	FShaderAssociationInfo AssocInfo;
};

class FSerializedShaderArchiveBuffer;

// Processor to load cooked shader libraries and package them into IoStore entries
class FIoStoreShaderLibraryProcessor
{
	// Shader map hash with its IoChunk Ids of all its shader groups
	struct FShaderGroupIoChunkMap
	{
		FShaderHash ShaderMapHash;
		TArray<FIoChunkId> ShaderGroupChunkIds;
	};

	struct FContainerShaderArchives
	{
		TArray<FSerializedShaderArchiveBuffer*> AssignedSerializedShaders;
	};

	// Final content of one converted shader library, written out by WriteShaderLibraryAssignment()
	struct FShaderLibraryAssignment
	{
		struct FShaderGroup
		{
			FIoChunkId ChunkId;
			TArray<int32> ShaderIndices; // Into ShaderHashes

			bool operator==(const FShaderGroup& Other) const
			{
				return ChunkId == Other.ChunkId && ShaderIndices == Other.ShaderIndices;
			}
		};

		FString LibraryName;
		FString FormatAndPlatformName;
		FName CodeContainerName; // Container holding the shader code; an IAD library's TOC later moves to an installed container
		FGuid EncryptionKeyGuid;
		bool bIsIAD = false;
		bool bIsOnDemand = false;
		bool bIsEncrypted = false;
		bool bIsGlobal = false;
		TArray<FShaderHash> ShaderMapHashes;
		TArray<FShaderHash> ShaderHashes;
		TArray<FShaderGroup> ShaderGroups;
	};

	// Input arguments
	FCookedPackageStore* PackageStore = nullptr;
	const TMap<FString, TUniquePtr<IShaderLibraryInput>>* ShaderLibraryInputs = nullptr;
	FOodleDataCompression::ECompressor ShaderOodleCompressor = FOodleDataCompression::ECompressor::NotSet;
	FOodleDataCompression::ECompressionLevel ShaderOodleLevel = FOodleDataCompression::ECompressionLevel::None;

	// Persitent data for entire shader library processing
	TMap<FIoChunkId, FShaderInfo*> ChunkIdToShaderInfoMap;
	TMap<FShaderHash, TArray<FIoChunkId>> ShaderMapToGroupChunkIds; // Maps from shader map hash to its set of shader group IoChunk Ids
	TMap<FContainerTargetSpec*, TSet<FShaderInfo*>> ContainerTargetToShaderLibrary;
	FShaderMapAssetAssociations ShaderMapAssetAssociations;
	TMap<const FContainerTargetSpec*, FContainerChunkDependency> ContainerTargetToChunkDependencies;

	// Intermediate data while processing a subset of target files
	TArray<FShaderGroupIoChunk> CodeIoChunks;
	TArray<FShaderGroupIoChunkMap> CodeIoChunkMaps; // Maps from shadermap index to shader group IoChunks

	/** Converted fallback twins to append once the conversion pass no longer holds target file pointers */
	TArray<FContainerTargetFile> PendingFallbackTargetFiles;

	// Shader library assignment output, only collected when bWriteLibraryAssignment is set
	bool bWriteLibraryAssignment = false;
	FString LibraryAssignmentDir;
	TArray<FShaderLibraryAssignment> ShaderLibraryAssignments;

#if WITH_EDITORONLY_DATA
	// Intermediate data for chunk re-assignment
	TMap<FString, TUniquePtr<FEditorShaderCodeArchive>> AllMonolithicShaderArchives; // Shader format to archive
	TMap<const FContainerTargetFile*, TUniquePtr<FSerializedShaderArchiveBuffer>> AllAssignedSerializedShaders;
	TMap<int32, FContainerShaderArchives> ChunkIdToContainerInfo; // Maps ChunkId to the container information with all their assigned shader archives

	// Resolved [ShaderCodeLibrary.PakChunkOverride] +FormatTargetContainer rules. Maps a shader Format-Platform
	// string (e.g. "PCD3D_SM5-PCD3D_SM5") to the container that should receive all shaders for that format.
	TMap<FString, FContainerTargetSpec*> FormatToOverrideContainer;

	// Union of every package across every container, used as the "include all" asset filter when assigning shaders
	// into a FormatTargetContainer override target. Empty when no format-target rules are active.
	TSet<FName> AllPackagesAcrossContainers;

	// Containers whose override assignment has been redirected; their packages reach the destination via
	// AdditionalAssignmentPackages and their TargetFiles take the non-override path.
	TSet<const FContainerTargetSpec*> ContainersRedirectedFromAssignment;

	// Packages pulled in from redirected containers, keyed by destination. Unioned into the destination's
	// PackagesInChunk during shader assignment.
	TMap<const FContainerTargetSpec*, TSet<FName>> AdditionalAssignmentPackages;

	// With IAD shader assignment allowed: shadermaps an on-demand container shares with resident containers outside its
	// dependency chain, or with other on-demand containers, are assigned to the lowest common ancestor of all of them
	// (the base for a split pair's children), so every sharer deduplicates against a container that is mounted
	// whenever one of them is in use. Keyed by destination.
	struct FIADSplitPromotion
	{
		TSet<FName> IADPackages;
		TSet<FShaderHash> ShaderMaps;
	};
	TMap<const FContainerTargetSpec*, FIADSplitPromotion> IADSplitPromotions;

	// Debug information (used with CVar `r.ShaderCodeLibrary.PakChunkOverride.DumpDebugInfo`)
	enum EChunkAssignmentType
	{
		ChunkAssignment_Old = (1 << 0),
		ChunkAssignment_New = (1 << 1),
	};
	struct FChunkAssignmentInfo
	{
		TArray<FName> OldPakChunks;
		TArray<FName> NewPakChunks;
	};
	struct FMonolithicArchiveDebugInfo
	{
		TMap<FShaderHash, FChunkAssignmentInfo> ShaderMaps;
	};
	TMap<FName, FMonolithicArchiveDebugInfo> ChunkAssignmentDebugInfo;

	// Canonicalized tables per platform
	TMap<EShaderPlatform, FSharedMaterializationContext> SharedCanonicalTables;
#endif

public:
	FIoStoreShaderLibraryProcessor();
	~FIoStoreShaderLibraryProcessor();

	void ProcessShaderLibraries(const FIoStoreArguments& Arguments, TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets, FIoStoreShaderLibraryOutput& Output, IIoStoreWriter* GlobalIoStoreWriter);

private:
	bool ProcessShaderLibraryFromTargetFile(const FIoStoreArguments& Arguments, FContainerTargetFile& TargetFile, FIoStoreShaderLibraryOutput& Output, const FString& ProjectDir);

	bool WantsFallbackArchive(const FShaderLibraryNameInfo& LibraryNameInfo) const;

	void ConvertFallbackShaderLibrary(FContainerTargetSpec* ContainerTarget, const FString& SourcePath, const FSerializedShaderArchiveBuffer& SerializedShaders, FIoStoreShaderLibraryOutput& Output, const FString& ProjectDir);

#if WITH_EDITORONLY_DATA
	// Reads [ShaderCodeLibrary.PakChunkOverride] +FormatTargetContainer entries from GEngineIni, resolves each
	// referenced container against ContainerTarget->Name, validates that the configured format is one the cook
	// actually produces, and populates FormatToOverrideContainer.
	void ResolveFormatTargetContainerOverrides(TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets, TArrayView<const FString> InFormatAndPlatformNames);

	// Routes containers' packages to a redirect destination, excluding them from override assignment.
	// Qualifies: IAD containers when IAD assignment is disabled, or non-numeric pakchunks with no
	// cook-emitted shader library. Skips FormatTargetContainer overrides.
	void BuildShaderAssignmentRedirects(TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets);

	// Fills IADSplitPromotions for every IAD container whose base resolves (redirect hint, else its own name without the
	// marker suffix), and makes the IAD container a dedup child of its base. Needs chunk dependencies and the preloaded asset associations.
	void BuildIADSplitPromotions(TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets);

	// Builds the chunk dependency information for the specified container target.
	void BuildContainerTargetChunkDependencies(const FContainerTargetSpec* ContainerTarget);

	// Preloads the *.ushaderbytecode for the specified target file for later chunk assignment.
	bool PreloadShaderArchive(const FContainerTargetFile& TargetFile);

	// Assigns preloaded shader archives to their respective target file (i.e. to their respective pakchunks).
	bool AssignShaderArchives(const FContainerTargetFile& TargetFile);

	void AddShaderMapsToPakChunkDebugInfo(const FContainerTargetFile& TargetFile, const FSerializedShaderArchiveBuffer& SerializedShaders,
		FName FormatAndPlatformName, int32 ChunkAssignmentType);

	// Logs statistics about how many shadermaps have been duplicated and deduplicated.
	void LogChunkOverrideStats(FName FormatAndPlatformName);

	// Logs per-destination shadermap counts absorbed by the shader-assignment redirect.
	void LogShaderRedirectStats() const;

	// Writes out a debug file with information about all the shaders that have been re-assigned
	// to a difference chunk (if r.ShaderCodeLibrary.PakChunkOverride is enabled).
	bool DumpChunkOverrideDebugInfo(FName FormatAndPlatformName, FArchive& Ar);
#endif // WITH_EDITORONLY_DATA
	
	void BuildSharedMaterializationCanonicalTables(class FContainerTargetFileIterator& TargetFileIterator, const FString& CookedDir, const FString& OutputDir);

	// Returns true if the target file should be skipped by the override pipeline (preload/normalize/drop/assign).
	// Global shader libraries and redirected containers always take the non-override path.
	bool IsTargetFileExcludedFromChunkReassignment(const FContainerTargetFile& TargetFile) const;

	// Loads the serialized shaders of the *.ushaderbytecode file of the specified target.
	bool LoadSerializedShaders(const FContainerTargetFile& TargetFile, FSerializedShaderArchiveBuffer& OutSerializedShaders, bool bIncludeTypeInfo = false, FShaderLibraryNameInfo* OutNameInfo = nullptr);

	// Records the shader maps and shaders of the converted library of the specified target. Takes the hashes out of the final header.
	void RecordShaderLibraryAssignment(const FContainerTargetFile& TargetFile, const FShaderLibraryNameInfo& LibraryNameInfo, FIoStoreShaderCodeArchiveHeader& IoStoreLibraryHeader);

	// Writes ShaderLibraryAssignment-<FormatAndPlatform>.json per shader format into LibraryAssignmentDir with the content of every converted library.
	void WriteShaderLibraryAssignment() const;

	// Converts the *.ushaderbytecode file of the specified target to an IoStore shader code library.
	bool ConvertToIoStoreShaderLibrary(FContainerTargetFile& TargetFile, const FSerializedShaderArchiveBuffer& SerializedShaders, const FString& ProjectDir, const FString* FallbackOfChunkName);

	// Flushes all generated shader code IoChunks to the output.
	void FlushCodeIoChunks(FContainerTargetSpec* ContainerTarget, FIoStoreShaderLibraryOutput& Output, FShaderInfo::EShaderType ShaderType, bool bLinkShaderMaps);

	void UpdatePackageStoreShaders(FCookedPackage* Package, const FName& ContainerTargetName);
	void AddAllReferencedShadersToContainerTarget(FContainerTargetSpec* ContainerTarget, FIoStoreShaderLibraryOutput& Output);

};

} // namespace UE::IoStore::Private
