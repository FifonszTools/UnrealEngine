// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnlineCatchHelper.h"
#include "Online/Sessions.h"
#include "Helpers/TickForTime.h"

// Session invites on Null. FSessionsLAN (OnlineServicesCommonEngineUtils) and FSessionsNull override none of the invite
// methods, so SendSessionInvite, RejectSessionInvite, GetSessionInviteById and GetAllSessionInvites are the FSessionsCommon
// defaults (OnlineServicesCommon SessionsCommon.cpp): the async *Impl functions return Errors::NotImplemented() and no invite
// is ever added to SessionInvitesUserMap. Every case is Null on desktop only, uses its own session names and leaves every
// session it creates.

#define SESSIONS_TAG "[suite_sessions]"
#define SESSIONS_NULL_INVITE_TAG SESSIONS_TAG "[sessionsnullinvite]"
#define SESSIONS_NULL_INVITE_MULTIACCOUNT_TAG SESSIONS_NULL_INVITE_TAG "[MultiAccount]"
#define SESSIONS_NULL_INVITE_TEST_CASE(x, ...) ONLINE_TEST_CASE(x, __VA_ARGS__)

namespace SessionsNullInviteTests
{
	// An invite id with a non-zero handle, so it passes the IsValid checks; no Null code path creates invite ids.
	const FSessionInviteId MadeUpInviteId(UE::Online::EOnlineServices::Null, 0x00ABCDEF);

	void CreateSession(FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services, const FAccountId& AccountId, const FName& SessionName)
	{
		FCreateSession::Params Params;
		Params.LocalAccountId = AccountId;
		Params.SessionName = SessionName;
		Params.SessionSettings.SchemaName = FName("SchemaName");
		Params.SessionSettings.NumMaxConnections = 2;
		// InviteOnly: a Public session hosts the LAN beacon (FSessionsLAN::CreateSessionImpl); these cases only need the named session to exist.
		Params.SessionSettings.JoinPolicy = ESessionJoinPolicy::InviteOnly;
		Params.bPresenceEnabled = false;

		Services->GetSessionsInterface()->CreateSession(MoveTemp(Params))
			.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<FCreateSession>& Result)
				{
					CHECK_OP(Result);
					Promise->SetValue(Result.IsOk());
				});
	}

	void LeaveSession(FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services, const FAccountId& AccountId, const FName& SessionName)
	{
		FLeaveSession::Params Params;
		Params.LocalAccountId = AccountId;
		Params.SessionName = SessionName;
		Params.bDestroySession = true;

		Services->GetSessionsInterface()->LeaveSession(MoveTemp(Params))
			.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<FLeaveSession>& Result)
				{
					CHECK_OP(Result);
					Promise->SetValue(Result.IsOk());
				});
	}

	// Requires that AccountId is a logged-in local user.
	void RequireLoggedIn(const IOnlineServicesPtr& Services, const FAccountId& AccountId)
	{
		TOnlineResult<FAuthGetLocalOnlineUserByOnlineAccountId> LocalUser = Services->GetAuthInterface()->GetLocalOnlineUserByOnlineAccountId({ AccountId });
		REQUIRE_OP(LocalUser);
		REQUIRE(LocalUser.GetOkValue().AccountInfo->LoginStatus == UE::Online::ELoginStatus::LoggedIn);
	}

	// Checks that GetAllSessionInvites for AccountId succeeds with no invites.
	void CheckNoInvites(const ISessionsPtr& SessionsInterface, const FAccountId& AccountId)
	{
		TOnlineResult<FGetAllSessionInvites> Result = SessionsInterface->GetAllSessionInvites({ AccountId });
		CHECK_OP(Result);
		if (Result.IsOk())
		{
			CHECK(Result.GetOkValue().SessionInvites.Num() == 0);
		}
	}
}

SESSIONS_NULL_INVITE_TEST_CASE("SendSessionInvite with valid params on Null completes with NotImplemented and delivers no invite", SESSIONS_NULL_INVITE_MULTIACCOUNT_TAG)
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins FSessionsCommon invite defaults");
	}

	const FName SessionName("SessionsNullInviteSend");
	FAccountId FirstAccountId, SecondAccountId;
	int32 InviteReceivedCount = 0;
	FOnlineEventDelegateHandle InviteReceivedHandle;

	GetLoginPipeline({ FirstAccountId, SecondAccountId })
		.EmplaceAsyncLambda([&FirstAccountId, &SessionName](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
			{
				SessionsNullInviteTests::CreateSession(MoveTemp(Promise), Services, FirstAccountId, SessionName);
			})
		.EmplaceLambda([&SessionName, &InviteReceivedCount, &InviteReceivedHandle](const IOnlineServicesPtr& Services)
			{
				ISessionsPtr SessionsInterface = Services->GetSessionsInterface();

				// Positive control: the session the invite names exists, so SendSessionInvite passes FSessionsCommon::CheckState
				TOnlineResult<FGetSessionByName> GetResult = SessionsInterface->GetSessionByName({ SessionName });
				CHECK_OP(GetResult);

				InviteReceivedHandle = SessionsInterface->OnSessionInviteReceived().Add([&InviteReceivedCount](const FSessionInviteReceived&)
					{
						++InviteReceivedCount;
					});
			})
		.EmplaceAsyncLambda([&FirstAccountId, &SecondAccountId, &SessionName](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
			{
				FSendSessionInvite::Params Params;
				Params.LocalAccountId = FirstAccountId;
				Params.SessionName = SessionName;
				Params.TargetUsers.Add(SecondAccountId);

				Services->GetSessionsInterface()->SendSessionInvite(MoveTemp(Params))
					.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<FSendSessionInvite>& Result)
						{
							// Pins current FSessionsCommon::SendSessionInviteImpl behaviour on Null; open question for the plugin owner.
							CHECK_OP_ERROR(Result, Errors::NotImplemented());
							Promise->SetValue(true);
						});
			})
		.EmplaceStep<FTickForTime>(FTimespan::FromMilliseconds(500))
		.EmplaceLambda([&SecondAccountId, &InviteReceivedCount, &InviteReceivedHandle](const IOnlineServicesPtr& Services)
			{
				InviteReceivedHandle.Unbind();

				// Pins current FSessionsCommon::GetAllSessionInvites behaviour on Null; open question for the plugin owner.
				SessionsNullInviteTests::CheckNoInvites(Services->GetSessionsInterface(), SecondAccountId);
				// Pins current FSessionsCommon OnSessionInviteReceived behaviour on Null (never broadcast); open question for the plugin owner.
				CHECK(InviteReceivedCount == 0);
			})
		.EmplaceAsyncLambda([&FirstAccountId, &SessionName](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
			{
				SessionsNullInviteTests::LeaveSession(MoveTemp(Promise), Services, FirstAccountId, SessionName);
			});

	RunToCompletion();
}

SESSIONS_NULL_INVITE_TEST_CASE("RejectSessionInvite on Null with a made-up invite id completes with InvalidState", SESSIONS_NULL_INVITE_MULTIACCOUNT_TAG)
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins FSessionsCommon invite defaults");
	}

	FAccountId FirstAccountId, SecondAccountId;

	GetLoginPipeline({ FirstAccountId, SecondAccountId })
		.EmplaceLambda([&SecondAccountId](const IOnlineServicesPtr& Services)
			{
				// Positive control: the second account is logged in
				SessionsNullInviteTests::RequireLoggedIn(Services, SecondAccountId);
				// GetAllSessionInvites accepts this account id and reports no invites
				SessionsNullInviteTests::CheckNoInvites(Services->GetSessionsInterface(), SecondAccountId);
			})
		.EmplaceAsyncLambda([&SecondAccountId](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
			{
				FRejectSessionInvite::Params Params;
				Params.LocalAccountId = SecondAccountId;
				Params.SessionInviteId = SessionsNullInviteTests::MadeUpInviteId;

				Services->GetSessionsInterface()->RejectSessionInvite(MoveTemp(Params))
					.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<FRejectSessionInvite>& Result)
						{
							// Pins current FSessionsCommon::CheckState(FRejectSessionInvite) behaviour on Null (no invite map for the account, so InvalidState before the NotImplemented Impl); open question for the plugin owner.
							CHECK_OP_ERROR(Result, Errors::InvalidState());
							Promise->SetValue(true);
						});
			});

	RunToCompletion();
}

SESSIONS_NULL_INVITE_TEST_CASE("GetSessionInviteById on Null with a made-up invite id returns InvalidState", SESSIONS_NULL_INVITE_TAG)
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins FSessionsCommon invite defaults");
	}

	FAccountId AccountId;

	GetLoginPipeline({ AccountId })
		.EmplaceLambda([&AccountId](const IOnlineServicesPtr& Services)
			{
				ISessionsPtr SessionsInterface = Services->GetSessionsInterface();

				// Positive control: the account is logged in
				SessionsNullInviteTests::RequireLoggedIn(Services, AccountId);
				// GetAllSessionInvites accepts this account id and reports no invites
				SessionsNullInviteTests::CheckNoInvites(SessionsInterface, AccountId);

				// Pins current FSessionsCommon::GetSessionInviteById behaviour on Null (no invite map for the account, so InvalidState rather than NotFound); open question for the plugin owner.
				TOnlineResult<FGetSessionInviteById> Result = SessionsInterface->GetSessionInviteById({ AccountId, SessionsNullInviteTests::MadeUpInviteId });
				CHECK_OP_ERROR(Result, Errors::InvalidState());
			});

	RunToCompletion();
}
