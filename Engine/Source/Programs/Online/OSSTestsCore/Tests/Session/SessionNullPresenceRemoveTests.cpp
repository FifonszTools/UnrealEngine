// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

#include "TestDriver.h"
#include "TestUtilities.h"

#include "OnlineSubsystemCatchHelper.h"
#include "Misc/ScopeExit.h"

#include "Helpers/TickForTime.h"
#include "Helpers/Session/SessionCreateSessionHelper.h"
#include "Helpers/Session/SessionDestroySessionHelper.h"

// Null-only OSSv1 HasPresenceSession / RemoveNamedSession cases. [.NULL] keeps them from being generated
// for other subsystems, and each case also skips at runtime when it is not running on Null.
// Other cases may leave sessions behind, so each case records the HasPresenceSession / GetNumSessions value it
// compares against just before its own change, and never expects a fixed count. The presence cases also
// require that recorded HasPresenceSession value to be false, so their presence checks cannot pass vacuously.
// Sessions are neither LAN nor advertised, so FOnlineSessionNull::NeedsToAdvertise is false and no LAN
// beacon is started.

#define SESSION_TAG "[suite_session]"
#define EG_SESSION_NULL_PRESENCE_REMOVE_TAG SESSION_TAG "[sessionnullpresenceremove][.NULL]"

#define SESSION_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, SESSION_TAG __VA_ARGS__)

#define SESSION_NULL_PRESENCE_REMOVE_REQUIRE_NULL() \
	if (GetSubsystem() != TEXT("NULL")) \
	{ \
		SKIP("Null-only case: expectations pin FOnlineSessionNull behaviour"); \
	}

namespace SessionNullPresenceRemoveTests
{
	static FName MakeSessionName(const TCHAR* Prefix)
	{
		return FName(FString::Printf(TEXT("%s_%s"), Prefix, *FTestUtilities::GetUniqueTestString()));
	}

	/** Not LAN, not advertised and no presence join, so no LAN beacon is started. */
	static FOnlineSessionSettings MakeSettings(bool bUsesPresence)
	{
		FOnlineSessionSettings Settings;
		Settings.NumPublicConnections = 2;
		Settings.bIsLANMatch = false;
		Settings.bShouldAdvertise = false;
		Settings.bUsesPresence = bUsesPresence;
		Settings.bAllowJoinViaPresence = false;
		Settings.bAllowJoinViaPresenceFriendsOnly = false;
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

	/** Destroy-complete calls seen per session name. */
	struct FDestroyRecord
	{
		TMap<FName, int32> NumCallsByName;
		TMap<FName, bool> LastResultByName;

		int32 NumCalls(FName SessionName) const
		{
			const int32* Found = NumCallsByName.Find(SessionName);
			return Found ? *Found : 0;
		}
	};
}

SESSION_TEST_CASE("SubsystemNull. Verify HasPresenceSession ignores a non-presence session and is true while a presence session exists", EG_SESSION_NULL_PRESENCE_REMOVE_TAG)
{
	SESSION_NULL_PRESENCE_REMOVE_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName PlainSessionName = SessionNullPresenceRemoveTests::MakeSessionName(TEXT("NullPresencePlain"));
	const FName PresenceSessionName = SessionNullPresenceRemoveTests::MakeSessionName(TEXT("NullPresenceOn"));
	bool bHadPresenceBefore = false;
	ON_SCOPE_EXIT{ SessionNullPresenceRemoveTests::DestroyRemainingSessions(GetSubsystemPtr(), { PresenceSessionName, PlainSessionName }); };

	GetLoginPipeline(1)
		.EmplaceLambda([&PlainSessionName, &PresenceSessionName, &bHadPresenceBefore](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				REQUIRE(SessionInt->GetNamedSession(PlainSessionName) == nullptr);
				REQUIRE(SessionInt->GetNamedSession(PresenceSessionName) == nullptr);
				bHadPresenceBefore = SessionInt->HasPresenceSession();
				// A presence session left over from an earlier case would make these checks vacuous.
				REQUIRE(!bHadPresenceBefore);
			})
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, PlainSessionName, SessionNullPresenceRemoveTests::MakeSettings(false))
		.EmplaceLambda([&PlainSessionName, &bHadPresenceBefore](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt->GetNamedSession(PlainSessionName) != nullptr);
				// Negative: a session with bUsesPresence = false does not change the value.
				CHECK(SessionInt->HasPresenceSession() == bHadPresenceBefore);
			})
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, PresenceSessionName, SessionNullPresenceRemoveTests::MakeSettings(true))
		.EmplaceLambda([&PresenceSessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt->GetNamedSession(PresenceSessionName) != nullptr);
				// Positive: a session with bUsesPresence = true makes it true.
				CHECK(SessionInt->HasPresenceSession() == true);
			})
		.EmplaceStep<FSessionDestroySessionStep>(PresenceSessionName)
		.EmplaceLambda([&PresenceSessionName, &bHadPresenceBefore](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				CHECK(SessionInt->GetNamedSession(PresenceSessionName) == nullptr);
				CHECK(SessionInt->HasPresenceSession() == bHadPresenceBefore);
			})
		.EmplaceStep<FSessionDestroySessionStep>(PlainSessionName)
		.EmplaceLambda([&PlainSessionName, &bHadPresenceBefore](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				CHECK(SessionInt->GetNamedSession(PlainSessionName) == nullptr);
				CHECK(SessionInt->HasPresenceSession() == bHadPresenceBefore);
			});

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify RemoveNamedSession on a presence session restores HasPresenceSession", EG_SESSION_NULL_PRESENCE_REMOVE_TAG)
{
	SESSION_NULL_PRESENCE_REMOVE_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName PresenceSessionName = SessionNullPresenceRemoveTests::MakeSessionName(TEXT("NullPresenceRemove"));
	bool bHadPresenceBefore = false;
	ON_SCOPE_EXIT{ SessionNullPresenceRemoveTests::DestroyRemainingSessions(GetSubsystemPtr(), { PresenceSessionName }); };

	GetLoginPipeline(1)
		.EmplaceLambda([&PresenceSessionName, &bHadPresenceBefore](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				REQUIRE(SessionInt->GetNamedSession(PresenceSessionName) == nullptr);
				bHadPresenceBefore = SessionInt->HasPresenceSession();
				// A presence session left over from an earlier case would make these checks vacuous.
				REQUIRE(!bHadPresenceBefore);
			})
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, PresenceSessionName, SessionNullPresenceRemoveTests::MakeSettings(true))
		.EmplaceLambda([&PresenceSessionName, &bHadPresenceBefore](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt->GetNamedSession(PresenceSessionName) != nullptr);
				// Positive control: the presence session makes it true before the removal.
				CHECK(SessionInt->HasPresenceSession() == true);

				SessionInt->RemoveNamedSession(PresenceSessionName);

				CHECK(SessionInt->GetNamedSession(PresenceSessionName) == nullptr);
				CHECK(SessionInt->HasPresenceSession() == bHadPresenceBefore);
			});

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify RemoveNamedSession drops the session, lowers GetNumSessions by one and fires no destroy delegate", EG_SESSION_NULL_PRESENCE_REMOVE_TAG)
{
	SESSION_NULL_PRESENCE_REMOVE_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName RemovedSessionName = SessionNullPresenceRemoveTests::MakeSessionName(TEXT("NullRemoveDrop"));
	const FName DestroyedSessionName = SessionNullPresenceRemoveTests::MakeSessionName(TEXT("NullRemoveDropControl"));
	TSharedRef<SessionNullPresenceRemoveTests::FDestroyRecord> Record = MakeShared<SessionNullPresenceRemoveTests::FDestroyRecord>();
	FDelegateHandle DestroyHandle;
	ON_SCOPE_EXIT
	{
		IOnlineSubsystem* OnlineSubsystem = GetSubsystemPtr();
		if (OnlineSubsystem != nullptr && DestroyHandle.IsValid())
		{
			IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
			if (SessionInt.IsValid())
			{
				SessionInt->ClearOnDestroySessionCompleteDelegate_Handle(DestroyHandle);
			}
		}
		SessionNullPresenceRemoveTests::DestroyRemainingSessions(OnlineSubsystem, { RemovedSessionName, DestroyedSessionName });
	};

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, RemovedSessionName, SessionNullPresenceRemoveTests::MakeSettings(false))
		.EmplaceLambda([&RemovedSessionName, &DestroyHandle, Record](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				REQUIRE(SessionInt->GetNamedSession(RemovedSessionName) != nullptr);
				const int32 NumSessionsBefore = SessionInt->GetNumSessions();

				DestroyHandle = SessionInt->AddOnDestroySessionCompleteDelegate_Handle(FOnDestroySessionCompleteDelegate::CreateLambda([Record](FName SessionName, bool bWasSuccessful)
					{
						Record->NumCallsByName.FindOrAdd(SessionName)++;
						Record->LastResultByName.Add(SessionName, bWasSuccessful);
					}));

				SessionInt->RemoveNamedSession(RemovedSessionName);

				CHECK(SessionInt->GetNamedSession(RemovedSessionName) == nullptr);
				CHECK(SessionInt->GetSessionState(RemovedSessionName) == EOnlineSessionState::NoSession);
				CHECK(SessionInt->GetNumSessions() == NumSessionsBefore - 1);
			})
		.EmplaceStep<FTickForTime>(FTimespan::FromMilliseconds(500))
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, DestroyedSessionName, SessionNullPresenceRemoveTests::MakeSettings(false))
		.EmplaceLambda([&RemovedSessionName, &DestroyedSessionName, &DestroyHandle, Record](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				// RemoveNamedSession only edits the session array (IOnlineSession contract). DestroySession calls it and fires
				// the delegate itself, so a delegate here would double-fire on every destroy.
				CHECK(Record->NumCalls(RemovedSessionName) == 0);

				// Positive control: the same delegate fires once for a DestroySession call.
				// FOnlineSessionNull::DestroySession fires the delegate inside the call when no LAN beacon is involved.
				const bool bResult = SessionInt->DestroySession(DestroyedSessionName);
				SessionInt->ClearOnDestroySessionCompleteDelegate_Handle(DestroyHandle);

				CHECK(bResult == true);
				CHECK(Record->NumCalls(DestroyedSessionName) == 1);
				const bool* LastResult = Record->LastResultByName.Find(DestroyedSessionName);
				REQUIRE(LastResult != nullptr);
				CHECK(*LastResult == true);
				CHECK(SessionInt->GetNamedSession(DestroyedSessionName) == nullptr);
				CHECK(Record->NumCalls(RemovedSessionName) == 0);
			});

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify RemoveNamedSession with a name never created changes nothing", EG_SESSION_NULL_PRESENCE_REMOVE_TAG)
{
	SESSION_NULL_PRESENCE_REMOVE_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName HostSessionName = SessionNullPresenceRemoveTests::MakeSessionName(TEXT("NullRemoveUnknownHost"));
	const FName UnknownSessionName = SessionNullPresenceRemoveTests::MakeSessionName(TEXT("NullRemoveUnknown"));
	ON_SCOPE_EXIT{ SessionNullPresenceRemoveTests::DestroyRemainingSessions(GetSubsystemPtr(), { HostSessionName }); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, HostSessionName, SessionNullPresenceRemoveTests::MakeSettings(false))
		.EmplaceLambda([&HostSessionName, &UnknownSessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				REQUIRE(SessionInt->GetNamedSession(UnknownSessionName) == nullptr);
				REQUIRE(SessionInt->GetNamedSession(HostSessionName) != nullptr);
				const int32 NumSessionsBefore = SessionInt->GetNumSessions();
				const bool bHadPresenceBefore = SessionInt->HasPresenceSession();

				SessionInt->RemoveNamedSession(UnknownSessionName);

				// Negative: nothing was removed.
				CHECK(SessionInt->GetNumSessions() == NumSessionsBefore);
				CHECK(SessionInt->GetNamedSession(UnknownSessionName) == nullptr);
				CHECK(SessionInt->HasPresenceSession() == bHadPresenceBefore);
				// Positive control: the session this case created is still there.
				FNamedOnlineSession* HostSession = SessionInt->GetNamedSession(HostSessionName);
				REQUIRE(HostSession != nullptr);
				CHECK(HostSession->SessionName == HostSessionName);
			})
		.EmplaceStep<FSessionDestroySessionStep>(HostSessionName);

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify CreateSession succeeds again with a name freed by RemoveNamedSession", EG_SESSION_NULL_PRESENCE_REMOVE_TAG)
{
	SESSION_NULL_PRESENCE_REMOVE_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName SessionName = SessionNullPresenceRemoveTests::MakeSessionName(TEXT("NullRemoveRecreate"));
	int32 NumSessionsAfterRemove = -1;
	ON_SCOPE_EXIT{ SessionNullPresenceRemoveTests::DestroyRemainingSessions(GetSubsystemPtr(), { SessionName }); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, SessionName, SessionNullPresenceRemoveTests::MakeSettings(false))
		.EmplaceLambda([&SessionName, &NumSessionsAfterRemove](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				REQUIRE(SessionInt->GetNamedSession(SessionName) != nullptr);

				SessionInt->RemoveNamedSession(SessionName);

				REQUIRE(SessionInt->GetNamedSession(SessionName) == nullptr);
				NumSessionsAfterRemove = SessionInt->GetNumSessions();
			})
		// The create step requires CreateSession to return true and its delegate to report success for this name.
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, SessionName, SessionNullPresenceRemoveTests::MakeSettings(false))
		.EmplaceLambda([&SessionName, &NumSessionsAfterRemove](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				FNamedOnlineSession* Session = SessionInt->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				CHECK(Session->SessionName == SessionName);
				CHECK(SessionInt->GetNumSessions() == NumSessionsAfterRemove + 1);
			})
		.EmplaceStep<FSessionDestroySessionStep>(SessionName)
		.EmplaceLambda([&SessionName, &NumSessionsAfterRemove](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				CHECK(SessionInt->GetNamedSession(SessionName) == nullptr);
				CHECK(SessionInt->GetNumSessions() == NumSessionsAfterRemove);
			});

	RunToCompletion();
}

#endif // PLATFORM_DESKTOP
