// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "IO/IoHash.h"
#include "Memory/CompositeBuffer.h"
#include "ShaderCodeArchive.h"
#include "ShaderLibrary/ShaderLibraryMetadata.h"
#include "Serialization/CompactBinary.h"

class FCbPackage;

// Bump when publication input encoding or the output recipe changes.
inline constexpr uint32 ZenShaderLibraryInputRecipe = 4;

/**
 * The op that lists, for one shader format, the package libraries that the shaders of a project or of a DLC are
 * published as. An oplog can hold one of the project and one of each DLC: a reader takes the libraries of all of them.
 */
inline constexpr FUtf8StringView ZenShaderLibraryIndexOpType = UTF8TEXTVIEW("ShaderLibraryIndex");
/** Bump when the index op changes, or how a project's shaders are divided into library ops. ShaderLibraryOplogEntry.cs has the same type and version. */
inline constexpr uint32 ZenShaderLibraryIndexOpVersion = 4;

struct FZenShaderLibraryOutput
{
	FIoHash InputHash;
	FString LibraryName;
	FName FormatName;
	/**
	 * The cooked content directory of the library's owner, relative to the cooked platform directory: of the plugin
	 * for a package library <base>/<plugin>, else of the project or of the DLC that is cooked. Forward slashes, no
	 * trailing slash, not empty. The cook writes no file by these names: they are where a tool that writes an oplog
	 * out as files puts each chunk, beside the packages of its owner:
	 *   <dir>/ShaderArchive-<name>-<format>.ushaderheader              the header of a library
	 *   <dir>/ShaderArchive-<name>-<format>/<chunk id>.ushaderresource a shader of a library
	 *   <dir>/ShaderLibraryIndex-<format>.ushaderindex                 the chunk of the index op
	 * <name> is the plugin of <base>/<plugin>, the base of <base>/, else the library's name. The directory of the
	 * index op is that of the project or the DLC.
	 */
	FString ChunkDirectory;
	uint32 ResourceHeaderSize = 0;
	FShaderLibraryMetadataState Reusable;
	TArray<FShaderLibraryStageMetadata> StageViews;
	TArray<FShaderHash> RequiredRuntimeMaps;
	/**
	 * Raw hashes of stored shaders that the op keeps besides the selected ones: the stored forms that the descriptions
	 * of the members name. Another cook can select any of them without the package that stored it being saved again.
	 */
	TSet<FIoHash> RetainedResources;
	/** The description each member package committed. Published as the op's records attachment, not in the metadata. */
	TMap<FName, FIoHash> ConsumedPackageRecords;
	/** Ready complete original resources, keyed by raw hash; retained existing resources need no body. */
	TMap<FIoHash, FCompositeBuffer> ReadyResources;
};

/** Build one canonical live op, including ZLH5 and all direct retaining resource references. */
IOSTOREUTILITIES_API bool BuildZenShaderLibraryOp(const FZenShaderLibraryOutput& Output,
	const FCbObject* PublishedOp, FCbPackage& OutOp, bool& bOutUnchanged, FString& OutError);
/** Loads everything but the package records. */
IOSTOREUTILITIES_API bool LoadZenShaderLibraryMetadata(FMemoryView RawBytes,
	FZenShaderLibraryOutput& OutOutput, FString& OutError);
/** Loads the records attachment of a library op. */
IOSTOREUTILITIES_API bool LoadZenShaderLibraryRecords(FMemoryView RawBytes, TMap<FName, FIoHash>& OutRecords, FString& OutError);
IOSTOREUTILITIES_API FString MakeZenShaderLibraryOpKey(const FString& LibraryName, FName FormatName);

