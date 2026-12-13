// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnlineCatchHelper.h"

// FAuthNull overrides none of the 11 non-login Auth calls below, so each falls back to FAuthCommon, which returns Errors::NotImplemented().
// Login and Logout also fall back to NotImplemented on Null (it uses implicit login); Logout is pinned by AuthLogoutTests, Login is not covered here.
// These cases fail when Null implements one of these calls or the common fallback changes.
#define AUTH_NULL_UNSUPPORTED_TAG "[AUTH][authnullunsupported]"
#define AUTH_NULL_UNSUPPORTED_TEST_CASE(x, ...) ONLINE_TEST_CASE(x, AUTH_NULL_UNSUPPORTED_TAG __VA_ARGS__)

namespace AuthNullUnsupportedTestsPrivate
{
	// Pins current Null behaviour: the FAuthCommon fallback for OpType completes with NotImplemented.
	template <typename OpType>
	static void CheckNotImplemented(TOnlineAsyncOpHandle<OpType>&& OpHandle, FAsyncLambdaResult&& Promise)
	{
		OpHandle.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<OpType>& Result) mutable
		{
			CHECK_OP_ERROR(Result, Errors::ErrorCode::Common::NotImplemented);
			Promise->SetValue(true);
		});
	}

	// Postcondition: the unsupported calls left the user's login state unchanged (still LoggedIn).
	static void CheckStillLoggedIn(const IOnlineServicesPtr& Services, const FAccountId& AccountId)
	{
		IAuthPtr Auth = Services->GetAuthInterface();
		REQUIRE(Auth);
		TOnlineResult<FAuthGetLocalOnlineUserByOnlineAccountId> LocalUser = Auth->GetLocalOnlineUserByOnlineAccountId({ AccountId });
		REQUIRE_OP(LocalUser);
		CHECK(LocalUser.GetOkValue().AccountInfo->AccountId == AccountId);
		CHECK(LocalUser.GetOkValue().AccountInfo->LoginStatus == UE::Online::ELoginStatus::LoggedIn);
	}
}

AUTH_NULL_UNSUPPORTED_TEST_CASE("Auth account management calls return NotImplemented on Null and leave the user logged in")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins the FAuthCommon NotImplemented fallback that FAuthNull does not override");
	}

	FAccountId AccountId;
	int32 NumLoginStatusChangedEvents = 0;
	int32 NumAccountAttributesChangedEvents = 0;
	FOnlineEventDelegateHandle LoginStatusChangedHandle;
	FOnlineEventDelegateHandle AccountAttributesChangedHandle;

	GetLoginPipeline({ AccountId })
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			IAuthPtr Auth = Services->GetAuthInterface();
			REQUIRE(Auth);
			REQUIRE(AccountId.IsValid());

			LoginStatusChangedHandle = Auth->OnLoginStatusChanged().Add([&NumLoginStatusChangedEvents](const FAuthLoginStatusChanged&)
			{
				++NumLoginStatusChangedEvents;
			});
			AccountAttributesChangedHandle = Auth->OnAccountAttributesChanged().Add([&NumAccountAttributesChangedEvents](const FAuthAccountAttributesChanged&)
			{
				++NumAccountAttributesChangedEvents;
			});

			// Pins current Null behaviour: FAuthCommon::GetLinkAccountContinuationId returns NotImplemented
			TOnlineResult<FAuthGetLinkAccountContinuationId> ContinuationId = Auth->GetLinkAccountContinuationId({ FPlatformMisc::GetPlatformUserForUserIndex(0) });
			CHECK_OP_ERROR(ContinuationId, Errors::NotImplemented());
		})
		.EmplaceAsyncLambda([](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			FAuthCreateAccount::Params Params;
			Params.PlatformUserId = FPlatformMisc::GetPlatformUserForUserIndex(0);
			AuthNullUnsupportedTestsPrivate::CheckNotImplemented(Services->GetAuthInterface()->CreateAccount(MoveTemp(Params)), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			FAuthLinkAccount::Params Params;
			Params.PlatformUserId = FPlatformMisc::GetPlatformUserForUserIndex(0);
			AuthNullUnsupportedTestsPrivate::CheckNotImplemented(Services->GetAuthInterface()->LinkAccount(MoveTemp(Params)), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([&AccountId](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			FAuthModifyAccountAttributes::Params Params;
			Params.LocalAccountId = AccountId;
			Params.ClearedAttributes.Add(FSchemaAttributeId("AuthNullUnsupportedTestAttribute"));
			AuthNullUnsupportedTestsPrivate::CheckNotImplemented(Services->GetAuthInterface()->ModifyAccountAttributes(MoveTemp(Params)), MoveTemp(Promise));
		})
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			LoginStatusChangedHandle.Unbind();
			AccountAttributesChangedHandle.Unbind();
			CHECK(NumLoginStatusChangedEvents == 0);
			CHECK(NumAccountAttributesChangedEvents == 0);

			AuthNullUnsupportedTestsPrivate::CheckStillLoggedIn(Services, AccountId);
		});

	RunToCompletion();
}

AUTH_NULL_UNSUPPORTED_TEST_CASE("Auth external and verified auth calls return NotImplemented on Null and leave the user logged in")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins the FAuthCommon NotImplemented fallback that FAuthNull does not override");
	}

	FAccountId AccountId;
	int32 NumLoginStatusChangedEvents = 0;
	FOnlineEventDelegateHandle LoginStatusChangedHandle;

	GetLoginPipeline({ AccountId })
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			IAuthPtr Auth = Services->GetAuthInterface();
			REQUIRE(Auth);
			REQUIRE(AccountId.IsValid());

			LoginStatusChangedHandle = Auth->OnLoginStatusChanged().Add([&NumLoginStatusChangedEvents](const FAuthLoginStatusChanged&)
			{
				++NumLoginStatusChangedEvents;
			});

			// Pins current Null behaviour: FAuthCommon::GetRelyingParty returns NotImplemented
			TOnlineResult<FAuthGetRelyingParty> RelyingParty = Auth->GetRelyingParty({});
			CHECK_OP_ERROR(RelyingParty, Errors::NotImplemented());
		})
		.EmplaceAsyncLambda([&AccountId](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			AuthNullUnsupportedTestsPrivate::CheckNotImplemented(Services->GetAuthInterface()->QueryExternalServerAuthTicket({ AccountId }), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([&AccountId](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			FAuthQueryExternalAuthToken::Params Params;
			Params.LocalAccountId = AccountId;
			Params.Method = EExternalAuthTokenMethod::Primary;
			AuthNullUnsupportedTestsPrivate::CheckNotImplemented(Services->GetAuthInterface()->QueryExternalAuthToken(MoveTemp(Params)), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([&AccountId](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			FAuthQueryVerifiedAuthTicket::Params Params;
			Params.LocalAccountId = AccountId;
			Params.Audience = ERemoteAuthTicketAudience::Peer;
			AuthNullUnsupportedTestsPrivate::CheckNotImplemented(Services->GetAuthInterface()->QueryVerifiedAuthTicket(MoveTemp(Params)), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([&AccountId](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			FAuthCancelVerifiedAuthTicket::Params Params;
			Params.LocalAccountId = AccountId;
			AuthNullUnsupportedTestsPrivate::CheckNotImplemented(Services->GetAuthInterface()->CancelVerifiedAuthTicket(MoveTemp(Params)), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			FAuthBeginVerifiedAuthSession::Params Params;
			Params.Ticket.Type = FName("AuthNullUnsupportedTestTicket");
			Params.Ticket.Data = TEXT("dummy");
			AuthNullUnsupportedTestsPrivate::CheckNotImplemented(Services->GetAuthInterface()->BeginVerifiedAuthSession(MoveTemp(Params)), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			AuthNullUnsupportedTestsPrivate::CheckNotImplemented(Services->GetAuthInterface()->EndVerifiedAuthSession({}), MoveTemp(Promise));
		})
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			LoginStatusChangedHandle.Unbind();
			CHECK(NumLoginStatusChangedEvents == 0);

			AuthNullUnsupportedTestsPrivate::CheckStillLoggedIn(Services, AccountId);
		});

	RunToCompletion();
}
