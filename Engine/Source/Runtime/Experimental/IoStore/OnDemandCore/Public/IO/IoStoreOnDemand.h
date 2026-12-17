// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/StringFwd.h"
#include "Containers/SharedString.h"
#include "Containers/StaticArray.h"
#include "Delegates/Delegate.h"
#include "Experimental/UnifiedError/UnifiedError.h"
#include "IO/IoStatus.h"
#include "IO/PackageId.h"
#include "Misc/EnumClassFlags.h"
#include "Features/IModularFeature.h"
#include "Misc/EnumRange.h"
#include "Misc/Optional.h"
#include "Modules/ModuleInterface.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/NameTypes.h"
#include "IO/OnDemandContentHandle.h"

#define UE_API IOSTOREONDEMANDCORE_API

struct FAnalyticsEventAttribute;

// Custom initialization allows users to control when
// the system should be initialized.
#if !defined(UE_IAS_CUSTOM_INITIALIZATION)
	#define UE_IAS_CUSTOM_INITIALIZATION 0
#endif

UE_API DECLARE_LOG_CATEGORY_EXTERN(LogIoStoreOnDemand, Log, All);
UE_API DECLARE_LOG_CATEGORY_EXTERN(LogIas, Log, All);

namespace UE::IoStore
{

using FSharedOnDemandIoStore				= TSharedPtr<class IOnDemandIoStore, ESPMode::ThreadSafe>;
using FWeakOnDemandIoStore					= TWeakPtr<class IOnDemandIoStore, ESPMode::ThreadSafe>;
using FSharedInternalInstallRequest			= TSharedPtr<class FOnDemandInternalInstallRequest, ESPMode::ThreadSafe>;
using FSharedOnDemandDevelopmentExtension	= TSharedPtr<class IOnDemandDevelopmentExtension, ESPMode::ThreadSafe>;
;

/** Interface for on-demand request types. */
class FOnDemandRequest
{
public:
	/** Request status. */
	enum class EStatus : uint8
	{
		/** The request has not been issued. */
		None,
		/** The request is pending. */
		Pending,
		/** The request is issuing callbacks. */
		PendingCallbacks,
		/** The request completed successfully. */
		Ok,
		/** The request was cancelled. */
		Cancelled,
		/** The request failed. */
		Error
	};
	/** Destructor. */
	virtual ~FOnDemandRequest() = default;
	/** Returns the current status. */
	virtual EStatus GetStatus() const = 0;
	/** Returns true if the request is invalid. */
	bool IsNone() const { return EStatus::None == GetStatus(); }
	/** Returns true if the request is pending. */
	bool IsPending() const { return EStatus::Pending == GetStatus(); }
	/** Returns true if the request is issuing callbacks. */
	bool IsPendingCallbacks() const { return EStatus::PendingCallbacks == GetStatus(); }
	/** Returns true if the request was successful. */
	bool IsOk() const { return EStatus::Ok == GetStatus(); }
	/** Returns true if the request was cancelled. */
	bool IsCancelled() const { return EStatus::Cancelled == GetStatus(); }
	/** Returns true if the request was unsuccessful. */
	bool IsError() const { return EStatus::Error == GetStatus(); }
	/** Returns true if the request is completed. */
	bool IsCompleted() const { return static_cast<uint8>(EStatus::Pending) < static_cast<uint8>(GetStatus()); }

protected:
	FOnDemandRequest() = default;
};


/** Options for controlling the behavior of mounted container(s). */
enum class EOnDemandMountOptions : uint8
{
	/** No additional options. */
	None					= 0,
	/** Trigger callback on game thread. */
	CallbackOnGameThread	= 1 << 2,
	/** Make soft references available */
	WithSoftReferences		= 1 << 3,
	/** Install chunks resolved from the mounted container(s) into the General CAS. Overrides the configured default CAS. */
	GeneralCache			= 1 << 4,
	/** Install chunks resolved from the mounted container(s) into the GfpCache CAS, if it is enabled. Overrides the configured default CAS. */
	GfpCache				= 1 << 5,
};
ENUM_CLASS_FLAGS(EOnDemandMountOptions);

/** Arguments for mounting on-demand container TOC(s).
 *
 * On-demand content can be mounted by providing:
 * 1. a serialized TOC
 * 2. a filepath to a TOC on disk
 * 3. a URL from where to fetch the TOC using HTTP
 *
 * The chunk URLs are derived from the provided TOC URL or from the
 * serialized chunks directory property in the TOC, i.e. if the
 * TocRelativeUrl is not specified the TOC ChunksDirectory property
 * needs to form a qualified path from the host.
 * Example:
 * http(s)://<Host>/<TocRelativePath>/chunks/<1-Byte Hex>/<hash>.iochunk
 * http(s)://<Host>/<TOC.ChunksDirectory>/chunks/<1-Byte Hex>/<hash>.iochunk
 *
 * Host group parameters does not need to be specific when mounting on-demand containers.
 * The containers will be deferred until the specified host group is registered.
 */
struct FOnDemandMountArgs
{
	/** Mandatory ID to be used for unmounting all container file(s) included in the TOC. */
	FString MountId;
	/** Relative URL from the primary endpoint from where to download the TOC. */
	FString TocRelativeUrl;
	/** Serialize the TOC from the specified file path. */
	FString FilePath;
	/** Overrides the host group name stored in the TOC, see IOnDemandIoStore::RegisterHostGroup. */
	FName HostGroupName = NAME_None;
	/** Mount options. */
	EOnDemandMountOptions Options = EOnDemandMountOptions::None;
	/** The mount order. */
	int32 Order = INDEX_NONE;
};

/** Arguments for registering a host group. */
struct FOnDemandRegisterHostGroupArgs
{
	/** Name that containers and HTTP requests use to refer to the host group. */
	FName HostGroupName;
	/**
	 * The first url is considered primary, unless another name already registered the same hosts in a different
	 * order. Raw hostnames will default to https.
	 */
	TArray<FString> Urls;
	/** Relative url used to test the connection to the hosts. Ignored if the host group already has a test path. */
	FString TestPath;
};

/** Holds the result when registering a host group. */
struct FOnDemandRegisterHostGroupResult
{
	/** Returns True if the request succeeded. */
	bool IsOk() const
	{
		return Error.IsSet() == false;
	}

	/** Error information about the request. */
	TOptional<UE::UnifiedError::FError> Error;
};

/** The kinds of container an on-demand TOC holds. */
enum class EOnDemandTocContainerTypes : uint8
{
	None			= 0,
	InstallOnDemand	= 1 << 0,
	StreamOnDemand	= 1 << 1,
};
ENUM_CLASS_FLAGS(EOnDemandTocContainerTypes);

/** Holds information about a mount request. */
struct FOnDemandMountResult
{
	/** The mount ID used for mounting the container(s). */
	FString MountId;
	/** The status of the mount request. */
	FIoStatus Status;
	/** Duration in seconds. */
	double DurationInSeconds = 0.0;
	/** The kinds of container in the mounted TOC; None if the TOC wasn't read or holds no install-on-demand or stream-on-demand containers. */
	EOnDemandTocContainerTypes ContainerTypes = EOnDemandTocContainerTypes::None;

	/** 
	 * Prints the result to the log.
	 * If the result was a success then nothing will be logged.
	 * If the mount failed on EIoErrorCode::PendingHostGroup then the result will be printed with 'log' verbosity.
	 * All other results will be printed with 'error' verbosity.
	 */
	UE_API void LogResult();
};

/** Mount completion callback. */
using FOnDemandMountCompleted = TUniqueFunction<void(FOnDemandMountResult)>;

#define ON_DEMAND_INSTALL_CAS_TYPE_LIST(XCASTYPE) \
	XCASTYPE(General) \
	XCASTYPE(MMap) \
	XCASTYPE(GfpCache) \
	XCASTYPE(GfpSharedCache)

#define ON_DEMAND_INSTALL_DECLARE_CAS_TYPE(CasType) CasType,

/** Specifies a particular CAS Type when relevant */
struct EOnDemandInstallCasTypeNS
{
	enum Enum : uint8
	{
		ON_DEMAND_INSTALL_CAS_TYPE_LIST(ON_DEMAND_INSTALL_DECLARE_CAS_TYPE)
		Count, // Count does not include 'None'
		None = 0xff
	};
};
using EOnDemandInstallCasType = EOnDemandInstallCasTypeNS::Enum;

#undef ON_DEMAND_INSTALL_DECLARE_CAS_TYPE

/** Options for controlling the behavior of the install request. */
enum class EOnDemandInstallOptions : uint16
{
	/** No additional options. */
	None						= 0,
	/** Trigger callback on game thread. */
	CallbackOnGameThread		= 1 << 0,
	/** Follow soft references when gathering packages to install. */
	InstallSoftReferences		= 1 << 1,
	/** Do not install any data, only succeed if all data is already cached. */
	DoNotDownload				= 1 << 3,
	/** Do not return an error if missing iochunk dependencies are missing. */
	AllowMissingDependencies	= 1 << 4,
	/**
	 * Count chunks with identical content once in the progress sizes, since they are downloaded and stored once. Costs a
	 * set lookup per resolved chunk, so only use it when the sizes need to be accurate.
	 */
	CountIdenticalChunksOnce	= 1 << 5,
	/**
	 * Allow the chunks to be downloaded by the platform's background downloader while the application is not in the
	 * foreground, see FHttpIoDispatcher::Suspend.
	 */
	AllowBackgroundDownload		= 1 << 6
};
ENUM_CLASS_FLAGS(EOnDemandInstallOptions);

/** Arguments for installing/downloading on-demand content. */
struct FOnDemandInstallArgs 
{
	/** Install all content from containers matching this mount ID. */
	FString MountId;
	/** Install content matching a set of tag(s) and optionally the mount ID. */
	TArray<FString> TagSets;
	/** Package ID's to install. */
	TArray<FPackageId> PackageIds;
	/** 
	 * Package ID's to attempt to exclude. Removes ExcludedPackageIds from the request root set and soft reference resolution.
	 * If the package is otherwise reachable, it will still be included. 
	 */
	TArray<FPackageId> ExcludedPackageIds;
	/**
	 * Content filters to enable in addition to the filters enabled by default.
	 * Content filters are configured with [OnDemandInstall] ContentFilters in the engine ini. Requested packages and soft
	 * references matched by an enabled filter are skipped along with their dependencies, without being reported as missing.
	 * Hard imports are always installed, even when matched by a filter, and content mounted with MountId is never filtered.
	 */
	TArray<FName> EnabledContentFilters;
	/** Content filters to disable, including filters enabled by default. Takes precedence over EnabledContentFilters. */
	TArray<FName> DisabledContentFilters;
	/** Content handle. */
	FOnDemandContentHandle ContentHandle;
	/** Install options. */
	EOnDemandInstallOptions Options = EOnDemandInstallOptions::None;
	/** Priority. */
	int32 Priority = 0;
	/** Optional debug name . */
	FSharedString DebugName;
};

/** Holds information about progress for an install request. */
struct FOnDemandInstallProgress
{
	/** The total size of the requested content. */
	uint64 TotalContentSize = 0;
	/** The total size to be installed/downloaded (<= TotalContentSize). */
	uint64 TotalInstallSize = 0;
	/** The size currently installed/downloaded (<= TotalInstallSize). */
	uint64 CurrentInstallSize = 0;

	FOnDemandInstallProgress& Combine(const FOnDemandInstallProgress& Other)
	{
		TotalContentSize += Other.TotalContentSize;
		TotalInstallSize += Other.TotalInstallSize;
		CurrentInstallSize += Other.CurrentInstallSize;
		return *this;
	}

	uint64 GetTotalDownloadSize() const
	{
		return TotalInstallSize;
	}

	uint64 GetAlreadyDownloadedSize() const
	{
		return CurrentInstallSize;
	}

	float GetRelativeProgress() const 
	{
		const double Progress = (TotalInstallSize > 0) ?
			FMath::Clamp(double(CurrentInstallSize) / double(TotalInstallSize), 0.0, 1.0) :
			0;

		return float(Progress);
	}

	float GetAbsoluteProgress() const
	{
		const double Progress = (TotalContentSize > 0) ?
			FMath::Clamp(double(GetCachedSize()) / double(TotalContentSize), 0.0, 1.0) :
			0;

		return float(Progress);
	}

	uint64 GetCachedSize() const 
	{
		return TotalContentSize - TotalInstallSize + CurrentInstallSize;
	}

	uint64 GetTotalSize() const
	{
		return TotalContentSize;
	}
};

/** Install Progress callback. */
using FOnDemandInstallProgressed = TFunction<void(FOnDemandInstallProgress)>;

/** Holds information about an install request. */
struct FOnDemandInstallResult
{
	/** Returns True if the request succeeded. */
	bool IsOk() const { return Error.IsSet() == false; }
	/** Duration in seconds. */
	double DurationInSeconds = 0.0;
	/** Final progress for the install request. */
	FOnDemandInstallProgress Progress;
	/** Error information about the request. */ 
	TOptional<UE::UnifiedError::FError> Error;
};

/** Install completion callback. */
using FOnDemandInstallCompleted = TUniqueFunction<void(FOnDemandInstallResult)>;

/** What an install would do to one install cache, see IOnDemandIoStore::DryRunInstall. */
struct FOnDemandInstallCacheEstimate
{
	EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;
	/** Bytes the install would download into this cache. */
	uint64 DownloadSize = 0;
	/**
	 * Cached bytes the install would evict to make room. Growing the cache's disk quota by this much avoids the
	 * eviction. Eviction removes whole blocks, so the actual amount can differ by up to a block, and downloads in
	 * progress for other requests count as growth although their own evictions make room for some of them.
	 */
	uint64 EvictSize = 0;
	/** True if the content would not fit even after evicting everything that can be evicted, i.e. isn't referenced or otherwise held. */
	bool bWouldFail = false;
};

/** Holds information about a dry run install request. */
struct FOnDemandDryRunResult
{
	/** Returns True if the request succeeded. */
	bool IsOk() const { return Error.IsSet() == false; }
	/** Duration in seconds. */
	double DurationInSeconds = 0.0;
	/**
	 * Size of the requested content, and of the part that isn't cached yet, counting each chunk once, so GetCachedSize()
	 * is the part the content handle now pins. CurrentInstallSize is always 0. Unset when Error is set, apart from what
	 * was counted before the request failed.
	 */
	FOnDemandInstallProgress Progress;
	/** The estimate for each install cache, indexed by EOnDemandInstallCasType. Caches that aren't configured have CasType None. Unset when Error is set. */
	TStaticArray<FOnDemandInstallCacheEstimate, EOnDemandInstallCasType::Count> InstallCaches;
	/** Error information about the request. */
	TOptional<UE::UnifiedError::FError> Error;
};

/** Dry run install completion callback. */
using FOnDemandDryRunCompleted = TUniqueFunction<void(FOnDemandDryRunResult)>;

/** A single-ownership handle to an install request. */
class FOnDemandInstallRequest final
	: public FOnDemandRequest
{
	friend class FOnDemandIoStore;
public:
	/** Creates an invalid install request. */
	FOnDemandInstallRequest() = default;
	/** Move constructor. */;
	FOnDemandInstallRequest(FOnDemandInstallRequest&&) = default;
	/** Move assignable. */
	FOnDemandInstallRequest& operator=(FOnDemandInstallRequest&&) = default;
	/** Destructor. */
	~FOnDemandInstallRequest() = default;
	/** Returns the current request status. */
	UE_API virtual EStatus GetStatus() const override;
	/** Cancel the install request. */
	UE_API void Cancel();
	/** Update priority of the install request. */
	UE_API void UpdatePriority(int32 NewPriority);

private:
	FOnDemandInstallRequest(FSharedInternalInstallRequest InternalRequest)
		: Request(InternalRequest)
	{}
	FOnDemandInstallRequest(const FOnDemandInstallRequest&) = delete;
	FOnDemandInstallRequest& operator=(const FOnDemandInstallRequest&) = delete;

	FSharedInternalInstallRequest Request;
};

/** Options for controlling the behavior of the purge request. */
enum class EOnDemandPurgeOptions : uint8
{
	/** No additional options. */
	None = 0,
	/** Trigger callback on game thread. */
	CallbackOnGameThread = 1 << 0,
	/** Defrag after purging */
	Defrag = 1 << 1,
};
ENUM_CLASS_FLAGS(EOnDemandPurgeOptions)

/** Arguments for purging on-demand content. */
struct FOnDemandPurgeArgs
{
	/** Cas to purge */
	EOnDemandInstallCasType CasType = EOnDemandInstallCasType::General;
	/** Purge options. */
	EOnDemandPurgeOptions Options = EOnDemandPurgeOptions::None;
	/** Optional Size to purge. If not set will purge all unreferenced blocks. */
	TOptional<uint64> BytesToPurge;
};

/** Holds information about a purge request */
struct FOnDemandPurgeResult
{
	/** Returns True if the request succeeded. */
	bool IsOk() const { return Error.IsSet() == false; }
	/** Duration in seconds. */
	double DurationInSeconds = 0.0;
	/** Error information about the request. */ 
	TOptional<UE::UnifiedError::FError> Error;
};

/** Purge completion callback */
using FOnDemandPurgeCompleted = TUniqueFunction<void(FOnDemandPurgeResult)>;

/** Options for controlling the behavior of the defrag request. */
enum class EOnDemandDefragOptions : uint8
{
	/** No additional options. */
	None = 0,
	/** Trigger callback on game thread. */
	CallbackOnGameThread = 1 << 0,
};
ENUM_CLASS_FLAGS(EOnDemandDefragOptions)

/** Arguments for defragmenting on-demand content. */
struct FOnDemandDefragArgs
{
	/** Cas to defrag */
	EOnDemandInstallCasType CasType = EOnDemandInstallCasType::General;
	/** Defrag options. */
	EOnDemandDefragOptions Options = EOnDemandDefragOptions::None;
	/** Optional Size to free. If not set, will defrag all blocks and free all unreferenced chunks. */
	TOptional<uint64> BytesToFree;
};

/** Holds information about a defrag request */
struct FOnDemandDefragResult
{
	/** Returns True if the request succeeded. */
	bool IsOk() const { return Error.IsSet() == false; }
	/** Duration in seconds. */
	double DurationInSeconds = 0.0;
	/** Error information about the request. */ 
	TOptional<UE::UnifiedError::FError> Error;
};

/** Defrag completion callback */
using FOnDemandDefragCompleted = TUniqueFunction<void(FOnDemandDefragResult)>;

/** Options for controlling the behavior of the resize request. */
enum class EOnDemandResizeOptions : uint8
{
	/** No additional options. */
	None = 0,
	/** Trigger callback on game thread. */
	CallbackOnGameThread = 1 << 0,
};
ENUM_CLASS_FLAGS(EOnDemandResizeOptions)

/** Arguments for changing the disk quota of an install cache. */
struct FOnDemandResizeArgs
{
	/** Cas to resize */
	EOnDemandInstallCasType CasType = EOnDemandInstallCasType::General;
	/** Resize options. */
	EOnDemandResizeOptions Options = EOnDemandResizeOptions::None;
	/** The new disk quota, raised to the CAS's configured quota (FOnDemandInstallCacheUsage::FCasUsage::MinDiskQuota) if below it. If not set, resizes to the configured quota. */
	TOptional<uint64> DiskQuota;
};

/** Holds information about a resize request */
struct FOnDemandResizeResult
{
	/** Returns True if the request succeeded. */
	bool IsOk() const { return Error.IsSet() == false; }
	/** Duration in seconds. */
	double DurationInSeconds = 0.0;
	/**
	 * Disk quota before and after the request. NewDiskQuota is the quota in effect, which is above the requested one if
	 * purging could not free enough, and equal to OldDiskQuota if the new quota could not be persisted.
	 */
	uint64 OldDiskQuota = 0;
	uint64 NewDiskQuota = 0;
	/** Error information about the request. */
	TOptional<UE::UnifiedError::FError> Error;
};

/** Resize completion callback */
using FOnDemandResizeCompleted = TUniqueFunction<void(FOnDemandResizeResult)>;

/** Options for controlling the behavior of the prune request. */
enum class EOnDemandPruneOptions : uint8
{
	/** No additional options. */
	None = 0,
	/** Trigger callback on game thread. */
	CallbackOnGameThread = 1 << 0,
};
ENUM_CLASS_FLAGS(EOnDemandPruneOptions)

/** Arguments for pruning an install cache. */
struct FOnDemandPruneArgs
{
	/** Cas to prune. MMap can't be pruned. */
	EOnDemandInstallCasType CasType = EOnDemandInstallCasType::General;
	/** Prune options. */
	EOnDemandPruneOptions Options = EOnDemandPruneOptions::None;
	/**
	 * MountIds of the containers whose chunks are kept, including containers still waiting on an encryption key or host
	 * group. Every one must have a container and no pending mount request, or nothing is pruned. Don't mount containers
	 * with these MountIds while the prune runs, as their chunks are not kept. Chunks of any other container are dropped
	 * unless referenced. Chunks are matched by hash whichever cache their container installs to, so list every container
	 * whose chunks may be in the pruned cache.
	 */
	TArray<FString> MountIds;
};

/** Holds information about a prune request */
struct FOnDemandPruneResult
{
	/** Returns True if the request succeeded. */
	bool IsOk() const { return Error.IsSet() == false; }
	/** Duration in seconds. */
	double DurationInSeconds = 0.0;
	/** Bytes freed. */
	uint64 PrunedSize = 0;
	/** Bytes of kept chunks that were moved to new blocks. */
	uint64 RewrittenSize = 0;
	/** Error information about the request. */
	TOptional<UE::UnifiedError::FError> Error;
};

/** Prune completion callback */
using FOnDemandPruneCompleted = TUniqueFunction<void(FOnDemandPruneResult)>;

/** Options for controlling the behavior of the install size request. */
enum class EOnDemandGetInstallSizeOptions : uint8
{
	/** No additional options. */
	None					= 0,
	/** Follow soft references when gathering packages to install. */
	IncludeSoftReferences	= 1 << 0,
	/**
	 * Count a package as on-demand whenever a mounted on-demand container has it, even if a higher-priority backend
	 * (e.g. a resident pak) also does. For measuring content that is resident here but installed on demand elsewhere.
	 */
	PreferOnDemandPackageStore	= 1 << 1,
	/**
	 * Count chunks with identical content once, since they are downloaded and stored once. Costs a set lookup per
	 * resolved chunk, so only use it when the size needs to be accurate.
	 */
	CountIdenticalChunksOnce	= 1 << 2,
};
ENUM_CLASS_FLAGS(EOnDemandGetInstallSizeOptions);

/** Arguments for getting the size of on-demand content. */
struct FOnDemandGetInstallSizeArgs 
{
	/** Get total install size for containers matching this mount ID. */
	FString MountId;
	/** Get total install size for the specified tag(s) and optionally matching the mount ID. */
	TArray<FString> TagSets;
	/** Get total install size for the specified package IDs. */
	TArray<FPackageId> PackageIds;
	/**
	 * Package ID's to attempt to exclude. Removes ExcludedPackageIds from the request root set and soft reference resolution.
	 * If the package is otherwise reachable, it will still be included.
	 */
	TArray<FPackageId> ExcludedPackageIds;
	/** Content filters to enable in addition to the filters enabled by default. See FOnDemandInstallArgs::EnabledContentFilters. */
	TArray<FName> EnabledContentFilters;
	/** Content filters to disable, including filters enabled by default. See FOnDemandInstallArgs::DisabledContentFilters. */
	TArray<FName> DisabledContentFilters;
	/** Options */
	EOnDemandGetInstallSizeOptions Options = EOnDemandGetInstallSizeOptions::None;
};

/** Holds information about an install size request. */ 
struct FOnDemandInstallSizeResult
{
	/** The total size of the content. */
	uint64	InstallSize = 0;	
};

/** Options for controlling the behavior of the GetIsOnDemand request. */
enum class EOnDemandIsOnDemandOptions : uint8
{
	/** No additional options. */
	None = 0,
	/** Follow soft references when gathering packages. */
	IncludeSoftReferences = 1 << 0,
};
ENUM_CLASS_FLAGS(EOnDemandIsOnDemandOptions);

/** Arguments for checking if any on-demand content exists in the dependency graph. */
struct FOnDemandIsOnDemandArgs
{
	/** Return true if any of the specified package IDs has on-demand dependencies. */
	TArray<FPackageId> PackageIds;
	/**
	 * Package ID's to attempt to exclude. Removes ExcludedPackageIds from the request root set and soft reference resolution.
	 * If the package is otherwise reachable, it will still be included.
	 */
	TArray<FPackageId> ExcludedPackageIds;
	/** Options */
	EOnDemandIsOnDemandOptions Options = EOnDemandIsOnDemandOptions::None;
};

/** Results for GetIsOnDemand */
struct FOnDemandIsOnDemandResult
{
	bool bIsOnDemand = false;
};

/** Options for controlling the behavior of the install size request. */
enum class EOnDemandGetCacheUsageOptions : uint8
{
	/** No additional options. */
	None = 0,
	/** Dump Handle information to log */
	DumpHandlesToLog = 1 << 0,
	/** Dump Handle information to returned FOnDemandInstallCacheUsage */
	DumpHandlesToResults = 1 << 1,
	/** Fill in the install cache blocks and the streaming cache layout. Walks every cache entry, so it is meant for debug displays. */
	IncludeLayout = 1 << 2,
};
ENUM_CLASS_FLAGS(EOnDemandGetCacheUsageOptions);

/** Arguments for getting the install cache usage. */
struct FOnDemandGetCacheUsageArgs
{
	EOnDemandGetCacheUsageOptions Options = EOnDemandGetCacheUsageOptions::None;
	/** Number of equal-size regions the streaming cache layout splits its disk ring buffer into. Only used with IncludeLayout. */
	int32 NumStreamingCacheRegions = 128;
};

/** One block of an install cache CAS. Only populated if IncludeLayout is specified. */
struct FOnDemandInstallCacheBlockUsage
{
	/** Size of the block on disk. */
	uint64 FileSize = 0;
	/** Bytes of the block that still hold valid chunks (<= FileSize). The rest is dead space that only a defrag frees. */
	uint64 UsedSize = 0;
	/** Bytes of the block referenced by content handles (<= UsedSize). Valid but unreferenced bytes can be purged. */
	uint64 ReferencedSize = 0;
	int64 CreationUtcTicks = 0;
	/** The block has open handles, so it can not be deleted or defragmented. */
	bool bHasOpenHandles = false;
	/** The running defrag is moving the referenced chunks out of this block, and deletes it when they are moved. */
	bool bDefragSource = false;
	/** The last write of chunks to the CAS went to this block. */
	bool bLastWritten = false;
};

/** Layout of the streaming cache. Only populated if IncludeLayout is specified. */
struct FOnDemandStreamingCacheLayout
{
	/** False if there is no streaming cache. */
	bool bIsValid = false;
	/** Size of the disk ring buffer. */
	uint64 DataSize = 0;
	/** Offset of the ring buffer write head. New data is written here, overwriting the oldest data just after it. */
	uint64 WriteOffset = 0;
	/** Times the write head wrapped back to the start of the ring buffer this session. */
	uint32 WrapCount = 0;
	/** Number of entries on disk. */
	int32 NumEntries = 0;
	/** Bytes held in memory waiting to be written to disk. */
	uint32 PendingBytes = 0;
	/** Memory budget for the pending bytes. */
	uint32 PendingMaxBytes = 0;
	/** Number of entries held in memory waiting to be written to disk. */
	int32 NumPendingEntries = 0;
	/** Bytes written to the ring buffer this session. */
	uint64 WrittenBytes = 0;
	/** Bytes of the last write to the ring buffer. Each write is at most one governor allowance. */
	uint32 LastWriteBytes = 0;
	/** Bytes of older entries removed by the write head this session. */
	uint64 OverwrittenBytes = 0;
	/** Bytes of entries removed explicitly this session, for example corrupt ones. */
	uint64 EvictedBytes = 0;
	/** Bytes dropped from memory this session before they were written to disk, because the memory budget was full or the entry was too big. */
	uint64 DroppedBytes = 0;
	/** Bytes of entries in each equal-size region of the ring buffer, from offset 0. */
	TArray<uint64> RegionBytes;
};

struct FOnDemandInstallHandleCacheUsage
{
	UPTRINT			HandleId = 0;
	FSharedString	DebugName;
	uint64			ReferencedBytes = 0;
};

/** Holds information about the install cache usage */
struct FOnDemandInstallCacheUsage
{
	struct FCasUsage
	{
		uint64 MaxSize = 0;
		uint64 TotalSize = 0;
		uint64 ReferencedBlockSize = 0;
		uint64 ReferencedSize = 0;
		uint64 FragmentedChunksSize = 0;
		/** Disk quota in effect, MaxSize plus one block kept free for defrag. */
		uint64 DiskQuota = 0;
		/** Configured disk quota, the smallest IOnDemandIoStore::Resize can set. */
		uint64 MinDiskQuota = 0;
		/** Bytes of chunks waiting in memory to be written to the CAS. Can exceed MaxPendingSize by one chunk until the next put or flush. */
		uint64 PendingSize = 0;
		/** Pending size that makes the next put flush the pending chunks to the CAS. */
		uint64 MaxPendingSize = 0;
		int32 NumPendingChunks = 0;
		/** Blocks the running defrag rewrites, 0 when no defrag is running. */
		int32 NumDefragBlocks = 0;
		/** Blocks the running defrag has rewritten and deleted. */
		int32 NumDefraggedBlocks = 0;
		/** Referenced bytes the running defrag moves out of its blocks. */
		uint64 DefragMoveSize = 0;
		/** Referenced bytes the running defrag has copied so far. They reach the disk when the next block is flushed. */
		uint64 DefragMovedSize = 0;
		/** Bytes of the last write of chunks to the CAS. Each write is at most one governor allowance. */
		uint64 LastWriteSize = 0;
		EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;

		bool IsValid() const { return CasType != EOnDemandInstallCasType::None && MaxSize != 0; }

		/** Sorted oldest first. Only populated if IncludeLayout is specified. */
		TArray<FOnDemandInstallCacheBlockUsage> Blocks;

		UE_API friend FUtf8StringBuilderBase& operator<<(FUtf8StringBuilderBase& Sb, const FCasUsage& CasUsage);
	};

	TStaticArray<FCasUsage, EOnDemandInstallCasType::Count> CasUsage;

	// Only populated if DumpHandlesToResults is specified
	TArray<FOnDemandInstallHandleCacheUsage> ReferencedBytesByHandle;

	UE_API friend FUtf8StringBuilderBase& operator<<(FUtf8StringBuilderBase& Sb, const FOnDemandInstallCacheUsage& CacheUsage);
};

/** Holds information about the streaming cache usage */
struct FOnDemandStreamingCacheUsage
{
	uint64 MaxSize = 0;
	uint64 TotalSize = 0;

	/** Only populated if IncludeLayout is specified. */
	FOnDemandStreamingCacheLayout Layout;

	UE_API friend FUtf8StringBuilderBase& operator<<(FUtf8StringBuilderBase& Sb, const FOnDemandStreamingCacheUsage& CacheUsage);
};

/** Holds information about install and streaming cache usage */
struct FOnDemandCacheUsage
{
	FOnDemandInstallCacheUsage InstallCache;
	FOnDemandStreamingCacheUsage StreamingCache;
};

/** Result from verifying the install cache. */
struct FOnDemandVerifyCacheResult
{
	/** Returns True if the request succeeded. */
	bool IsOk() const { return Error.IsSet() == false; }
	/** Duration in seconds. */
	double DurationInSeconds = 0.0;
	/** Error information about the request. */ 
	TOptional<UE::UnifiedError::FError> Error;
};

/** Verify cache completion callback. */
using FOnDemandVerifyCacheCompleted = TUniqueFunction<void(FOnDemandVerifyCacheResult)>;

/** Time the http client has had requests in flight, including connecting, waiting for the first byte and rate limit waits. */
struct FOnDemandHttpActiveStats
{
	uint32 ActiveMs = 0;
	/** Monotonic count of completed active periods. Only the most recent one is kept, so diff against a prior value to tell whether LastPeriod is new. */
	uint32 PeriodCount = 0;
	uint32 LastPeriodMs = 0;
	uint32 LastPeriodKiB = 0;
};

/** Container for http stats */
class FOnDemandHttpStats
{
public:
	enum { SAMPLE_COUNT = 8 };
	UE_API FOnDemandHttpStats();
	UE_API ~FOnDemandHttpStats();
	UE_API uint32 GetRecvKiBps() const;
	UE_API void GetRecvKiBps(uint32 (&Out)[SAMPLE_COUNT]) const;
	UE_API uint32 GetTotalRecvKiB() const;
	UE_API void GetActiveStats(FOnDemandHttpActiveStats& Out) const;
	UE_API uint32 GetTimeToFirstByteMs() const;
	UE_API uint32 GetRoundTripTimeMs() const;
	/** Current HTTP receive rate limit in KiB/s. Returns 0 (or negative) when uncapped. */
	UE_API int32 GetRateLimitKiBPerSecond() const;
	/** Monotonic count of one-second sample buckets on the HTTP loop clock. Advances every second even with no traffic. Compare against a prior value to learn how many buckets elapsed since. */
	UE_API uint32 GetRecvSampleMarker() const;

private:
	friend class FMultiEndpointHttpClient;
	TUniquePtr<class IOnDemandInternalHttpStats> Internal;
};

/** Interface for recording analytics over a given time period */
class IAnalyticsRecording
{
public:
	IAnalyticsRecording() = default;
	virtual ~IAnalyticsRecording() = default;

	/** Writes the current value of the analytics to the output array */
	virtual void Report(TArray<FAnalyticsEventAttribute>& OutAnalyticsArray) const = 0;
	
	/** Calling this will stop recording. Any calls to ::Report after this point will return the same data */
	virtual void StopRecording() = 0;
};

struct FOnDemandImmediateAnalytic
{
	FString EventName;
	TArray<FAnalyticsEventAttribute> AnalyticsArray;
};

struct FOnDemandImmediateAnalyticHandler
{
	TUniqueFunction<void(FOnDemandImmediateAnalytic)> EventHandler;
};

/** How a host group came out of the initial connection check. */
enum class EOnDemandHostGroupConnectionState : uint8
{
	/** A url responded to the test path and the group is connected to it. */
	Connected = 0,
	/** Every url failed the test. */
	Failed,
	/** The group has no test path, so it was connected to its first url without a test. */
	Untested,
};

/** What made a connection test fail. */
enum class EOnDemandHostGroupConnectionErrorType : uint8
{
	/** Nothing failed. */
	None = 0,
	/** The url responded with a status other than 2xx. */
	Http,
	/** The host name could not be resolved. */
	Resolve,
	/** No response arrived before the timeout. */
	Timeout,
	/** A socket could not be created. */
	Socket,
	/** Any other transport error. */
	Transport,
};

/** Why a connection test failed. */
struct FOnDemandHostGroupConnectionError
{
	EOnDemandHostGroupConnectionErrorType Type = EOnDemandHostGroupConnectionErrorType::None;
	/** The HTTP client's error code, or -1 when it gave none. Never set for an Http error. */
	int32 ErrorCode = -1;
	/** The response status of an Http error, 0 for any other type. */
	int32 HttpStatusCode = 0;
};

/** The result of the initial connection check for one host group. */
struct FOnDemandHostGroupConnectionResult
{
	/** First name the host group was registered with. Names registered with the same urls share the result. */
	FName HostGroupName;
	EOnDemandHostGroupConnectionState State = EOnDemandHostGroupConnectionState::Failed;
	/** Set from the last url tested when State is Failed. Type is None otherwise. */
	FOnDemandHostGroupConnectionError Error;
};

/**
 * Called once for each host group in the initial connection check. Usually called on the HTTP dispatcher thread,
 * but results reported before the handler was set are passed to it on the thread that sets it. The handler must
 * not set a new handler and must not block, because it is called with the registry's handler lock held.
 */
using FOnDemandHostGroupConnectionResultHandler = TUniqueFunction<void(const FOnDemandHostGroupConnectionResult&)>;

/** Streaming options (IAS). */
enum class EOnDemandStreamingOptions : uint8
{
	/** No special options enabled. */
	Default						= 0,
	/** Optional bulk data disabled. */
	OptionalBulkDataDisabled	= (1 << 0)
};
ENUM_CLASS_FLAGS(EOnDemandStreamingOptions);

/** Describes the current pressure level for on-demand install requests. */
enum class EOnDemandInstallPressure : uint8
{
	Normal,
	Elevated,
	Critical,
};

DECLARE_MULTICAST_DELEGATE_OneParam(FOnDemandInstallPressureChanged, EOnDemandInstallPressure);

/** Severity of a single IAX on-screen statistics line. */
enum class EIaxStatLineType : uint8
{
	Info,
	Warning,
	Error,
};

/**
 * A single line of IAX on-screen statistics text.
 *
 * Consecutive rows are drawn against one shared set of column widths. Padding with spaces cannot line them
 * up because the hud font is proportional.
 */
struct FIaxStatLine
{
	using FCells = TArray<FString, TInlineAllocator<1>>;

	FIaxStatLine() = default;

	/** An ordinary line of text. */
	explicit FIaxStatLine(FString Text, EIaxStatLineType InType = EIaxStatLineType::Info)
		: Type(InType)
	{
		Cells.Emplace(MoveTemp(Text));
	}

	/** A row whose entries are drawn as columns. */
	explicit FIaxStatLine(FCells&& InCells, EIaxStatLineType InType = EIaxStatLineType::Info)
		: Cells(MoveTemp(InCells))
		, Type(InType)
	{
	}

	FCells Cells;
	EIaxStatLineType Type = EIaxStatLineType::Info;

	/** A line with more than one entry is displayed as a row of columns, aligned with the rows next to it. */
	bool HasMultipleEntries() const
	{
		return Cells.Num() > 1;
	}
};

/** Amount of detail requested for one section of the IAX on-screen statistics. */
enum class EIaxStatDetail : uint8
{
	/** Display the minimal amount of info to be viable. */
	Condensed,
	/** Display more info, helpful for indepth debugging. */
	Extended,
};

/** Display options for gathering IAX on-screen statistics lines. */
struct FIaxStatLineOptions
{
	/** Extended reports every statistic each install CAS tracks, condensed a summary line per CAS plus errors. */
	EIaxStatDetail InstallCacheDetail = EIaxStatDetail::Condensed;
	/** Extended lists every host group, condensed only the summary plus the groups needing attention. */
	EIaxStatDetail HostGroupDetail = EIaxStatDetail::Condensed;
};

/** Interface for installing and streaming content on-demand. */
class IOnDemandIoStore
{
public:
	/** Destroy the I/O store. */
	virtual ~IOnDemandIoStore() = default;
	/** Initialize the I/O store. Called after the module feature has been registered. */
	virtual FIoStatus InitializePostHotfix() = 0;
	/**
	 * Mount an on-demand container.
	 * @param	Args		Mount arguments.
	 * @param	OnCompleted	Completion callback.
	 */
	virtual void Mount(FOnDemandMountArgs&& Args, FOnDemandMountCompleted&& OnCompleted) = 0;
	/**
	 * Unmount all container(s) associated with the specified mount ID.
	 * @param	MountId	The Mount ID passed to the mount call.
	 */
	virtual FIoStatus Unmount(FStringView MountId) = 0;
	/**
	 * Register a host group name with the urls to download from. Names stay registered until the process exits.
	 * Registering a name that is already registered keeps its existing urls. Check IsHostGroupRegistered first to
	 * skip the url validation on repeated calls.
	 *
	 * Names whose urls connect to the same hosts share one host group. Url order, a trailing slash or path, letter
	 * case and the default port (443 for https, 80 for http) are ignored when matching. Names that share a
	 * group also share:
	 * - The url order of the first name registered, so a later name's first url may not be primary.
	 * - The connection state, so request failures under one name can disconnect every name in the group.
	 * - The test path of the first name registered with one.
	 *
	 * @param	Args	Registration arguments.
	 */
	[[nodiscard]] virtual FOnDemandRegisterHostGroupResult RegisterHostGroup(FOnDemandRegisterHostGroupArgs&& Args) = 0;
	/** Returns whether the host group name is registered. */
	[[nodiscard]] virtual bool IsHostGroupRegistered(FName HostGroupName) const = 0;
	/**
	 * Install content.
	 * @param	Args				The install arguments.
	 * @param	OnCompleted			Completion callback.
	 * @param	OnProgress			Optional progress callback.
	 * 
	 * @return A handle representing the install request. @see FOnDemandInstallRequest
	 * @note A None handle can still deliver one completion if the install cache is unavailable.
	 */
	virtual FOnDemandInstallRequest Install(
			FOnDemandInstallArgs&& Args,
			FOnDemandInstallCompleted&& OnCompleted,
			FOnDemandInstallProgressed&& OnProgress = nullptr) = 0;
	/**
	 * Estimate what installing content would do without downloading anything: how much it would download into each
	 * install cache, how much cached content that would evict, and whether it would fit at all. The request runs after
	 * every request submitted before it, so it sees the caches as they are after earlier purges and resizes, and may run
	 * alongside installs. Priority is ignored: the request runs after any install queued with it, which is what keeps it
	 * behind earlier purges and resizes. While it waits it pins its cached content like a
	 * queued install does, so a purge ahead of it keeps that content as it would for the install. Referenced content,
	 * including the cached part of the requested content, is kept, and downloads already in progress for other requests
	 * take up room too. The cached part of the content is pinned by the content handle, like an install, so installing
	 * with the same handle later finds it still cached. Without a handle it is pinned only until the request completes.
	 * @param	Args			The install arguments. DoNotDownload and CountIdenticalChunksOnce are implied. The content handle is optional.
	 * @param	OnCompleted		Completion callback.
	 */
	virtual void DryRunInstall(FOnDemandInstallArgs&& Args, FOnDemandDryRunCompleted&& OnCompleted) = 0;
	/**
	 * Purge the cache.
	 * @param	Args		The purge arguments.
	 * @param	OnComplete	Completion callback.
	 */
	virtual void Purge(FOnDemandPurgeArgs&& Args, FOnDemandPurgeCompleted&& OnCompleted) = 0;
	/**
	 * Defrag the cache.
	 * @param	Args		The defrag arguments.
	 * @param	OnComplete	Completion callback.
	 */
	virtual void Defrag(FOnDemandDefragArgs&& Args, FOnDemandDefragCompleted&& OnCompleted) = 0;
	/**
	 * Change the disk quota of an install cache. The quota is persisted and replaces the configured DiskQuota on later starts.
	 * Shrinking purges unreferenced blocks and defrags down to the new quota.
	 * @param	Args		The resize arguments.
	 * @param	OnComplete	Completion callback.
	 */
	virtual void Resize(FOnDemandResizeArgs&& Args, FOnDemandResizeCompleted&& OnCompleted) = 0;
	/**
	 * Drop every chunk of an install cache that is not in a container mounted with one of FOnDemandPruneArgs::MountIds,
	 * unless it is referenced, and compact the blocks that held them. Blocks keep their order of eviction. A block that
	 * only holds a few such chunks, less than the cache's PruneMinStaleRatio, is kept whole until it is evicted, unless it
	 * fits in a small block written just before it. Fails without pruning if MountIds is empty, or any of them has no
	 * container or a pending mount request. A cache is pending a prune until it has been pruned for the running build, see
	 * IsInstallCachePrunePending. The MMap cache can't be pruned.
	 * @param	Args		The prune arguments.
	 * @param	OnComplete	Completion callback.
	 */
	virtual void Prune(FOnDemandPruneArgs&& Args, FOnDemandPruneCompleted&& OnCompleted) = 0;
	/**
	 * Whether an install cache has not been pruned for the running build version yet. A cache that is empty when the
	 * build starts counts as pruned. False if the cache is not configured, and for the MMap cache, which can't be pruned.
	 */
	virtual bool IsInstallCachePrunePending(EOnDemandInstallCasType CasType) const = 0;
	/**
	 * Verify the install cache.
	 * @param	OnComplete	Completion callback.
	 */
	virtual void Verify(FOnDemandVerifyCacheCompleted&& OnCompleted) = 0;
	/**
	 * Get the total space in bytes needed to install the specified content.
	 * @param Args	Arguments for computing required install size.
	 */
	virtual TIoStatusOr<FOnDemandInstallSizeResult> GetInstallSize(const FOnDemandGetInstallSizeArgs& Args) const = 0;
	/**
	 * Get the total space in bytes needed to install the specified content, by the mount ID of the containers it is in.
	 * With EOnDemandGetInstallSizeOptions::CountIdenticalChunksOnce, chunks with identical content in several containers count
	 * against the first one mounted, so the sizes add up to GetInstallSize.
	 * @param Args	Arguments for computing required install size.
	 * @return		The total size by mount ID.
	 */
	virtual FIoStatus GetInstallSizesByMountId(const FOnDemandGetInstallSizeArgs& Args, TMap<FString, uint64>& OutSizesByMountId) const = 0;
	/**
	 * Query whether any of the specified packages have on-demand dependencies.
	 * @param Args	Array of package sets to query.
	 * @return		One result per package set, in the same order as Args.
	 */
	virtual FIoStatus GetIsOnDemand(TConstArrayView<FOnDemandIsOnDemandArgs> Args, TArrayView<FOnDemandIsOnDemandResult> OutResults) const = 0;
	/**
	 * Query whether any of the specified packages have on-demand dependencies.
	 * @param Args	Package set to query.
	 * @return		Results indicating whether on-demand dependencies exist.
	 */
	UE_API TIoStatusOr<FOnDemandIsOnDemandResult> GetIsOnDemand(const FOnDemandIsOnDemandArgs& Args) const;
	/** Returns the total cache size in bytes. */
	virtual FOnDemandCacheUsage GetCacheUsage(const FOnDemandGetCacheUsageArgs& Args) const = 0;
	/** Dump information about mounted containers to the log */
	virtual void DumpMountedContainersToLog() const = 0;
	/** Return if the OnDemand streaming system is enabled. */
	virtual bool IsOnDemandStreamingEnabled() const = 0;
	/**
	 * Returns false when the cache is disabled by configuration or failed to reserve its space at startup.
	 */
	virtual bool IsInstallCacheEnabled() const = 0;
	/** Set streaming options.*/
	virtual void SetStreamingOptions(EOnDemandStreamingOptions Options) = 0;

	/** Returns statistics about the network */
	virtual void GetHttpStats(FOnDemandHttpStats& Out) const = 0;
	/** Bytes downloaded over HTTP so far by IAS (streaming) and IAD (installed) requests, counted as each request completes. */
	virtual void GetHttpDownloadedBytes(uint64& OutIasBytes, uint64& OutIadBytes) const = 0;
	/**
	 * Clears OutLines and populates it with the current IAX statistics formatted for on-screen display.
	 * Options selects how much of each section is emitted.
	 * Returns false if statistics are unavailable (e.g. the backend has not been initialized),
	 * in which case OutLines is left empty.
	 */
	virtual bool GatherOnScreenStatLines(TArray<FIaxStatLine>& OutLines, const FIaxStatLineOptions& Options) const = 0;
	/**
	 * Reports the statistics for the current OnDemandBackend. It will record any events that have occurred from the last time that this was called.
	 * This is a legacy method, prefer using StartAnalyticsRecording if possible.
	 */
	virtual void ReportAnalytics(TArray<FAnalyticsEventAttribute>& OutAnalyticsArray) const = 0;
	/** 
	 * Create a new analytics interface for the current OnDemandBackend, can be used to record statistics for a set period of time.
	 * This can return a nullptr if the analytics system is not enabled. Currently only supports the streaming backend.
	 */
	virtual TUniquePtr<IAnalyticsRecording> StartAnalyticsRecording() const = 0;
	/**
	 * Report immediate analytics events that are not recorded over a timespan.
	 * Useful for analytics that are better reported as single events.
	 */
	virtual void OnImmediateAnalytic(FOnDemandImmediateAnalyticHandler EventHandler) = 0;
	/**
	 * Set the handler for the result of each host group's initial connection check. Results reported before
	 * a handler was set are passed to it when it is set. Only the initial check reports, later retries do not.
	 */
	virtual void OnInitialConnectionResult(FOnDemandHostGroupConnectionResultHandler Handler) = 0;
	/** Set the development extension. */
	virtual void SetDevelopmentExtension(FSharedOnDemandDevelopmentExtension Ctx) { }
	/** Whether development mode is enabled or not. */
	virtual bool IsDevelopmentModeEnabled() const { return false; }
	/** Returns the current install pressure level. Thread-safe. */
	virtual EOnDemandInstallPressure GetInstallPressure() const = 0;
	/** Returns the delegate broadcast when the install pressure level changes if it exists. */
	virtual FOnDemandInstallPressureChanged* TryGetOnInstallPressureChangedDelegate() = 0;

private:
	/** Initialize the I/O store. Called after the I/O store factory module feature has been registered. */
	virtual FIoStatus Initialize() = 0;
	/** Cancel the install request. */
	virtual void CancelInstallRequest(FSharedInternalInstallRequest InstallRequest) = 0;
	/** Update the priority for the install request. */
	virtual void UpdateInstallRequestPriority(FSharedInternalInstallRequest InstallRequest, int32 NewPriority) = 0;
	/** Release all content referenced by the content handle. */
	virtual void ReleaseContent(class FOnDemandInternalContentHandle& ContentHandle) = 0;

	friend class FIoStoreOnDemandCoreModule;
	friend class FOnDemandInternalContentHandle;
	friend class FOnDemandInstallRequest;
};

/** Module feature for creating a concrete implementation of the on-demand I/O store. */
class IOnDemandIoStoreFactory
	: public IModularFeature
{
public:
	/** Feature name. */
	UE_API static FName FeatureName;
	/** Create a new instance of the I/O store.  Called once the feature has been registered. */
	virtual IOnDemandIoStore* CreateInstance() = 0;
	/** Destroy the instance. */
	virtual void DestroyInstance(IOnDemandIoStore* Instance) = 0;
};

/** Returns the on-demand I/O store if available. */
UE_API IOnDemandIoStore* TryGetOnDemandIoStore();
/** Returns the on-demand I/O store. */
UE_API IOnDemandIoStore& GetOnDemandIoStore();
/**
 * Returns the kinds of container in the TOC file at TocPath, to tell install-on-demand TOCs from stream-on-demand ones
 * before mounting them. Nothing is mounted.
 * Note: this opens the file and reads its header from disk synchronously on the calling thread.
 */
UE_API TIoStatusOr<EOnDemandTocContainerTypes> GetOnDemandTocContainerTypes(const FString& TocPath);

} // namespace UE::IoStore

UE_API const TCHAR* LexToString(UE::IoStore::EOnDemandInstallCasType CacheType);
UE_API const TCHAR* LexToString(UE::IoStore::EOnDemandInstallPressure Pressure);
UE_API const TCHAR* LexToString(UE::IoStore::EOnDemandHostGroupConnectionState State);
UE_API const TCHAR* LexToString(UE::IoStore::EOnDemandHostGroupConnectionErrorType Type);
UE_API void LexFromString(UE::IoStore::EOnDemandInstallCasType& CacheType, FStringView String);
ENUM_RANGE_BY_COUNT(UE::IoStore::EOnDemandInstallCasType, UE::IoStore::EOnDemandInstallCasType::Count);
UE_API void LexFromString(UE::IoStore::EOnDemandInstallPressure& Pressure, FStringView String);
ENUM_RANGE_BY_COUNT(UE::IoStore::EOnDemandInstallPressure, (int)UE::IoStore::EOnDemandInstallPressure::Critical+1);

#undef UE_API
