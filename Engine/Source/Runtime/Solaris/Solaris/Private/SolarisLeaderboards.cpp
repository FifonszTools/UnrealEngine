// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "SolarisLeaderboards.h"

#include "uLang/Common/Common.h"
#include "VerseVM/VVMRuntimeError.h"

FSolarisLeaderboards::FSolarisLeaderboards()
{
}

FSolarisLeaderboards::~FSolarisLeaderboards()
{
}

void FSolarisLeaderboards::AddLeaderboard(const FString& Path, FAddLeaderboardConnectedCallback&& OnConnected, FAddLeaderboardInitializedCallback&& OnInitialized)
{
#if WITH_SERVER_CODE
	if (OnLeaderboardConstructedStagedEvent.IsBound())
	{
		OnLeaderboardConstructedStagedEvent.Broadcast(Path, OnConnected, OnInitialized);
	}
	else
	{
		OnConnected(false);
	}
#else
	OnConnected(false);
#endif // WITH_SERVER_CODE
}

void FSolarisLeaderboards::RemoveLeaderboard(const FString& Path)
{
#if WITH_SERVER_CODE
	OnLeaderboardRemovedEvent.Broadcast(Path);
#endif // WITH_SERVER_CODE
}

void FSolarisLeaderboards::WriteStat(const FString& Path, const FUniqueNetIdRepl& PlayerId, double Value)
{
#if WITH_SERVER_CODE
	OnLeaderboardStatWrittenEvent.Broadcast(Path, PlayerId, Value);
#endif // WITH_SERVER_CODE
}

void FSolarisLeaderboards::GetTop(const FString& Path, int64 Limit, UObject* RequestOuter, TArray<ISolarisLeaderboards::FLeaderboardResult>& OutResults)
{
#if WITH_SERVER_CODE
	OnLeaderboardTopRequestedEvent.Broadcast(Path, Limit, RequestOuter, OutResults);
#endif // WITH_SERVER_CODE
}

FSolarisLeaderboards::FOnLeaderboardConstructedStaged& FSolarisLeaderboards::OnLeaderboardConstructedStaged()
{
	return OnLeaderboardConstructedStagedEvent;
}

FSolarisLeaderboards::FOnLeaderboardRemoved& FSolarisLeaderboards::OnLeaderboardRemoved()
{
	return OnLeaderboardRemovedEvent;
}

FSolarisLeaderboards::FOnLeaderboardStatWritten& FSolarisLeaderboards::OnLeaderboardStatWritten()
{
	return OnLeaderboardStatWrittenEvent;
}

FSolarisLeaderboards::FOnLeaderboardTopRequested& FSolarisLeaderboards::OnLeaderboardTopRequested()
{
	return OnLeaderboardTopRequestedEvent;
}
