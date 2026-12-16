// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once 

#include "IVirtualizationBackend.h"

#include "DerivedDataCacheKey.h"
#include "Templates/UniquePtr.h"

namespace UE::DerivedData { class ICache; class ICacheEx; enum class ECachePolicy : uint32; }

namespace UE::Virtualization
{
/**
 * A backend that uses the DDC2 as it's storage mechanism. It is intended to be used as a local caching
 * system to speed up operations rather than for use as persistent storage.
 * 
 * Ini file setup:
 * 'Name'=(Type=DDCBackend, Bucket="XXX", LocalStorage=True/False, RemoteStorage=True/False, Graph=XXX, ReuseGlobalGraphs="XXX,YYY")
 * 
 * Required Values:
 * 'Name': The backend name in the hierarchy.
 * 
 * Optional Values:
 * Bucket: An alphanumeric identifier used to group the payloads together in storage. [Default="BulkData"]
 * LocalStorage: When set to true, the payloads can be stored locally. [Default=true]
 * RemoteStorage: When set to true, the payloads can be stored remotely. [Default=true]
 * Graph: The DDC cache graph to store the payloads in. Either the name of a graph in [DerivedDataCacheGraphs]
 *        or a quoted inline graph config such as "(ZenLocal, ZenShared, Cloud)". When it is not set, or names the
 *        graph that the global cache was created from, the global cache is used and so -DDC= applies to it.
 *        Otherwise the backend creates and owns its own cache, which -DDC= does not affect. If that cache cannot
 *        be created, a warning is logged and the global cache is used. [Default=not set]
 *        An inline config cannot contain quoted values, such as Path="...". Name a graph in [DerivedDataCacheGraphs]
 *        instead.
 *        The -VADDCGraph= command line value overrides it.
 * ReuseGlobalGraphs: Only used when a graph is set. A quoted, comma separated list of graph names. When the global
 *        cache was created from one of these graphs, the global cache is used instead of the Graph= value. This lets
 *        a project share the global cache on normal runs and use its own graph only when -DDC= picks another graph,
 *        such as -DDC=Cold. Names are compared case-insensitively. A graph set with -VADDCGraph= ignores the list.
 *        [Default=not set]
 */
class FDDCBackend final : public IVirtualizationBackend
{
public:
	explicit FDDCBackend(FStringView ProjectName, FStringView ConfigName, FStringView InDebugName);
	virtual ~FDDCBackend();

	/** Returns true if the backend created its own cache from the Graph= value rather than using the global cache. */
	bool HasDedicatedCache() const
	{
		return DedicatedCache.IsValid();
	}

private:
	/* IVirtualizationBackend implementation */

	virtual bool Initialize(const FString& ConfigEntry) override;

	virtual EConnectionStatus OnConnect() override;

	virtual bool PushData(TArrayView<FPushRequest> Requests, EPushFlags Flags) override;
	virtual bool PullData(TArrayView<FPullRequest> Requests, EPullFlags Flags, FText& OutErrors) override;
	
	virtual bool DoesPayloadExist(const FIoHash& Id) override;

private:
	/** Sets up DedicatedCache from the Graph= value or its command line override. */
	void InitializeCache(const FString& ConfigEntry);

	/** Returns the dedicated cache if there is one, otherwise the global cache. */
	UE::DerivedData::ICache& GetCache() const;

	/** The cache created from the Graph= value, or null when the global cache is used. */
	TUniquePtr<UE::DerivedData::ICacheEx> DedicatedCache;

	/** The bucket being used to group together the virtualized payloads in storage */
	FString BucketName;

	/** The FCacheBucket used with the DDC, cached to avoid recreating it for each request */
	UE::DerivedData::FCacheBucket Bucket;

	/** The policy to use when uploading or downloading data from the cache */
	UE::DerivedData::ECachePolicy TransferPolicy;
	/** The policy to use when querying the cache for information */
	UE::DerivedData::ECachePolicy QueryPolicy;
};

} // namespace UE::Virtualization