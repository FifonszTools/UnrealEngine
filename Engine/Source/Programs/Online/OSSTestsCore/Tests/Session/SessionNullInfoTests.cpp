// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

#include "TestDriver.h"
#include "TestUtilities.h"

#include "OnlineSubsystemCatchHelper.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "HAL/CriticalSection.h"
#include "Interfaces/OnlineSessionInterface.h"

#include "Helpers/Session/SessionCreateSessionHelper.h"
#include "Helpers/Session/SessionDestroySessionHelper.h"

// Null-only OSSv1 FOnlineSessionInfoNull accessor (IsValid / GetSessionId / ToString / ToDebugString /
// GetBytes / GetSize) and FOnlineSessionNull::DumpSessionState cases. [.NULL] keeps them from being
// generated for other subsystems, and each case also skips at runtime when it is not running on Null.
// FOnlineSessionNull::CreateSession and DestroySession fire their delegates inside the call.
// Sessions are not advertised, not LAN and allow no presence join, so no LAN beacon is started.

#define SESSION_TAG "[suite_session]"
#define EG_SESSION_NULL_INFO_TAG SESSION_TAG "[sessionnullinfo][.NULL]"

#define SESSION_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, SESSION_TAG __VA_ARGS__)

#define SESSION_NULL_INFO_REQUIRE_NULL() \
	if (GetSubsystem() != TEXT("NULL")) \
	{ \
		SKIP("Null-only case: expectations pin FOnlineSessionInfoNull / FOnlineSessionNull behaviour"); \
	}

namespace SessionNullInfoTests
{
	static FName MakeSessionName(const TCHAR* Prefix)
	{
		return FName(FString::Printf(TEXT("%s_%s"), Prefix, *FTestUtilities::GetUniqueTestString()));
	}

	/** Not advertised, not LAN and no presence join, so no LAN beacon is started. */
	static FOnlineSessionSettings MakeHostSettings()
	{
		FOnlineSessionSettings Settings;
		Settings.NumPublicConnections = 2;
		Settings.bIsLANMatch = false;
		Settings.bShouldAdvertise = false;
		Settings.bAllowJoinViaPresence = false;
		Settings.bAllowJoinViaPresenceFriendsOnly = false;
		Settings.bUsesPresence = false;
		return Settings;
	}

	/** Destroys any of the named sessions that still exist, so a failed step does not leave them behind. */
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
				if (!SessionInt->DestroySession(SessionName))
				{
					UE_LOG(LogTemp, Warning, TEXT("SessionNullInfoTests: failed to destroy leftover session '%s'."), *SessionName.ToString());
				}
			}
		}
	}

#if !NO_LOGGING
	// Log capture needs a real LogOnlineSession category; under NO_LOGGING nothing is logged, so only the
	// no-mutation checks of the DumpSessionState case run there.

	/** Records the LogOnlineSession lines written while it is registered with GLog. */
	class FSessionLogCapture : public FOutputDevice
	{
	public:
		virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
		{
			if (Category == LogOnlineSession.GetCategoryName())
			{
				FScopeLock Lock(&LinesLock);
				Lines.Emplace(V);
			}
		}

		virtual bool CanBeUsedOnMultipleThreads() const override
		{
			return true;
		}

		TArray<FString> GetLines() const
		{
			FScopeLock Lock(&LinesLock);
			return Lines;
		}

	private:
		mutable FCriticalSection LinesLock;
		TArray<FString> Lines;
	};

	/** Calls DumpSessionState and returns the LogOnlineSession lines it wrote. */
	static TArray<FString> CaptureDumpSessionState(const IOnlineSessionPtr& SessionInt)
	{
		FSessionLogCapture Capture;
		GLog->AddOutputDevice(&Capture);
		ON_SCOPE_EXIT{ GLog->RemoveOutputDevice(&Capture); };
		SessionInt->DumpSessionState();
		GLog->Flush();
		return Capture.GetLines();
	}

	/** True when one of the lines names the session the way DumpNamedSession does ("SessionName: <name>"). */
	static bool AnyLineNamesSession(const TArray<FString>& Lines, FName SessionName)
	{
		const FString Expected = FString::Printf(TEXT("SessionName: %s"), *SessionName.ToString());
		return Lines.ContainsByPredicate([&Expected](const FString& Line) { return Line.Contains(Expected, ESearchCase::CaseSensitive); });
	}
#endif // !NO_LOGGING

	/** Returns the session info of the named session, failing the case if the session or its info is missing. */
	static TSharedPtr<FOnlineSessionInfo> RequireSessionInfo(const IOnlineSessionPtr& SessionInt, FName SessionName)
	{
		FNamedOnlineSession* Session = SessionInt->GetNamedSession(SessionName);
		REQUIRE(Session != nullptr);
		REQUIRE(Session->SessionInfo.IsValid());
		return Session->SessionInfo;
	}
}

SESSION_TEST_CASE("SubsystemNull. Verify a created session's SessionInfo is valid and ToString is its session id string", EG_SESSION_NULL_INFO_TAG)
{
	SESSION_NULL_INFO_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName SessionName = SessionNullInfoTests::MakeSessionName(TEXT("NullInfoValid"));
	ON_SCOPE_EXIT{ SessionNullInfoTests::DestroyRemainingSessions(GetSubsystemPtr(), { SessionName }); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, SessionName, SessionNullInfoTests::MakeHostSettings())
		.EmplaceLambda([&SessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				TSharedPtr<FOnlineSessionInfo> SessionInfo = SessionNullInfoTests::RequireSessionInfo(SessionInt, SessionName);

				// Pins current FOnlineSessionInfoNull::IsValid behaviour (valid when the host address read at creation is valid).
				CHECK(SessionInfo->IsValid());
				CHECK(SessionInfo->GetSessionId().IsValid());
				CHECK(!SessionInfo->GetSessionId().ToString().IsEmpty());
				// Pins current FOnlineSessionInfoNull::ToString behaviour (the session id string). Update this case if Null changes it.
				CHECK(SessionInfo->ToString() == SessionInfo->GetSessionId().ToString());
			})
		.EmplaceStep<FSessionDestroySessionStep>(SessionName)
		.EmplaceLambda([&SessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				CHECK(OnlineSubsystem->GetSessionInterface()->GetNamedSession(SessionName) == nullptr);
			});

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify SessionInfo ToDebugString starts with the host address and contains the session id", EG_SESSION_NULL_INFO_TAG)
{
	SESSION_NULL_INFO_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName SessionName = SessionNullInfoTests::MakeSessionName(TEXT("NullInfoDebug"));
	ON_SCOPE_EXIT{ SessionNullInfoTests::DestroyRemainingSessions(GetSubsystemPtr(), { SessionName }); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, SessionName, SessionNullInfoTests::MakeHostSettings())
		.EmplaceLambda([&SessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				TSharedPtr<FOnlineSessionInfo> SessionInfo = SessionNullInfoTests::RequireSessionInfo(SessionInt, SessionName);

				const FString DebugString = SessionInfo->ToDebugString();
				const FString SessionIdDebugString = SessionInfo->GetSessionId().ToDebugString();
				REQUIRE(!SessionIdDebugString.IsEmpty());
				// Pins current FOnlineSessionInfoNull::ToDebugString behaviour ("HostIP: <address> SessionId: <id debug string>"). Update this case if Null changes it.
				CHECK(DebugString.StartsWith(TEXT("HostIP: "), ESearchCase::CaseSensitive));
				CHECK(DebugString.Contains(SessionIdDebugString, ESearchCase::CaseSensitive));
				CHECK(DebugString.EndsWith(FString::Printf(TEXT(" SessionId: %s"), *SessionIdDebugString), ESearchCase::CaseSensitive));
				// The host address is valid, so the placeholder for a missing address is not used.
				CHECK(!DebugString.StartsWith(TEXT("HostIP: INVALID"), ESearchCase::CaseSensitive));
			})
		.EmplaceStep<FSessionDestroySessionStep>(SessionName);

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify SessionInfo GetBytes returns null and GetSize is positive", EG_SESSION_NULL_INFO_TAG)
{
	SESSION_NULL_INFO_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName SessionName = SessionNullInfoTests::MakeSessionName(TEXT("NullInfoBytes"));
	ON_SCOPE_EXIT{ SessionNullInfoTests::DestroyRemainingSessions(GetSubsystemPtr(), { SessionName }); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, SessionName, SessionNullInfoTests::MakeHostSettings())
		.EmplaceLambda([&SessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				TSharedPtr<FOnlineSessionInfo> SessionInfo = SessionNullInfoTests::RequireSessionInfo(SessionInt, SessionName);

				// Pins current FOnlineSessionInfoNull::GetBytes / GetSize behaviour: Null exposes no byte form of the
				// session info (GetBytes is null) while GetSize reports a fixed positive size. Update this case if Null changes it.
				CHECK(SessionInfo->GetBytes() == nullptr);
				CHECK(SessionInfo->GetSize() > 0);
				// Positive control: the same info object still answers the other accessors.
				CHECK(SessionInfo->IsValid());
			})
		.EmplaceStep<FSessionDestroySessionStep>(SessionName);

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify two created sessions have different session ids", EG_SESSION_NULL_INFO_TAG)
{
	SESSION_NULL_INFO_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName FirstSessionName = SessionNullInfoTests::MakeSessionName(TEXT("NullInfoFirst"));
	const FName SecondSessionName = SessionNullInfoTests::MakeSessionName(TEXT("NullInfoSecond"));
	ON_SCOPE_EXIT{ SessionNullInfoTests::DestroyRemainingSessions(GetSubsystemPtr(), { SecondSessionName, FirstSessionName }); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, FirstSessionName, SessionNullInfoTests::MakeHostSettings())
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, SecondSessionName, SessionNullInfoTests::MakeHostSettings())
		.EmplaceLambda([&FirstSessionName, &SecondSessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				TSharedPtr<FOnlineSessionInfo> FirstInfo = SessionNullInfoTests::RequireSessionInfo(SessionInt, FirstSessionName);
				TSharedPtr<FOnlineSessionInfo> SecondInfo = SessionNullInfoTests::RequireSessionInfo(SessionInt, SecondSessionName);
				REQUIRE(FirstInfo != SecondInfo);

				// Pins current FOnlineSessionInfoNull::Init behaviour (a new GUID-based session id per created session). Update this case if Null changes it.
				CHECK(FirstInfo->GetSessionId().IsValid());
				CHECK(SecondInfo->GetSessionId().IsValid());
				CHECK(!(FirstInfo->GetSessionId() == SecondInfo->GetSessionId()));
				CHECK(FirstInfo->ToString() != SecondInfo->ToString());
			})
		.EmplaceStep<FSessionDestroySessionStep>(SecondSessionName)
		.EmplaceStep<FSessionDestroySessionStep>(FirstSessionName);

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify DumpSessionState logs each named session and leaves the session count and each SessionInfo unchanged", EG_SESSION_NULL_INFO_TAG)
{
	SESSION_NULL_INFO_REQUIRE_NULL();

	const int32 LocalUserNum = 0;
	const FName FirstSessionName = SessionNullInfoTests::MakeSessionName(TEXT("NullInfoDumpFirst"));
	const FName SecondSessionName = SessionNullInfoTests::MakeSessionName(TEXT("NullInfoDumpSecond"));
	ON_SCOPE_EXIT{ SessionNullInfoTests::DestroyRemainingSessions(GetSubsystemPtr(), { SecondSessionName, FirstSessionName }); };

	GetLoginPipeline(1)
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, FirstSessionName, SessionNullInfoTests::MakeHostSettings())
		.EmplaceStep<FSessionCreateSessionStep>(LocalUserNum, SecondSessionName, SessionNullInfoTests::MakeHostSettings())
		.EmplaceLambda([&FirstSessionName, &SecondSessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				REQUIRE(SessionInt.IsValid());
				TSharedPtr<FOnlineSessionInfo> FirstInfoBefore = SessionNullInfoTests::RequireSessionInfo(SessionInt, FirstSessionName);
				TSharedPtr<FOnlineSessionInfo> SecondInfoBefore = SessionNullInfoTests::RequireSessionInfo(SessionInt, SecondSessionName);
				const FString FirstIdBefore = FirstInfoBefore->ToString();
				const FString SecondIdBefore = SecondInfoBefore->ToString();
				const int32 NumSessionsBefore = SessionInt->GetNumSessions();
				REQUIRE(NumSessionsBefore >= 2);

				// Pins current FOnlineSessionNull::DumpSessionState behaviour (logs each named session through DumpNamedSession,
				// changes nothing). Update this case if Null changes it.
#if !NO_LOGGING
				const TArray<FString> DumpLines = SessionNullInfoTests::CaptureDumpSessionState(SessionInt);
				CHECK(SessionNullInfoTests::AnyLineNamesSession(DumpLines, FirstSessionName));
				CHECK(SessionNullInfoTests::AnyLineNamesSession(DumpLines, SecondSessionName));
#else
				SessionInt->DumpSessionState();
#endif // !NO_LOGGING

				CHECK(SessionInt->GetNumSessions() == NumSessionsBefore);
				// Positive control: both sessions are still found by name, with the same info object and session id.
				TSharedPtr<FOnlineSessionInfo> FirstInfoAfter = SessionNullInfoTests::RequireSessionInfo(SessionInt, FirstSessionName);
				TSharedPtr<FOnlineSessionInfo> SecondInfoAfter = SessionNullInfoTests::RequireSessionInfo(SessionInt, SecondSessionName);
				CHECK(FirstInfoAfter == FirstInfoBefore);
				CHECK(SecondInfoAfter == SecondInfoBefore);
				CHECK(FirstInfoAfter->ToString() == FirstIdBefore);
				CHECK(SecondInfoAfter->ToString() == SecondIdBefore);
				CHECK(FirstInfoAfter->IsValid());
				CHECK(SecondInfoAfter->IsValid());
			})
		.EmplaceStep<FSessionDestroySessionStep>(SecondSessionName)
		.EmplaceStep<FSessionDestroySessionStep>(FirstSessionName)
		.EmplaceLambda([&FirstSessionName, &SecondSessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				CHECK(SessionInt->GetNamedSession(FirstSessionName) == nullptr);
				CHECK(SessionInt->GetNamedSession(SecondSessionName) == nullptr);
#if !NO_LOGGING
				// Negative control: once destroyed, the sessions are no longer named in the dump.
				const TArray<FString> DumpLines = SessionNullInfoTests::CaptureDumpSessionState(SessionInt);
				CHECK(!SessionNullInfoTests::AnyLineNamesSession(DumpLines, FirstSessionName));
				CHECK(!SessionNullInfoTests::AnyLineNamesSession(DumpLines, SecondSessionName));
#endif // !NO_LOGGING
			});

	RunToCompletion();
}

#endif // PLATFORM_DESKTOP
