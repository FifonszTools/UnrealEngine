// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Null-only OSSv1 ResetAchievements cases. Expected values come from the [OnlineSubsystemNull] section of the
// OSSTests DefaultEngine.ini (Achievement_0 = EASY). [.NULL] keeps the cases off other services in the services list;
// the GetSubsystem() SKIP at the start of each case covers configs whose services list has no Null entry.
// The Null subsystem is not recreated between cases. Each case queries and resets only a made-up per-run user id
// (Null Query/Reset key on the player id and don't check login), never the logged-in user, so no other case depends
// on cache state left by these cases. The "never queried" negative uses a made-up id unique to this file that no case queries.

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#include "HAL/Platform.h"
#if PLATFORM_DESKTOP

// ResetAchievements is only declared when !UE_BUILD_SHIPPING.
#if !UE_BUILD_SHIPPING

#include "TestDriver.h"
#include "TestUtilities.h"
#include "OnlineSubsystemCatchHelper.h"

#include "Misc/Guid.h"
#include "Interfaces/OnlineIdentityInterface.h"
#include "Interfaces/OnlineAchievementsInterface.h"

#define ACHIEVEMENTS_RESET_NULL_SUITE_TAG "[suite_achievements]"
#define ACHIEVEMENTS_RESET_NULL_TAG "[achievementsresetnull][.NULL]"

#define ACHIEVEMENTS_RESET_NULL_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, ACHIEVEMENTS_RESET_NULL_SUITE_TAG __VA_ARGS__)

#define ACHIEVEMENTS_RESET_REQUIRE_NULL() \
	if (!GetSubsystem().Equals(TEXT("NULL"), ESearchCase::IgnoreCase)) \
	{ \
		SKIP("Null-only: expected values come from the [OnlineSubsystemNull] config"); \
	}

namespace AchievementsNullResetTests
{
	static const TCHAR* const EasyId = TEXT("EASY");
	static const TCHAR* const ResetNeverQueriedUserId = TEXT("osstests-reset-never-queried-user");
	static const TCHAR* const DummyAchievementId = TEXT("osstests-reset-dummy-entry");

	static const FOnlineAchievement* FindAchievement(const TArray<FOnlineAchievement>& Achievements, const TCHAR* Id)
	{
		return Achievements.FindByPredicate([Id](const FOnlineAchievement& Achievement) { return Achievement.Id.Equals(Id, ESearchCase::CaseSensitive); });
	}

	static FUniqueNetIdPtr CreateMadeUpUserId(IOnlineSubsystem* OnlineSubsystem, const FString& Id)
	{
		IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
		REQUIRE(Identity != nullptr);
		FUniqueNetIdPtr UserId = Identity->CreateUniquePlayerId(Id);
		REQUIRE(UserId.IsValid());
		return UserId;
	}

	static FString MakePerRunUserId()
	{
		return FString::Printf(TEXT("osstests-reset-user-%s"), *FGuid::NewGuid().ToString());
	}

	// Null completes QueryAchievements synchronously; the completion count proves the delegate fired exactly once.
	static void QueryAchievementsOnce(IOnlineAchievementsPtr Achievements, const FUniqueNetId& UserId)
	{
		TSharedRef<int32> NumCompletions = MakeShared<int32>(0);
		TSharedRef<bool> bQuerySucceeded = MakeShared<bool>(false);
		Achievements->QueryAchievements(UserId, FOnQueryAchievementsCompleteDelegate::CreateLambda([NumCompletions, bQuerySucceeded](const FUniqueNetId&, const bool bWasSuccessful)
			{
				++(*NumCompletions);
				*bQuerySucceeded = bWasSuccessful;
			}));
		REQUIRE(*NumCompletions == 1);
		REQUIRE(*bQuerySucceeded);
	}

	// Same count, every id still present (the lookup by id is the id check), same Progress.
	static void CheckSameEntries(const TArray<FOnlineAchievement>& Before, const TArray<FOnlineAchievement>& After)
	{
		CHECK(After.Num() == Before.Num());
		for (const FOnlineAchievement& BeforeEntry : Before)
		{
			CAPTURE(BeforeEntry.Id);
			const FOnlineAchievement* AfterEntry = FindAchievement(After, *BeforeEntry.Id);
			REQUIRE(AfterEntry != nullptr);
			CHECK(AfterEntry->Progress == BeforeEntry.Progress);
		}
	}
}

ACHIEVEMENTS_RESET_NULL_TEST_CASE("Verify Achievements ResetAchievements on Null returns true for a queried user and keeps the cached count and ids", ACHIEVEMENTS_RESET_NULL_TAG "[resetachievements]")
{
	ACHIEVEMENTS_RESET_REQUIRE_NULL();
	using namespace AchievementsNullResetTests;

	// No WriteAchievements step: Null Write never changes cached Progress, so it adds nothing observable here.
	const FString PerRunUserId = MakePerRunUserId();
	int32 NumUsersToImplicitLogin = 1;
	bool bLogout = true;
	bool bWaitBeforeLogout = true;

	GetLoginPipeline(NumUsersToImplicitLogin)
		.EmplaceLambda([&PerRunUserId](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineAchievementsPtr Achievements = OnlineSubsystem->GetAchievementsInterface();
				REQUIRE(Achievements != nullptr);
				FUniqueNetIdPtr UserId = CreateMadeUpUserId(OnlineSubsystem, PerRunUserId);

				QueryAchievementsOnce(Achievements, *UserId);

				TArray<FOnlineAchievement> CachedBefore;
				REQUIRE(Achievements->GetCachedAchievements(*UserId, CachedBefore) == EOnlineCachedResult::Success);
				REQUIRE(FindAchievement(CachedBefore, EasyId) != nullptr);

				CHECK(Achievements->ResetAchievements(*UserId));

				TArray<FOnlineAchievement> CachedAfter;
				REQUIRE(Achievements->GetCachedAchievements(*UserId, CachedAfter) == EOnlineCachedResult::Success);
				CHECK(CachedAfter.Num() == CachedBefore.Num());
				for (const FOnlineAchievement& Before : CachedBefore)
				{
					CAPTURE(Before.Id);
					const FOnlineAchievement* After = FindAchievement(CachedAfter, *Before.Id);
					REQUIRE(After != nullptr);
					// Pins current FOnlineAchievementsNull::ResetAchievements behaviour: Progress is 0 before the reset too; Null cannot hold Progress > 0 today, so the zeroing is not observable.
					CHECK(After->Progress == 0.0);
				}
			});

	RunToCompletion(bLogout, bWaitBeforeLogout);
}

ACHIEVEMENTS_RESET_NULL_TEST_CASE("Verify Achievements ResetAchievements on Null returns false for a user whose achievements were never queried and the queried user's cache keeps the same count and ids", ACHIEVEMENTS_RESET_NULL_TAG "[resetachievements]")
{
	ACHIEVEMENTS_RESET_REQUIRE_NULL();
	using namespace AchievementsNullResetTests;

	const FString PerRunUserId = MakePerRunUserId();
	int32 NumUsersToImplicitLogin = 1;
	bool bLogout = true;
	bool bWaitBeforeLogout = true;

	GetLoginPipeline(NumUsersToImplicitLogin)
		.EmplaceLambda([&PerRunUserId](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineAchievementsPtr Achievements = OnlineSubsystem->GetAchievementsInterface();
				REQUIRE(Achievements != nullptr);
				FUniqueNetIdPtr QueriedUser = CreateMadeUpUserId(OnlineSubsystem, PerRunUserId);

				QueryAchievementsOnce(Achievements, *QueriedUser);

				TArray<FOnlineAchievement> CachedBefore;
				REQUIRE(Achievements->GetCachedAchievements(*QueriedUser, CachedBefore) == EOnlineCachedResult::Success);
				REQUIRE(FindAchievement(CachedBefore, EasyId) != nullptr);

				FUniqueNetIdPtr NeverQueriedUser = CreateMadeUpUserId(OnlineSubsystem, FString(ResetNeverQueriedUserId));
				REQUIRE(*NeverQueriedUser != *QueriedUser);

				// Negative first, before anything else touches the queried user's cache.
				CHECK_FALSE(Achievements->ResetAchievements(*NeverQueriedUser));

				// The failed reset does not create a cache entry for the never-queried user; the seeded out array stays untouched.
				TArray<FOnlineAchievement> NeverQueriedCached;
				NeverQueriedCached.Add(FOnlineAchievement{ FString(DummyAchievementId), 42.0 });
				CHECK(Achievements->GetCachedAchievements(*NeverQueriedUser, NeverQueriedCached) == EOnlineCachedResult::NotFound);
				REQUIRE(NeverQueriedCached.Num() == 1);
				CHECK(NeverQueriedCached[0].Id == DummyAchievementId);
				CHECK(NeverQueriedCached[0].Progress == 42.0);

				// The queried user's cache is still there with the same count, every id still present and the same Progress.
				TArray<FOnlineAchievement> CachedAfter;
				REQUIRE(Achievements->GetCachedAchievements(*QueriedUser, CachedAfter) == EOnlineCachedResult::Success);
				CheckSameEntries(CachedBefore, CachedAfter);

				// Positive control: the same call succeeds for the queried user.
				CHECK(Achievements->ResetAchievements(*QueriedUser));
			});

	RunToCompletion(bLogout, bWaitBeforeLogout);
}

#undef ACHIEVEMENTS_RESET_REQUIRE_NULL
#undef ACHIEVEMENTS_RESET_NULL_TEST_CASE
#undef ACHIEVEMENTS_RESET_NULL_TAG
#undef ACHIEVEMENTS_RESET_NULL_SUITE_TAG

#endif // !UE_BUILD_SHIPPING

#endif // PLATFORM_DESKTOP
