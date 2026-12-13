// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Helpers/LambdaStep.h"
#include "Online/OnlineServices.h"
#include "Online/SessionsCommon.h"
#include "OnlineCatchHelper.h"

#define SESSIONS_TAG "[suite_sessions]"
#define NULL_CONNECT_STRING_TAG SESSIONS_TAG "[nullconnectstring]"
#define SESSIONS_TEST_CASE(x, ...) ONLINE_TEST_CASE(x, SESSIONS_TAG __VA_ARGS__)

// GetResolvedConnectString, session path, as FOnlineServicesNull implements it: it looks the session id up in
// GetAllSessions for LocalAccountId and returns that session's CustomSettings[CONNECT_STRING_TAG]; every other
// outcome is InvalidParams. The interface docs promise no error codes, so every case here is Null only.
// The harness releases pipelines and destroys the services instance after each case (OnlineCatchHelper FinishInterfaceGate / RunToCompletion), which drops any session a failed step left.
namespace NullConnectStringTests
{

/** One session a case creates and leaves. */
struct FCaseSession
{
	FAccountId AccountId;
	FName SessionName;
	FOnlineSessionId SessionId;
};

FCustomSessionSettingsMap MakeConnectStringSettings(const FString& ConnectString)
{
	FCustomSessionSetting Setting;
	Setting.Data.Set(ConnectString);
	Setting.Visibility = ESchemaAttributeVisibility::Public;

	FCustomSessionSettingsMap CustomSettings;
	CustomSettings.Add(CONNECT_STRING_TAG, MoveTemp(Setting));
	return CustomSettings;
}

/** Creates Session.SessionName with CustomSettings, then records its id from GetSessionByName. */
void EmplaceCreateSession(FTestPipeline& Pipeline, FCaseSession& Session, const FCustomSessionSettingsMap& CustomSettings)
{
	Pipeline
		.EmplaceAsyncLambda([&Session, CustomSettings](FAsyncLambdaResult Promise, const IOnlineServicesPtr& OnlineSubsystem)
			{
				FCreateSession::Params OpCreateParams;
				OpCreateParams.LocalAccountId = Session.AccountId;
				OpCreateParams.SessionName = Session.SessionName;
				OpCreateParams.bPresenceEnabled = false;
				OpCreateParams.SessionSettings.SchemaName = FName("SchemaName");
				OpCreateParams.SessionSettings.NumMaxConnections = 2;
				// Not Public: Null hosts Public sessions on its LAN beacon, one at a time, and these cases don't need it.
				OpCreateParams.SessionSettings.JoinPolicy = ESessionJoinPolicy::InviteOnly;
				OpCreateParams.SessionSettings.CustomSettings = CustomSettings;

				ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();
				SessionsInterface->CreateSession(MoveTemp(OpCreateParams))
					.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<FCreateSession>& Result) mutable
					{
						// Completion callback: CHECK, not REQUIRE; a false result fails the step in FAsyncLambdaStep::Tick.
						CHECK_OP(Result);
						Promise->SetValue(Result.IsOk());
					});
			})
		.EmplaceLambda([&Session](const IOnlineServicesPtr& OnlineSubsystem)
			{
				ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();
				TOnlineResult<FGetSessionByName> Result = SessionsInterface->GetSessionByName({ Session.SessionName });
				REQUIRE_OP(Result);
				Session.SessionId = Result.GetOkValue().Session->GetSessionId();
				REQUIRE(Session.SessionId.IsValid());
			});
}

/** Leaves (and destroys) Session.SessionName, then confirms it is gone from GetAllSessions. */
void EmplaceLeaveSession(FTestPipeline& Pipeline, FCaseSession& Session)
{
	Pipeline
		.EmplaceAsyncLambda([&Session](FAsyncLambdaResult Promise, const IOnlineServicesPtr& OnlineSubsystem)
			{
				FLeaveSession::Params OpLeaveParams;
				OpLeaveParams.LocalAccountId = Session.AccountId;
				OpLeaveParams.SessionName = Session.SessionName;
				OpLeaveParams.bDestroySession = true;

				ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();
				SessionsInterface->LeaveSession(MoveTemp(OpLeaveParams))
					.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<FLeaveSession>& Result) mutable
					{
						CHECK_OP(Result);
						Promise->SetValue(Result.IsOk());
					});
			})
		.EmplaceLambda([&Session](const IOnlineServicesPtr& OnlineSubsystem)
			{
				ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();
				TOnlineResult<FGetAllSessions> Result = SessionsInterface->GetAllSessions({ Session.AccountId });
				REQUIRE_OP(Result);
				const FOnlineSessionId SessionId = Session.SessionId;
				REQUIRE_FALSE(Result.GetOkValue().Sessions.ContainsByPredicate([&SessionId](const TSharedRef<const ISession>& Listed) { return Listed->GetSessionId() == SessionId; }));
			});
}

TOnlineResult<FGetResolvedConnectString> ResolveSessionConnectString(const IOnlineServicesPtr& OnlineSubsystem, const FAccountId& AccountId, const FOnlineSessionId& SessionId)
{
	FGetResolvedConnectString::Params Params;
	Params.LocalAccountId = AccountId;
	Params.SessionId = SessionId;
	return OnlineSubsystem->GetResolvedConnectString(MoveTemp(Params));
}

/* NullConnectStringTests */ }

using namespace NullConnectStringTests;

SESSIONS_TEST_CASE("GetResolvedConnectString on Null with neither a lobby id nor a session id fails with InvalidParams", NULL_CONNECT_STRING_TAG)
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins the FOnlineServicesNull::GetResolvedConnectString result when no id is given");
	}

	FCaseSession Session;
	Session.SessionName = FName("NullConnectStringNoIdName");
	const FString ConnectString = TEXT("NullConnectString-NoId.Example:7101");

	FTestPipeline& LoginPipeline = GetLoginPipeline({ Session.AccountId });
	EmplaceCreateSession(LoginPipeline, Session, MakeConnectStringSettings(ConnectString));
	LoginPipeline.EmplaceLambda([&Session, &ConnectString](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Positive control: the same account with the session id resolves.
			TOnlineResult<FGetResolvedConnectString> WithSessionId = ResolveSessionConnectString(OnlineSubsystem, Session.AccountId, Session.SessionId);
			REQUIRE_OP(WithSessionId);
			CHECK(WithSessionId.GetOkValue().ResolvedConnectString.Equals(ConnectString, ESearchCase::CaseSensitive));

			// Pins current Null behaviour: FOnlineServicesNull::GetResolvedConnectString returns InvalidParams when neither LobbyId nor SessionId is valid. Update this case if Null changes it.
			FGetResolvedConnectString::Params NoIdParams;
			NoIdParams.LocalAccountId = Session.AccountId;
			TOnlineResult<FGetResolvedConnectString> NoId = OnlineSubsystem->GetResolvedConnectString(MoveTemp(NoIdParams));
			REQUIRE(NoId.IsError());
			CHECK(NoId.GetErrorValue() == Errors::InvalidParams());
		});
	EmplaceLeaveSession(LoginPipeline, Session);

	RunToCompletion();
}

SESSIONS_TEST_CASE("GetResolvedConnectString on Null returns the CONNECT_STRING custom setting of a session the account is in", NULL_CONNECT_STRING_TAG)
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins FOnlineServicesNull::GetResolvedConnectString reading the CONNECT_STRING custom session setting");
	}

	FCaseSession Session;
	Session.SessionName = FName("NullConnectStringSetName");
	const FString ConnectString = TEXT("NullConnectString-Set.Example:7102");

	FTestPipeline& LoginPipeline = GetLoginPipeline({ Session.AccountId });
	EmplaceCreateSession(LoginPipeline, Session, MakeConnectStringSettings(ConnectString));
	LoginPipeline.EmplaceLambda([&Session, &ConnectString](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Pins current Null behaviour: FOnlineServicesNull::GetResolvedConnectString returns CustomSettings[CONNECT_STRING_TAG] unchanged. Update this case if Null changes it.
			TOnlineResult<FGetResolvedConnectString> Result = ResolveSessionConnectString(OnlineSubsystem, Session.AccountId, Session.SessionId);
			REQUIRE_OP(Result);
			CHECK(Result.GetOkValue().ResolvedConnectString.Equals(ConnectString, ESearchCase::CaseSensitive));
		});
	EmplaceLeaveSession(LoginPipeline, Session);

	RunToCompletion();
}

SESSIONS_TEST_CASE("GetResolvedConnectString on Null for a session without the CONNECT_STRING setting fails with InvalidParams", NULL_CONNECT_STRING_TAG)
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins the FOnlineServicesNull::GetResolvedConnectString result for a session with no CONNECT_STRING setting");
	}

	FCaseSession Session;
	Session.SessionName = FName("NullConnectStringUnsetName");

	FTestPipeline& LoginPipeline = GetLoginPipeline({ Session.AccountId });
	EmplaceCreateSession(LoginPipeline, Session, FCustomSessionSettingsMap());
	LoginPipeline.EmplaceLambda([&Session](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Positive control: the session is one GetResolvedConnectString searches, i.e. in GetAllSessions for the account.
			ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();
			TOnlineResult<FGetAllSessions> AllSessions = SessionsInterface->GetAllSessions({ Session.AccountId });
			REQUIRE_OP(AllSessions);
			const FOnlineSessionId SessionId = Session.SessionId;
			const TSharedRef<const ISession>* Listed = AllSessions.GetOkValue().Sessions.FindByPredicate([&SessionId](const TSharedRef<const ISession>& Candidate) { return Candidate->GetSessionId() == SessionId; });
			REQUIRE(Listed != nullptr);
			// FSessionsLAN::AddLANSession replaces the settings (and the CONNECT_STRING the FSessionLAN constructor adds) with the CreateSession ones.
			CHECK_FALSE((*Listed)->GetSessionSettings().CustomSettings.Contains(CONNECT_STRING_TAG));

			// Pins current Null behaviour: FOnlineServicesNull::GetResolvedConnectString returns InvalidParams for a listed session with no CONNECT_STRING setting. Update this case if Null changes it.
			TOnlineResult<FGetResolvedConnectString> Result = ResolveSessionConnectString(OnlineSubsystem, Session.AccountId, Session.SessionId);
			REQUIRE(Result.IsError());
			CHECK(Result.GetErrorValue() == Errors::InvalidParams());
		});
	EmplaceLeaveSession(LoginPipeline, Session);

	RunToCompletion();
}

SESSIONS_TEST_CASE("GetResolvedConnectString on Null for a session id that was never created fails with InvalidParams", NULL_CONNECT_STRING_TAG)
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins the FOnlineServicesNull::GetResolvedConnectString result for an unknown session id");
	}

	FCaseSession Session;
	Session.SessionName = FName("NullConnectStringUnknownIdName");
	const FString ConnectString = TEXT("NullConnectString-UnknownId.Example:7104");

	// Valid (non-zero handle) but never issued: 0x00FFFFFF is the largest handle a TOnlineId holds, and the Null session
	// id registry issues handles 1, 2, 3... in creation order (TOnlineBasicIdRegistry::FindOrAddHandle).
	const FOnlineSessionId UnknownSessionId(UE::Online::EOnlineServices::Null, 0x00FFFFFF);

	FTestPipeline& LoginPipeline = GetLoginPipeline({ Session.AccountId });
	EmplaceCreateSession(LoginPipeline, Session, MakeConnectStringSettings(ConnectString));
	LoginPipeline.EmplaceLambda([&Session, &ConnectString, &UnknownSessionId](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Positive control: the same account resolves the session it is in.
			TOnlineResult<FGetResolvedConnectString> Known = ResolveSessionConnectString(OnlineSubsystem, Session.AccountId, Session.SessionId);
			REQUIRE_OP(Known);
			CHECK(Known.GetOkValue().ResolvedConnectString.Equals(ConnectString, ESearchCase::CaseSensitive));
			REQUIRE(Session.SessionId != UnknownSessionId);

			// Pins current Null behaviour: FOnlineServicesNull::GetResolvedConnectString returns InvalidParams for a session id not in GetAllSessions. Update this case if Null changes it.
			TOnlineResult<FGetResolvedConnectString> Unknown = ResolveSessionConnectString(OnlineSubsystem, Session.AccountId, UnknownSessionId);
			REQUIRE(Unknown.IsError());
			CHECK(Unknown.GetErrorValue() == Errors::InvalidParams());
		});
	EmplaceLeaveSession(LoginPipeline, Session);

	RunToCompletion();
}

SESSIONS_TEST_CASE("GetResolvedConnectString on Null for a session the account has left fails with InvalidParams", NULL_CONNECT_STRING_TAG)
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins the FOnlineServicesNull::GetResolvedConnectString result after LeaveSession");
	}

	FCaseSession Session;
	Session.SessionName = FName("NullConnectStringLeftName");
	const FString ConnectString = TEXT("NullConnectString-Left.Example:7105");

	FTestPipeline& LoginPipeline = GetLoginPipeline({ Session.AccountId });
	EmplaceCreateSession(LoginPipeline, Session, MakeConnectStringSettings(ConnectString));
	LoginPipeline.EmplaceLambda([&Session, &ConnectString](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Positive control before the leave.
			TOnlineResult<FGetResolvedConnectString> BeforeLeave = ResolveSessionConnectString(OnlineSubsystem, Session.AccountId, Session.SessionId);
			REQUIRE_OP(BeforeLeave);
			CHECK(BeforeLeave.GetOkValue().ResolvedConnectString.Equals(ConnectString, ESearchCase::CaseSensitive));
		});
	EmplaceLeaveSession(LoginPipeline, Session);
	LoginPipeline.EmplaceLambda([&Session](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Pins current Null behaviour: FOnlineServicesNull::GetResolvedConnectString returns InvalidParams once the account has left the session. Update this case if Null changes it.
			TOnlineResult<FGetResolvedConnectString> AfterLeave = ResolveSessionConnectString(OnlineSubsystem, Session.AccountId, Session.SessionId);
			REQUIRE(AfterLeave.IsError());
			CHECK(AfterLeave.GetErrorValue() == Errors::InvalidParams());
		});

	RunToCompletion();
}
