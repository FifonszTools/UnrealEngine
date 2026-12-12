// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

#include "TestDriver.h"
#include "TestUtilities.h"

#include "OnlineSubsystemCatchHelper.h"
#include "Interfaces/OnlineIdentityInterface.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Misc/ScopeExit.h"

#include "Helpers/Session/SessionCreateSessionHelper.h"
#include "Helpers/Session/SessionDestroySessionHelper.h"

// Null-only OSSv1 CreateSessionIdFromString / StartMatchmaking / CancelMatchmaking / GetNumSessions /
// GetSessionSettings cases. [.NULL] keeps them from being generated for other subsystems, and each case
// also skips at runtime when it is not running on Null.
// FOnlineSessionNull fires the matchmaking delegates inside the call, so the delegate count is checked
// right after the call returns, and the delegate is cleared in the same step.
// FOnlineSessionNull logs each unsupported matchmaking call on LogOnlineSession at Warning level, so the
// step overrides LogOnlineSession to Error around the call and a scoped override restores it.
// Sessions advertise but are not LAN and allow no presence join, so FOnlineSessionNull::NeedsToAdvertise
// is false and no LAN beacon is started.

#define SESSION_TAG "[suite_session]"
#define EG_SESSION_MISC_NULL_TAG SESSION_TAG "[sessionmiscnull][.NULL]"

#define SESSION_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, SESSION_TAG __VA_ARGS__)

#define SESSION_MISC_NULL_REQUIRE_NULL() \
	if (GetSubsystem() != TEXT("NULL")) \
	{ \
		SKIP("Null-only case: expectations pin FOnlineSessionNull behaviour"); \
	}

namespace SessionNullMiscTests
{
	static const FName CustomSettingKey(TEXT("SESSIONMISCNULL_KEY"));
	static const FString CustomSettingValue(TEXT("SessionMiscNullValue"));

	static FName MakeSessionName(const TCHAR* Prefix)
	{
		return FName(FString::Printf(TEXT("%s_%s"), Prefix, *FTestUtilities::GetUniqueTestString()));
	}

	/** Non-default capacity and advertising, no presence join and no LAN, so no LAN beacon is started. */
	static FOnlineSessionSettings MakeHostSettings()
	{
		FOnlineSessionSettings Settings;
		Settings.NumPublicConnections = 3;
		Settings.bIsLANMatch = false;
		Settings.bShouldAdvertise = true;
		Settings.bAllowJoinViaPresence = false;
		Settings.bAllowJoinViaPresenceFriendsOnly = false;
		Settings.Set(CustomSettingKey, CustomSettingValue, EOnlineDataAdvertisementType::ViaOnlineService);
		return Settings;
	}

	/** Destroys any of the named sessions that still exist, so a failed REQUIRE or a timeout does not leave them behind. */
	static void DestroyRemainingSessions(IOnlineSubsystem* OnlineSubsystem, const TArray<FName>& SessionNames)
	{
		if (OnlineSubsystem == nullptr)
		{
			return;
		}
		IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
		if (!SessionInt.IsValid())
		{
			return;
		}
		for (const FName& SessionName : SessionNames)
		{
			if (SessionInt->GetNamedSession(SessionName) != nullptr)
			{
				SessionInt->DestroySession(SessionName);
			}
		}
	}

	/** What a matchmaking delegate reported. */
	struct FDelegateRecord
	{
		int32 NumCalls = 0;
		FName SessionName = NAME_None;
		bool bWasSuccessful = true;
	};

	/** Builds a matchmaking delegate body that counts calls and stores the last arguments in Record. */
	static TFunction<void(FName, bool)> MakeRecordingLambda(const TSharedRef<FDelegateRecord>& Record)
	{
		return [Record](FName SessionName, bool bWasSuccessful)
		{
			++Record->NumCalls;
			Record->SessionName = SessionName;
			Record->bWasSuccessful = bWasSuccessful;
		};
	}
}

SESSION_TEST_CASE("SubsystemNull. Verify CreateSessionIdFromString wraps a non-empty string and returns null for an empty one", EG_SESSION_MISC_NULL_TAG)
{
	SESSION_MISC_NULL_REQUIRE_NULL();

	GetLoginPipeline(1)
		.EmplaceLambda([](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());

				const FString IdString = FString::Printf(TEXT("SessionMiscNullId_%s"), *FTestUtilities::GetUniqueTestString());
				const FString OtherIdString = IdString + TEXT("_Other");

				// Positive: a non-empty string gives a valid id carrying that string.
				FUniqueNetIdPtr SessionId = SessionInt->CreateSessionIdFromString(IdString);
				REQUIRE(SessionId.IsValid());
				CHECK(SessionId->IsValid());
				CHECK(SessionId->ToString() == IdString);

				// Two calls with the same string compare equal; a different string does not.
				FUniqueNetIdPtr SameSessionId = SessionInt->CreateSessionIdFromString(IdString);
				FUniqueNetIdPtr OtherSessionId = SessionInt->CreateSessionIdFromString(OtherIdString);
				REQUIRE(SameSessionId.IsValid());
				REQUIRE(OtherSessionId.IsValid());
				CHECK(SameSessionId != SessionId);
				CHECK(*SameSessionId == *SessionId);
				CHECK(OtherSessionId->ToString() == OtherIdString);
				CHECK(!(*OtherSessionId == *SessionId));

				// Negative: an empty string gives a null pointer.
				// Pins current FOnlineSessionNull::CreateSessionIdFromString behaviour; open question for the subsystem owner.
				FUniqueNetIdPtr EmptySessionId = SessionInt->CreateSessionIdFromString(FString());
				CHECK(!EmptySessionId.IsValid());
			});

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify StartMatchmaking returns false, reports failure once and creates no named session", EG_SESSION_MISC_NULL_TAG)
{
	SESSION_MISC_NULL_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName HostSessionName = SessionNullMiscTests::MakeSessionName(TEXT("NullMiscMatchHost"));
	const FName MatchSessionName = SessionNullMiscTests::MakeSessionName(TEXT("NullMiscMatch"));
	ON_SCOPE_EXIT{ SessionNullMiscTests::DestroyRemainingSessions(GetSubsystemPtr(), { MatchSessionName, HostSessionName }); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, HostSessionName, SessionNullMiscTests::MakeHostSettings())
		.EmplaceLambda([&HostSessionName, &MatchSessionName, LocalUserNum](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				IOnlineIdentityPtr IdentityInt = OnlineSubsystem->GetIdentityInterface();
				REQUIRE(SessionInt.IsValid());
				REQUIRE(IdentityInt.IsValid());
				FUniqueNetIdPtr LocalUserId = IdentityInt->GetUniquePlayerId(LocalUserNum);
				REQUIRE(LocalUserId.IsValid());
				REQUIRE(SessionInt->GetNamedSession(MatchSessionName) == nullptr);

				TSharedRef<SessionNullMiscTests::FDelegateRecord> Record = MakeShared<SessionNullMiscTests::FDelegateRecord>();
				FDelegateHandle Handle = SessionInt->AddOnMatchmakingCompleteDelegate_Handle(FOnMatchmakingCompleteDelegate::CreateLambda(SessionNullMiscTests::MakeRecordingLambda(Record)));

				TArray<FUniqueNetIdRef> LocalPlayers;
				LocalPlayers.Add(LocalUserId.ToSharedRef());
				TSharedRef<FOnlineSessionSearch> SearchSettings = MakeShared<FOnlineSessionSearch>();
				bool bResult = true;
				{
					LOG_SCOPE_VERBOSITY_OVERRIDE(LogOnlineSession, ELogVerbosity::Error);
					// Pins current FOnlineSessionNull::StartMatchmaking behaviour (unsupported: delegate fired with false inside the call); open question for the subsystem owner.
					bResult = SessionInt->StartMatchmaking(LocalPlayers, MatchSessionName, SessionNullMiscTests::MakeHostSettings(), SearchSettings);
				}
				SessionInt->ClearOnMatchmakingCompleteDelegate_Handle(Handle);

				CHECK(bResult == false);
				CHECK(Record->NumCalls == 1);
				CHECK(Record->SessionName == MatchSessionName);
				CHECK(Record->bWasSuccessful == false);

				// Negative: no session under the matchmaking name.
				CHECK(SessionInt->GetNamedSession(MatchSessionName) == nullptr);
				CHECK(SessionInt->GetSessionState(MatchSessionName) == EOnlineSessionState::NoSession);
				// Positive control: the session this case created is still found.
				FNamedOnlineSession* HostSession = SessionInt->GetNamedSession(HostSessionName);
				REQUIRE(HostSession != nullptr);
				CHECK(HostSession->SessionName == HostSessionName);
			})
		.EmplaceStep<FSessionDestroySessionStep>(HostSessionName);

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify CancelMatchmaking by local user number returns false and reports failure once", EG_SESSION_MISC_NULL_TAG)
{
	SESSION_MISC_NULL_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName HostSessionName = SessionNullMiscTests::MakeSessionName(TEXT("NullMiscCancelNumHost"));
	ON_SCOPE_EXIT{ SessionNullMiscTests::DestroyRemainingSessions(GetSubsystemPtr(), { HostSessionName }); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, HostSessionName, SessionNullMiscTests::MakeHostSettings())
		.EmplaceLambda([&HostSessionName, LocalUserNum](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());

				TSharedRef<SessionNullMiscTests::FDelegateRecord> Record = MakeShared<SessionNullMiscTests::FDelegateRecord>();
				FDelegateHandle Handle = SessionInt->AddOnCancelMatchmakingCompleteDelegate_Handle(FOnCancelMatchmakingCompleteDelegate::CreateLambda(SessionNullMiscTests::MakeRecordingLambda(Record)));

				bool bResult = true;
				{
					LOG_SCOPE_VERBOSITY_OVERRIDE(LogOnlineSession, ELogVerbosity::Error);
					// Pins current FOnlineSessionNull::CancelMatchmaking (local user number) behaviour (unsupported: delegate fired with false inside the call); open question for the subsystem owner.
					bResult = SessionInt->CancelMatchmaking(LocalUserNum, HostSessionName);
				}
				SessionInt->ClearOnCancelMatchmakingCompleteDelegate_Handle(Handle);

				CHECK(bResult == false);
				CHECK(Record->NumCalls == 1);
				CHECK(Record->SessionName == HostSessionName);
				CHECK(Record->bWasSuccessful == false);

				// Positive control: the session this case created is untouched by the cancel.
				FNamedOnlineSession* HostSession = SessionInt->GetNamedSession(HostSessionName);
				REQUIRE(HostSession != nullptr);
				CHECK(HostSession->SessionName == HostSessionName);
			})
		.EmplaceStep<FSessionDestroySessionStep>(HostSessionName);

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify CancelMatchmaking by user id returns false and reports failure once", EG_SESSION_MISC_NULL_TAG)
{
	SESSION_MISC_NULL_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName HostSessionName = SessionNullMiscTests::MakeSessionName(TEXT("NullMiscCancelIdHost"));
	ON_SCOPE_EXIT{ SessionNullMiscTests::DestroyRemainingSessions(GetSubsystemPtr(), { HostSessionName }); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, HostSessionName, SessionNullMiscTests::MakeHostSettings())
		.EmplaceLambda([&HostSessionName, LocalUserNum](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				IOnlineIdentityPtr IdentityInt = OnlineSubsystem->GetIdentityInterface();
				REQUIRE(SessionInt.IsValid());
				REQUIRE(IdentityInt.IsValid());
				FUniqueNetIdPtr LocalUserId = IdentityInt->GetUniquePlayerId(LocalUserNum);
				REQUIRE(LocalUserId.IsValid());

				TSharedRef<SessionNullMiscTests::FDelegateRecord> Record = MakeShared<SessionNullMiscTests::FDelegateRecord>();
				FDelegateHandle Handle = SessionInt->AddOnCancelMatchmakingCompleteDelegate_Handle(FOnCancelMatchmakingCompleteDelegate::CreateLambda(SessionNullMiscTests::MakeRecordingLambda(Record)));

				bool bResult = true;
				{
					LOG_SCOPE_VERBOSITY_OVERRIDE(LogOnlineSession, ELogVerbosity::Error);
					// Pins current FOnlineSessionNull::CancelMatchmaking (user id) behaviour (unsupported: delegate fired with false inside the call); open question for the subsystem owner.
					bResult = SessionInt->CancelMatchmaking(*LocalUserId, HostSessionName);
				}
				SessionInt->ClearOnCancelMatchmakingCompleteDelegate_Handle(Handle);

				CHECK(bResult == false);
				CHECK(Record->NumCalls == 1);
				CHECK(Record->SessionName == HostSessionName);
				CHECK(Record->bWasSuccessful == false);

				// Positive control: the session this case created is untouched by the cancel.
				FNamedOnlineSession* HostSession = SessionInt->GetNamedSession(HostSessionName);
				REQUIRE(HostSession != nullptr);
				CHECK(HostSession->SessionName == HostSessionName);
			})
		.EmplaceStep<FSessionDestroySessionStep>(HostSessionName);

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify GetNumSessions goes up by one on CreateSession and back on DestroySession", EG_SESSION_MISC_NULL_TAG)
{
	SESSION_MISC_NULL_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName HostSessionName = SessionNullMiscTests::MakeSessionName(TEXT("NullMiscCount"));
	int32 NumSessionsBefore = -1;
	ON_SCOPE_EXIT{ SessionNullMiscTests::DestroyRemainingSessions(GetSubsystemPtr(), { HostSessionName }); };

	GetLoginPipeline(1)
		.EmplaceLambda([&HostSessionName, &NumSessionsBefore](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				REQUIRE(SessionInt->GetNamedSession(HostSessionName) == nullptr);
				NumSessionsBefore = SessionInt->GetNumSessions();
			})
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, HostSessionName, SessionNullMiscTests::MakeHostSettings())
		.EmplaceLambda([&NumSessionsBefore](IOnlineSubsystem* OnlineSubsystem)
			{
				CHECK(OnlineSubsystem->GetSessionInterface()->GetNumSessions() == NumSessionsBefore + 1);
			})
		.EmplaceStep<FSessionDestroySessionStep>(HostSessionName)
		.EmplaceLambda([&HostSessionName, &NumSessionsBefore](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				CHECK(SessionInt->GetNamedSession(HostSessionName) == nullptr);
				CHECK(SessionInt->GetNumSessions() == NumSessionsBefore);
			});

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify GetSessionSettings returns the creation settings and nullptr for an unknown name", EG_SESSION_MISC_NULL_TAG)
{
	SESSION_MISC_NULL_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName HostSessionName = SessionNullMiscTests::MakeSessionName(TEXT("NullMiscSettings"));
	const FName UnknownSessionName = SessionNullMiscTests::MakeSessionName(TEXT("NullMiscSettingsUnknown"));
	ON_SCOPE_EXIT{ SessionNullMiscTests::DestroyRemainingSessions(GetSubsystemPtr(), { HostSessionName }); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, HostSessionName, SessionNullMiscTests::MakeHostSettings())
		.EmplaceLambda([&HostSessionName, &UnknownSessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());

				// Positive: the created session's settings are the ones passed to CreateSession.
				FOnlineSessionSettings* Settings = SessionInt->GetSessionSettings(HostSessionName);
				REQUIRE(Settings != nullptr);
				CHECK(Settings->NumPublicConnections == 3);
				CHECK(Settings->bIsLANMatch == false);
				CHECK(Settings->bShouldAdvertise == true);
				FString CustomValue;
				CHECK(Settings->Get(SessionNullMiscTests::CustomSettingKey, CustomValue));
				CHECK(CustomValue == SessionNullMiscTests::CustomSettingValue);
				// Pins current FOnlineSessionNull::GetSessionSettings behaviour (pointer into the named session); open question for the subsystem owner.
				FNamedOnlineSession* HostSession = SessionInt->GetNamedSession(HostSessionName);
				REQUIRE(HostSession != nullptr);
				CHECK(Settings == &HostSession->SessionSettings);

				// Negative: an unknown name gives nullptr.
				REQUIRE(SessionInt->GetNamedSession(UnknownSessionName) == nullptr);
				CHECK(SessionInt->GetSessionSettings(UnknownSessionName) == nullptr);
			})
		.EmplaceStep<FSessionDestroySessionStep>(HostSessionName);

	RunToCompletion();
}

#endif // PLATFORM_DESKTOP
