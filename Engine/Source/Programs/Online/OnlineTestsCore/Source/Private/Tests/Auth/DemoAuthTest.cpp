// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnlineCatchHelper.h"

#define AUTH_ERROR_TAG "[AUTH]"
#define AUTH_ERROR_TEST_CASE(x, ...) ONLINE_TEST_CASE(x, AUTH_ERROR_TAG __VA_ARGS__)

AUTH_ERROR_TEST_CASE("Basic login test", AUTH_ERROR_TAG)
{
	FAccountId AccountId;
	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });

	// Post-login checks: Null only. Other services run the login-only body.
	if (GetServiceType() == EOnlineServices::Null)
	{
		// Null has no real login (implicit login), so this checks the auth registry is consistent for the first test user.
		// CHECK + return, not REQUIRE: keeps the step safe for services that queue logout steps after it (Null queues none).
		LoginPipeline.EmplaceLambda([&AccountId](const IOnlineServicesPtr& Services)
		{
			CHECK(AccountId.IsValid());
			IAuthPtr Auth = Services->GetAuthInterface();
			CHECK(Auth);
			if (!AccountId.IsValid() || !Auth)
			{
				return;
			}

			TOnlineResult<FAuthGetLocalOnlineUserByOnlineAccountId> ByAccountId = Auth->GetLocalOnlineUserByOnlineAccountId({ AccountId });
			CHECK(ByAccountId.IsOk());
			if (!ByAccountId.IsOk())
			{
				return;
			}
			CHECK(ByAccountId.GetOkValue().AccountInfo->AccountId == AccountId);
			CHECK(ByAccountId.GetOkValue().AccountInfo->LoginStatus == UE::Online::ELoginStatus::LoggedIn);

			// The by-account lookup reports the platform user GetLoginPipeline logged the first account in as (local user index 0).
			CHECK(ByAccountId.GetOkValue().AccountInfo->PlatformUserId == FPlatformMisc::GetPlatformUserForUserIndex(0));
		});
	}

	RunToCompletion();
}
