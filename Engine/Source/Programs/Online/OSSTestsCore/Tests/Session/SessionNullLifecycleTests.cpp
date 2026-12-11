// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

#include "TestDriver.h"
#include "TestUtilities.h"

#include "Interfaces/OnlineIdentityInterface.h"

#include "Misc/ScopeExit.h"

#include "OnlineSubsystemCatchHelper.h"

#include "Helpers/Session/SessionNullLifecycleHelper.h"

// Null-only OSSv1 session lifecycle cases (UpdateSession, StartSession/EndSession, DestroySession,
// RegisterPlayer/UnregisterPlayer, IsPlayerInSession). [.NULL] keeps them from being generated for other subsystems,
// and each case also skips at runtime when it is not running on Null.
// FOnlineSessionNull completes these calls synchronously; the expected values pin its current behaviour.

#define SESSION_TAG "[suite_session]"
#define EG_SESSION_NULL_LIFECYCLE_TAG SESSION_TAG "[sessionnulllifecycle][.NULL]"

#define SESSION_NULL_LIFECYCLE_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, SESSION_TAG __VA_ARGS__)

#define SESSION_NULL_LIFECYCLE_REQUIRE_NULL() \
	if (!GetSubsystem().Equals(TEXT("NULL"), ESearchCase::IgnoreCase)) \
	{ \
		SKIP("Null-only case: expectations pin FOnlineSessionNull behaviour"); \
	}

namespace SessionNullLifecycle
{
	using EOp = ESessionNullLifecycleOp;

	FName CustomSettingKey()
	{
		return FName(TEXT("SessionNullLifecycleKey"));
	}

	FName MakeSessionName(const TCHAR* Suffix)
	{
		return FName(FString::Printf(TEXT("SessionNullLifecycle_%s_%s"), Suffix, *FTestUtilities::GetUniqueTestString()));
	}

	// Not advertised and not LAN, so no LAN beacon is involved.
	FOnlineSessionSettings MakeSettings(int32 NumPublicConnections, const FString& CustomValue)
	{
		FOnlineSessionSettings Settings;
		Settings.NumPublicConnections = NumPublicConnections;
		Settings.NumPrivateConnections = 0;
		Settings.bShouldAdvertise = false;
		Settings.bIsLANMatch = false;
		Settings.bUsesPresence = false;
		Settings.bAllowJoinViaPresence = false;
		Settings.Set(CustomSettingKey(), CustomValue, EOnlineDataAdvertisementType::DontAdvertise);
		return Settings;
	}

	FString GetCustomValue(const FOnlineSessionSettings& Settings)
	{
		FString Value;
		Settings.Get(CustomSettingKey(), Value);
		return Value;
	}
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify UpdateSession replaces NumPublicConnections and a custom setting", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("Update"));
	const FOnlineSessionSettings OldSettings = MakeSettings(2, TEXT("OldValue"));
	const FOnlineSessionSettings NewSettings = MakeSettings(5, TEXT("NewValue"));
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); };

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, OldSettings)
		.EmplaceLambda([SessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				// Positive control: the old values are in place before the update, with no player registered.
				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				FOnlineSessionSettings* Settings = SessionPtr->GetSessionSettings(SessionName);
				REQUIRE(Settings != nullptr);
				CHECK(Settings->NumPublicConnections == 2);
				CHECK(GetCustomValue(*Settings) == TEXT("OldValue"));
				FNamedOnlineSession* Session = SessionPtr->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				CHECK(Session->RegisteredPlayers.Num() == 0);
				CHECK(Session->NumOpenPublicConnections == 2);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Update, SessionName, true, true, true, NewSettings)
		.EmplaceLambda([SessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				FOnlineSessionSettings* Settings = SessionPtr->GetSessionSettings(SessionName);
				REQUIRE(Settings != nullptr);
				CHECK(Settings->NumPublicConnections == 5);
				CHECK(GetCustomValue(*Settings) == TEXT("NewValue"));

				// FOnlineSessionNull::UpdateSession sets NumOpenPublicConnections to the new NumPublicConnections minus the 0 registered players.
				FNamedOnlineSession* Session = SessionPtr->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				CHECK(Session->NumOpenPublicConnections == 5);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true);

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify UpdateSession recomputes open public and private connections from the registered players", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("UpdateCapacity"));
	const FString IdPrefix = FString::Printf(TEXT("SessionNullLifecycle_Capacity_%s"), *FTestUtilities::GetUniqueTestString());
	FUniqueNetIdPtr PlayerA;
	FUniqueNetIdPtr PlayerB;
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); };

	// Settings come from MakeSettings (not LAN, not advertised), so no LAN beacon is involved.
	auto MakeCapacitySettings = [](int32 NumPublic, int32 NumPrivate)
	{
		FOnlineSessionSettings Settings = MakeSettings(NumPublic, TEXT("Capacity"));
		Settings.NumPrivateConnections = NumPrivate;
		return Settings;
	};

	auto CheckOpenCounts = [SessionName](IOnlineSubsystem* OnlineSubsystem, int32 ExpectedPublic, int32 ExpectedPrivate, int32 ExpectedRegistered = 2)
	{
		FNamedOnlineSession* Session = OnlineSubsystem->GetSessionInterface()->GetNamedSession(SessionName);
		REQUIRE(Session != nullptr);
		CHECK(Session->RegisteredPlayers.Num() == ExpectedRegistered);
		CHECK(Session->NumOpenPublicConnections == ExpectedPublic);
		CHECK(Session->NumOpenPrivateConnections == ExpectedPrivate);
	};
	int32 OpenPublicBeforeNoOp = INDEX_NONE;
	int32 OpenPrivateBeforeNoOp = INDEX_NONE;

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, MakeCapacitySettings(3, 2))
		.EmplaceLambda([IdPrefix, &PlayerA, &PlayerB](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineIdentityPtr IdentityPtr = OnlineSubsystem->GetIdentityInterface();
				REQUIRE(IdentityPtr != nullptr);
				PlayerA = IdentityPtr->CreateUniquePlayerId(IdPrefix + TEXT("_A"));
				PlayerB = IdentityPtr->CreateUniquePlayerId(IdPrefix + TEXT("_B"));
				REQUIRE(PlayerA.IsValid());
				REQUIRE(PlayerB.IsValid());
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::RegisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &PlayerA)
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::RegisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &PlayerB)
		// Positive control: RegisterPlayers took 2 of the 3 public connections, the 2 private ones are open.
		.EmplaceLambda([CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem) { CheckOpenCounts(OnlineSubsystem, 1, 2); })
		// Growing capacity: 2 registered, 0 of them in private, so 5 public - 2 = 3 open public and 2 - 0 = 2 open private.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Update, SessionName, true, true, true, MakeCapacitySettings(5, 2))
		.EmplaceLambda([CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem) { CheckOpenCounts(OnlineSubsystem, 3, 2); })
		// Shrinking capacity: 1 public is taken, the second registered player overflows into private, 2 - 1 = 1 open private.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Update, SessionName, true, true, true, MakeCapacitySettings(1, 2))
		.EmplaceLambda([CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem) { CheckOpenCounts(OnlineSubsystem, 0, 1); })
		// UnregisterPlayers gives the freed slot back to public first: 1 public and 1 private open, 1 registered.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::UnregisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &PlayerB)
		.EmplaceLambda([SessionName, CheckOpenCounts, &OpenPublicBeforeNoOp, &OpenPrivateBeforeNoOp](IOnlineSubsystem* OnlineSubsystem)
			{
				// Positive control: the counts read just before the same-capacity update.
				CheckOpenCounts(OnlineSubsystem, 1, 1, 1);
				FNamedOnlineSession* Session = OnlineSubsystem->GetSessionInterface()->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				OpenPublicBeforeNoOp = Session->NumOpenPublicConnections;
				OpenPrivateBeforeNoOp = Session->NumOpenPrivateConnections;
			})
		// Same capacity: the open counts are unchanged by the update.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Update, SessionName, true, true, true, MakeCapacitySettings(1, 2))
		.EmplaceLambda([SessionName, &OpenPublicBeforeNoOp, &OpenPrivateBeforeNoOp](IOnlineSubsystem* OnlineSubsystem)
			{
				FNamedOnlineSession* Session = OnlineSubsystem->GetSessionInterface()->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				CHECK(Session->NumOpenPublicConnections == OpenPublicBeforeNoOp);
				CHECK(Session->NumOpenPrivateConnections == OpenPrivateBeforeNoOp);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::RegisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &PlayerB)
		.EmplaceLambda([CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem) { CheckOpenCounts(OnlineSubsystem, 0, 1); })
		// Capacity below the occupied slots: both counts clamp at 0 (0 public; 1 private - 2 occupied).
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Update, SessionName, true, true, true, MakeCapacitySettings(0, 1))
		.EmplaceLambda([CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem) { CheckOpenCounts(OnlineSubsystem, 0, 0); })
		// Growing after the clamp: 2 registered, 1 of them in private, so 5 - 1 = 4 open public and 2 - 1 = 1 open private.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Update, SessionName, true, true, true, MakeCapacitySettings(5, 2))
		.EmplaceLambda([CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem) { CheckOpenCounts(OnlineSubsystem, 4, 1); })
		// In-place edits of the settings GetSessionSettings returns, passed back to UpdateSession.
		.EmplaceLambda([SessionName, CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				FOnlineSessionSettings* Settings = SessionPtr->GetSessionSettings(SessionName);
				REQUIRE(Settings != nullptr);
				// Shrink 5 -> 1 public: 1 - 1 = 0 open public, 2 - 1 = 1 open private.
				Settings->NumPublicConnections = 1;
				REQUIRE(SessionPtr->UpdateSession(SessionName, *Settings));
				CheckOpenCounts(OnlineSubsystem, 0, 1);
				// Grow 1 -> 3 public: 3 - 1 = 2 open public, 1 open private.
				Settings = SessionPtr->GetSessionSettings(SessionName);
				REQUIRE(Settings != nullptr);
				Settings->NumPublicConnections = 3;
				REQUIRE(SessionPtr->UpdateSession(SessionName, *Settings));
				CheckOpenCounts(OnlineSubsystem, 2, 1);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true);

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify UpdateSession with in-place NumPrivateConnections edits keeps the registered player in public", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("UpdateInPlacePrivate"));
	const FString IdPrefix = FString::Printf(TEXT("SessionNullLifecycle_InPlacePrivate_%s"), *FTestUtilities::GetUniqueTestString());
	FUniqueNetIdPtr PlayerA;
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); };

	// Settings come from MakeSettings (not LAN, not advertised), so no LAN beacon is involved.
	FOnlineSessionSettings CreateSettings = MakeSettings(1, TEXT("InPlacePrivate"));
	CreateSettings.NumPrivateConnections = 1;

	auto CheckOpenCounts = [SessionName](IOnlineSubsystem* OnlineSubsystem, int32 ExpectedPublic, int32 ExpectedPrivate)
	{
		FNamedOnlineSession* Session = OnlineSubsystem->GetSessionInterface()->GetNamedSession(SessionName);
		REQUIRE(Session != nullptr);
		CHECK(Session->RegisteredPlayers.Num() == 1);
		CHECK(Session->NumOpenPublicConnections == ExpectedPublic);
		CHECK(Session->NumOpenPrivateConnections == ExpectedPrivate);
	};

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, CreateSettings)
		.EmplaceLambda([IdPrefix, &PlayerA](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineIdentityPtr IdentityPtr = OnlineSubsystem->GetIdentityInterface();
				REQUIRE(IdentityPtr != nullptr);
				PlayerA = IdentityPtr->CreateUniquePlayerId(IdPrefix + TEXT("_A"));
				REQUIRE(PlayerA.IsValid());
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::RegisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &PlayerA)
		// Positive control: the player took the only public connection, the private one is open.
		.EmplaceLambda([CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem) { CheckOpenCounts(OnlineSubsystem, 0, 1); })
		.EmplaceLambda([SessionName, CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				FOnlineSessionSettings* Settings = SessionPtr->GetSessionSettings(SessionName);
				REQUIRE(Settings != nullptr);
				// Grow 1 -> 2 private in place: the player stays in public, 0 open public, 2 open private.
				Settings->NumPrivateConnections = 2;
				REQUIRE(SessionPtr->UpdateSession(SessionName, *Settings));
				CheckOpenCounts(OnlineSubsystem, 0, 2);
				// Shrink 2 -> 0 private in place: 0 open public, 0 open private.
				Settings = SessionPtr->GetSessionSettings(SessionName);
				REQUIRE(Settings != nullptr);
				Settings->NumPrivateConnections = 0;
				REQUIRE(SessionPtr->UpdateSession(SessionName, *Settings));
				CheckOpenCounts(OnlineSubsystem, 0, 0);
				// Grow 0 -> 1 private in place: 0 open public, 1 open private.
				Settings = SessionPtr->GetSessionSettings(SessionName);
				REQUIRE(Settings != nullptr);
				Settings->NumPrivateConnections = 1;
				REQUIRE(SessionPtr->UpdateSession(SessionName, *Settings));
				CheckOpenCounts(OnlineSubsystem, 0, 1);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true);

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify UpdateSession counts players registered beyond capacity", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("UpdateOverCapacity"));
	const FString IdPrefix = FString::Printf(TEXT("SessionNullLifecycle_OverCapacity_%s"), *FTestUtilities::GetUniqueTestString());
	FUniqueNetIdPtr PlayerA;
	FUniqueNetIdPtr PlayerB;
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); };

	// Settings come from MakeSettings (not LAN, not advertised), so no LAN beacon is involved.
	FOnlineSessionSettings CreateSettings = MakeSettings(1, TEXT("OverCapacity"));
	FOnlineSessionSettings UpdateSettings = MakeSettings(3, TEXT("OverCapacity"));

	auto CheckOpenCounts = [SessionName](IOnlineSubsystem* OnlineSubsystem, int32 ExpectedPublic, int32 ExpectedPrivate)
	{
		FNamedOnlineSession* Session = OnlineSubsystem->GetSessionInterface()->GetNamedSession(SessionName);
		REQUIRE(Session != nullptr);
		CHECK(Session->RegisteredPlayers.Num() == 2);
		CHECK(Session->NumOpenPublicConnections == ExpectedPublic);
		CHECK(Session->NumOpenPrivateConnections == ExpectedPrivate);
	};

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, CreateSettings)
		.EmplaceLambda([IdPrefix, &PlayerA, &PlayerB](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineIdentityPtr IdentityPtr = OnlineSubsystem->GetIdentityInterface();
				REQUIRE(IdentityPtr != nullptr);
				PlayerA = IdentityPtr->CreateUniquePlayerId(IdPrefix + TEXT("_A"));
				PlayerB = IdentityPtr->CreateUniquePlayerId(IdPrefix + TEXT("_B"));
				REQUIRE(PlayerA.IsValid());
				REQUIRE(PlayerB.IsValid());
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::RegisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &PlayerA)
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::RegisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &PlayerB)
		// Positive control: the first player took the only public connection, the second is registered without a slot.
		.EmplaceLambda([CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem) { CheckOpenCounts(OnlineSubsystem, 0, 0); })
		// Both registered players count as occupied: 3 public - 2 = 1 open public.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Update, SessionName, true, true, true, UpdateSettings)
		.EmplaceLambda([CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem) { CheckOpenCounts(OnlineSubsystem, 1, 0); })
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true);

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify UpdateSession moves players in removed private connections to public", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("UpdatePrivateShrink"));
	const FString IdPrefix = FString::Printf(TEXT("SessionNullLifecycle_PrivateShrink_%s"), *FTestUtilities::GetUniqueTestString());
	FUniqueNetIdPtr PlayerA;
	FUniqueNetIdPtr PlayerB;
	FUniqueNetIdPtr PlayerC;
	FUniqueNetIdPtr PlayerD;
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); };

	// Settings come from MakeSettings (not LAN, not advertised), so no LAN beacon is involved.
	auto MakeCapacitySettings = [](int32 NumPublic, int32 NumPrivate)
	{
		FOnlineSessionSettings Settings = MakeSettings(NumPublic, TEXT("PrivateShrink"));
		Settings.NumPrivateConnections = NumPrivate;
		return Settings;
	};

	auto CheckOpenCounts = [SessionName](IOnlineSubsystem* OnlineSubsystem, int32 ExpectedPublic, int32 ExpectedPrivate, int32 ExpectedRegistered)
	{
		FNamedOnlineSession* Session = OnlineSubsystem->GetSessionInterface()->GetNamedSession(SessionName);
		REQUIRE(Session != nullptr);
		CHECK(Session->RegisteredPlayers.Num() == ExpectedRegistered);
		CHECK(Session->NumOpenPublicConnections == ExpectedPublic);
		CHECK(Session->NumOpenPrivateConnections == ExpectedPrivate);
	};

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, MakeCapacitySettings(2, 2))
		.EmplaceLambda([IdPrefix, &PlayerA, &PlayerB, &PlayerC, &PlayerD](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineIdentityPtr IdentityPtr = OnlineSubsystem->GetIdentityInterface();
				REQUIRE(IdentityPtr != nullptr);
				PlayerA = IdentityPtr->CreateUniquePlayerId(IdPrefix + TEXT("_A"));
				PlayerB = IdentityPtr->CreateUniquePlayerId(IdPrefix + TEXT("_B"));
				PlayerC = IdentityPtr->CreateUniquePlayerId(IdPrefix + TEXT("_C"));
				PlayerD = IdentityPtr->CreateUniquePlayerId(IdPrefix + TEXT("_D"));
				REQUIRE(PlayerA.IsValid());
				REQUIRE(PlayerB.IsValid());
				REQUIRE(PlayerC.IsValid());
				REQUIRE(PlayerD.IsValid());
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::RegisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &PlayerA)
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::RegisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &PlayerB)
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::RegisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &PlayerC)
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::RegisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &PlayerD)
		.EmplaceLambda([CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem) { CheckOpenCounts(OnlineSubsystem, 0, 0, 4); })
		// UnregisterPlayers returns both freed slots to public first, so the counts now attribute the 2 remaining players to the 2 private slots.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::UnregisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &PlayerC)
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::UnregisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &PlayerD)
		// Positive control: 2 open public, 0 open private before the update.
		.EmplaceLambda([CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem) { CheckOpenCounts(OnlineSubsystem, 2, 0, 2); })
		// Removing the 2 private connections moves both players to the 2 public ones: 0 open public, 0 open private.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Update, SessionName, true, true, true, MakeCapacitySettings(2, 0))
		.EmplaceLambda([CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem) { CheckOpenCounts(OnlineSubsystem, 0, 0, 2); })
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true);

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify UpdateSession treats a negative NumPrivateConnections as 0", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("UpdateNegativePrivate"));
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); };

	// Settings come from MakeSettings (not LAN, not advertised), so no LAN beacon is involved.
	auto MakeCapacitySettings = [](int32 NumPublic, int32 NumPrivate)
	{
		FOnlineSessionSettings Settings = MakeSettings(NumPublic, TEXT("NegativePrivate"));
		Settings.NumPrivateConnections = NumPrivate;
		return Settings;
	};

	auto CheckOpenCounts = [SessionName](IOnlineSubsystem* OnlineSubsystem, int32 ExpectedPublic, int32 ExpectedPrivate)
	{
		FNamedOnlineSession* Session = OnlineSubsystem->GetSessionInterface()->GetNamedSession(SessionName);
		REQUIRE(Session != nullptr);
		CHECK(Session->RegisteredPlayers.Num() == 0);
		CHECK(Session->NumOpenPublicConnections == ExpectedPublic);
		CHECK(Session->NumOpenPrivateConnections == ExpectedPrivate);
	};

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, MakeCapacitySettings(2, 0))
		// Positive control: 2 open public, 0 open private before the update.
		.EmplaceLambda([CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem) { CheckOpenCounts(OnlineSubsystem, 2, 0); })
		// With no players registered, 4 public / -1 private gives 4 open public and 0 open private.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Update, SessionName, true, true, true, MakeCapacitySettings(4, -1))
		.EmplaceLambda([CheckOpenCounts](IOnlineSubsystem* OnlineSubsystem) { CheckOpenCounts(OnlineSubsystem, 4, 0); })
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true);

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify UpdateSession on a joined session keeps the open connections from the search result", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName HostSessionName = MakeSessionName(TEXT("JoinedHost"));
	const FName JoinedSessionName = MakeSessionName(TEXT("JoinedClient"));
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), JoinedSessionName); DestroyIfPresent(GetSubsystemPtr(), HostSessionName); };

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, HostSessionName, true, true, true, MakeSettings(2, TEXT("JoinedHost")))
		.EmplaceLambda([HostSessionName, JoinedSessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				// The search result is copied in-process from the hosted session, with the counts a host would report.
				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				FNamedOnlineSession* HostSession = SessionPtr->GetNamedSession(HostSessionName);
				REQUIRE(HostSession != nullptr);
				FOnlineSessionSearchResult SearchResult;
				SearchResult.Session = *HostSession;
				SearchResult.Session.SessionSettings.NumPublicConnections = 4;
				SearchResult.Session.NumOpenPublicConnections = 1;
				SearchResult.Session.NumOpenPrivateConnections = 0;
				REQUIRE(SessionPtr->JoinSession(0, JoinedSessionName, SearchResult));

				// Positive control: the joined session is not hosting and has the search result's counts.
				FNamedOnlineSession* JoinedSession = SessionPtr->GetNamedSession(JoinedSessionName);
				REQUIRE(JoinedSession != nullptr);
				REQUIRE(!JoinedSession->bHosting);
				CHECK(JoinedSession->NumOpenPublicConnections == 1);
				CHECK(JoinedSession->NumOpenPrivateConnections == 0);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Update, JoinedSessionName, true, true, true, MakeSettings(6, TEXT("JoinedUpdate")))
		.EmplaceLambda([JoinedSessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				FNamedOnlineSession* JoinedSession = SessionPtr->GetNamedSession(JoinedSessionName);
				REQUIRE(JoinedSession != nullptr);
				CHECK(JoinedSession->SessionSettings.NumPublicConnections == 6);
				CHECK(GetCustomValue(JoinedSession->SessionSettings) == TEXT("JoinedUpdate"));
				// The settings are replaced, the open counts stay as the search result reported them.
				CHECK(JoinedSession->NumOpenPublicConnections == 1);
				CHECK(JoinedSession->NumOpenPrivateConnections == 0);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, JoinedSessionName, true, true, true)
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, HostSessionName, true, true, true);

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify UpdateSession switching a hosted session to LAN advertising and back succeeds", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("UpdateLan"));
	FOnlineSessionSettings LanSettings = MakeSettings(3, TEXT("Lan"));
	LanSettings.bShouldAdvertise = true;
	LanSettings.bIsLANMatch = true;
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); };

	auto CheckAdvertised = [SessionName](IOnlineSubsystem* OnlineSubsystem, bool bExpected)
	{
		FOnlineSessionSettings* Settings = OnlineSubsystem->GetSessionInterface()->GetSessionSettings(SessionName);
		REQUIRE(Settings != nullptr);
		CHECK(Settings->bShouldAdvertise == bExpected);
		CHECK(Settings->bIsLANMatch == bExpected);
	};

	// A logged-in local user owns the session, so the advertised LAN settings make UpdateSession host the LAN beacon.
	GetLoginPipeline(1)
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, MakeSettings(3, TEXT("NotLan")))
		// Positive control: the session starts neither advertised nor LAN.
		.EmplaceLambda([CheckAdvertised](IOnlineSubsystem* OnlineSubsystem) { CheckAdvertised(OnlineSubsystem, false); })
		// UpdateSession returns true and the delegate fires once with true.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Update, SessionName, true, true, true, LanSettings)
		.EmplaceLambda([SessionName, CheckAdvertised](IOnlineSubsystem* OnlineSubsystem)
			{
				CheckAdvertised(OnlineSubsystem, true);
				FNamedOnlineSession* Session = OnlineSubsystem->GetSessionInterface()->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				CHECK(Session->NumOpenPublicConnections == 3);
			})
		// The update back to non-advertised settings also succeeds.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Update, SessionName, true, true, true, MakeSettings(3, TEXT("NotLanAgain")))
		.EmplaceLambda([CheckAdvertised](IOnlineSubsystem* OnlineSubsystem) { CheckAdvertised(OnlineSubsystem, false); })
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true);

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify StartSession then EndSession moves the state Pending -> InProgress -> Ended", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("End"));
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); };

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, MakeSettings(2, TEXT("End")))
		.EmplaceLambda([SessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				// Pins current FOnlineSessionNull::CreateSession behaviour: the session is Pending once creation completes.
				CHECK(OnlineSubsystem->GetSessionInterface()->GetSessionState(SessionName) == EOnlineSessionState::Pending);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Start, SessionName, true, true, true)
		.EmplaceLambda([SessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				CHECK(OnlineSubsystem->GetSessionInterface()->GetSessionState(SessionName) == EOnlineSessionState::InProgress);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::End, SessionName, true, true, true)
		.EmplaceLambda([SessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				// Pins current FOnlineSessionNull::EndSession behaviour: InProgress -> Ended.
				CHECK(OnlineSubsystem->GetSessionInterface()->GetSessionState(SessionName) == EOnlineSessionState::Ended);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true);

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify DestroySession removes the named session and lowers GetNumSessions by one", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("Destroy"));
	int32 NumSessionsBeforeDestroy = INDEX_NONE;
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); };

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, MakeSettings(2, TEXT("Destroy")))
		.EmplaceLambda([SessionName, &NumSessionsBeforeDestroy](IOnlineSubsystem* OnlineSubsystem)
			{
				// Positive control: the session exists before the destroy.
				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				CHECK(SessionPtr->GetNamedSession(SessionName) != nullptr);
				NumSessionsBeforeDestroy = SessionPtr->GetNumSessions();
				CHECK(NumSessionsBeforeDestroy >= 1);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true)
		.EmplaceLambda([SessionName, &NumSessionsBeforeDestroy](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				CHECK(SessionPtr->GetNamedSession(SessionName) == nullptr);
				CHECK(SessionPtr->GetNumSessions() == NumSessionsBeforeDestroy - 1);
				CHECK(SessionPtr->GetSessionState(SessionName) == EOnlineSessionState::NoSession);
			});

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify RegisterPlayer then UnregisterPlayer of a made-up id updates IsPlayerInSession and RegisteredPlayers", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("Register"));
	const FString MadeUpIdString = FString::Printf(TEXT("SessionNullLifecycle_Player_%s"), *FTestUtilities::GetUniqueTestString());
	FUniqueNetIdPtr MadeUpId;
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); };

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, MakeSettings(2, TEXT("Register")))
		.EmplaceLambda([SessionName, MadeUpIdString, &MadeUpId](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineIdentityPtr IdentityPtr = OnlineSubsystem->GetIdentityInterface();
				REQUIRE(IdentityPtr != nullptr);
				MadeUpId = IdentityPtr->CreateUniquePlayerId(MadeUpIdString);
				REQUIRE(MadeUpId.IsValid());

				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				FNamedOnlineSession* Session = SessionPtr->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				CHECK_FALSE(SessionPtr->IsPlayerInSession(SessionName, *MadeUpId));
				// Pins current FOnlineSessionNull::CreateSession behaviour: RegisteredPlayers starts empty and all public connections are open.
				CHECK(Session->RegisteredPlayers.Num() == 0);
				CHECK(Session->NumOpenPublicConnections == 2);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::RegisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &MadeUpId)
		.EmplaceLambda([SessionName, &MadeUpId](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				FNamedOnlineSession* Session = SessionPtr->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				CHECK(SessionPtr->IsPlayerInSession(SessionName, *MadeUpId));
				REQUIRE(Session->RegisteredPlayers.Num() == 1);
				CHECK(*Session->RegisteredPlayers[0] == *MadeUpId);
				// Pins current FOnlineSessionNull::RegisterPlayers behaviour: one open public connection is used.
				CHECK(Session->NumOpenPublicConnections == 1);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::UnregisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &MadeUpId)
		.EmplaceLambda([SessionName, &MadeUpId](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				FNamedOnlineSession* Session = SessionPtr->GetNamedSession(SessionName);
				REQUIRE(Session != nullptr);
				CHECK_FALSE(SessionPtr->IsPlayerInSession(SessionName, *MadeUpId));
				CHECK(Session->RegisteredPlayers.Num() == 0);
				// Pins current FOnlineSessionNull::UnregisterPlayers behaviour: the public connection is given back.
				CHECK(Session->NumOpenPublicConnections == 2);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true);

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify UpdateSession on an unknown session name fails and creates no session", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("UpdateKnown"));
	const FName UnknownSessionName = MakeSessionName(TEXT("UpdateUnknown"));
	int32 NumSessionsBefore = INDEX_NONE;
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); DestroyIfPresent(GetSubsystemPtr(), UnknownSessionName); };

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, MakeSettings(2, TEXT("Old")))
		.EmplaceLambda([&NumSessionsBefore](IOnlineSubsystem* OnlineSubsystem)
			{
				NumSessionsBefore = OnlineSubsystem->GetSessionInterface()->GetNumSessions();
			})
		// FOnlineSessionNull::UpdateSession on an unknown name returns false and OnUpdateSessionComplete fires once with false.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Update, UnknownSessionName, false, true, false, MakeSettings(3, TEXT("Unknown")))
		.EmplaceLambda([UnknownSessionName, &NumSessionsBefore](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				CHECK(SessionPtr->GetNamedSession(UnknownSessionName) == nullptr);
				CHECK(SessionPtr->GetNumSessions() == NumSessionsBefore);
			})
		// Positive control: the same call on the created session fires once with success and applies the settings.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Update, SessionName, true, true, true, MakeSettings(3, TEXT("New")))
		.EmplaceLambda([SessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				FOnlineSessionSettings* Settings = OnlineSubsystem->GetSessionInterface()->GetSessionSettings(SessionName);
				REQUIRE(Settings != nullptr);
				CHECK(Settings->NumPublicConnections == 3);
				CHECK(GetCustomValue(*Settings) == TEXT("New"));
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true);

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify EndSession on an unknown session name fails", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("EndKnown"));
	const FName UnknownSessionName = MakeSessionName(TEXT("EndUnknown"));
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); DestroyIfPresent(GetSubsystemPtr(), UnknownSessionName); };

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, MakeSettings(2, TEXT("EndKnown")))
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Start, SessionName, true, true, true)
		// Pins current FOnlineSessionNull::EndSession behaviour: an unknown name returns false and OnEndSessionComplete fires once with false.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::End, UnknownSessionName, false, true, false)
		.EmplaceLambda([SessionName, UnknownSessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				CHECK(SessionPtr->GetNamedSession(UnknownSessionName) == nullptr);
				// The failed call leaves the real session alone.
				CHECK(SessionPtr->GetSessionState(SessionName) == EOnlineSessionState::InProgress);
			})
		// Positive control: ending the started session succeeds.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::End, SessionName, true, true, true)
		.EmplaceLambda([SessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				CHECK(OnlineSubsystem->GetSessionInterface()->GetSessionState(SessionName) == EOnlineSessionState::Ended);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true);

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify a failed EndSession on a Pending session keeps the state Pending", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("EndPending"));
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); };

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, MakeSettings(2, TEXT("EndPending")))
		.EmplaceLambda([SessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				// Positive control: the session is Pending before the call.
				CHECK(OnlineSubsystem->GetSessionInterface()->GetSessionState(SessionName) == EOnlineSessionState::Pending);
			})
		// FOnlineSessionNull::EndSession on a session that was never started returns false and OnEndSessionComplete fires once with false.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::End, SessionName, false, true, false)
		.EmplaceLambda([SessionName](IOnlineSubsystem* OnlineSubsystem)
			{
				// The failed call leaves the state unchanged.
				CHECK(OnlineSubsystem->GetSessionInterface()->GetSessionState(SessionName) == EOnlineSessionState::Pending);
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true);

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify DestroySession on an unknown session name fails", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("DestroyKnown"));
	const FName UnknownSessionName = MakeSessionName(TEXT("DestroyUnknown"));
	int32 NumSessionsBefore = INDEX_NONE;
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); DestroyIfPresent(GetSubsystemPtr(), UnknownSessionName); };

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, MakeSettings(2, TEXT("DestroyKnown")))
		.EmplaceLambda([&NumSessionsBefore](IOnlineSubsystem* OnlineSubsystem)
			{
				NumSessionsBefore = OnlineSubsystem->GetSessionInterface()->GetNumSessions();
			})
		// Pins current FOnlineSessionNull::DestroySession behaviour: an unknown name returns false, and both the CompletionDelegate
		// and OnDestroySessionComplete fire once with false.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, UnknownSessionName, false, true, false)
		.EmplaceLambda([SessionName, &NumSessionsBefore](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				CHECK(SessionPtr->GetNumSessions() == NumSessionsBefore);
				CHECK(SessionPtr->GetNamedSession(SessionName) != nullptr);
			})
		// Positive control: destroying the created session succeeds and removes it.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true)
		.EmplaceLambda([SessionName, &NumSessionsBefore](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionPtr = OnlineSubsystem->GetSessionInterface();
				CHECK(SessionPtr->GetNamedSession(SessionName) == nullptr);
				CHECK(SessionPtr->GetNumSessions() == NumSessionsBefore - 1);
			});

	RunToCompletion();
}

SESSION_NULL_LIFECYCLE_TEST_CASE("SubsystemNull. Verify UnregisterPlayer on an unknown session name fails", EG_SESSION_NULL_LIFECYCLE_TAG)
{
	SESSION_NULL_LIFECYCLE_REQUIRE_NULL();
	using namespace SessionNullLifecycle;

	const FName SessionName = MakeSessionName(TEXT("UnregisterKnown"));
	const FName UnknownSessionName = MakeSessionName(TEXT("UnregisterUnknown"));
	const FString MadeUpIdString = FString::Printf(TEXT("SessionNullLifecycle_UnregisterPlayer_%s"), *FTestUtilities::GetUniqueTestString());
	FUniqueNetIdPtr MadeUpId;
	ON_SCOPE_EXIT{ DestroyIfPresent(GetSubsystemPtr(), SessionName); DestroyIfPresent(GetSubsystemPtr(), UnknownSessionName); };

	GetPipeline()
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Create, SessionName, true, true, true, MakeSettings(2, TEXT("UnregisterKnown")))
		.EmplaceLambda([MadeUpIdString, &MadeUpId](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineIdentityPtr IdentityPtr = OnlineSubsystem->GetIdentityInterface();
				REQUIRE(IdentityPtr != nullptr);
				MadeUpId = IdentityPtr->CreateUniquePlayerId(MadeUpIdString);
				REQUIRE(MadeUpId.IsValid());
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::RegisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &MadeUpId)
		// Pins current FOnlineSessionNull::UnregisterPlayers behaviour: an unknown name returns false and OnUnregisterPlayersComplete fires once with false.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::UnregisterPlayer, UnknownSessionName, false, true, false, FOnlineSessionSettings(), &MadeUpId)
		.EmplaceLambda([SessionName, &MadeUpId](IOnlineSubsystem* OnlineSubsystem)
			{
				// The failed call leaves the player registered in the real session.
				CHECK(OnlineSubsystem->GetSessionInterface()->IsPlayerInSession(SessionName, *MadeUpId));
			})
		// Positive control: unregistering from the created session succeeds.
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::UnregisterPlayer, SessionName, true, true, true, FOnlineSessionSettings(), &MadeUpId)
		.EmplaceLambda([SessionName, &MadeUpId](IOnlineSubsystem* OnlineSubsystem)
			{
				CHECK_FALSE(OnlineSubsystem->GetSessionInterface()->IsPlayerInSession(SessionName, *MadeUpId));
			})
		.EmplaceStep<FSessionNullLifecycleStep>(EOp::Destroy, SessionName, true, true, true);

	RunToCompletion();
}

#endif // PLATFORM_DESKTOP
