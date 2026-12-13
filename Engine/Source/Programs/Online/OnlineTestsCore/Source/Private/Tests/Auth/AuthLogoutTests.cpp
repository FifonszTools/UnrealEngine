// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnlineCatchHelper.h"

#include "GenericPlatform/GenericPlatformInputDeviceMapper.h"
#include "Helpers/Auth/AuthLoginWithExternalAuth.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/ScopeExit.h"

#define AUTH_LOGOUT_TAG "[AUTH][Logout]"
#define AUTH_LOGOUT_TEST_CASE(x, ...) ONLINE_TEST_CASE(x, AUTH_LOGOUT_TAG __VA_ARGS__)

// FAuthNull does not implement Logout: FAuthCommon::Logout completes every request with Errors::NotImplemented() (it
// ignores Params), the account stays registered and OnLoginStatusChanged does not fire. FAuthLoginStep / FAuthLogoutStep
// accept NotImplemented (CHECK_OP_EQ); Null uses UseImplicitLogin, so the harness adds no login / logout steps for it.
//
// [NullLogoutPending] marks the cases to change together when FAuthNull::Logout is implemented (sets NotLoggedIn,
// unregisters the account, broadcasts OnLoginStatusChanged); no JIRA id yet. Then: delete the Null pin case, drop the Null
// branch of the invalid-account-id case, and remove [.] from the hidden Logout case. The pin fails as soon as Logout works.
// Both Logout cases that need a harness login also SKIP on auto-login lanes (IsAutoLoginOnlyLane) until GetLoginPipeline's auto-login branch logs in; that is independent of FAuthNull::Logout.

namespace AuthLogoutTestsPrivate
{
	// Login category is auto-login only (UseAutoLogin, not UseImplicitLogin): no harness login until GetLoginPipeline's
	// auto-login branch logs in (FAuthAutoLoginStep todo in OnlineCatchHelper.cpp).
	static bool IsAutoLoginOnlyLane(const FString& LoginCredentialCategory)
	{
		bool bUseAutoLogin = false;
		bool bUseImplicitLogin = false;
		GConfig->GetBool(*LoginCredentialCategory, TEXT("UseAutoLogin"), bUseAutoLogin, GEngineIni);
		GConfig->GetBool(*LoginCredentialCategory, TEXT("UseImplicitLogin"), bUseImplicitLogin, GEngineIni);
		return bUseAutoLogin && !bUseImplicitLogin;
	}

	// Errors a service with an explicit Logout may return for an account that isn't logged in (invalid or unregistered id).
	static bool IsNotLoggedInLogoutError(const UE::Online::FOnlineError& Error)
	{
		return Error == Errors::InvalidUser() || Error == Errors::InvalidParams() || Error == Errors::NotLoggedIn();
	}
}

// Delete together with the Null branch of the invalid-account-id case when the hidden Logout case is un-hidden (see top).
AUTH_LOGOUT_TEST_CASE("Logout on Null returns NotImplemented, fires no OnLoginStatusChanged and leaves the user logged in (behaviour pin)", "[NullLogoutPending]")
{
	if (GetServiceType() != EOnlineServices::Null)
	{
		SKIP("Null semantics: pins FAuthNull's missing Logout (NotImplemented)");
	}

	FAccountId AccountId;
	int32 NumLoginStatusChangedEvents = 0;
	FOnlineEventDelegateHandle LoginStatusChangedHandle;

	GetLoginPipeline({ AccountId })
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			IAuthPtr Auth = Services->GetAuthInterface();
			REQUIRE(Auth);
			REQUIRE(Auth->IsLoggedIn(AccountId));

			LoginStatusChangedHandle = Auth->OnLoginStatusChanged().Add([&](const FAuthLoginStatusChanged& Event)
			{
				++NumLoginStatusChangedEvents;
			});
		})
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			Services->GetAuthInterface()->Logout({ AccountId })
				.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<FAuthLogout>& Result) mutable
				{
					CHECK_OP_ERROR(Result, Errors::NotImplemented());
					Promise->SetValue(true);
				});
		})
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			LoginStatusChangedHandle.Unbind();

			IAuthPtr Auth = Services->GetAuthInterface();
			CHECK(NumLoginStatusChangedEvents == 0);
			CHECK(Auth->IsLoggedIn(AccountId));

			TOnlineResult<FAuthGetLocalOnlineUserByOnlineAccountId> LocalUser = Auth->GetLocalOnlineUserByOnlineAccountId({ AccountId });
			REQUIRE_OP(LocalUser);
			CHECK(LocalUser.GetOkValue().AccountInfo->LoginStatus == UE::Online::ELoginStatus::LoggedIn);
		});

	RunToCompletion();
}

// The one path where FAuthNull broadcasts OnLoginStatusChanged: a new platform user's input device connects.
ONLINE_TEST_CASE("Connecting a new platform user on Null fires OnLoginStatusChanged LoggedIn once for that user", "[AUTH][LoginStatusChanged]")
{
	if (GetServiceType() != EOnlineServices::Null)
	{
		SKIP("Null semantics: FAuthNull logs in every connected platform user; other services need a real login");
	}

	FAccountId AccountId;
	FPlatformUserId NewPlatformUserId = PLATFORMUSERID_NONE;
	FInputDeviceId NewInputDeviceId = INPUTDEVICEID_NONE;
	int32 NumLoginStatusChangedEvents = 0;
	FPlatformUserId EventPlatformUserId = PLATFORMUSERID_NONE;
	FAccountId EventAccountId;
	UE::Online::ELoginStatus EventLoginStatus = UE::Online::ELoginStatus::NotLoggedIn;
	FOnlineEventDelegateHandle LoginStatusChangedHandle;

	// Unmap the device again (also on failure) so later cases see the same active users as before this one.
	ON_SCOPE_EXIT
	{
		if (NewInputDeviceId.IsValid())
		{
			IPlatformInputDeviceMapper::Get().Internal_MapInputDeviceToUser(NewInputDeviceId, PLATFORMUSERID_NONE, EInputDeviceConnectionState::Disconnected);
		}
	};

	GetLoginPipeline({ AccountId })
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			IAuthPtr Auth = Services->GetAuthInterface();
			REQUIRE(Auth);

			// Next user index, as EnsureLocalUserCount would add it (device N for user N).
			TArray<FPlatformUserId> ActiveUsers;
			IPlatformInputDeviceMapper::Get().GetAllActiveUsers(ActiveUsers);
			const int32 NewUserIndex = ActiveUsers.Num();
			const FPlatformUserId CandidateUserId = FPlatformMisc::GetPlatformUserForUserIndex(NewUserIndex);
			const FInputDeviceId CandidateDeviceId = FInputDeviceId::CreateFromInternalId(NewUserIndex);
			// Connected only: this case leaves its own device behind mapped to no user and Disconnected.
			TArray<FInputDeviceId> ConnectedDevices;
			IPlatformInputDeviceMapper::Get().GetAllConnectedInputDevices(ConnectedDevices);
			REQUIRE_FALSE(ActiveUsers.Contains(CandidateUserId));
			REQUIRE_FALSE(ConnectedDevices.Contains(CandidateDeviceId));
			REQUIRE_FALSE(Auth->IsLoggedIn(CandidateUserId));

			LoginStatusChangedHandle = Auth->OnLoginStatusChanged().Add([&](const FAuthLoginStatusChanged& Event)
			{
				++NumLoginStatusChangedEvents;
				EventPlatformUserId = Event.AccountInfo->PlatformUserId;
				EventAccountId = Event.AccountInfo->AccountId;
				EventLoginStatus = Event.LoginStatus;
			});

			NewPlatformUserId = CandidateUserId;
			NewInputDeviceId = CandidateDeviceId;
			IPlatformInputDeviceMapper::Get().Internal_MapInputDeviceToUser(NewInputDeviceId, NewPlatformUserId, EInputDeviceConnectionState::Connected);
		})
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			IAuthPtr Auth = Services->GetAuthInterface();
			CHECK(NumLoginStatusChangedEvents == 1);
			CHECK(EventPlatformUserId == NewPlatformUserId);
			CHECK(EventLoginStatus == UE::Online::ELoginStatus::LoggedIn);
			CHECK(Auth->IsLoggedIn(NewPlatformUserId));

			TOnlineResult<FAuthGetLocalOnlineUserByPlatformUserId> NewLocalUser = Auth->GetLocalOnlineUserByPlatformUserId({ NewPlatformUserId });
			REQUIRE_OP(NewLocalUser);
			CHECK(NewLocalUser.GetOkValue().AccountInfo->AccountId == EventAccountId);
			CHECK(EventAccountId != AccountId);

			// Negative: the same user's device connecting again is not a new login.
			IPlatformInputDeviceMapper::Get().Internal_MapInputDeviceToUser(NewInputDeviceId, NewPlatformUserId, EInputDeviceConnectionState::Connected);
		})
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			LoginStatusChangedHandle.Unbind();
			CHECK(NumLoginStatusChangedEvents == 1);
			CHECK(Services->GetAuthInterface()->IsLoggedIn(AccountId));
		});

	RunToCompletion();
}

AUTH_LOGOUT_TEST_CASE("Logout with an invalid account id returns an error and leaves the logged-in user alone", "[NullLogoutPending]")
{
	// Auto-login lanes: GetLoginPipeline adds no login step and never assigns AccountId (the auto-login branch in OnlineCatchHelper.cpp GetLoginPipeline is a todo, FAuthAutoLoginStep), so the final IsLoggedIn(AccountId) check has no user; the platform's own sign-in status events can also arrive while the case runs. Remove this SKIP when that branch logs in.
	if (AuthLogoutTestsPrivate::IsAutoLoginOnlyLane(GetLoginCredentialCategory()))
	{
		SKIP("Auto-login lanes: GetLoginPipeline does not log in yet");
	}

	FAccountId AccountId;
	const FAccountId InvalidAccountId; // Default-constructed: invalid, no local user has it.
	TOptional<UE::Online::FOnlineError> LogoutError;
	int32 NumLoginStatusChangedEvents = 0;
	FOnlineEventDelegateHandle LoginStatusChangedHandle;

	GetLoginPipeline({ AccountId })
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			IAuthPtr Auth = Services->GetAuthInterface();
			REQUIRE(Auth);
			REQUIRE_FALSE(Auth->IsLoggedIn(InvalidAccountId));

			LoginStatusChangedHandle = Auth->OnLoginStatusChanged().Add([&](const FAuthLoginStatusChanged& Event)
			{
				++NumLoginStatusChangedEvents;
			});
		})
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			Services->GetAuthInterface()->Logout({ InvalidAccountId })
				.OnComplete([&LogoutError, Promise = MoveTemp(Promise)](const TOnlineResult<FAuthLogout>& Result) mutable
				{
					CAPTURE(Result);
					CHECK_FALSE(Result.IsOk());
					if (Result.IsError())
					{
						LogoutError = Result.GetErrorValue();
					}
					Promise->SetValue(true);
				});
		})
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			LoginStatusChangedHandle.Unbind();
			CHECK(NumLoginStatusChangedEvents == 0);
			CHECK(Services->GetAuthInterface()->IsLoggedIn(AccountId));
		});

	RunToCompletion();

	REQUIRE(LogoutError.IsSet());
	INFO("Logout error: " << TCHAR_TO_UTF8(*ToLogString(LogoutError.GetValue())));
	if (GetServiceType() == EOnlineServices::Null)
	{
		// Null semantics ([NullLogoutPending]): FAuthCommon::Logout ignores the id; this adds no id-specific Null coverage.
		CHECK(LogoutError.GetValue() == Errors::NotImplemented());
	}
	else if (LogoutError.GetValue() == Errors::NotImplemented())
	{
		SKIP("Logout is not implemented on this service: no not-logged-in contract to check");
	}
	else
	{
		CHECK(AuthLogoutTestsPrivate::IsNotLoggedInLogoutError(LogoutError.GetValue()));
	}
}

// Hidden until FAuthNull implements Logout ([NullLogoutPending], see top); the Null pin case above fails when it does.
// Un-hiding also turns it on for every other service: they need a Logout that succeeds, broadcasts NotLoggedIn once and
// unregisters the user. Auto-login lanes are skipped until GetLoginPipeline's auto-login branch logs in (FAuthAutoLoginStep todo in OnlineCatchHelper.cpp).
// This case logs the user out itself, so it does the harness teardown without the FAuthLogoutStep (which would CHECK the
// user is still logged in): on explicit-login lanes it logs out the external-auth source, then destroys the instance.
AUTH_LOGOUT_TEST_CASE("Logout succeeds, fires OnLoginStatusChanged once with NotLoggedIn and removes the local user", "[NullLogoutPending][.]")
{
	if (AuthLogoutTestsPrivate::IsAutoLoginOnlyLane(GetLoginCredentialCategory()))
	{
		SKIP("Auto-login lanes: GetLoginPipeline does not log in yet");
	}
	bool bUseImplicitLogin = false;
	// Explicit login = !UseImplicitLogin; not the same as !IsAutoLoginOnlyLane (implicit-only lanes have no external-auth teardown).
	GConfig->GetBool(*GetLoginCredentialCategory(), TEXT("UseImplicitLogin"), bUseImplicitLogin, GEngineIni);
	const bool bExplicitLogin = !bUseImplicitLogin;
	const EOnlineServices ExternalAuthSourceServicesType = bExplicitLogin ? GetExternalAuthSourceServicesType() : EOnlineServices::None;

	FAccountId AccountId;
	int32 NumLoginStatusChangedEvents = 0;
	UE::Online::ELoginStatus EventLoginStatus = UE::Online::ELoginStatus::LoggedIn;
	bool bEventForAccount = false;
	FOnlineEventDelegateHandle LoginStatusChangedHandle;

	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });
	LoginPipeline
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			IAuthPtr Auth = Services->GetAuthInterface();
			REQUIRE(Auth);
			// Previous status: LoggedIn (FAuthLoginStatusChanged only carries the new status).
			TOnlineResult<FAuthGetLocalOnlineUserByOnlineAccountId> LocalUser = Auth->GetLocalOnlineUserByOnlineAccountId({ AccountId });
			REQUIRE_OP(LocalUser);
			REQUIRE(LocalUser.GetOkValue().AccountInfo->LoginStatus == UE::Online::ELoginStatus::LoggedIn);
			REQUIRE(LocalUser.GetOkValue().AccountInfo->PlatformUserId == FPlatformMisc::GetPlatformUserForUserIndex(0));

			LoginStatusChangedHandle = Auth->OnLoginStatusChanged().Add([&](const FAuthLoginStatusChanged& Event)
			{
				++NumLoginStatusChangedEvents;
				bEventForAccount = Event.AccountInfo->AccountId == AccountId;
				EventLoginStatus = Event.LoginStatus;
			});
		})
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			Services->GetAuthInterface()->Logout({ AccountId })
				.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<FAuthLogout>& Result) mutable
				{
					CHECK_OP(Result);
					Promise->SetValue(true);
				});
		})
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			LoginStatusChangedHandle.Unbind();

			IAuthPtr Auth = Services->GetAuthInterface();
			CHECK(NumLoginStatusChangedEvents == 1);
			CHECK(bEventForAccount);
			CHECK(EventLoginStatus == UE::Online::ELoginStatus::NotLoggedIn);
			CHECK_FALSE(Auth->IsLoggedIn(AccountId));

			TOnlineResult<FAuthGetLocalOnlineUserByOnlineAccountId> LocalUser = Auth->GetLocalOnlineUserByOnlineAccountId({ AccountId });
			CAPTURE(LocalUser);
			CHECK_FALSE(LocalUser.IsOk());
		})
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			// Negative: a valid account id that is no longer logged in.
			Services->GetAuthInterface()->Logout({ AccountId })
				.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<FAuthLogout>& Result) mutable
				{
					CAPTURE(Result);
					CHECK((Result.IsError() && AuthLogoutTestsPrivate::IsNotLoggedInLogoutError(Result.GetErrorValue())));
					Promise->SetValue(true);
				});
		});

	// As RunToCompletion's teardown would, minus the service's own logout (done above). GetLoginPipeline logs local user 0
	// in as platform user 0.
	if (ExternalAuthSourceServicesType != EOnlineServices::None)
	{
		LoginPipeline.EmplaceStep<FAuthLogoutExternalAuthSourceStep>(ExternalAuthSourceServicesType, FPlatformMisc::GetPlatformUserForUserIndex(0));
	}

	RunToCompletion(false);
	DestroyCurrentServiceModule();
}
