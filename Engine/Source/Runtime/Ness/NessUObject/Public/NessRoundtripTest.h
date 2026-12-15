// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Misc/EnumClassFlags.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#define UE_API NESSUOBJECT_API

class FStructProperty;
class UObject;
class UPackage;
class UStruct;
struct FSavePackageArgs;

namespace Ness::UE
{

struct FDiffObjectContext;

enum class ERoundtrip : uint8
{
	None 		= 0,
	TPS 		= 1 << 0,
	UPS 		= 1 << 1,
};
ENUM_CLASS_FLAGS(ERoundtrip);

enum class EPrint : uint8
{
	None 		= 0,
	Stringify	= 1 << 0,
	Yaml		= 1 << 1,
	Json		= 1 << 2,
};
ENUM_CLASS_FLAGS(EPrint);

enum class ESandboxMode : uint8
{
	Wipe,	// Clear the sandbox and save every package afresh
	Resave,	// Keep the sandbox but save every package again, overwriting what a previous run left
	Reuse,	// Keep whatever a previous run left on disk and only save the packages missing from it
	Bypass,	// Save nothing and skip mounting the sandbox, diffing loads of the original package files
};

using FDiffStructFunction = TFunction<bool(const void*, const void*, const FStructProperty*, struct FDiffObjectContext&)>;

struct FLinkerDiffSettings
{
	// Structs for which to bypass the native identical function
	TSet<FName> BypassNativeIdenticalStructs;
	// Structs for which to ignore any diffs
	TSet<FName> IgnoreStructs;
	// Struct specific properties for which to ignore any diffs
	TSet<TPair<FName, FName>> IgnorePropertiesForStructs;
	// Base class properties for which to ignore any diffs (more expensive to check)
	TMap<FName, FName> IgnorePropertiesForBases;
	// Extra diff functions for custom bound types
	TMap<UScriptStruct*, FDiffStructFunction> DiffFunctions;
};

using FDropPackagesFunc = void (*)(TArray<UPackage*>&&, int32);

UE_API TArray<UPackage*> GatherLoadedPackages(TConstArrayView<UObject*> Objects, TConstArrayView<FName> SkipPackages);
UE_API int32 ResavePackages(TConstArrayView<UObject*> Objects, TConstArrayView<FName> SkipPackages, EPrint PrintFlags);
UE_API int32 RoundtripViaPlainBatch(TConstArrayView<UObject*> Objects, TConstArrayView<FName> SkipPackages, ERoundtrip RoundtripFlags, EPrint PrintFlags);

UE_API bool DiffStructs(const void* A, const void* B, const UStruct* Struct, FDiffObjectContext& Ctx);

class FLinkerSandbox;
class FLinkerRoundtrip
{
public:
	UE_API explicit FLinkerRoundtrip(ESandboxMode SandboxMode);
	UE_API ~FLinkerRoundtrip();
	UE_API FString Save(
		TConstArrayView<UObject*> Objects,
		TConstArrayView<FName> SkipPackages,
		EPrint PrintFlags);
	UE_API int32 LoadAndDiff(const FLinkerDiffSettings& DiffSettings, FDropPackagesFunc DropPackagesFunc);

private:
	TUniquePtr<FLinkerSandbox> Impl;
};

UE_API bool SaveTestPackage(UPackage* Package, UObject* Asset, const FString& Filename, const FSavePackageArgs& SaveArgs);
UE_API UPackage* LoadTestPackage(UPackage* Package, const FString& Filename, ELoadFlags LoadFlags);

}

#undef UE_API
