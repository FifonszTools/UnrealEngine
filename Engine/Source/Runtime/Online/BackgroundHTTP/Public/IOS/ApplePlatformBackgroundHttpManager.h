// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#include "BackgroundHttpManagerImpl.h"
#include "Interfaces/IBackgroundHttpRequest.h"
#include "IOS/ApplePlatformBackgroundHttpRequest.h"

#define UE_API BACKGROUNDHTTP_API

typedef TWeakPtr<FApplePlatformBackgroundHttpRequest,ESPMode::ThreadSafe> FBackgroundHttpURLMappedRequestPtr;

DECLARE_DELEGATE(FIOSBackgroundHttpPostSessionWorkCallback);

/**
 * Manages Background Http request that are currently being processed if we are on an Apple Platform
 */
class FApplePlatformBackgroundHttpManager
	: public FBackgroundHttpManagerImpl
{
public:
	UE_API FApplePlatformBackgroundHttpManager();
	UE_API virtual ~FApplePlatformBackgroundHttpManager();

	UE_API virtual void Initialize(bool bClearPreExistingRequestsAtStartup) override;
	UE_API virtual void AddRequest(const FBackgroundHttpRequestPtr Request) override;
	UE_API virtual void RemoveRequest(const FBackgroundHttpRequestPtr Request) override;
	UE_API virtual void RequeueRequest(const FBackgroundHttpRequestPtr Request) override;
	UE_API virtual void GetActiveDownloadRequestIDs(TSet<FString>& OutActiveIDs) const override;
	UE_API virtual void SetCellularPreference(int32 Value) override;
	UE_API virtual void SetLimitedDataPreference(int32 Value) override;
	virtual bool IsGenericImplementation() const override { return false; }
	virtual bool IsRangeSupported() const override { return true; }
	UE_API virtual bool Tick(float DeltaTime) override;

protected:
	// The session handler's, which records downloads that finish before the first request
	virtual BackgroundHttpFileHashHelperRef GetFileHashHelper() override;
	virtual const BackgroundHttpFileHashHelperRef GetFileHashHelper() const override;

private:
	TArray<FBackgroundHttpRequestPtr> PendingRemoveRequests;
	FRWLock PendingRemoveRequestLock;
	FDelegateHandle OnDownloadCompletedHandle;
	FDelegateHandle OnDownloadMetricsExtendedHandle;
	UE_API void OnDownloadCompletedExtended(const uint64 DownloadId, EBackgroundHttpRequestCompletionResult Result);
	UE_API void OnDownloadMetricsExtended(const uint64 DownloadId, const FBackgroundHttpRequestMetricsExtended MetricsExtended);
};

#undef UE_API
