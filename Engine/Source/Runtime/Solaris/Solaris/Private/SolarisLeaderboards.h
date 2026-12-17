// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "ISolarisLeaderboards.h"

#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Misc/Crc.h"
#include "Misc/CString.h"
#include "Templates/Function.h"
#include "UObject/UnrealType.h"
#include "SolarisStringKey.h"

class FSolarisLeaderboards : public ISolarisLeaderboards, public TSharedFromThis<FSolarisLeaderboards>
{
public:
	FSolarisLeaderboards();

	FSolarisLeaderboards(const FSolarisLeaderboards&) = delete;

	FSolarisLeaderboards(FSolarisLeaderboards&&) = delete;

	FSolarisLeaderboards& operator=(const FSolarisLeaderboards&) = delete;

	FSolarisLeaderboards& operator=(FSolarisLeaderboards&&) = delete;

	~FSolarisLeaderboards() override;

	void AddLeaderboard(const FString& Path, FAddLeaderboardConnectedCallback&& OnConnected, FAddLeaderboardInitializedCallback&& OnInitialized) override;

	void RemoveLeaderboard(const FString& Path) override;

	void WriteStat(const FString& Path, const FUniqueNetIdRepl& PlayerId, double Value) override;

	void GetTop(const FString& Path, int64 Limit, UObject* RequestOuter, TArray<ISolarisLeaderboards::FLeaderboardResult>& OutResults) override;

	DECLARE_DERIVED_EVENT(ISolarisModule, ISolarisLeaderboards::FOnLeaderboardConstructedStaged, FOnLeaderboardConstructedStaged);
	virtual FOnLeaderboardConstructedStaged& OnLeaderboardConstructedStaged() override;

	DECLARE_DERIVED_EVENT(ISolarisLeaderboards, ISolarisLeaderboards::FOnLeaderboardRemoved, FOnLeaderboardRemoved);
	FOnLeaderboardRemoved& OnLeaderboardRemoved() override;

	DECLARE_DERIVED_EVENT(ISolarisLeaderboards, ISolarisLeaderboards::FOnLeaderboardStatWritten, FOnLeaderboardStatWritten);
	FOnLeaderboardStatWritten& OnLeaderboardStatWritten() override;

	DECLARE_DERIVED_EVENT(ISolarisLeaderboards, ISolarisLeaderboards::FOnLeaderboardTopRequested, FOnLeaderboardTopRequested);
	FOnLeaderboardTopRequested& OnLeaderboardTopRequested() override;

private:
	FOnLeaderboardConstructedStaged OnLeaderboardConstructedStagedEvent;
	FOnLeaderboardRemoved OnLeaderboardRemovedEvent;
	FOnLeaderboardStatWritten OnLeaderboardStatWrittenEvent;
	FOnLeaderboardTopRequested OnLeaderboardTopRequestedEvent;
};
