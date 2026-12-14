// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "IO/PackageId.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FIoChunkId;

namespace UE::IoStore
{

class IOnDemandPackageStoreBackend;
struct FOnDemandContainer;
using FSharedOnDemandContainer = TSharedPtr<FOnDemandContainer, ESPMode::ThreadSafe>;

/**
 * Named set of on-demand content that install requests skip while the filter is enabled, when the content is requested
 * directly or only reachable through soft references. Hard imports are always installed, and content in containers
 * mounted with the request's own MountId is never filtered.
 * Configured in the engine ini, e.g.
 *
 * [OnDemandInstall]
 * +ContentFilters=(Name=Cosmetics, EnabledByDefault=true, MountIds=("CosmeticsMountId"), TagSets=(), Packages=("/Game/Path/Package"))
 *
 * A package is matched if it is in a container mounted with any of the MountIds, is in any of the TagSets of
 * any container, or is one of the Packages. Install requests can enable or disable filters by name.
 */
struct FOnDemandContentFilter
{
	FName				Name;
	TArray<FString>		MountIds;
	TArray<FString>		TagSets;
	TSet<FPackageId>	PackageIds;
	bool				bEnabledByDefault = false;
};

using FSharedOnDemandContentFilters = TSharedPtr<const TArray<FOnDemandContentFilter>, ESPMode::ThreadSafe>;

namespace Config
{

/** Parses a single ContentFilters entry. Returns false and leaves OutFilter in an unspecified state on malformed input. */
bool TryParseContentFilter(FStringView Text, FOnDemandContentFilter& OutFilter);

/** Reads [OnDemandInstall] ContentFilters from the engine ini and applies the -Iad.EnableContentFilters / -Iad.DisableContentFilters overrides. */
TArray<FOnDemandContentFilter> ParseContentFilters(const TCHAR* CommandLine);

} // namespace UE::IoStore::Config

/**
 * Returns the filters to apply to a single request: filters enabled by default, plus Enabled, minus Disabled.
 * Names in Enabled or Disabled that don't match a configured filter are returned in OutUnknownNames.
 */
TArray<const FOnDemandContentFilter*> GetActiveContentFilters(
	TConstArrayView<FOnDemandContentFilter> Filters,
	TConstArrayView<FName> Enabled,
	TConstArrayView<FName> Disabled,
	TArray<FName>* OutUnknownNames = nullptr);

/**
 * The active content filters for a single request, resolved against the containers considered for installation.
 * Containers mounted with RequestMountId are exempt, so installing filtered content by its own MountId still works.
 * With a PackageStore, FindFilter(FPackageId) must be called in a package store read scope.
 */
class FOnDemandContentFilterSet
{
public:
	FOnDemandContentFilterSet() = default;
	FOnDemandContentFilterSet(
		FSharedOnDemandContentFilters InFilters,
		TArray<const FOnDemandContentFilter*>&& InActiveFilters,
		const TSet<FSharedOnDemandContainer>& Containers,
		FStringView InRequestMountId,
		TSharedPtr<const IOnDemandPackageStoreBackend> InPackageStore = nullptr);

	bool IsEmpty() const
	{
		return ActiveFilters.IsEmpty();
	}

	/** Returns the name of an active filter matching the package, or NAME_None if the package is not filtered. */
	FName FindFilter(FPackageId PackageId) const;

	/** Returns the name of an active filter matching all content of the mount, or NAME_None. Never matches the request's own MountId. */
	FName FindFilter(FStringView MountId) const;

	/** Comma separated names of the active filters, for logging. */
	FString GetActiveFilterNames() const;

private:
	struct FFilteredContainer
	{
		FSharedOnDemandContainer	Container;
		FName						FilterName;
	};

	/** Returns the filter that names the package, its tag set or its reference-only container, whether or not the package is exempt */
	FName FindFilterInTables(FPackageId PackageId) const;

	/** True if one of ExemptContainers holds the package */
	bool IsExemptPackage(FPackageId PackageId) const;

	/** Asks PackageStore if it has the container, else searches the container's chunk IDs */
	bool ContainsPackage(const FOnDemandContainer& Container, FPackageId PackageId, const FIoChunkId& PackageChunkId) const;

	/** Keeps ActiveFilters alive */
	FSharedOnDemandContentFilters			Filters;
	TArray<const FOnDemandContentFilter*>	ActiveFilters;
	TArray<FFilteredContainer>				FilteredContainers;
	/** The containers mounted with RequestMountId */
	TArray<FSharedOnDemandContainer>		ExemptContainers;
	TMap<FPackageId, FName>					FilteredTagSetPackages;
	TMap<FPackageId, FName>					FilteredRefOnlyPackages;
	FString									RequestMountId;
	TSharedPtr<const IOnDemandPackageStoreBackend>	PackageStore;
};

} // namespace UE::IoStore
