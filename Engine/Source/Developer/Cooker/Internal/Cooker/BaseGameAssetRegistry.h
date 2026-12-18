// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetRegistry/AssetRegistryState.h"
#include "Async/Mutex.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Cooker/CookTypes.h"
#include "HAL/Event.h"
#include "Misc/Optional.h"
#include "Templates/RefCounting.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"

namespace UE::Cook { class FCookDirector; }

namespace UE::Cook
{

/** Return the leaf filename of the AssetRegistry.bin file written by the cooker. */
const FString& GetAssetRegistryFilename();

class FBaseGameAssetRegistry : public FRefCountedObject
{
public:
	FBaseGameAssetRegistry() = default;
	~FBaseGameAssetRegistry() override;

	void SetFileName(FStringView InFileName);
	const FString& GetFileName() const;
	/**
	 * Indicates that this structure came from the pre-cook-main preload. That path has different validation
	 * and logging since it is in engine boot and we defer as much work as possible when constructing it.
	 */
	void SetPreloaded();

	/** If the state has not already been loaded, kick off the load. Call WaitStateAsync to wait on it. */
	void LoadStateAsync();
	/** Waits on LoadStateAsync to finish if it has been kicked off. */
	void WaitStateAsync();
	/** If the state has not already been loaded, load it. Waits for LoadStateAsync if that was already kicked. */
	void LoadStateSync();
	/**
	 * Returns the state if load has been requested and it succeeded. Waits for the Async load
	 * to complete if it was launched. Calling LoadStateSync() before calling GetState will ensure that
	 * load has been requested, and will only return null if the load failed.
	 */
	const FAssetRegistryState* GetState();
	/** Free memory from the loaded state. It can be loaded again afterwards. */
	void ClearState();

	/**
	 * Loads the state if necessary and reads the PackageNames out of it. Waits for LoadStateAsync
	 * if necessary. Sets a flag even if the load fails; calling multiple times is a noop; call ClearPackageDatas
	 * if you want to read again with different parameters.
	 * 
	 * @param bVerifyPackagesExist If true, tests whether each package recorded in the AssetRegistry exists in the
	 *        source depot, and if not, does not report it to GetPackageDatas() and logs a warning about it.
	 * @param bSkipUncookedPackages If true, packages that failed to cook (e.g. only had editoronly types) are
	 *        not reported in GetPackageDatas().
	 * @param RequestedPackages If null, all packages that pass the other filters are reported to GetPackageDatas().
	 *        If non-null, only packages present in RequestedPackages are reported. This is useful for better performance
	 *        when only a few packages need to be tested for existence.
	 */
	void LoadPackageDatas(FCookDirector& Cooker, bool bVerifyPackagesExist, bool bSkipUncookedPackages,
		const TSet<FName>* RequestedPackages);
	/** Clears the result of LoadPackageDatas; it can be called again to read them again. */
	void ClearPackageDatas();
	const TArray<FConstructPackageData>& GetPackageDatas() const;

	/**
	 * Whether the base-game cook cooked the package.  Loads the state if it is not loaded, and keeps it.  Returns unset
	 * if the state cannot be loaded.
	 */
	TOptional<bool> IsPackageCooked(FName PackageName);

	/** Returns the path of the CookMetadata file written by the base-game cook next to its AssetRegistry. */
	FString GetCookMetadataPath() const;
	/**
	 * Returns the names of the plugins that were enabled during the base-game cook, read from the CookMetadata
	 * file on first call. Returns null if the CookMetadata file does not exist or could not be read.
	 */
	const TSet<FString>* GetPluginsEnabledInBaseGameCook();

	/**
	 * Looks for the possible locations that could hold the DevelopmentAssetRegistry for the given platform;
	 * reports the filename and returns true if found. Sets OutAttemptedNames to all of the searched locations.
	 */
	static bool TryGetBaseGameAssetRegistryFilename(FCookDirector& Cooker,
		const FString& InPlatformName, FString& OutFileName, TArray<FString>& OutAttemptedNames);
	/**
	 * Returns the root path under which to look for DevelopmentAssetRegistry for the given Release version.
	 * Considers commandline arguments that override the release root location.
	 */
	static FString GetBasedOnReleaseVersionAssetRegistryPath(const FString& ReleaseVersion,
		const FString& PlatformName);
	/**
	 * Returns the root path under which to store the created DevelopmentAssetRegistry for the given Release
	 * version. Considers commandline arguments that override the release root location.
	 */
	static FString GetCreateReleaseVersionAssetRegistryPath(const FString& ReleaseVersion,
		const FString& PlatformName);
	/** Clear GPreloadedBaseGameAssetRegistry if set. */
	static void ClearGlobalPreloads();

private:
	void DestroyEvent();
	void ClearStateInnerNoWait();
	void LoadStateSyncInnerNoWait();
	const FAssetRegistryState* GetStateInnerNoWait();
	/**
	 * Returns the root path under which to find or store DevelopmentAssetRegistry for the given Release
	 * version, with optional override location from commandline.
	 */
	static FString GetReleaseVersionAssetRegistryPath(const FString& ReleaseVersion, const FString& PlatformName,
		const FString& RootOverride);

private:
	FString FileName;
	TArray<FConstructPackageData> PackageDatas;
	TSet<FString> PluginsEnabledInBaseGameCook;
	bool bPackageDatasLoadAttempted = false;
	bool bPluginsEnabledInBaseGameCookLoadAttempted = false;
	bool bPluginsEnabledInBaseGameCookValid = false;
	bool bPreloaded = false;
	bool bPreloadReviewed = false;

	/**
	 * Synchronizes access between cooker's scheduler thread and LoadStateAsync task. Public interface must be
	 * accessed only from cooker's scheduler thread.
	 */
	UE::FMutex Lock;
	FEvent* LoadEvent = nullptr;

	// Lock-protected data
	TUniquePtr<FAssetRegistryState> State;
	bool bLoadStarted = false;
	bool bLoadFailed = false;
};

} // namespace UE::Cook
