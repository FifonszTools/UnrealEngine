// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Mutex.h"
#include "Containers/AnsiString.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/StringView.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "HAL/CriticalSection.h"
#include "IO/IoStatus.h"
#include "IO/IoStoreOnDemand.h"
#include "OnDemandHostGroup.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"

#include <atomic>

namespace UE::IoStore
{

/**
 * Maps host group names to the host groups themselves. Names whose urls resolve to the same hosts (see
 * HostGroupUrls::MakeKey) share one host group, and with it the url order, connection state and test path
 * of the first name registered. Names are never unregistered.
 */
class FOnDemandHostGroupRegistry
{
public:
	DECLARE_TS_MULTICAST_DELEGATE_OneParam(FOnHostGroupRegistered, const FName&);

	/** Name used by containers that do not name a host group. */
	static const FName DefaultHostGroupName;

	static FOnDemandHostGroupRegistry& Get();

	FOnDemandHostGroupRegistry() = default;
	UE_NONCOPYABLE(FOnDemandHostGroupRegistry);

	/**
	 * Registers the name with the urls, or does nothing if the name is already registered. Re-registering a name
	 * keeps the urls it was first registered with. A new name whose urls match an existing host group joins that
	 * group. The test path is only applied if the group has none.
	 */
	[[nodiscard]] FIoStatus Register(FName Name, TConstArrayView<FAnsiString> Urls, FAnsiStringView TestPath);

	/** Registers from the public arguments, used by IOnDemandIoStore and FHttpIoDispatcher. Logs a warning on failure. */
	[[nodiscard]] FIoStatus Register(const FOnDemandRegisterHostGroupArgs& Args);

	/** Applies the test path and returns true if the name is registered, returns false otherwise. */
	[[nodiscard]] bool TryApplyTestPath(FName Name, FAnsiStringView TestPath);

	/** Only used by FHttpDispatcher and tests as requests currently store the hostgroup as FName. */
	[[nodiscard]] FSharedOnDemandHostGroup Find(FName Name) const;

	[[nodiscard]] bool IsRegistered(FName Name) const;

	/** Returns true if the name is registered and its host group is connected. */
	[[nodiscard]] bool IsConnected(FName Name) const;

	/** Calls back once per host group with every name that refers to it, without holding the registry lock. */
	void ForEachHostGroup(TFunctionRef<void(TConstArrayView<FName> Names, const FOnDemandHostGroup& HostGroup)> Callback) const;

	[[nodiscard]] int32 GetNumHostGroups() const;
	[[nodiscard]] int32 GetNumDisconnectedHostGroups() const;

	/**
	 * Tests every host group with a forced reconnection. Returns false if there are no host groups yet.
	 * OutNumReconnected is the number of groups that connected. Each group's result is reported to the
	 * connection result handler, named by the group's debug name. Nothing is reported once bCancel is set,
	 * because a cancelled test fails without trying every url.
	 */
	bool ResolveInitialConnection(FHostGroupConnectionTest ConnectionTest, const std::atomic_bool& bCancel, int32& OutNumReconnected);

	/** Tries to reconnect disconnected groups. Returns the number of groups that connected. */
	int32 Tick(FHostGroupConnectionTest ConnectionTest);

	void DisconnectAll();

	FOnHostGroupRegistered& OnHostGroupRegistered()
	{
		return HostGroupRegistered;
	}

	/** Sets the handler and passes it every result reported before it was set. */
	void SetConnectionResultHandler(FOnDemandHostGroupConnectionResultHandler Handler);

private:
	TArray<FSharedOnDemandHostGroup> GetHostGroups() const;

	/** Passes the result to the handler, or keeps it until a handler is set. */
	void ReportConnectionResult(FOnDemandHostGroupConnectionResult Result);

	TMap<FName, FSharedOnDemandHostGroup> HostGroups;
	FOnHostGroupRegistered HostGroupRegistered;
	mutable FRWLock Mutex;

	/** Guards ConnectionResultHandler and PendingConnectionResults. */
	FMutex ConnectionResultMutex;
	FOnDemandHostGroupConnectionResultHandler ConnectionResultHandler;
	TArray<FOnDemandHostGroupConnectionResult> PendingConnectionResults;
};

namespace HostGroupUrls
{

/**
 * Cleans up the urls a host group is registered with: trims whitespace, defaults to https, removes a trailing
 * slash and drops urls ShouldSkipUrl returns true for, unless that would leave no urls.
 */
[[nodiscard]] TIoStatusOr<TArray<FAnsiString>> Normalize(TConstArrayView<FAnsiString> Urls, TFunctionRef<bool(FAnsiStringView Url)> ShouldSkipUrl);

/** Key that is the same for url lists that connect to the same hosts, regardless of order. */
[[nodiscard]] FAnsiString MakeKey(TConstArrayView<FAnsiString> NormalizedUrls);

} // namespace HostGroupUrls

} // namespace UE::IoStore
