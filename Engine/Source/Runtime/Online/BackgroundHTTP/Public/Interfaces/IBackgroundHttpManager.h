// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "IBackgroundHttpRequest.h"

typedef TSharedPtr<class IBackgroundHttpManager, ESPMode::ThreadSafe> FBackgroundHttpManagerPtr;

class IBackgroundHttpManager : public TSharedFromThis<IBackgroundHttpManager>
{
public:

	virtual ~IBackgroundHttpManager() = default;

	/**
	 * Initialize
	 */
	virtual void Initialize(bool bClearPreExistingRequestsAtStartup) = 0;

	/**
	 * Shutdown
	 */
	virtual void Shutdown() = 0;

	/**
	 * Adds a Background Http request instance to the manager for tracking
	 * Manager should always have a list of requests currently being processed
	 *
	 * @param Request - the request object to add
	 */
	virtual void AddRequest(const FBackgroundHttpRequestPtr Request) = 0;

	/**
	 * Starts several requests at once. Same as calling ProcessRequest on each, but lets the platform write its
	 * bookkeeping to disk once for the whole batch.
	 *
	 * @param Requests - the requests to start; none may be null
	 */
	virtual void AddRequests(TConstArrayView<FBackgroundHttpRequestPtr> Requests)
	{
		// A request can complete inside ProcessRequest, and its delegate may change the array behind Requests
		const TArray<FBackgroundHttpRequestPtr> Batch(Requests);
		for (const FBackgroundHttpRequestPtr& Request : Batch)
		{
			Request->ProcessRequest();
		}
	}

	/** Whether this platform honours IBackgroundHttpRequest::SetRange. */
	virtual bool IsRangeSupported() const { return false; }

	/**
	 * Removes a Background Http request instance from the manager
	 * Presumably it is done being processed
	 *
	 * @param Request - the request object to remove
	 */
	virtual void RemoveRequest(const FBackgroundHttpRequestPtr Request) = 0;

	/**
	 * Re-queues an active request by canceling the current platform download and creating a fresh one.
	 * Unlike CancelRequest+ProcessRequest, this is safe on all platforms as it avoids deferred removal races.
	 * The URL list is rotated so the retry hits a different CDN.
	 *
	 * @param Request - the request object to re-queue
	 */
	virtual void RequeueRequest(const FBackgroundHttpRequestPtr Request) {}

	/**
	* Function to remove all temporary files used by the system to store completed downloads.
	* This should be called when there are no active background downloads that we care
	* about to regain disk space from background downloads that may no longer be relevant (IE: downloads that were never moved after completion)
	* but are still on disk.
	*
	*/
	virtual void DeleteAllTemporaryFiles() = 0;

	/** Returns whether or not this is a platform specific implementation */
	virtual bool IsGenericImplementation() const = 0;

	/**
	* Function that returns how many active BackgroundHttpRequests we should have actively downloading at once.
	*
	* @return int Number of downloads we should have active at once.
	*/
	virtual int GetMaxActiveDownloads() const = 0;

	/**
	* Function that sets how many active BackgroundHttpRequests we should have actively downloading at once.
	*
	* @param MaxActiveDownloads the maximum number of downloads that should be active at once
	*/
	virtual void SetMaxActiveDownloads(int MaxActiveDownloads) = 0;

	/**
	 * Function that returns an FString fullpath where we would expect the given URL's temp part of the given RequestID to be located
	 *
	 */
	virtual FString GetTempFileLocationForURL(const FString& URL, const FString& RequestID) = 0;
	UE_DEPRECATED(5.8, "Please use GetTempFileLocationForURL with added RequestID argument instead")
	FString GetTempFileLocationForURL(const FString& URL) { return GetTempFileLocationForURL(URL, {}); }
	
	/**
	 * Function that cleans up any persistent data after we have completed a reqeust.
	 * Should really never be calling this outside of a BackgroundHTTP class
	 */
	virtual void CleanUpDataAfterCompletingRequest(const FBackgroundHttpRequestPtr Request) = 0;

	/**
	 * Setting cellular network preference
	 */
	virtual void SetCellularPreference(int32 Value) = 0;

	/**
	 * Setting limited data network preference
	 */
	virtual void SetLimitedDataPreference(int32 Value) = 0;

	/**
	 * Returns the set of RequestIDs that are actively being downloaded by the platform.
	 * Requests queued by the platform (waiting for a concurrency slot) are excluded.
	 * Default implementation returns empty set (treats no requests as confirmed active).
	 */
	virtual void GetActiveDownloadRequestIDs(TSet<FString>& OutActiveIDs) const {}

protected:
	/**
	* Designed to be called internally by AddRequest to associate our incoming request with any 
	* previously completed background downloads (might have completed before this app launch, or 
	* carried over from a previous application launch and be running without any other information.
	*
	* @param Request - The request to check for any existing request matches on.
	*
	* @return bool - true if we found an existing request and associated with it. false otherwise.
	*/
	virtual bool AssociateWithAnyExistingRequest(const FBackgroundHttpRequestPtr Request) = 0;

public:
	/** Whether aggregate bandwidth limiting, including a zero budget, is supported. Defaults to unsupported. Game thread only. */
	virtual bool SupportsDownloadBandwidthLimiting() const
	{
		return false;
	}

	/**
	 * Sets the aggregate limit for existing and future downloads, in bytes/second.
	 * Zero stops download traffic without cancelling requests; -1 removes the limit.
	 * Called on the game thread. Returns false if the platform cannot accept the limit.
	 */
	virtual bool SetDownloadBandwidthLimit(int64 BytesPerSecond)
	{
		return false;
	}

	/**
	 * Gets the configured aggregate download bandwidth limit in bytes/second.
	 * Returns 0 if download traffic is suspended, > 0 for an active cap, or -1 if unlimited or unsupported.
	 */
	virtual int64 GetDownloadBandwidthLimit() const
	{
		return -1;
	}

	/**
	 * Monotonic network bytes received by this manager in this process, including retries but excluding
	 * cached files and bytes downloaded before this process. Platforms supporting limiting must implement this.
	 * Called on the game thread; the implementation must safely snapshot any worker-thread counters.
	 */
	virtual uint64 GetTotalDownloadedBytes() const
	{
		return 0;
	}

	/** Includes queued requests and requests held by a zero budget, so they can receive a future allocation. Required for supported backends. */
	virtual bool HasDownloadRequests() const
	{
		return false;
	}
};
