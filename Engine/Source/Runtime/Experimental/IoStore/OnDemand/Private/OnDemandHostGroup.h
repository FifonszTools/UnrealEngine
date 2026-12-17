// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Mutex.h"
#include "Containers/AnsiString.h"
#include "Containers/ArrayView.h"
#include "Containers/BitArray.h"
#include "Containers/StringView.h"
#include "CoreTypes.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#include <atomic>

namespace UE::IoStore
{

class FOnDemandHostGroup;
struct FOnDemandHostGroupConnectionError;

using FSharedOnDemandHostGroup = TSharedPtr<FOnDemandHostGroup, ESPMode::ThreadSafe>;
using FWeakOnDemandHostGroup = TWeakPtr<FOnDemandHostGroup, ESPMode::ThreadSafe>;

/**
 * Tests the urls in order and returns the index of the first url that responds to the test path,
 * or INDEX_NONE if none do. When none do, OutError is the error of the last url tested.
 */
using FHostGroupConnectionTest = TFunctionRef<int32(TConstArrayView<FAnsiString> Urls, FAnsiStringView TestPath, FOnDemandHostGroupConnectionError& OutError)>;

/**
 * A set of CDN urls that serve the same content, plus the state of the connection to them.
 * Created and owned by FOnDemandHostGroupRegistry, one or more registered names refer to each group.
 */
class FOnDemandHostGroup
{
public:
	enum class EReconnectionResult : uint8
	{
		AlreadyConnected = 0,
		Reconnected,
		FailedToConnect,
	};

	/** Urls must be valid and not empty, see FOnDemandHostGroupRegistry for the validation. */
	FOnDemandHostGroup(FName InDebugName, TArray<FAnsiString>&& InUrls, FAnsiString&& InUrlKey);

	/** First name registered for the group, only used for logging. */
	FName GetDebugName() const
	{
		return DebugName;
	}

	TConstArrayView<FAnsiString> GetUrls() const
	{
		return Urls;
	}

	/** Returns an empty view if the index is out of range. */
	FAnsiStringView GetUrl(int32 Index) const;

	/** The normalized url set the registry uses to find groups with the same urls. */
	const FAnsiString& GetUrlKey() const
	{
		return UrlKey;
	}

	/** Index of the url currently in use, INDEX_NONE when disconnected. */
	int32 GetPrimaryIndex() const
	{
		return PrimaryIndex.load(std::memory_order_relaxed);
	}

	bool IsConnected() const
	{
		return GetPrimaryIndex() != INDEX_NONE;
	}

	/** Moves InOutIndex to the next url, wrapping around, and returns that url. */
	FAnsiStringView CycleHost(int32& InOutIndex) const;

	FAnsiString GetTestPath() const;

	/** Only sets the test path if the group does not have one yet. */
	void TrySetTestPath(FAnsiStringView InTestPath);

	void Connect(int32 HostIndex);

	/** Returns false if the group cannot be disconnected because it has no test path to reconnect with. */
	bool Disconnect();

	/**
	 * Tries to connect a disconnected group, or to move a group connected on a fallback url back to the
	 * first url. A forced attempt disconnects the group first. OutError is set when every url failed and
	 * FailedToConnect is returned.
	 */
	EReconnectionResult AttemptReconnection(bool bForce, FHostGroupConnectionTest ConnectionTest, FOnDemandHostGroupConnectionError* OutError = nullptr);

	void OnSuccessfulResponse();

	/** Returns true if this response caused the group to disconnect. */
	bool OnFailedResponse();

private:
	/** Moving average of failed requests over a fixed number of samples. */
	struct FErrorWindow
	{
		FErrorWindow();

		void Reset();
		void Add(bool bFailed);
		float GetFailureRate() const;

	private:
		void Init(uint32 Count);

		TBitArray<> Bits;
		uint32 Counter = 0;
		uint32 Mask = 0;
	};

	const TArray<FAnsiString> Urls;
	const FAnsiString UrlKey;
	const FName DebugName;
	std::atomic<int32> PrimaryIndex{ 0 };

	/** Guards TestPath and ErrorWindow. */
	mutable FMutex Mutex;
	FAnsiString TestPath;
	FErrorWindow ErrorWindow;
};

} // namespace UE::IoStore
