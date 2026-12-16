// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

#include "TestDriver.h"
#include "TestUtilities.h"

#include "OnlineSubsystemCatchHelper.h"
#include "OnlineSubsystemTypes.h"
#include "Interfaces/OnlineIdentityInterface.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"

#include "Helpers/Session/SessionCreateSessionHelper.h"
#include "Helpers/Session/SessionDestroySessionHelper.h"

// Null-only OSSv1 FindSessionById, GetVoiceChatRoomName and RemovePlayerFromSession cases. [.NULL] keeps them
// from being generated for other subsystems, and each case also skips at runtime when it is not running on Null.
// FOnlineSessionNull::FindSessionById runs the completion delegate inside the call, so the delegate count is
// checked right after the call returns.
// GetVoiceChatRoomName and RemovePlayerFromSession are not overridden by FOnlineSessionNull; the IOnlineSession
// defaults log a Warning on LogOnlineSession, so the call is wrapped in a scoped override to Error.
// Sessions advertise but are not LAN and allow no presence join, so no LAN beacon is started.

#define SESSION_TAG "[suite_session]"
#define EG_SESSION_NULL_FINDBYID_TAG SESSION_TAG "[session_null_findbyid][.NULL]"

#define SESSION_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, SESSION_TAG __VA_ARGS__)

#define SESSION_NULL_FINDBYID_REQUIRE_NULL() \
	if (GetSubsystem() != TEXT("NULL")) \
	{ \
		SKIP("Null-only case: expectations pin FOnlineSessionNull / IOnlineSession default behaviour"); \
	}

namespace SessionNullFindByIdTests
{
	static FName MakeSessionName(const TCHAR* Prefix)
	{
		return FName(FString::Printf(TEXT("%s_%s"), Prefix, *FTestUtilities::GetUniqueTestString()));
	}

	/** Advertising, no presence join and no LAN, so no LAN beacon is started. */
	static FOnlineSessionSettings MakeHostSettings()
	{
		FOnlineSessionSettings Settings;
		Settings.NumPublicConnections = 3;
		Settings.bIsLANMatch = false;
		Settings.bShouldAdvertise = true;
		Settings.bAllowJoinViaPresence = false;
		Settings.bAllowJoinViaPresenceFriendsOnly = false;
		return Settings;
	}

	/** Destroys the named session if it still exists, so a failed REQUIRE or a timeout does not leave it behind. */
	static void DestroyLeftoverSession(IOnlineSubsystem* OnlineSubsystem, FName SessionName)
	{
		if (OnlineSubsystem == nullptr)
		{
			return;
		}
		IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
		if (SessionInt.IsValid() && SessionInt->GetNamedSession(SessionName) != nullptr)
		{
			SessionInt->DestroySession(SessionName);
		}
	}

	/** What a FindSessionById completion delegate reported. The defaults are the opposite of the expected Null values, so an un-fired delegate fails every check. */
	struct FFindRecord
	{
		int32 NumCalls = 0;
		int32 LocalUserNum = -1;
		bool bWasSuccessful = true;
		bool bResultValid = true;
	};

	static FOnSingleSessionResultCompleteDelegate MakeFindDelegate(const TSharedRef<FFindRecord>& Record)
	{
		return FOnSingleSessionResultCompleteDelegate::CreateLambda([Record](int32 LocalUserNum, bool bWasSuccessful, const FOnlineSessionSearchResult& SearchResult)
			{
				++Record->NumCalls;
				Record->LocalUserNum = LocalUserNum;
				Record->bWasSuccessful = bWasSuccessful;
				Record->bResultValid = SearchResult.IsValid();
			});
	}

	static FUniqueNetIdRef RequireLocalUserId(IOnlineSubsystem* OnlineSubsystem, int32 LocalUserNum)
	{
		IOnlineIdentityPtr IdentityInt = OnlineSubsystem->GetIdentityInterface();
		REQUIRE(IdentityInt.IsValid());
		FUniqueNetIdPtr LocalUserId = IdentityInt->GetUniquePlayerId(LocalUserNum);
		REQUIRE(LocalUserId.IsValid());
		return LocalUserId.ToSharedRef();
	}

	static bool ContainsPlayer(const FNamedOnlineSession& Session, const FUniqueNetId& PlayerId)
	{
		return Session.RegisteredPlayers.ContainsByPredicate([&PlayerId](const FUniqueNetIdRef& Registered) { return *Registered == PlayerId; });
	}
}

SESSION_TEST_CASE("SubsystemNull. Verify FindSessionById for a session the user created returns true and reports an invalid result once inside the call", EG_SESSION_NULL_FINDBYID_TAG)
{
	SESSION_NULL_FINDBYID_REQUIRE_NULL();
	using namespace SessionNullFindByIdTests;

	const int32 LocalUserNum = 0;
	const FName SessionName = MakeSessionName(TEXT("NullFindByIdOwn"));
	ON_SCOPE_EXIT{ DestroyLeftoverSession(GetSubsystemPtr(), SessionName); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, SessionName, MakeHostSettings())
		.EmplaceLambda([SessionName, LocalUserNum](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				const FUniqueNetIdRef LocalUserId = RequireLocalUserId(OnlineSubsystem, LocalUserNum);

				// Positive control: the created session is found by name and has a valid session id.
				FNamedOnlineSession* Session = SessionInt->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				REQUIRE(Session->SessionInfo.IsValid());
				REQUIRE(Session->SessionInfo->IsValid());
				const FUniqueNetId& SessionId = Session->SessionInfo->GetSessionId();
				REQUIRE(SessionId.IsValid());

				TSharedRef<FFindRecord> Record = MakeShared<FFindRecord>();
				// Pins current FOnlineSessionNull::FindSessionById: ignores all ids, fires (0, false, empty result) inside the call, returns true.
				const bool bResult = SessionInt->FindSessionById(*LocalUserId, SessionId, *LocalUserId, MakeFindDelegate(Record));

				CHECK(bResult == true);
				REQUIRE(Record->NumCalls == 1);
				CHECK(Record->LocalUserNum == 0);
				CHECK(Record->bWasSuccessful == false);
				CHECK(Record->bResultValid == false);

				// The session is still there after the call.
				CHECK(SessionInt->GetNamedSession(SessionName) != nullptr);
			})
		.EmplaceStep<FSessionDestroySessionStep>(SessionName);

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify FindSessionById for a made-up session id and an invalid friend id returns true and reports an invalid result once inside the call", EG_SESSION_NULL_FINDBYID_TAG)
{
	SESSION_NULL_FINDBYID_REQUIRE_NULL();
	using namespace SessionNullFindByIdTests;

	const int32 LocalUserNum = 0;
	const FString MadeUpIdString = FString::Printf(TEXT("NullFindByIdMadeUp_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));

	GetLoginPipeline(1)
		.EmplaceLambda([MadeUpIdString, LocalUserNum](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				const FUniqueNetIdRef LocalUserId = RequireLocalUserId(OnlineSubsystem, LocalUserNum);

				// Positive control: the made-up string gives a valid session id carrying that string.
				FUniqueNetIdPtr MadeUpSessionId = SessionInt->CreateSessionIdFromString(MadeUpIdString);
				REQUIRE(MadeUpSessionId.IsValid());
				REQUIRE(MadeUpSessionId->IsValid());
				CHECK(MadeUpSessionId->ToString() == MadeUpIdString);
				// The friend id is the empty string id, which is not valid.
				const FUniqueNetIdStringRef& InvalidFriendId = FUniqueNetIdString::EmptyId();
				REQUIRE(!InvalidFriendId->IsValid());

				TSharedRef<FFindRecord> Record = MakeShared<FFindRecord>();
				// Pins current FOnlineSessionNull::FindSessionById: ignores all ids, fires (0, false, empty result) inside the call, returns true.
				const bool bResult = SessionInt->FindSessionById(*LocalUserId, *MadeUpSessionId, *InvalidFriendId, MakeFindDelegate(Record));

				CHECK(bResult == true);
				REQUIRE(Record->NumCalls == 1);
				// Null hard-codes 0; this case cannot detect an id-to-user mapping.
				CHECK(Record->LocalUserNum == 0);
				CHECK(Record->bWasSuccessful == false);
				CHECK(Record->bResultValid == false);
			});

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify GetVoiceChatRoomName returns an empty string for an existing and an unknown session name", EG_SESSION_NULL_FINDBYID_TAG)
{
	SESSION_NULL_FINDBYID_REQUIRE_NULL();
	using namespace SessionNullFindByIdTests;

	const int32 LocalUserNum = 0;
	const FName SessionName = MakeSessionName(TEXT("NullFindByIdVoice"));
	const FName UnknownSessionName = MakeSessionName(TEXT("NullFindByIdVoiceUnknown"));
	ON_SCOPE_EXIT{ DestroyLeftoverSession(GetSubsystemPtr(), SessionName); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, SessionName, MakeHostSettings())
		.EmplaceLambda([SessionName, UnknownSessionName, LocalUserNum](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());

				// Positive control: one name is an existing session, the other is not.
				REQUIRE(SessionInt->GetNamedSession(SessionName) != nullptr);
				REQUIRE(SessionInt->GetNamedSession(UnknownSessionName) == nullptr);

				FString ExistingRoomName(TEXT("NotCleared"));
				FString UnknownRoomName(TEXT("NotCleared"));
				{
					LOG_SCOPE_VERBOSITY_OVERRIDE(LogOnlineSession, ELogVerbosity::Error);
					// Pins current GetVoiceChatRoomName on Null (IOnlineSession default: Warning, returns empty).
					ExistingRoomName = SessionInt->GetVoiceChatRoomName(LocalUserNum, SessionName);
					UnknownRoomName = SessionInt->GetVoiceChatRoomName(LocalUserNum, UnknownSessionName);
				}

				CHECK(ExistingRoomName.IsEmpty());
				CHECK(UnknownRoomName.IsEmpty());
			})
		.EmplaceStep<FSessionDestroySessionStep>(SessionName);

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify RemovePlayerFromSession leaves a registered player and the session state unchanged", EG_SESSION_NULL_FINDBYID_TAG)
{
	SESSION_NULL_FINDBYID_REQUIRE_NULL();
	using namespace SessionNullFindByIdTests;

	const int32 LocalUserNum = 0;
	const FName SessionName = MakeSessionName(TEXT("NullFindByIdRemove"));
	ON_SCOPE_EXIT{ DestroyLeftoverSession(GetSubsystemPtr(), SessionName); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, SessionName, MakeHostSettings())
		.EmplaceLambda([SessionName, LocalUserNum](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				const FUniqueNetIdRef LocalUserId = RequireLocalUserId(OnlineSubsystem, LocalUserNum);

				// Positive control: RegisterPlayer puts the player in RegisteredPlayers.
				FNamedOnlineSession* Session = SessionInt->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				REQUIRE(!ContainsPlayer(*Session, *LocalUserId));
				REQUIRE(SessionInt->RegisterPlayer(SessionName, *LocalUserId, false));
				Session = SessionInt->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				REQUIRE(ContainsPlayer(*Session, *LocalUserId));
				const int32 NumPlayersBefore = Session->RegisteredPlayers.Num();
				const int32 NumOpenPublicBefore = Session->NumOpenPublicConnections;
				const EOnlineSessionState::Type StateBefore = SessionInt->GetSessionState(SessionName);

				{
					LOG_SCOPE_VERBOSITY_OVERRIDE(LogOnlineSession, ELogVerbosity::Error);
					// Pins current RemovePlayerFromSession on Null (IOnlineSession default: Warning, no-op).
					SessionInt->RemovePlayerFromSession(LocalUserNum, SessionName, *LocalUserId);
				}

				Session = SessionInt->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				CHECK(ContainsPlayer(*Session, *LocalUserId));
				CHECK(Session->RegisteredPlayers.Num() == NumPlayersBefore);
				CHECK(Session->NumOpenPublicConnections == NumOpenPublicBefore);
				CHECK(SessionInt->GetSessionState(SessionName) == StateBefore);
			})
		.EmplaceStep<FSessionDestroySessionStep>(SessionName);

	RunToCompletion();
}

#endif // PLATFORM_DESKTOP
