// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnlineCatchHelper.h"
#include "Online/Sessions.h"

// ISessions::GetSessionName on Null. Null sessions come from FSessionsLAN (OnlineServicesCommonEngineUtils SessionsLAN.cpp) and
// GetSessionName is FSessionsCommon::GetSessionName (OnlineServicesCommon SessionsCommon.cpp), a reverse lookup of the id in
// LocalSessionsByName that returns Errors::NotFound() when no name maps to the id. Every case is Null only and uses its own
// session names, and leaves every session it creates.

#define SESSIONS_TAG "[suite_sessions]"
#define SESSIONS_NULL_NAME_TAG SESSIONS_TAG "[sessionsnullname]"
#define SESSIONS_NULL_NAME_TEST_CASE(x, ...) ONLINE_TEST_CASE(x, SESSIONS_NULL_NAME_TAG __VA_ARGS__)

namespace SessionsNullNameTests
{
	// Null hosts only one Public session at a time on its LAN beacon, so a second session in the same case uses FriendsOnly.
	void CreateSession(FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services, const FAccountId& AccountId, const FName& SessionName, ESessionJoinPolicy JoinPolicy)
	{
		FCreateSession::Params Params;
		Params.LocalAccountId = AccountId;
		Params.SessionName = SessionName;
		Params.SessionSettings.SchemaName = FName("SchemaName");
		Params.SessionSettings.NumMaxConnections = 2;
		Params.SessionSettings.JoinPolicy = JoinPolicy;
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

	// Returns the id of the named session, or a default-constructed id (and a failed CHECK) if there is none.
	FOnlineSessionId FindSessionId(const ISessionsPtr& SessionsInterface, const FName& SessionName)
	{
		TOnlineResult<FGetSessionByName> Result = SessionsInterface->GetSessionByName({ SessionName });
		CHECK_OP(Result);
		if (Result.IsOk())
		{
			const FOnlineSessionId SessionId = Result.GetOkValue().Session->GetSessionId();
			CHECK(SessionId.IsValid());
			return SessionId;
		}
		return FOnlineSessionId();
	}

	// Checks that GetSessionName for SessionId succeeds and returns ExpectedName.
	void CheckSessionName(const ISessionsPtr& SessionsInterface, const FOnlineSessionId& SessionId, const FName& ExpectedName)
	{
		TOnlineResult<FGetSessionName> Result = SessionsInterface->GetSessionName({ SessionId });
		CHECK_OP(Result);
		if (Result.IsOk())
		{
			CHECK(Result.GetOkValue().SessionName == ExpectedName);
		}
	}
}

SESSIONS_NULL_NAME_TEST_CASE("GetSessionName with the id of a created session returns the name it was created with")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins FSessionsCommon::GetSessionName with sessions created by the Null LAN sessions implementation");
	}

	const FName SessionName("SessionsNullNameSingle");
	FAccountId AccountId;

	GetLoginPipeline({ AccountId })
		.EmplaceAsyncLambda([&AccountId, &SessionName](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
			{
				SessionsNullNameTests::CreateSession(MoveTemp(Promise), Services, AccountId, SessionName, ESessionJoinPolicy::Public);
			})
		.EmplaceLambda([&SessionName](const IOnlineServicesPtr& Services)
			{
				ISessionsPtr SessionsInterface = Services->GetSessionsInterface();
				const FOnlineSessionId SessionId = SessionsNullNameTests::FindSessionId(SessionsInterface, SessionName);
				SessionsNullNameTests::CheckSessionName(SessionsInterface, SessionId, SessionName);
			})
		.EmplaceAsyncLambda([&AccountId, &SessionName](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
			{
				SessionsNullNameTests::LeaveSession(MoveTemp(Promise), Services, AccountId, SessionName);
			});

	RunToCompletion();
}

SESSIONS_NULL_NAME_TEST_CASE("GetSessionName maps the ids of two sessions of one user back to their own names")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: more than one session per local user and the LAN beacon join policy rule are Null-specific");
	}

	const FName FirstSessionName("SessionsNullNameFirst");
	const FName SecondSessionName("SessionsNullNameSecond");
	FAccountId AccountId;

	GetLoginPipeline({ AccountId })
		.EmplaceAsyncLambda([&AccountId, &FirstSessionName](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
			{
				SessionsNullNameTests::CreateSession(MoveTemp(Promise), Services, AccountId, FirstSessionName, ESessionJoinPolicy::Public);
			})
		.EmplaceAsyncLambda([&AccountId, &SecondSessionName](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
			{
				SessionsNullNameTests::CreateSession(MoveTemp(Promise), Services, AccountId, SecondSessionName, ESessionJoinPolicy::FriendsOnly);
			})
		.EmplaceLambda([&FirstSessionName, &SecondSessionName](const IOnlineServicesPtr& Services)
			{
				ISessionsPtr SessionsInterface = Services->GetSessionsInterface();
				const FOnlineSessionId FirstSessionId = SessionsNullNameTests::FindSessionId(SessionsInterface, FirstSessionName);
				const FOnlineSessionId SecondSessionId = SessionsNullNameTests::FindSessionId(SessionsInterface, SecondSessionName);
				CHECK(FirstSessionId != SecondSessionId);

				SessionsNullNameTests::CheckSessionName(SessionsInterface, FirstSessionId, FirstSessionName);
				SessionsNullNameTests::CheckSessionName(SessionsInterface, SecondSessionId, SecondSessionName);
			})
		.EmplaceAsyncLambda([&AccountId, &SecondSessionName](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
			{
				SessionsNullNameTests::LeaveSession(MoveTemp(Promise), Services, AccountId, SecondSessionName);
			})
		.EmplaceAsyncLambda([&AccountId, &FirstSessionName](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
			{
				SessionsNullNameTests::LeaveSession(MoveTemp(Promise), Services, AccountId, FirstSessionName);
			});

	RunToCompletion();
}

SESSIONS_NULL_NAME_TEST_CASE("GetSessionName with a default-constructed session id returns NotFound")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins the FSessionsCommon::GetSessionName error for an id no Null session has");
	}

	const FName SessionName("SessionsNullNameDefaultIdControl");
	FAccountId AccountId;

	GetLoginPipeline({ AccountId })
		.EmplaceAsyncLambda([&AccountId, &SessionName](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
			{
				SessionsNullNameTests::CreateSession(MoveTemp(Promise), Services, AccountId, SessionName, ESessionJoinPolicy::Public);
			})
		.EmplaceLambda([&SessionName](const IOnlineServicesPtr& Services)
			{
				ISessionsPtr SessionsInterface = Services->GetSessionsInterface();

				// Positive control: a known id resolves while a session exists
				const FOnlineSessionId SessionId = SessionsNullNameTests::FindSessionId(SessionsInterface, SessionName);
				SessionsNullNameTests::CheckSessionName(SessionsInterface, SessionId, SessionName);

				// A default-constructed id is an invalid handle; FSessionsLAN registers sessions only under ids from GetNextSessionId
				const FOnlineSessionId UnknownSessionId;

				// Pins current FSessionsCommon::GetSessionName behaviour (no id validation, so NotFound where GetSessionById returns InvalidParams); open question for the plugin owner
				TOnlineResult<FGetSessionName> Result = SessionsInterface->GetSessionName({ UnknownSessionId });
				CHECK_OP_ERROR(Result, Errors::NotFound());
			})
		.EmplaceAsyncLambda([&AccountId, &SessionName](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
			{
				SessionsNullNameTests::LeaveSession(MoveTemp(Promise), Services, AccountId, SessionName);
			});

	RunToCompletion();
}

SESSIONS_NULL_NAME_TEST_CASE("GetSessionName with the id of a session that was left returns NotFound")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins the FSessionsCommon::GetSessionName error after the Null LAN sessions implementation clears a left session");
	}

	const FName SessionName("SessionsNullNameLeft");
	FAccountId AccountId;
	FOnlineSessionId SessionId;

	GetLoginPipeline({ AccountId })
		.EmplaceAsyncLambda([&AccountId, &SessionName](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
			{
				SessionsNullNameTests::CreateSession(MoveTemp(Promise), Services, AccountId, SessionName, ESessionJoinPolicy::Public);
			})
		.EmplaceLambda([&SessionName, &SessionId](const IOnlineServicesPtr& Services)
			{
				// Positive control: the id resolves to its name before the leave
				ISessionsPtr SessionsInterface = Services->GetSessionsInterface();
				SessionId = SessionsNullNameTests::FindSessionId(SessionsInterface, SessionName);
				SessionsNullNameTests::CheckSessionName(SessionsInterface, SessionId, SessionName);
			})
		.EmplaceAsyncLambda([&AccountId, &SessionName](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
			{
				SessionsNullNameTests::LeaveSession(MoveTemp(Promise), Services, AccountId, SessionName);
			})
		.EmplaceLambda([&SessionId](const IOnlineServicesPtr& Services)
			{
				REQUIRE(SessionId.IsValid());

				// Pins current FSessionsCommon::GetSessionName behaviour (LeaveSession removes the name, so the old id has no name); open question for the plugin owner
				TOnlineResult<FGetSessionName> Result = Services->GetSessionsInterface()->GetSessionName({ SessionId });
				CHECK_OP_ERROR(Result, Errors::NotFound());
			});

	RunToCompletion();
}
