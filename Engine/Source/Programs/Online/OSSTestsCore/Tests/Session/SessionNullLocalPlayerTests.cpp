// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

#include "TestDriver.h"
#include "TestUtilities.h"

#include "OnlineSubsystemCatchHelper.h"
#include "Interfaces/OnlineIdentityInterface.h"
#include "Misc/ScopeExit.h"

#include "Helpers/Session/SessionCreateSessionHelper.h"
#include "Helpers/Session/SessionDestroySessionHelper.h"

// Null-only OSSv1 RegisterLocalPlayer / UnregisterLocalPlayer cases. [.NULL] keeps them from being generated for
// other subsystems, and each case also skips at runtime when it is not running on Null.
// FOnlineSessionNull::RegisterLocalPlayer / UnregisterLocalPlayer execute the delegate inside the call, so the
// delegate count is checked right after the call returns.
// Pins current Null behaviour (RegisterLocalPlayer / UnregisterLocalPlayer run the delegate inside the call with Success / true
// and change no session state; UE-421737). Update these cases if Null changes it.
// Sessions are not advertised, not LAN and use no presence, so no LAN beacon is started.

#define SESSION_TAG "[suite_session]"
#define EG_SESSION_NULL_LOCALPLAYER_TAG SESSION_TAG "[sessionnulllocalplayer][.NULL]"

#define SESSION_NULL_LOCALPLAYER_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, SESSION_TAG __VA_ARGS__)

#define SESSION_NULL_LOCALPLAYER_REQUIRE_NULL() \
	if (!GetSubsystem().Equals(TEXT("NULL"), ESearchCase::IgnoreCase)) \
	{ \
		SKIP("Null-only case: expectations pin FOnlineSessionNull behaviour"); \
	}

namespace SessionNullLocalPlayer
{
	static FName MakeSessionName(const TCHAR* Suffix)
	{
		return FName(FString::Printf(TEXT("SessionNullLocalPlayer_%s_%s"), Suffix, *FTestUtilities::GetUniqueTestString()));
	}

	static FString MakeIdString(const TCHAR* Suffix)
	{
		return FString::Printf(TEXT("SessionNullLocalPlayer_%s_%s"), Suffix, *FTestUtilities::GetUniqueTestString());
	}

	/** Not advertised, not LAN, no presence. */
	static FOnlineSessionSettings MakeSettings()
	{
		FOnlineSessionSettings Settings;
		Settings.NumPublicConnections = 3;
		Settings.NumPrivateConnections = 0;
		Settings.bShouldAdvertise = false;
		Settings.bIsLANMatch = false;
		Settings.bUsesPresence = false;
		Settings.bAllowJoinViaPresence = false;
		Settings.bAllowJoinViaPresenceFriendsOnly = false;
		return Settings;
	}

	/** Scope-exit backstop: destroys the session if a failed step left it behind, and warns if that destroy fails. */
	static void DestroyLeftoverSession(IOnlineSubsystem* OnlineSubsystem, FName SessionName)
	{
		if (OnlineSubsystem == nullptr)
		{
			return;
		}
		IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
		if (!SessionInt.IsValid() || SessionInt->GetNamedSession(SessionName) == nullptr)
		{
			return;
		}
		if (!SessionInt->DestroySession(SessionName))
		{
			UE_LOG_OSSTESTS(Warning, TEXT("Backstop DestroySession failed for leftover session %s"), *SessionName.ToString());
		}
	}

	/** What a RegisterLocalPlayer delegate reported. */
	struct FRegisterRecord
	{
		int32 NumCalls = 0;
		FUniqueNetIdPtr PlayerId;
		EOnJoinSessionCompleteResult::Type Result = EOnJoinSessionCompleteResult::UnknownError;
	};

	/** What an UnregisterLocalPlayer delegate reported. */
	struct FUnregisterRecord
	{
		int32 NumCalls = 0;
		FUniqueNetIdPtr PlayerId;
		bool bWasSuccessful = false;
	};

	static FOnRegisterLocalPlayerCompleteDelegate MakeRegisterDelegate(const TSharedRef<FRegisterRecord>& Record)
	{
		return FOnRegisterLocalPlayerCompleteDelegate::CreateLambda([Record](const FUniqueNetId& PlayerId, EOnJoinSessionCompleteResult::Type Result)
			{
				++Record->NumCalls;
				Record->PlayerId = PlayerId.AsShared();
				Record->Result = Result;
			});
	}

	static FOnUnregisterLocalPlayerCompleteDelegate MakeUnregisterDelegate(const TSharedRef<FUnregisterRecord>& Record)
	{
		return FOnUnregisterLocalPlayerCompleteDelegate::CreateLambda([Record](const FUniqueNetId& PlayerId, const bool bWasSuccessful)
			{
				++Record->NumCalls;
				Record->PlayerId = PlayerId.AsShared();
				Record->bWasSuccessful = bWasSuccessful;
			});
	}

	/** Checks the session's RegisteredPlayers is exactly ExpectedPlayers (same count, same ids in the same order). */
	static void CheckRegisteredPlayers(IOnlineSessionPtr SessionInt, FName SessionName, const TArray<FUniqueNetIdRef>& ExpectedPlayers)
	{
		FNamedOnlineSession* Session = SessionInt->GetNamedSession(SessionName);
		REQUIRE(Session != nullptr);
		REQUIRE(Session->RegisteredPlayers.Num() == ExpectedPlayers.Num());
		for (int32 Index = 0; Index < ExpectedPlayers.Num(); ++Index)
		{
			CHECK(*Session->RegisteredPlayers[Index] == *ExpectedPlayers[Index]);
		}
	}

	static FUniqueNetIdRef GetLoggedInId(IOnlineSubsystem* OnlineSubsystem)
	{
		IOnlineIdentityPtr IdentityInt = OnlineSubsystem->GetIdentityInterface();
		REQUIRE(IdentityInt.IsValid());
		FUniqueNetIdPtr LoggedInId = IdentityInt->GetUniquePlayerId(0);
		REQUIRE(LoggedInId.IsValid());
		REQUIRE(LoggedInId->IsValid());
		return LoggedInId.ToSharedRef();
	}

	static FUniqueNetIdRef MakeMadeUpId(IOnlineSubsystem* OnlineSubsystem, const FString& IdString)
	{
		IOnlineIdentityPtr IdentityInt = OnlineSubsystem->GetIdentityInterface();
		REQUIRE(IdentityInt.IsValid());
		FUniqueNetIdPtr MadeUpId = IdentityInt->CreateUniquePlayerId(IdString);
		REQUIRE(MadeUpId.IsValid());
		return MadeUpId.ToSharedRef();
	}
}

SESSION_NULL_LOCALPLAYER_TEST_CASE("SubsystemNull. Verify RegisterLocalPlayer reports Success once inside the call and leaves RegisteredPlayers unchanged", EG_SESSION_NULL_LOCALPLAYER_TAG)
{
	SESSION_NULL_LOCALPLAYER_REQUIRE_NULL();
	using namespace SessionNullLocalPlayer;

	const FName SessionName = MakeSessionName(TEXT("Register"));
	const FString OtherIdString = MakeIdString(TEXT("RegisterOther"));
	ON_SCOPE_EXIT{ DestroyLeftoverSession(GetSubsystemPtr(), SessionName); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(0, SessionName, MakeSettings())
		.EmplaceLambda([SessionName, OtherIdString](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				const FUniqueNetIdRef LoggedInId = GetLoggedInId(OnlineSubsystem);
				const FUniqueNetIdRef OtherId = MakeMadeUpId(OnlineSubsystem, OtherIdString);

				// FOnlineSessionNull::CreateSession does not add the creator to RegisteredPlayers (its RegisterLocalPlayers only registers voice talkers).
				CheckRegisteredPlayers(SessionInt, SessionName, {});

				// Positive control: RegisterPlayer with another id does change RegisteredPlayers, so the checks below can see a change.
				REQUIRE(SessionInt->RegisterPlayer(SessionName, *OtherId, false));
				const TArray<FUniqueNetIdRef> PlayersBefore = { OtherId };
				CheckRegisteredPlayers(SessionInt, SessionName, PlayersBefore);
				FNamedOnlineSession* Session = SessionInt->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				CHECK(Session->NumOpenPublicConnections == 2);

				TSharedRef<FRegisterRecord> Record = MakeShared<FRegisterRecord>();
				SessionInt->RegisterLocalPlayer(*LoggedInId, SessionName, MakeRegisterDelegate(Record));

				// Pins current FOnlineSessionNull::RegisterLocalPlayer behaviour (see file header): delegate once with the given id and
				// Success; RegisteredPlayers and open connections unchanged.
				CHECK(Record->NumCalls == 1);
				REQUIRE(Record->PlayerId.IsValid());
				CHECK(*Record->PlayerId == *LoggedInId);
				CHECK(Record->Result == EOnJoinSessionCompleteResult::Success);
				// RegisteredPlayers is read directly: IsPlayerInSession is true for the logged-in id anyway, as it owns the session.
				CheckRegisteredPlayers(SessionInt, SessionName, PlayersBefore);
				Session = SessionInt->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				CHECK(Session->NumOpenPublicConnections == 2);
			})
		.EmplaceStep<FSessionDestroySessionStep>(SessionName);

	RunToCompletion();
}

SESSION_NULL_LOCALPLAYER_TEST_CASE("SubsystemNull. Verify UnregisterLocalPlayer reports true once inside the call and leaves RegisteredPlayers unchanged", EG_SESSION_NULL_LOCALPLAYER_TAG)
{
	SESSION_NULL_LOCALPLAYER_REQUIRE_NULL();
	using namespace SessionNullLocalPlayer;

	const FName SessionName = MakeSessionName(TEXT("Unregister"));
	ON_SCOPE_EXIT{ DestroyLeftoverSession(GetSubsystemPtr(), SessionName); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(0, SessionName, MakeSettings())
		.EmplaceLambda([SessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				const FUniqueNetIdRef LoggedInId = GetLoggedInId(OnlineSubsystem);

				// The logged-in id is put in RegisteredPlayers with RegisterPlayer, so a removal by UnregisterLocalPlayer would show.
				CheckRegisteredPlayers(SessionInt, SessionName, {});
				REQUIRE(SessionInt->RegisterPlayer(SessionName, *LoggedInId, false));
				const TArray<FUniqueNetIdRef> PlayersBefore = { LoggedInId };
				CheckRegisteredPlayers(SessionInt, SessionName, PlayersBefore);

				TSharedRef<FUnregisterRecord> Record = MakeShared<FUnregisterRecord>();
				SessionInt->UnregisterLocalPlayer(*LoggedInId, SessionName, MakeUnregisterDelegate(Record));

				// Pins current FOnlineSessionNull::UnregisterLocalPlayer behaviour (see file header): delegate once with the given id and
				// true; RegisteredPlayers and open connections unchanged.
				CHECK(Record->NumCalls == 1);
				REQUIRE(Record->PlayerId.IsValid());
				CHECK(*Record->PlayerId == *LoggedInId);
				CHECK(Record->bWasSuccessful == true);
				CheckRegisteredPlayers(SessionInt, SessionName, PlayersBefore);
				FNamedOnlineSession* Session = SessionInt->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				CHECK(Session->NumOpenPublicConnections == 2);

				// Positive control: UnregisterPlayer does remove the id.
				REQUIRE(SessionInt->UnregisterPlayer(SessionName, *LoggedInId));
				CheckRegisteredPlayers(SessionInt, SessionName, {});
			})
		.EmplaceStep<FSessionDestroySessionStep>(SessionName);

	RunToCompletion();
}

SESSION_NULL_LOCALPLAYER_TEST_CASE("SubsystemNull. Verify UnregisterLocalPlayer on an unknown session name reports true once", EG_SESSION_NULL_LOCALPLAYER_TAG)
{
	SESSION_NULL_LOCALPLAYER_REQUIRE_NULL();
	using namespace SessionNullLocalPlayer;

	const FName SessionName = MakeSessionName(TEXT("UnregisterKnown"));
	const FName UnknownSessionName = MakeSessionName(TEXT("UnregisterUnknown"));
	ON_SCOPE_EXIT{ DestroyLeftoverSession(GetSubsystemPtr(), SessionName); DestroyLeftoverSession(GetSubsystemPtr(), UnknownSessionName); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(0, SessionName, MakeSettings())
		.EmplaceLambda([SessionName, UnknownSessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				const FUniqueNetIdRef LoggedInId = GetLoggedInId(OnlineSubsystem);
				REQUIRE(SessionInt->GetNamedSession(UnknownSessionName) == nullptr);
				const int32 NumSessionsBefore = SessionInt->GetNumSessions();

				TSharedRef<FUnregisterRecord> Record = MakeShared<FUnregisterRecord>();
				SessionInt->UnregisterLocalPlayer(*LoggedInId, UnknownSessionName, MakeUnregisterDelegate(Record));

				// Pins current FOnlineSessionNull::UnregisterLocalPlayer behaviour (see file header): it does not look the session up,
				// so an unknown name still reports true once inside the call.
				CHECK(Record->NumCalls == 1);
				REQUIRE(Record->PlayerId.IsValid());
				CHECK(*Record->PlayerId == *LoggedInId);
				CHECK(Record->bWasSuccessful == true);
				CHECK(SessionInt->GetNamedSession(UnknownSessionName) == nullptr);
				CHECK(SessionInt->GetNumSessions() == NumSessionsBefore);

				// Positive control: the case's own session still exists.
				FNamedOnlineSession* Session = SessionInt->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				CHECK(Session->SessionName == SessionName);
			})
		.EmplaceStep<FSessionDestroySessionStep>(SessionName);

	RunToCompletion();
}

#endif // PLATFORM_DESKTOP
