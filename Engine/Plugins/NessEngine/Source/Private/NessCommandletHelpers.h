// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"

class FSandboxPlatformFile;
class UObject;
struct FAssetData;

// Package selection and sandbox helpers shared by the Ness commandlets

namespace Ness::UE::CommandletHelper
{

void FlushAsyncOperations(const TCHAR* Context);

/** Calls Visitor with each non-empty entry of a comma separated list */
void ForEachListEntry(FStringView List, TFunctionRef<void(FStringView)> Visitor);

/** The assets of the asset registry, all of them or only the maps, optionally restricted to mount paths like "/Game/" */
TArray<FAssetData> GatherAssets(bool bMapsOnly, TConstArrayView<FString> MountPathsFilter);

/** The mount paths -dlcname=<plugin> restricts the assets to, the plugin and the published module plugins it depends on */
TArray<FString> ParseMountPathsFilter(FStringView Params);

/** The packages -skipassets=<package>,<package> excludes */
TArray<FName> ParseSkipAssets(FStringView Params);

/**
 * Loads what -assets= selects: -assets=all, -assets=maps (both restricted by -dlcname=), -assets=file:<path> with one object or
 * package path per line, or -assets=<path>,<path>. Returns the loaded objects, empty for all and maps without -dlcname=, which
 * stands for every loaded package.
 */
TArray<UObject*> LoadObjects(FStringView Params);

void InitWorlds();

/** Mounts a sandbox folder over the platform file for the lifetime of the scope */
struct FScopedSandboxFile
{
	explicit FScopedSandboxFile(const FString& SandboxDir);
	~FScopedSandboxFile();

	TUniquePtr<FSandboxPlatformFile> Sandbox;
	bool bInserted = false;
};

} // namespace Ness::UE::CommandletHelper
