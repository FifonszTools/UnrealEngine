// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ContainersFwd.h"
#include "Containers/UnrealString.h"
#include "IO/IoHash.h"
#include "Memory/MemoryFwd.h"
#include "Templates/UniquePtrFwd.h"

class FCbFieldView;
class FCbObject;
class IShaderLibraryInput;
struct FZenShaderLibraryOutput;
namespace UE { class FZenStoreHttpClient; }

/** Decode the identity and Stage views without constructing cooker-only reusable/consumed state. */
bool LoadZenShaderLibraryStageMetadata(FMemoryView RawBytes, FZenShaderLibraryOutput& OutOutput, FString& OutError);

/** A live library op that the shaders of the selected cook come from. */
struct FZenShaderLibraryOpSelection
{
	FString Key;
	FIoHash MetadataHash;
	bool bGlobal = false;
};

/**
 * Selects the library ops among the entries of an oplog without reading anything: Global, and the package libraries
 * that the index ops list. A package library that the index of its format does not list is left over from an earlier
 * publication and skipped. Fails, leaving OutOps empty, when the oplog does not hold one complete publication for
 * each format that has package libraries, or holds an op it does not understand.
 * CopyBuildToStagingDirectory.Automation.cs has the same rules.
 */
bool SelectZenShaderLibraryOps(FCbFieldView Entries, TArray<FZenShaderLibraryOpSelection>& OutOps, FString& OutError);

/**
 * Whether the cook published shader libraries to its oplog: it holds a library or index op that is not retired.
 * An index selects them too, so that a publication that did not finish is refused and not taken for a cook without them.
 */
bool SelectsZenShaderLibraryInputs(const FCbObject& LoadedOplog);

/** Reuse the owning inventory returned by an existing FCookedPackageStore load; never fetch it a second time. */
bool PrepareZenShaderLibraryInputs(FCbObject&& LoadedOplog,
	UE::FZenStoreHttpClient& Client, TMap<FString, TUniquePtr<IShaderLibraryInput>>& OutInputs, FString& OutError);
