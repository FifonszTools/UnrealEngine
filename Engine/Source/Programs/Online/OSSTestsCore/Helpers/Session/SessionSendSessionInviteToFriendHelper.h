// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once
#include "CoreMinimal.h"
#include "TestDriver.h"
#include "TestHarness.h"

#include "Interfaces/OnlineSessionInterface.h"
#include "OnlineSubsystem.h"

struct FSessionSendSessionInviteToFriendStep : public FTestPipeline::FStep
{
	FSessionSendSessionInviteToFriendStep(FUniqueNetIdPtr* InLocalUserId, const FName& InSessionName, FUniqueNetIdPtr* InFriendId)
		: LocalUserId(InLocalUserId)
		, FriendId(InFriendId)
		, SessionName(InSessionName)
	{}

	FSessionSendSessionInviteToFriendStep(int32 InLocalUserNum, const FName& InSessionName, FUniqueNetIdPtr* InFriendId)
		: LocalUserNum(InLocalUserNum)
		, FriendId(InFriendId)
		, SessionName(InSessionName)
		, bUseOverload(true)
	{}
	
	virtual ~FSessionSendSessionInviteToFriendStep() = default;
	
	enum class EState { Init, SendSessionInviteToFriendCall, SendSessionInviteToFriendCalled, ClearDelegates, Done } State = EState::Init;
	
	virtual EContinuance Tick(IOnlineSubsystem* OnlineSubsystem) override
	{
		switch (State)
		{
		case EState::Init:
		{
			OnlineSessionPtr = OnlineSubsystem->GetSessionInterface();
			REQUIRE(OnlineSessionPtr != nullptr);
			
			State = EState::SendSessionInviteToFriendCall;
			break;
		}
		case EState::SendSessionInviteToFriendCall:
		{
			bool Result = false;
			if (bUseOverload)
			{
				Result = OnlineSessionPtr->SendSessionInviteToFriend(LocalUserNum, SessionName, *FriendId->Get());
			}
			else
			{
				Result = OnlineSessionPtr->SendSessionInviteToFriend(*LocalUserId->Get(), SessionName, *FriendId->Get());
			}
			
			CHECK(Result == true);
			// The session interface has no delegate for a sent invite, so the step ends after the call.
			State = EState::ClearDelegates;
			break;
		}
		case EState::SendSessionInviteToFriendCalled:
		{
			break;
		}
		case EState::ClearDelegates:
		{
			State = EState::Done;
			break;
		}
		case EState::Done:
		{
			return EContinuance::Done;
		}
		}
		return EContinuance::ContinueStepping;
	}
protected:
	int32 LocalUserNum = 0;
	FUniqueNetIdPtr* LocalUserId = nullptr;
	FUniqueNetIdPtr* FriendId = nullptr;
	FName SessionName = TEXT("");
	bool bUseOverload = false;
	IOnlineSessionPtr OnlineSessionPtr = nullptr;
};