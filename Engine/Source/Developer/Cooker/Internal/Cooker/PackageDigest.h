// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetRegistry/AssetData.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/StringFwd.h"
#include "Containers/StringView.h"
#include "Containers/StripedMap.h"
#include "Containers/UnrealString.h"
#include "HAL/CriticalSection.h"
#include "Hash/Blake3.h"
#include "IO/IoHash.h"
#include "Logging/LogMacros.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "Serialization/CustomVersion.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"
#include "UObject/TopLevelAssetPath.h"

class FAssetPackageData;
class IAssetRegistry;
class UClass;
class UObject;
class UPackage;

namespace UE::Cook { class FCookDependency; }
namespace UE::Cook { struct FCookDependencyContext; }

#define UE_API COOKER_API

UE_API DECLARE_LOG_CATEGORY_EXTERN(LogEditorDomain, Log, All);

namespace UE::EditorDomain
{

/** Flags for whether a package is allowed to be loaded/saved in the EditorDomain. */
enum class EDomainUse : uint8
{
	None = 0x0,
	/** The package can be loaded from the EditorDomain. */
	LoadEnabled = 0x1,
	/** The package can be saved to the EditorDomain. */
	SaveEnabled = 0x2,
};
ENUM_CLASS_FLAGS(EDomainUse);
UE_API FStringBuilderBase& operator<<(FStringBuilderBase& Writer, UE::EditorDomain::EDomainUse DomainUse);

/** Information about a package's loading from the EditorDomain. */
struct FPackageDigest
{
	enum class EStatus : uint8
	{
		NotYetRequested,
		Successful,
		InvalidPackageName,
		DoesNotExistInAssetRegistry,
		MissingClass,
		MissingCustomVersion,
	};

	FPackageDigest() = default;
	UE_API FPackageDigest(EStatus InStatus, FName InStatusArg = NAME_None);
	UE_API bool IsSuccessful() const;
	UE_API FString GetStatusString() const;

	/**
	 * Hash used to lookup the resaved package in the cache;
	 * created from properties that change if the saved version would change (package bytes, serialization versions).
	 */
	FIoHash Hash;
	/** List of CustomVersions used to save the package. */
	UE::AssetRegistry::FPackageCustomVersionsHandle CustomVersions;
	/** Allow flags for whether the package can be saved/loaded from EditorDomain. */
	EDomainUse DomainUse = EDomainUse::None;
	/** Status for creation of this digest. Either Success or an error code for why it couldn't be created. */
	EStatus Status = EStatus::NotYetRequested;
	/** Extended information for the status description (e.g. missing class name). */
	FName StatusArg;
};

/**
 * An interface to cache repeated calls to GetPackageDigest. This would be just a global TMap without an interface,
 * except that EditorDomain if enabled needs to store other data along with the digest so it takes over the cache duty
 * using its own storage.
 */
class IPackageDigestCache
{
public:
	virtual ~IPackageDigestCache() = default;
	/**
	 * Calculate the PackageDigest for the given PackageName.
	 * Callable from any thread, but will return !IsSuccessful digest if game-thread data is required and not cached.
	 */
	virtual FPackageDigest GetPackageDigest(FName PackageName) = 0;

	/** Whether packages are read from a store keyed by their digest; precaching and batch downloads only pay off then. */
	virtual bool IsReadingPackages() const { return false; }
	/** Request the download of the given packages from the upstream DDC server. */
	virtual void BatchDownload(TArrayView<FName> PackageNames) {}

	UE_API static IPackageDigestCache* Get();
	UE_API static void Set(IPackageDigestCache* Cache);
	UE_API static void SetDefault();
};

using FCustomVersionsStripedMap = TStripedMap<8, const UClass*, TArray<FGuid, TInlineAllocator<1>>>;

/** A UClass's data that is used in the EditorDomain Digest, and holds other information about Classes the EditorDomain needs. */
struct FClassDigestData
{
public:
	/** Inclusive schemahash for the class and all of its transitively constructible classes */
	FBlake3Hash InclusiveSchemaHash;
	/** CustomVersions used by the class or its constructed classes*/
	TArray<int32> CustomVersionHandles;
	/** Classes that can be created by the class during PostLoad/PreSave (reported by DeclareConstructClasses) */
	TArray<FTopLevelAssetPath> ConstructClasses;
	/** The closest native parent of (the possibly CoreRedirected target of) the class */
	FTopLevelAssetPath ClosestNative;
	/** EditorDomainEnabled allows everything and uses only a blocklist, so DomainUse by default is enabled. */
	EDomainUse EditorDomainUse = EDomainUse::LoadEnabled | EDomainUse::SaveEnabled;

	bool bNative : 1 = false;
	/** bTargetIterativeEnabled uses an allowlist (with a blocklist override), so defaults to false. */
	bool bTargetIterativeEnabled : 1 = false;

	bool bConstructed : 1 = false;
	bool bConstructionComplete : 1 = false;

	/** Whether or not this class is the source of a redirection.*/
	bool bIsRedirected : 1 = false;
};

/** Threadsafe cache of ClassName -> Digest data for calculating EditorDomain Digests */
struct FClassDigestMap
{
	TMap<FTopLevelAssetPath, FClassDigestData> Map;
	FRWLock Lock;
};

/**
 * Thread-safe cache to compress CustomVersion Guids into integer handles, to reduce the cost of removing duplicates
 * when lists of CustomVersion Guids are merged
*/
class FKnownCustomVersions
{
public:
	/** Find or if necessary add the handle for each Guid; append them to the output handles. */
	UE_API static void FindOrAddHandles(TArray<int32>& OutHandles, TConstArrayView<FGuid> InGuids);
	/** Find or if necessary add the handle for each Guid; append them to the output handles. */
	UE_API static void FindOrAddHandles(TArray<int32>& OutHandles, int32 NumGuids, TFunctionRef<const FGuid& (int32)> GetGuid);
	/** Find the guid for each handle. Handles must be values returned from a FindHandle function. */
	UE_API static void FindGuidsChecked(TArray<FGuid>& OutGuids, TConstArrayView<int32> Handles);

private:
	static FRWLock Lock;
	static TMap<FGuid, int32> GuidToHandle;
	static TArray<FGuid> Guids;
};

/**
 * Calculate the PackageDigest for the given packagePath.
 * Reads information from the AssetRegistry to compute the digest.
 */
UE_API FPackageDigest CalculatePackageDigest(IAssetRegistry& AssetRegistry, FName PackageName);
UE_API FPackageDigest CalculatePackageDigest(const FAssetPackageData& PackageData, FName PackageName);

/** FindOrAdd class digests for the given class dependencies, and append hashes onto the writer. Returns false if not found. */
UE_API bool TryAppendClassDigests(const TArrayView<UE::Cook::FCookDependency>& Dependencies, FBlake3& Writer,
	UE::Cook::FCookDependencyContext& Context, bool bUpdateValues);

/** FindOrAdd class digests for the given class dependencies, and return it. Returns empty optional if not found. */
UE_API TOptional<FBlake3Hash> TryGetClassDigest(FTopLevelAssetPath ClassPath);

/** For any ClassNames not already in ClassDigests, look up their UStruct and add them. An optional cache for precalculated custom versions can be used. */
UE_API void PrecacheClassDigests(TConstArrayView<FTopLevelAssetPath> ClassNames, FCustomVersionsStripedMap* CustomVersionsCache = nullptr);

/**
 * Fetch data from game-thread sources that is required to calculate the PackageDigest of the given PackageName.
 * This is necessary to ensure that a later GetPackageDigest from another thread can succeed.
 */
UE_API void PrecachePackageDigest(IAssetRegistry& AssetRegistry, FName PackageName);

/** Accessor for the global ClassDigest map shared by systems needing to calculate PackageDigests. */
UE_API FClassDigestMap& GetClassDigests();

/** Classes that any package can construct during load or save; their digests are part of every package digest. */
UE_API const TArray<FTopLevelAssetPath>& GetGlobalConstructClasses();

/** For each guid, find an object in the package whose class declares that CustomVersion. */
UE_API TMap<FGuid, UObject*> FindCustomVersionCulprits(TConstArrayView<FGuid> UnknownGuids, UPackage* Package);

/** Editor.ini:[EditorDomain]:SaveUnversioned */
UE_API bool GetEditorDomainSaveUnversioned();

/** Initializes some global config-driven values used by the EditorDomain and TargetDomain. */
UE_API void UtilsInitialize();

/** Initializes global config-driven values that are only needed by the cooker. */
UE_API void UtilsCookInitialize();

/**
 * Utility function for stripping comment and white space from config line: "Key=Value    ; comment"
 * This is not supported in general because general key/value might have a ; in them.
 * Only usable for key/value known to disallow ; characters
 */
UE_API FStringView RemoveConfigComment(FStringView Line);

/** Parse Editor.ini:[CookSettings]:IncrementalClassDenyList */
UE_API TSet<FTopLevelAssetPath> ConstructTargetIncrementalClassBlockList();

} // namespace UE::EditorDomain

UE_API FString LexToString(UE::EditorDomain::FPackageDigest::EStatus Status, FName StatusArg);

#undef UE_API
