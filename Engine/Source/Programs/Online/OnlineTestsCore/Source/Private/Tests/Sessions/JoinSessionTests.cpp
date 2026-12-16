// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Helpers/Sessions/CreateSessionHelper.h"
#include "Helpers/Sessions/FindSessionsHelper.h"
#include "Helpers/Sessions/LeaveSessionHelper.h"
#include "Helpers/Sessions/AddRemoveSessionMemberHelper.h"
#include "Helpers/Sessions/JoinSessionHelper.h"
#include "Helpers/Sessions/UpdateSessionSettingsHelper.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Online/OnlineServicesLog.h"
#include "EOSShared.h"
#include "Helpers/LambdaStep.h"
#include "Helpers/TickForTime.h"

#define SESSIONS_TAG "[suite_sessions]"
#define EG_SESSIONS_JOINSESSIONS_TAG SESSIONS_TAG "[joinsession]"
#define EG_SESSIONS_JOINSESSIONS_MULTIACCOUNT_TAG SESSIONS_TAG "[joinsession][MultiAccount]"
#define SESSIONS_TEST_CASE(x, ...) ONLINE_TEST_CASE(x, SESSIONS_TAG __VA_ARGS__)

// disable: N-29 ticket=FORT-1198512 review=2027-01-08
// The multi-account JoinSession error cases are verified on EpicGame and on Null (Windows, Linux); other services and platforms skip them.
static bool IsMultiAccountJoinErrorVerified(UE::Online::EOnlineServices Service)
{
	return Service == UE::Online::EOnlineServices::EpicGame || (Service == UE::Online::EOnlineServices::Null && (PLATFORM_WINDOWS || PLATFORM_LINUX));
}
static const char* const MultiAccountJoinErrorSkipReason = "EpicGame and Null on Windows and Linux only: not yet verified on other services or platforms";

SESSIONS_TEST_CASE("If I call JoinSession with an invalid account id, I get an error", EG_SESSIONS_JOINSESSIONS_TAG)
{
	FJoinSession::Params OpJoinParams;
	FJoinSessionHelper::FHelperParams JoinSessionHelperParams;
	JoinSessionHelperParams.OpParams = &OpJoinParams;
	JoinSessionHelperParams.OpParams->LocalAccountId = FAccountId();
	JoinSessionHelperParams.ExpectedError = TOnlineResult<FJoinSession>(Errors::InvalidParams());

	GetPipeline()
		.EmplaceStep<FJoinSessionHelper>(MoveTemp(JoinSessionHelperParams));

	RunToCompletion();
}

SESSIONS_TEST_CASE("If I call JoinSession with an invalid session id, I get an error", EG_SESSIONS_JOINSESSIONS_TAG)
{
	FAccountId AccountId;

	FJoinSession::Params OpJoinParams;
	FJoinSessionHelper::FHelperParams JoinSessionHelperParams;
	JoinSessionHelperParams.OpParams = &OpJoinParams;
	JoinSessionHelperParams.OpParams->SessionId = FOnlineSessionId();
	JoinSessionHelperParams.ExpectedError = TOnlineResult<FJoinSession>(Errors::InvalidParams());

	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });

	JoinSessionHelperParams.OpParams->LocalAccountId = AccountId;

	LoginPipeline
		.EmplaceStep<FJoinSessionHelper>(MoveTemp(JoinSessionHelperParams));

	RunToCompletion();
}

SESSIONS_TEST_CASE("If I call JoinSession with an empty session name, I get an error", EG_SESSIONS_JOINSESSIONS_TAG)
{
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogEOSSDK, ELogVerbosity::NoLogging);

	int32 TestAccountIndex = 7;
	FAccountId AccountId;

	FCreateSession::Params OpCreateParams;
	FCreateSessionHelper::FHelperParams CreateSessionHelperParams;
	CreateSessionHelperParams.OpParams = &OpCreateParams;
	CreateSessionHelperParams.OpParams->SessionName = TEXT("EmptySessionNameJoin");
	CreateSessionHelperParams.OpParams->bPresenceEnabled = false;
	CreateSessionHelperParams.OpParams->SessionSettings.SchemaName = TEXT("EmptySessionSchemaName");
	CreateSessionHelperParams.OpParams->SessionSettings.NumMaxConnections = 2;
	CreateSessionHelperParams.OpParams->bPresenceEnabled = true;

	FLeaveSession::Params OpLeaveParams;
	FLeaveSessionHelper::FHelperParams LeaveSessionHelperParams;
	LeaveSessionHelperParams.OpParams = &OpLeaveParams;
	LeaveSessionHelperParams.OpParams->SessionName = TEXT("EmptySessionNameJoin");
	LeaveSessionHelperParams.OpParams->bDestroySession = true;

	FJoinSession::Params OpJoinParams;
	FJoinSessionHelper::FHelperParams JoinSessionHelperParams;
	JoinSessionHelperParams.OpParams = &OpJoinParams;
	JoinSessionHelperParams.ExpectedError = TOnlineResult<FJoinSession>(Errors::InvalidParams());

	FTestPipeline& LoginPipeline = GetLoginPipeline(TestAccountIndex, { AccountId });

	CreateSessionHelperParams.OpParams->LocalAccountId = AccountId;
	JoinSessionHelperParams.OpParams->LocalAccountId = AccountId;
	LeaveSessionHelperParams.OpParams->LocalAccountId = AccountId;

	LoginPipeline
		.EmplaceStep<FCreateSessionHelper>(MoveTemp(CreateSessionHelperParams))
		.EmplaceLambda([&JoinSessionHelperParams](const IOnlineServicesPtr& OnlineSubsystem)
			{
				ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();
				TOnlineResult<FGetSessionByName> Result = SessionsInterface->GetSessionByName({ TEXT("EmptySessionNameJoin") });
				REQUIRE_OP(Result);

				JoinSessionHelperParams.OpParams->SessionId = Result.GetOkValue().Session->GetSessionId();
			})
		.EmplaceStep<FJoinSessionHelper>(MoveTemp(JoinSessionHelperParams))
		.EmplaceStep<FLeaveSessionHelper>(MoveTemp(LeaveSessionHelperParams));

	RunToCompletion();
}

// [findsessions_search]: needs a successful Null LAN search.
SESSIONS_TEST_CASE("If I call JoinSession with an name already in use, I get an error", EG_SESSIONS_JOINSESSIONS_MULTIACCOUNT_TAG "[findsessions_search]")
{
	if (!IsMultiAccountJoinErrorVerified(GetServiceType()))
	{
		SKIP(MultiAccountJoinErrorSkipReason);
	}

	LOG_SCOPE_VERBOSITY_OVERRIDE(LogEOSSDK, ELogVerbosity::NoLogging);

	int32 TestAccountIndex = 7;
	FAccountId FirstAccountId, SecondAccountId;

	FCreateSession::Params OpFirstCreateParams;
	FCreateSessionHelper::FHelperParams FirstCreateSessionHelperParams;
	FirstCreateSessionHelperParams.OpParams = &OpFirstCreateParams;
	FirstCreateSessionHelperParams.OpParams->SessionName = TEXT("SessionNameInUseJoin");
	FirstCreateSessionHelperParams.OpParams->SessionSettings.SchemaName = TEXT("SessionNameInUseSchemaName");
	FirstCreateSessionHelperParams.OpParams->SessionSettings.NumMaxConnections = 4;
	FirstCreateSessionHelperParams.OpParams->bPresenceEnabled = true;

	FCreateSession::Params OpSecondCreateParams;
	FCreateSessionHelper::FHelperParams SecondCreateSessionHelperParams;
	SecondCreateSessionHelperParams.OpParams = &OpSecondCreateParams;
	SecondCreateSessionHelperParams.OpParams->SessionName = TEXT("SessionNameInUseJoin1");
	SecondCreateSessionHelperParams.OpParams->bPresenceEnabled = false;
	SecondCreateSessionHelperParams.OpParams->SessionSettings.SchemaName = TEXT("SessionNameInUseSchemaName1");
	SecondCreateSessionHelperParams.OpParams->SessionSettings.NumMaxConnections = 4;

	// Friends Only for the second session, because otherwise it defaults to public.
	// For LAN sessions, we will try to host public ones and only 1 can be hosted at a time, which should be occupied by the first session.
	SecondCreateSessionHelperParams.OpParams->SessionSettings.JoinPolicy = ESessionJoinPolicy::FriendsOnly;

	FAddSessionMember::Params OpFirstAddParams;
	FAddSessionMemberHelper::FHelperParams FirstAddSessionMemberHelperParams;
	FirstAddSessionMemberHelperParams.OpParams = &OpFirstAddParams;
	FirstAddSessionMemberHelperParams.OpParams->SessionName = TEXT("SessionNameInUseJoin");

	FAddSessionMember::Params OpSecondAddParams;
	FAddSessionMemberHelper::FHelperParams SecondAddSessionMemberHelperParams;
	SecondAddSessionMemberHelperParams.OpParams = &OpSecondAddParams;
	SecondAddSessionMemberHelperParams.OpParams->SessionName = TEXT("SessionNameInUseJoin1");

	FFindSessions::Params OpFirstFindParams;
	FFindSessionsHelper::FHelperParams FirstFindSessionsHelperParams;
	FirstFindSessionsHelperParams.OpParams = &OpFirstFindParams;
	FirstFindSessionsHelperParams.OpParams->MaxResults = 2;

	FFindSessions::Params OpSecondFindParams;
	FFindSessionsHelper::FHelperParams SecondFindSessionsHelperParams;
	SecondFindSessionsHelperParams.OpParams = &OpSecondFindParams;
	SecondFindSessionsHelperParams.OpParams->MaxResults = 2;

	FJoinSession::Params OpJoinParams;
	FJoinSessionHelper::FHelperParams JoinSessionHelperParams;
	JoinSessionHelperParams.OpParams = &OpJoinParams;
	JoinSessionHelperParams.OpParams->SessionName = TEXT("SessionNameInUseJoin");
	JoinSessionHelperParams.ExpectedError = TOnlineResult<FJoinSession>(Errors::InvalidState());

	FLeaveSession::Params OpFirstLeaveParams;
	FLeaveSessionHelper::FHelperParams FirstLeaveSessionHelperParams;
	FirstLeaveSessionHelperParams.OpParams = &OpFirstLeaveParams;
	FirstLeaveSessionHelperParams.OpParams->SessionName = TEXT("SessionNameInUseJoin");
	FirstLeaveSessionHelperParams.OpParams->bDestroySession = true;

	FLeaveSession::Params OpSecondLeaveParams;
	FLeaveSessionHelper::FHelperParams SecondLeaveSessionHelperParams;
	SecondLeaveSessionHelperParams.OpParams = &OpSecondLeaveParams;
	SecondLeaveSessionHelperParams.OpParams->SessionName = TEXT("SessionNameInUseJoin1");
	SecondLeaveSessionHelperParams.OpParams->bDestroySession = true;

	FTestPipeline& LoginPipeline = GetLoginPipeline(TestAccountIndex, { FirstAccountId, SecondAccountId });

	FirstCreateSessionHelperParams.OpParams->LocalAccountId = FirstAccountId;
	SecondCreateSessionHelperParams.OpParams->LocalAccountId = FirstAccountId;

	FirstAddSessionMemberHelperParams.OpParams->LocalAccountId = FirstAccountId;
	SecondAddSessionMemberHelperParams.OpParams->LocalAccountId = FirstAccountId;

	FirstFindSessionsHelperParams.OpParams->LocalAccountId = SecondAccountId;
	SecondFindSessionsHelperParams.OpParams->LocalAccountId = SecondAccountId;

	JoinSessionHelperParams.OpParams->LocalAccountId = SecondAccountId;
	JoinSessionHelperParams.ExpectedError = TOnlineResult<FJoinSession>(Errors::InvalidState());

	FirstLeaveSessionHelperParams.OpParams->LocalAccountId = FirstAccountId;
	SecondLeaveSessionHelperParams.OpParams->LocalAccountId = FirstAccountId;

	constexpr uint32_t ExpectedSessionsFound = 1;

	LoginPipeline
		.EmplaceStep<FCreateSessionHelper>(MoveTemp(FirstCreateSessionHelperParams))
		.EmplaceStep<FCreateSessionHelper>(MoveTemp(SecondCreateSessionHelperParams))
		.EmplaceStep<FAddSessionMemberHelper>(MoveTemp(FirstAddSessionMemberHelperParams))
		.EmplaceStep<FAddSessionMemberHelper>(MoveTemp(SecondAddSessionMemberHelperParams))
		.EmplaceLambda([&FirstFindSessionsHelperParams](const IOnlineServicesPtr& OnlineSubsystem)
			{
				ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();
				TOnlineResult<FGetSessionByName> Result = SessionsInterface->GetSessionByName({ TEXT("SessionNameInUseJoin") });
				REQUIRE_OP(Result);

				FirstFindSessionsHelperParams.OpParams->SessionId = Result.GetOkValue().Session->GetSessionId();
			})
		.EmplaceLambda([&JoinSessionHelperParams, &SecondFindSessionsHelperParams](const IOnlineServicesPtr& OnlineSubsystem)
			{
				ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();
				TOnlineResult<FGetSessionByName> Result = SessionsInterface->GetSessionByName({ TEXT("SessionNameInUseJoin1") });
				REQUIRE_OP(Result);

				FOnlineSessionId SessionId = Result.GetOkValue().Session->GetSessionId();

				JoinSessionHelperParams.OpParams->SessionId = SessionId;
				SecondFindSessionsHelperParams.OpParams->SessionId = SessionId;

			})
		.EmplaceStep<FFindSessionsHelper>(MoveTemp(FirstFindSessionsHelperParams), ExpectedSessionsFound)
		.EmplaceStep<FFindSessionsHelper>(MoveTemp(SecondFindSessionsHelperParams), ExpectedSessionsFound)
		.EmplaceStep<FJoinSessionHelper>(MoveTemp(JoinSessionHelperParams))
		.EmplaceStep<FLeaveSessionHelper>(MoveTemp(FirstLeaveSessionHelperParams))
		.EmplaceStep<FLeaveSessionHelper>(MoveTemp(SecondLeaveSessionHelperParams));

	RunToCompletion();
}

SESSIONS_TEST_CASE("If I call JoinSession with a valid but unregistered session id, I get an error", EG_SESSIONS_JOINSESSIONS_MULTIACCOUNT_TAG)
{
	if (GetServiceType() != UE::Online::EOnlineServices::EpicGame)
	{
		SKIP("EpicGame only: relies on EOS server-side session lookup after the session is destroyed");
	}

	LOG_SCOPE_VERBOSITY_OVERRIDE(LogEOSSDK, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogOnlineServices, ELogVerbosity::NoLogging);

	int32 TestAccountIndex = 7;
	FAccountId FirstAccountId, SecondAccountId;

	FCreateSession::Params OpCreateParams;
	FCreateSessionHelper::FHelperParams CreateSessionHelperParams;
	CreateSessionHelperParams.OpParams = &OpCreateParams;
	CreateSessionHelperParams.OpParams->SessionName = TEXT("SessionIdNotFoundJoinName");
	CreateSessionHelperParams.OpParams->bPresenceEnabled = true;
	CreateSessionHelperParams.OpParams->SessionSettings.SchemaName = TEXT("IdNotFoundSchemaName");
	CreateSessionHelperParams.OpParams->SessionSettings.NumMaxConnections = 2;

	FFindSessions::Params OpFirstFindParams;
	FFindSessionsHelper::FHelperParams FirstFindSessionsHelperParams;
	FirstFindSessionsHelperParams.OpParams = &OpFirstFindParams;
	FirstFindSessionsHelperParams.OpParams->MaxResults = 1;

	FFindSessions::Params OpSecondFindParams;
	FFindSessionsHelper::FHelperParams SecondFindSessionsHelperParams;
	SecondFindSessionsHelperParams.OpParams = &OpSecondFindParams;
	SecondFindSessionsHelperParams.OpParams->MaxResults = 1;
	SecondFindSessionsHelperParams.ExpectedError = TOnlineResult<FFindSessions>(Errors::NotFound());

	FJoinSession::Params OpFirstJoinParams;
	FJoinSessionHelper::FHelperParams FirstJoinSessionHelperParams;
	FirstJoinSessionHelperParams.OpParams = &OpFirstJoinParams;
	FirstJoinSessionHelperParams.OpParams->SessionName = TEXT("SessionIdNotFoundJoinName2");
	FirstJoinSessionHelperParams.OpParams->bPresenceEnabled = true;

	FJoinSession::Params OpSecondJoinParams;
	FJoinSessionHelper::FHelperParams SecondJoinSessionHelperParams;
	SecondJoinSessionHelperParams.OpParams = &OpSecondJoinParams;
	SecondJoinSessionHelperParams.OpParams->SessionName = TEXT("SessionIdNotFoundJoinName3");
	SecondJoinSessionHelperParams.ExpectedError = TOnlineResult<FJoinSession>(Errors::NotFound());

	FLeaveSession::Params OpFirstLeaveParams;
	FLeaveSessionHelper::FHelperParams FirstLeaveSessionHelperParams;
	FirstLeaveSessionHelperParams.OpParams = &OpFirstLeaveParams;
	FirstLeaveSessionHelperParams.OpParams->SessionName = TEXT("SessionIdNotFoundJoinName");
	FirstLeaveSessionHelperParams.OpParams->bDestroySession = true;

	FLeaveSession::Params OpSecondLeaveParams;
	FLeaveSessionHelper::FHelperParams SecondLeaveSessionHelperParams;
	SecondLeaveSessionHelperParams.OpParams = &OpSecondLeaveParams;
	SecondLeaveSessionHelperParams.OpParams->SessionName = TEXT("SessionIdNotFoundJoinName");
	SecondLeaveSessionHelperParams.ExpectedError = TOnlineResult<FLeaveSession>(Errors::InvalidState());

	FTestPipeline& LoginPipeline = GetLoginPipeline(TestAccountIndex, { FirstAccountId, SecondAccountId });

	CreateSessionHelperParams.OpParams->LocalAccountId = FirstAccountId;

	FirstFindSessionsHelperParams.OpParams->LocalAccountId = SecondAccountId;
	SecondFindSessionsHelperParams.OpParams->LocalAccountId = SecondAccountId;

	FirstJoinSessionHelperParams.OpParams->LocalAccountId = SecondAccountId;
	SecondJoinSessionHelperParams.OpParams->LocalAccountId = SecondAccountId;

	FirstLeaveSessionHelperParams.OpParams->LocalAccountId = FirstAccountId;
	SecondLeaveSessionHelperParams.OpParams->LocalAccountId = SecondAccountId;

	constexpr uint32_t ExpectedSessionsFound = 1;

	LoginPipeline
		.EmplaceStep<FCreateSessionHelper>(MoveTemp(CreateSessionHelperParams))
		.EmplaceLambda([&FirstJoinSessionHelperParams, &SecondJoinSessionHelperParams, &FirstFindSessionsHelperParams, &SecondFindSessionsHelperParams](const IOnlineServicesPtr& OnlineSubsystem)
			{
				ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();
				TOnlineResult<FGetSessionByName> Result = SessionsInterface->GetSessionByName({ TEXT("SessionIdNotFoundJoinName") });
				REQUIRE_OP(Result);

				FOnlineSessionId SessionId = Result.GetOkValue().Session->GetSessionId();

				FirstFindSessionsHelperParams.OpParams->SessionId = SessionId;
				SecondFindSessionsHelperParams.OpParams->SessionId = SessionId;

				FirstJoinSessionHelperParams.OpParams->SessionId = SessionId;
				SecondJoinSessionHelperParams.OpParams->SessionId = SessionId;
			})
		.EmplaceStep<FFindSessionsHelper>(MoveTemp(FirstFindSessionsHelperParams), ExpectedSessionsFound)
		.EmplaceStep<FJoinSessionHelper>(MoveTemp(FirstJoinSessionHelperParams))
		.EmplaceStep<FLeaveSessionHelper>(MoveTemp(FirstLeaveSessionHelperParams))
		.EmplaceStep<FFindSessionsHelper>(MoveTemp(SecondFindSessionsHelperParams))
		.EmplaceStep<FLeaveSessionHelper>(MoveTemp(SecondLeaveSessionHelperParams))
		.EmplaceStep<FJoinSessionHelper>(MoveTemp(SecondJoinSessionHelperParams));

	RunToCompletion();
}

// [findsessions_search]: needs a successful Null LAN search.
SESSIONS_TEST_CASE("If I call JoinSession for a session I'm already registered in, I get an error", EG_SESSIONS_JOINSESSIONS_MULTIACCOUNT_TAG "[findsessions_search]")
{
	if (!IsMultiAccountJoinErrorVerified(GetServiceType()))
	{
		SKIP(MultiAccountJoinErrorSkipReason);
	}

	FAccountId FirstAccountId, SecondAccountId;

	FCreateSession::Params OpCreateParams;
	FCreateSessionHelper::FHelperParams CreateSessionHelperParams;
	CreateSessionHelperParams.OpParams = &OpCreateParams;
	CreateSessionHelperParams.OpParams->SessionName = TEXT("AlreadyInSessionJoinName");
	CreateSessionHelperParams.OpParams->SessionSettings.SchemaName = TEXT("AlreadyInSchemaName");
	CreateSessionHelperParams.OpParams->SessionSettings.NumMaxConnections = 4;
	CreateSessionHelperParams.OpParams->bPresenceEnabled = true;

	FAddSessionMember::Params OpAddParams;
	FAddSessionMemberHelper::FHelperParams AddSessionMemberHelperParams;
	AddSessionMemberHelperParams.OpParams = &OpAddParams;
	AddSessionMemberHelperParams.OpParams->SessionName = TEXT("AlreadyInSessionJoinName");

	FFindSessions::Params OpFindParams;
	FFindSessionsHelper::FHelperParams FindSessionsHelperParams;
	FindSessionsHelperParams.OpParams = &OpFindParams;
	FindSessionsHelperParams.OpParams->MaxResults = 1;

	FJoinSession::Params OpFirstJoinParams;
	FJoinSessionHelper::FHelperParams FirstJoinSessionHelperParams;
	FirstJoinSessionHelperParams.OpParams = &OpFirstJoinParams;
	FirstJoinSessionHelperParams.OpParams->SessionName = TEXT("AlreadyInSessionJoinName2");

	FJoinSession::Params OpSecondJoinParams;
	FJoinSessionHelper::FHelperParams SecondJoinSessionHelperParams;
	SecondJoinSessionHelperParams.OpParams = &OpSecondJoinParams;
	SecondJoinSessionHelperParams.OpParams->SessionName = TEXT("AlreadyInSessionJoinName3");
	SecondJoinSessionHelperParams.ExpectedError = TOnlineResult<FJoinSession>(Errors::AccessDenied());

	FLeaveSession::Params OpLeaveParams;
	FLeaveSessionHelper::FHelperParams LeaveSessionHelperParams;
	LeaveSessionHelperParams.OpParams = &OpLeaveParams;
	LeaveSessionHelperParams.OpParams->SessionName = TEXT("AlreadyInSessionJoinName");
	LeaveSessionHelperParams.OpParams->bDestroySession = true;

	FTestPipeline& LoginPipeline = GetLoginPipeline({ FirstAccountId, SecondAccountId });

	CreateSessionHelperParams.OpParams->LocalAccountId = FirstAccountId;
	AddSessionMemberHelperParams.OpParams->LocalAccountId = SecondAccountId;

	FirstJoinSessionHelperParams.OpParams->LocalAccountId = SecondAccountId;
	SecondJoinSessionHelperParams.OpParams->LocalAccountId = SecondAccountId;
	LeaveSessionHelperParams.OpParams->LocalAccountId = FirstAccountId;

	FindSessionsHelperParams.OpParams->LocalAccountId = SecondAccountId;

	constexpr uint32_t ExpectedSessionsFound = 1;

	LoginPipeline
		.EmplaceStep<FCreateSessionHelper>(MoveTemp(CreateSessionHelperParams))
		.EmplaceLambda([&FirstJoinSessionHelperParams, &SecondJoinSessionHelperParams, &FindSessionsHelperParams](const IOnlineServicesPtr& OnlineSubsystem)
			{
				ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();
				TOnlineResult<FGetSessionByName> Result = SessionsInterface->GetSessionByName({ TEXT("AlreadyInSessionJoinName") });
				REQUIRE_OP(Result);

				FOnlineSessionId SessionId = Result.GetOkValue().Session->GetSessionId();

				FirstJoinSessionHelperParams.OpParams->SessionId = SessionId;
				SecondJoinSessionHelperParams.OpParams->SessionId = SessionId;
				FindSessionsHelperParams.OpParams->SessionId = SessionId;
			})
		.EmplaceStep<FFindSessionsHelper>(MoveTemp(FindSessionsHelperParams), ExpectedSessionsFound)
		.EmplaceStep<FJoinSessionHelper>(MoveTemp(FirstJoinSessionHelperParams))
		.EmplaceStep<FAddSessionMemberHelper>(MoveTemp(AddSessionMemberHelperParams))
		.EmplaceStep<FJoinSessionHelper>(MoveTemp(SecondJoinSessionHelperParams))
		.EmplaceStep<FLeaveSessionHelper>(MoveTemp(LeaveSessionHelperParams));

	RunToCompletion();
}

// [findsessions_search]: needs a successful Null LAN search.
SESSIONS_TEST_CASE("If I call JoinSession for a session that is not joinable, I get an error", EG_SESSIONS_JOINSESSIONS_MULTIACCOUNT_TAG "[findsessions_search]")
{
	if (!IsMultiAccountJoinErrorVerified(GetServiceType()))
	{
		SKIP(MultiAccountJoinErrorSkipReason);
	}

	int32 TestAccountIndex = 7;
	FAccountId FirstAccountId, SecondAccountId;

	FCreateSession::Params OpCreateParams;
	FCreateSessionHelper::FHelperParams CreateSessionHelperParams;
	CreateSessionHelperParams.OpParams = &OpCreateParams;
	CreateSessionHelperParams.OpParams->bPresenceEnabled = true;
	CreateSessionHelperParams.OpParams->SessionName = TEXT("SessionNotJoinableName");
	CreateSessionHelperParams.OpParams->SessionSettings.SchemaName = TEXT("NotJoinableSchemaName");
	CreateSessionHelperParams.OpParams->SessionSettings.NumMaxConnections = 2;
	CreateSessionHelperParams.OpParams->SessionSettings.bAllowNewMembers = true;

	FUpdateSessionSettings::Params OpUpdateParams;
	FUpdateSessionSettingsHelper::FHelperParams UpdateSessionSettingsHelperParams;
	UpdateSessionSettingsHelperParams.OpParams = &OpUpdateParams;
	UpdateSessionSettingsHelperParams.OpParams->SessionName = TEXT("SessionNotJoinableName");
	UpdateSessionSettingsHelperParams.OpParams->Mutations.bAllowNewMembers = false;
	UpdateSessionSettingsHelperParams.OpParams->Mutations.JoinPolicy = ESessionJoinPolicy::InviteOnly;

	FLeaveSession::Params OpLeaveParams;
	FLeaveSessionHelper::FHelperParams LeaveSessionHelperParams;
	LeaveSessionHelperParams.OpParams = &OpLeaveParams;
	LeaveSessionHelperParams.OpParams->SessionName = TEXT("SessionNotJoinableName");
	LeaveSessionHelperParams.OpParams->bDestroySession = true;

	FFindSessions::Params OpFindParams;
	FFindSessionsHelper::FHelperParams FindSessionsHelperParams;
	FindSessionsHelperParams.OpParams = &OpFindParams;
	FindSessionsHelperParams.OpParams->MaxResults = 1;

	FJoinSession::Params OpJoinParams;
	FJoinSessionHelper::FHelperParams JoinSessionHelperParams;
	JoinSessionHelperParams.OpParams = &OpJoinParams;
	JoinSessionHelperParams.OpParams->SessionName = TEXT("SessionNotJoinableName1");
	JoinSessionHelperParams.ExpectedError = TOnlineResult<FJoinSession>(Errors::AccessDenied());

	FTestPipeline& LoginPipeline = GetLoginPipeline(TestAccountIndex, { FirstAccountId, SecondAccountId });

	CreateSessionHelperParams.OpParams->LocalAccountId = FirstAccountId;
	UpdateSessionSettingsHelperParams.OpParams->LocalAccountId = FirstAccountId;
	FindSessionsHelperParams.OpParams->LocalAccountId = SecondAccountId;
	JoinSessionHelperParams.OpParams->LocalAccountId = SecondAccountId;
	LeaveSessionHelperParams.OpParams->LocalAccountId = FirstAccountId;

	constexpr uint32_t ExpectedSessionsFound = 1;

	LoginPipeline
		.EmplaceStep<FCreateSessionHelper>(MoveTemp(CreateSessionHelperParams))
		.EmplaceLambda([&FindSessionsHelperParams, &JoinSessionHelperParams](const IOnlineServicesPtr& OnlineSubsystem)
			{
				ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();
				TOnlineResult<FGetSessionByName> Result = SessionsInterface->GetSessionByName({ TEXT("SessionNotJoinableName") });
				REQUIRE_OP(Result);

				FOnlineSessionId SessionId = Result.GetOkValue().Session->GetSessionId();

				FindSessionsHelperParams.OpParams->SessionId = SessionId;
				JoinSessionHelperParams.OpParams->SessionId = SessionId;
			})
		.EmplaceStep<FFindSessionsHelper>(MoveTemp(FindSessionsHelperParams), ExpectedSessionsFound)
		.EmplaceStep<FUpdateSessionSettingsHelper>(MoveTemp(UpdateSessionSettingsHelperParams))
		.EmplaceStep<FJoinSessionHelper>(MoveTemp(JoinSessionHelperParams))
		.EmplaceStep<FLeaveSessionHelper>(MoveTemp(LeaveSessionHelperParams));

	RunToCompletion();
}

SESSIONS_TEST_CASE("If I call JoinSession with presence enabled when there is already a presence session, I get an error", EG_SESSIONS_JOINSESSIONS_TAG)
{
	FAccountId AccountId;

	FCreateSession::Params OpCreateParams;
	FCreateSessionHelper::FHelperParams CreateSessionHelperParams;
	CreateSessionHelperParams.OpParams = &OpCreateParams;
	CreateSessionHelperParams.OpParams->bPresenceEnabled = true;
	CreateSessionHelperParams.OpParams->SessionName = TEXT("PresenceJoinName");
	CreateSessionHelperParams.OpParams->SessionSettings.SchemaName = TEXT("PresenceJoinSchemaName");
	CreateSessionHelperParams.OpParams->SessionSettings.NumMaxConnections = 2;
	CreateSessionHelperParams.OpParams->SessionSettings.bAllowNewMembers = true;

	FLeaveSession::Params OpLeaveParams;
	FLeaveSessionHelper::FHelperParams LeaveSessionHelperParams;
	LeaveSessionHelperParams.OpParams = &OpLeaveParams;
	LeaveSessionHelperParams.OpParams->SessionName = TEXT("PresenceJoinName");
	LeaveSessionHelperParams.OpParams->bDestroySession = true;

	FJoinSession::Params OpJoinParams;
	FJoinSessionHelper::FHelperParams JoinSessionHelperParams;
	JoinSessionHelperParams.OpParams = &OpJoinParams;
	JoinSessionHelperParams.OpParams->SessionName = TEXT("PresenceJoinName2");
	JoinSessionHelperParams.OpParams->bPresenceEnabled = true;
	JoinSessionHelperParams.ExpectedError = TOnlineResult<FJoinSession>(Errors::InvalidState());

	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });

	CreateSessionHelperParams.OpParams->LocalAccountId = AccountId;
	LeaveSessionHelperParams.OpParams->LocalAccountId = AccountId;
	JoinSessionHelperParams.OpParams->LocalAccountId = AccountId;

	LoginPipeline
		.EmplaceStep<FCreateSessionHelper>(MoveTemp(CreateSessionHelperParams))
		.EmplaceLambda([&JoinSessionHelperParams](const IOnlineServicesPtr& OnlineSubsystem)
			{
				ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();
				TOnlineResult<FGetSessionByName> Result = SessionsInterface->GetSessionByName({ TEXT("PresenceJoinName") });
				REQUIRE_OP(Result);

				JoinSessionHelperParams.OpParams->SessionId = Result.GetOkValue().Session->GetSessionId();
			})
		.EmplaceStep<FJoinSessionHelper>(MoveTemp(JoinSessionHelperParams))
		.EmplaceStep<FLeaveSessionHelper>(MoveTemp(LeaveSessionHelperParams));

	RunToCompletion();
}

namespace
{
	// State for the valid JoinSession cases below. Lives in the test case scope: the helpers keep pointers to the Op params.
	struct FValidJoinSessionCase
	{
		FName OwnerSessionName;
		FName JoinSessionName;
		FName SchemaName;
		FAccountId OwnerAccountId;
		FAccountId JoinerAccountId;
		FOnlineSessionId SessionId;
		// EpicGame filters FindSessions by SessionId on the server, so exactly one result; Null sets this false (see AddValidJoinSessionSteps).
		bool bExactFoundCount = true;
		// Null sets this true: the joiner calls AddSessionMember on its own JoinSessionName; EpicGame keeps false and uses OwnerSessionName (see AddValidJoinSessionSteps).
		bool bJoinerRegistersOnOwnName = false;
		// The EpicGame-only valid case sets this false (see there); the owner is still checked after CreateSession in every case.
		bool bCheckOwnerAfterJoin = true;

		FCreateSession::Params OpCreateParams;
		FFindSessions::Params OpFindParams;
		FJoinSession::Params OpJoinParams;
		FAddSessionMember::Params OpAddParams;
		FLeaveSession::Params OpJoinerLeaveParams;
		FLeaveSession::Params OpOwnerLeaveParams;

		FOnlineEventDelegateHandle SessionJoinedHandle;
		TArray<FSessionJoined> SessionJoinedEvents;
	};

	// Checks a session reference the joiner gets back after the join: same session, and owner unchanged when bCheckOwnerAfterJoin.
	template <typename OpType>
	void CheckJoinedSession(const TOnlineResult<OpType>& Result, const FValidJoinSessionCase& Case)
	{
		CHECK_OP(Result);
		if (Result.IsOk())
		{
			CHECK(Result.GetOkValue().Session->GetSessionId() == Case.SessionId);
			if (Case.bCheckOwnerAfterJoin)
			{
				CHECK(Result.GetOkValue().Session->GetOwnerAccountId() == Case.OwnerAccountId);
			}
		}
	}

	// Owner creates a public session, joiner finds and joins it under its own local name, then both clean up.
	// Call after GetLoginPipeline has filled OwnerAccountId / JoinerAccountId.
	void AddValidJoinSessionSteps(FTestPipeline& Pipeline, FValidJoinSessionCase& Case)
	{
		FCreateSessionHelper::FHelperParams CreateSessionHelperParams;
		CreateSessionHelperParams.OpParams = &Case.OpCreateParams;
		CreateSessionHelperParams.OpParams->LocalAccountId = Case.OwnerAccountId;
		CreateSessionHelperParams.OpParams->SessionName = Case.OwnerSessionName;
		CreateSessionHelperParams.OpParams->bPresenceEnabled = true;
		CreateSessionHelperParams.OpParams->SessionSettings.SchemaName = Case.SchemaName;
		CreateSessionHelperParams.OpParams->SessionSettings.NumMaxConnections = 4;

		FFindSessionsHelper::FHelperParams FindSessionsHelperParams;
		FindSessionsHelperParams.OpParams = &Case.OpFindParams;
		FindSessionsHelperParams.OpParams->LocalAccountId = Case.JoinerAccountId;
		FindSessionsHelperParams.OpParams->MaxResults = 10;

		FJoinSessionHelper::FHelperParams JoinSessionHelperParams;
		JoinSessionHelperParams.OpParams = &Case.OpJoinParams;
		JoinSessionHelperParams.OpParams->LocalAccountId = Case.JoinerAccountId;
		JoinSessionHelperParams.OpParams->SessionName = Case.JoinSessionName;

		// JoinSession does not add members. EpicGame registers through the owner's session name (the existing 'already registered' case does the same); on Null the joiner adds itself on its own name.
		FAddSessionMemberHelper::FHelperParams AddSessionMemberHelperParams;
		AddSessionMemberHelperParams.OpParams = &Case.OpAddParams;
		AddSessionMemberHelperParams.OpParams->LocalAccountId = Case.JoinerAccountId;
		AddSessionMemberHelperParams.OpParams->SessionName = Case.bJoinerRegistersOnOwnName ? Case.JoinSessionName : Case.OwnerSessionName;

		FLeaveSessionHelper::FHelperParams JoinerLeaveSessionHelperParams;
		JoinerLeaveSessionHelperParams.OpParams = &Case.OpJoinerLeaveParams;
		JoinerLeaveSessionHelperParams.OpParams->LocalAccountId = Case.JoinerAccountId;
		JoinerLeaveSessionHelperParams.OpParams->SessionName = Case.JoinSessionName;
		JoinerLeaveSessionHelperParams.OpParams->bDestroySession = false;

		FLeaveSessionHelper::FHelperParams OwnerLeaveSessionHelperParams;
		OwnerLeaveSessionHelperParams.OpParams = &Case.OpOwnerLeaveParams;
		OwnerLeaveSessionHelperParams.OpParams->LocalAccountId = Case.OwnerAccountId;
		OwnerLeaveSessionHelperParams.OpParams->SessionName = Case.OwnerSessionName;
		OwnerLeaveSessionHelperParams.OpParams->bDestroySession = true;

		constexpr uint32 ExpectedSessionsFound = 1;

		Pipeline
			.EmplaceStep<FCreateSessionHelper>(MoveTemp(CreateSessionHelperParams))
			.EmplaceLambda([&Case](const IOnlineServicesPtr& OnlineSubsystem)
				{
					ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();
					TOnlineResult<FGetSessionByName> Result = SessionsInterface->GetSessionByName({ Case.OwnerSessionName });
					REQUIRE_OP(Result);

					Case.SessionId = Result.GetOkValue().Session->GetSessionId();
					CHECK(Result.GetOkValue().Session->GetOwnerAccountId() == Case.OwnerAccountId);

					Case.OpFindParams.SessionId = Case.SessionId;
					Case.OpJoinParams.SessionId = Case.SessionId;

					// Control: the joiner's local name is not in use before the join.
					TOnlineResult<FGetSessionByName> JoinNameResult = SessionsInterface->GetSessionByName({ Case.JoinSessionName });
					CHECK(JoinNameResult.IsError());
					if (JoinNameResult.IsError())
					{
						CHECK(JoinNameResult.GetErrorValue() == Errors::ErrorCode::Common::NotFound);
					}

					// Subscribe before FindSessions / JoinSession so the OnSessionJoined broadcast from JoinSessionImpl is caught.
					Case.SessionJoinedHandle = SessionsInterface->OnSessionJoined().Add([&Case](const FSessionJoined& Event)
						{
							Case.SessionJoinedEvents.Add(Event);
						});
				});

		if (Case.bExactFoundCount)
		{
			Pipeline.EmplaceStep<FFindSessionsHelper>(MoveTemp(FindSessionsHelperParams), ExpectedSessionsFound);
		}
		else
		{
			// Null: FindSessions also queries the real LAN without a SessionId filter, so other hosts on the subnet can add results; check 'contains', not an exact count.
			Pipeline.EmplaceAsyncLambda([&Case](FAsyncLambdaResult Promise, const IOnlineServicesPtr& OnlineSubsystem)
				{
					ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();
					SessionsInterface->FindSessions(MoveTemp(Case.OpFindParams))
						.OnComplete([&Case, Promise = MoveTemp(Promise)](const TOnlineResult<FFindSessions>& Result)
							{
								// CHECK, not REQUIRE: this runs inside the sessions implementation's TFuture continuations.
								CHECK_OP(Result);
								if (Result.IsOk())
								{
									CHECK(Result.GetOkValue().FoundSessionIds.Contains(Case.SessionId));
								}
								Promise->SetValue(true);
							});
				});
		}

		Pipeline
			.EmplaceStep<FJoinSessionHelper>(MoveTemp(JoinSessionHelperParams))
			.EmplaceLambda([&Case](const IOnlineServicesPtr& OnlineSubsystem)
				{
					ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();

					// OnSessionJoined fired exactly once, for the joiner and the joined session.
					CHECK(Case.SessionJoinedEvents.Num() == 1);
					if (Case.SessionJoinedEvents.Num() == 1)
					{
						CHECK(Case.SessionJoinedEvents[0].LocalAccountId == Case.JoinerAccountId);
						CHECK(Case.SessionJoinedEvents[0].SessionId == Case.SessionId);
					}

					// The joiner's local name now resolves to the joined session; lookup by id works; the owner is unchanged.
					CheckJoinedSession(SessionsInterface->GetSessionByName({ Case.JoinSessionName }), Case);
					CheckJoinedSession(SessionsInterface->GetSessionById({ Case.SessionId }), Case);

					// The owner's name still resolves to the same session.
					CheckJoinedSession(SessionsInterface->GetSessionByName({ Case.OwnerSessionName }), Case);
				})
			.EmplaceStep<FAddSessionMemberHelper>(MoveTemp(AddSessionMemberHelperParams))
			.EmplaceLambda([&Case](const IOnlineServicesPtr& OnlineSubsystem)
				{
					ISessionsPtr SessionsInterface = OnlineSubsystem->GetSessionsInterface();

					// Both local names resolve to the same session object in this process, so the joiner shows as a member through either.
					for (const FName& SessionName : { Case.JoinSessionName, Case.OwnerSessionName })
					{
						TOnlineResult<FGetSessionByName> Result = SessionsInterface->GetSessionByName({ SessionName });
						CheckJoinedSession(Result, Case);
						if (Result.IsOk())
						{
							CHECK(Result.GetOkValue().Session->GetSessionMembers().Contains(Case.JoinerAccountId));
						}
					}

					Case.SessionJoinedHandle.Unbind();
					// AddSessionMember must not fire OnSessionJoined again.
					CHECK(Case.SessionJoinedEvents.Num() == 1);
				})
			.EmplaceStep<FLeaveSessionHelper>(MoveTemp(JoinerLeaveSessionHelperParams))
			.EmplaceStep<FLeaveSessionHelper>(MoveTemp(OwnerLeaveSessionHelperParams));
	}
}

SESSIONS_TEST_CASE("If I call JoinSession with valid information, the operation completes successfully", EG_SESSIONS_JOINSESSIONS_MULTIACCOUNT_TAG)
{
	if (GetServiceType() != UE::Online::EOnlineServices::EpicGame)
	{
		SKIP("EpicGame only: EOS FindSessions filters by SessionId on the server; Null runs the LAN twin below");
	}

	FValidJoinSessionCase Case;
	Case.OwnerSessionName = TEXT("SessionValidJoinName");
	Case.JoinSessionName = TEXT("SessionValidJoinName2");
	Case.SchemaName = TEXT("ValidJoinSchemaName");
	// EpicGame: sessions built from search results report no owner (UE-421901), so the owner is checked only before FindSessions here; the hidden SessionsBug_JoinSessionReal case pins it.
	Case.bCheckOwnerAfterJoin = false;

	FTestPipeline& LoginPipeline = GetLoginPipeline({ Case.OwnerAccountId, Case.JoinerAccountId });

	AddValidJoinSessionSteps(LoginPipeline, Case);

	RunToCompletion();
}

// FSessionEpicGame built from a search result does not set OwnerAccountId, so the owner is lost after FindSessions (UE-421901).
SESSIONS_TEST_CASE("If I call JoinSession with valid information, the joined session still reports its owner", "[.EpicGame][.][SessionsBug_JoinSessionReal]")
{
	FValidJoinSessionCase Case;
	Case.OwnerSessionName = TEXT("BugSessionValidJoinName");
	Case.JoinSessionName = TEXT("BugSessionValidJoinName2");
	Case.SchemaName = TEXT("BugValidJoinSchemaName");
	Case.bCheckOwnerAfterJoin = true;

	FTestPipeline& LoginPipeline = GetLoginPipeline({ Case.OwnerAccountId, Case.JoinerAccountId });

	AddValidJoinSessionSteps(LoginPipeline, Case);

	RunToCompletion();
}

// Null twin of the EpicGame-only valid JoinSession case above (it skips on other services), so the Null run covers the same flow.
// [findsessions_search]: needs a successful Null LAN search.
SESSIONS_TEST_CASE("If I call JoinSession with valid information on a local LAN session, the operation completes successfully", EG_SESSIONS_JOINSESSIONS_TAG "[findsessions_search]")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only; EpicGame runs the EpicGame-only valid JoinSession case, other services have no valid-join case yet.");
	}

	FValidJoinSessionCase Case;
	Case.OwnerSessionName = TEXT("NullSessionValidJoinName");
	Case.JoinSessionName = TEXT("NullSessionValidJoinName2");
	Case.SchemaName = TEXT("NullValidJoinSchemaName");
	Case.bExactFoundCount = false;
	Case.bJoinerRegistersOnOwnName = true;

	FTestPipeline& LoginPipeline = GetLoginPipeline({ Case.OwnerAccountId, Case.JoinerAccountId });

	AddValidJoinSessionSteps(LoginPipeline, Case);

	RunToCompletion();
}
