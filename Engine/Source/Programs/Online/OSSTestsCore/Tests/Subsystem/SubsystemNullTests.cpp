// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

#include "TestDriver.h"

#include "OnlineSubsystemCatchHelper.h"
#include "OnlineSubsystem.h"
#include "OnlineSubsystemImpl.h"
#include "OnlineSubsystemNames.h"

// Null-only FOnlineSubsystemNull getter cases. [.NULL] keeps them from being generated for other subsystems,
// and each case also skips at runtime when it is not running on Null.
// The expected values pin which interfaces FOnlineSubsystemNull provides with default [OnlineSubsystemNull] config.
// Not pinned: GetExternalUIInterface (created only when OSSNull.SupportExternalUI / bSupportExternalUI is set)
// and GetVoiceInterface (created in FOnlineSubsystemNull::Init; the first call runs IOnlineVoice::Init(), and the
// getter returns null if that fails, which depends on engine voice settings).

#define SUBSYSTEMNULL_TAG "[subsysnull]"
#define SUBSYSTEMNULL_NULL_TAG "[.NULL]"
#define EG_SUBSYSTEMNULL_TAG SUBSYSTEMNULL_TAG SUBSYSTEMNULL_NULL_TAG

#define SUBSYSTEMNULL_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, SUBSYSTEMNULL_TAG __VA_ARGS__)

#define SUBSYSTEMNULL_REQUIRE_NULL() \
	if (GetSubsystem() != TEXT("NULL")) \
	{ \
		SKIP("Null-only case: expectations pin FOnlineSubsystemNull behaviour"); \
	}

namespace SubsystemNullTests
{
	struct FInterfaceResult
	{
		const TCHAR* Name;
		bool bIsValid;
	};
}

SUBSYSTEMNULL_TEST_CASE("SubsystemNull. Verify the interfaces FOnlineSubsystemNull provides are valid", EG_SUBSYSTEMNULL_TAG)
{
	SUBSYSTEMNULL_REQUIRE_NULL();

	GetPipeline()
		.EmplaceLambda([](IOnlineSubsystem* OnlineSubsystem)
			{
				REQUIRE(OnlineSubsystem != nullptr);
				FString AuthTypeToExclude;
				// Pins current FOnlineSubsystemNull::Get*Interface behaviour: these return the member created in FOnlineSubsystemNull::Init.
				const SubsystemNullTests::FInterfaceResult Results[] =
				{
					{ TEXT("Session"), OnlineSubsystem->GetSessionInterface().IsValid() },
					{ TEXT("Identity"), OnlineSubsystem->GetIdentityInterface().IsValid() },
					{ TEXT("Leaderboards"), OnlineSubsystem->GetLeaderboardsInterface().IsValid() },
					{ TEXT("TitleFile"), OnlineSubsystem->GetTitleFileInterface().IsValid() },
					{ TEXT("StoreV2"), OnlineSubsystem->GetStoreV2Interface().IsValid() },
					{ TEXT("Purchase"), OnlineSubsystem->GetPurchaseInterface().IsValid() },
					{ TEXT("Achievements"), OnlineSubsystem->GetAchievementsInterface().IsValid() },
					{ TEXT("MessageSanitizer"), OnlineSubsystem->GetMessageSanitizer(0, AuthTypeToExclude).IsValid() },
				};
				for (const SubsystemNullTests::FInterfaceResult& Result : Results)
				{
					const FString InterfaceName(Result.Name);
					CAPTURE(InterfaceName);
					CHECK(Result.bIsValid);
				}
			});

	RunToCompletion();
}

SUBSYSTEMNULL_TEST_CASE("SubsystemNull. Verify the interfaces FOnlineSubsystemNull does not provide return null", EG_SUBSYSTEMNULL_TAG)
{
	SUBSYSTEMNULL_REQUIRE_NULL();

	GetPipeline()
		.EmplaceLambda([](IOnlineSubsystem* OnlineSubsystem)
			{
				REQUIRE(OnlineSubsystem != nullptr);
				// Positive control: the same subsystem returns a valid Session interface.
				CHECK(OnlineSubsystem->GetSessionInterface().IsValid());

				// Pins current FOnlineSubsystemNull::Get*Interface behaviour: these getters return nullptr.
				const SubsystemNullTests::FInterfaceResult Results[] =
				{
					{ TEXT("Friends"), OnlineSubsystem->GetFriendsInterface().IsValid() },
					{ TEXT("Party"), OnlineSubsystem->GetPartyInterface().IsValid() },
					{ TEXT("Groups"), OnlineSubsystem->GetGroupsInterface().IsValid() },
					{ TEXT("SharedCloud"), OnlineSubsystem->GetSharedCloudInterface().IsValid() },
					{ TEXT("UserCloud"), OnlineSubsystem->GetUserCloudInterface().IsValid() },
					{ TEXT("Entitlements"), OnlineSubsystem->GetEntitlementsInterface().IsValid() },
					{ TEXT("Time"), OnlineSubsystem->GetTimeInterface().IsValid() },
					{ TEXT("Events"), OnlineSubsystem->GetEventsInterface().IsValid() },
					{ TEXT("Sharing"), OnlineSubsystem->GetSharingInterface().IsValid() },
					{ TEXT("User"), OnlineSubsystem->GetUserInterface().IsValid() },
					{ TEXT("Message"), OnlineSubsystem->GetMessageInterface().IsValid() },
					{ TEXT("Presence"), OnlineSubsystem->GetPresenceInterface().IsValid() },
					{ TEXT("Chat"), OnlineSubsystem->GetChatInterface().IsValid() },
					{ TEXT("Stats"), OnlineSubsystem->GetStatsInterface().IsValid() },
					{ TEXT("TurnBased"), OnlineSubsystem->GetTurnBasedInterface().IsValid() },
					{ TEXT("Tournament"), OnlineSubsystem->GetTournamentInterface().IsValid() },
					// Not overridden by FOnlineSubsystemNull: FOnlineSubsystemImpl defaults return nullptr.
					{ TEXT("GameActivity"), OnlineSubsystem->GetGameActivityInterface().IsValid() },
					{ TEXT("GameItemStats"), OnlineSubsystem->GetGameItemStatsInterface().IsValid() },
					{ TEXT("GameMatches"), OnlineSubsystem->GetGameMatchesInterface().IsValid() },
					{ TEXT("ContentAgeRestriction"), OnlineSubsystem->GetOnlineContentAgeRestrictionInterface().IsValid() },
				};
				for (const SubsystemNullTests::FInterfaceResult& Result : Results)
				{
					const FString InterfaceName(Result.Name);
					CAPTURE(InterfaceName);
					CHECK_FALSE(Result.bIsValid);
				}
			});

	RunToCompletion();
}

SUBSYSTEMNULL_TEST_CASE("SubsystemNull. Verify GetAppId, GetOnlineServiceName, GetSubsystemName and GetInstanceName", EG_SUBSYSTEMNULL_TAG)
{
	SUBSYSTEMNULL_REQUIRE_NULL();

	GetPipeline()
		.EmplaceLambda([](IOnlineSubsystem* OnlineSubsystem)
			{
				REQUIRE(OnlineSubsystem != nullptr);
				// Pins current FOnlineSubsystemNull::GetAppId behaviour: always an empty string.
				CHECK(OnlineSubsystem->GetAppId().IsEmpty());
				// Pins current FOnlineSubsystemNull::GetOnlineServiceName behaviour.
				CHECK(OnlineSubsystem->GetOnlineServiceName().ToString().Equals(TEXT("Null"), ESearchCase::CaseSensitive));
				CHECK(OnlineSubsystem->GetSubsystemName() == NULL_SUBSYSTEM);
				// The harness uses the default Null instance.
				CHECK(OnlineSubsystem->GetInstanceName() == FOnlineSubsystemImpl::DefaultInstanceName);
			});

	RunToCompletion();
}

SUBSYSTEMNULL_TEST_CASE("SubsystemNull. Verify repeated Session and Identity getter calls return the same instance", EG_SUBSYSTEMNULL_TAG)
{
	SUBSYSTEMNULL_REQUIRE_NULL();

	GetPipeline()
		.EmplaceLambda([](IOnlineSubsystem* OnlineSubsystem)
			{
				REQUIRE(OnlineSubsystem != nullptr);
				{
					const FString InterfaceName(TEXT("Session"));
					CAPTURE(InterfaceName);
					const IOnlineSessionPtr First = OnlineSubsystem->GetSessionInterface();
					REQUIRE(First.IsValid());
					CHECK(OnlineSubsystem->GetSessionInterface() == First);
				}
				{
					const FString InterfaceName(TEXT("Identity"));
					CAPTURE(InterfaceName);
					const IOnlineIdentityPtr First = OnlineSubsystem->GetIdentityInterface();
					REQUIRE(First.IsValid());
					CHECK(OnlineSubsystem->GetIdentityInterface() == First);
				}
			});

	RunToCompletion();
}

#endif // PLATFORM_DESKTOP
