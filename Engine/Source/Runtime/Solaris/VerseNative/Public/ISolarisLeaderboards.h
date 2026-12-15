// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Templates/Function.h"
#include "UObject/UnrealType.h"

namespace verse
{
	class message;
}

struct FUniqueNetIdRepl;


class ISolarisLeaderboards
{
protected:
	virtual ~ISolarisLeaderboards() = default;

public:
	struct FLeaderboardResult
	{
		TNonNullPtr<verse::message> DisplayName;
		int64 Rank = 0;
		double Score = 0.0;
	};

	using FAddLeaderboardConnectedCallback = TFunction<bool(bool bSuccess)>;
	using FAddLeaderboardInitializedCallback = TFunction<void()>;

public:
	/**
	 * Notify of the construction of a `leaderboard`
	 */
	virtual void AddLeaderboard(const FString& Path, FAddLeaderboardConnectedCallback&& OnConnected, FAddLeaderboardInitializedCallback&& OnInitialized) = 0;

	/**
	 * Notify that a `leaderboard` is no longer in use
	 */
	virtual void RemoveLeaderboard(const FString& Path) = 0;

	/**
	 * Commit a new value for a player to a `leaderboard`
	 */
	virtual void WriteStat(const FString& Path, const FUniqueNetIdRepl& PlayerId, double Value) = 0;

	/**
	 * Retrieve the 'Limit' top-ranking results from the `leaderboard`
	 */
	virtual void GetTop(const FString& Path, int64 Limit, UObject* RequestOuter, TArray<FLeaderboardResult>& OutResults) = 0;

	/**
	 * Event indicating when a `leaderboard` is constructed (correlating directly with a call to `AddLeaderboard`)
	 */
	DECLARE_EVENT_ThreeParams(ISolarisModule, FOnLeaderboardConstructedStaged, const FString& Path, FAddLeaderboardConnectedCallback OnConnected, FAddLeaderboardInitializedCallback OnInitialized);
	virtual FOnLeaderboardConstructedStaged& OnLeaderboardConstructedStaged() = 0;

	/**
	 * Event indicating when a `leaderboard` is removed (correlating directly with a call to `RemoveLeaderboard`)
	 */
	DECLARE_EVENT_OneParam(ISolarisModule, FOnLeaderboardRemoved, const FString& Path);
	virtual FOnLeaderboardRemoved& OnLeaderboardRemoved() = 0;

	/**
	 * Event indicating when a `leaderboard` has a new value for a player (correlating directly with a call to 'WriteStat')
	 */
	DECLARE_EVENT_ThreeParams(ISolarisModule, FOnLeaderboardStatWritten, const FString& Path, const FUniqueNetIdRepl& PlayerId, double Value);
	virtual FOnLeaderboardStatWritten& OnLeaderboardStatWritten() = 0;

	/**
	 * Event requesting the top values from a `leaderboard` (correlating directly with a call to 'GetTop')
	 */
	DECLARE_EVENT_FourParams(ISolarisModule, FOnLeaderboardTopRequested, const FString& Path, int64 Limit, UObject* RequestOuter, TArray<FLeaderboardResult>& OutResults);
	virtual FOnLeaderboardTopRequested& OnLeaderboardTopRequested() = 0;
};
