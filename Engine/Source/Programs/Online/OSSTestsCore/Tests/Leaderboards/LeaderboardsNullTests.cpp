// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"
#include "TestDriver.h"

#include "OnlineSubsystemCatchHelper.h"

#include "Interfaces/OnlineIdentityInterface.h"
#include "Helpers/Identity/IdentityGetUniquePlayerIdHelper.h"
#include "Helpers/Leaderboards/LeaderboardsWriteLeaderboardsHelper.h"
#include "Helpers/Leaderboards/LeaderboardsFlushLeaderboardsHelper.h"
#include "Helpers/Leaderboards/LeaderboardsNullReadHelper.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

// Null-only leaderboard cases: they check values and error behaviour that OnlineSubsystemNull produces.
// On every other subsystem they SKIP, so the shared Leaderboards cases keep their behaviour there.

#define LEADERBOARDS_TAG "[suite_leaderboards]"
#define EG_LEADERBOARDS_NULL_TAG "[leaderboardsnull]"

#define LEADERBOARDS_NULL_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, LEADERBOARDS_TAG EG_LEADERBOARDS_NULL_TAG __VA_ARGS__)

namespace LeaderboardsNullTests
{
	const FString ScoreStat = TEXT("Scores");

	FOnlineLeaderboardWrite MakeScoreWrite(const FString& LeaderboardName, int32 Score)
	{
		FOnlineLeaderboardWrite WriteObject;
		WriteObject.LeaderboardNames = { LeaderboardName };
		WriteObject.SortMethod = ELeaderboardSort::Ascending;
		WriteObject.UpdateMethod = ELeaderboardUpdateMethod::KeepBest;
		WriteObject.RatedStat = ScoreStat;
		WriteObject.SetIntStat(ScoreStat, Score);
		return WriteObject;
	}

	FOnlineLeaderboardReadRef MakeRead(const FString& LeaderboardName)
	{
		FOnlineLeaderboardReadRef ReadObject = MakeShared<FOnlineLeaderboardRead>();
		ReadObject->LeaderboardName = LeaderboardName;
		ReadObject->SortedColumn = ScoreStat;
		ReadObject->ColumnMetadata.Add(FColumnMetaData(ScoreStat, EOnlineKeyValuePairDataType::Int32));
		return ReadObject;
	}

	/** Checks Row has an Int32 Scores column equal to ExpectedScore. */
	void CheckScore(const FOnlineStatsRow& Row, int32 ExpectedScore)
	{
		const FVariantData* Score = Row.Columns.Find(ScoreStat);
		REQUIRE(Score != nullptr);
		CHECK(Score->GetType() == EOnlineKeyValuePairDataType::Int32);
		int32 Value = 0;
		Score->GetValue(Value);
		CHECK(Value == ExpectedScore);
	}

	FLeaderboardsNullReadStep::FIssueRead ReadForPlayers(TArray<FUniqueNetIdPtr*> PlayerIds)
	{
		return [PlayerIds](IOnlineLeaderboards& Leaderboards, FOnlineLeaderboardReadRef& ReadObject)
		{
			TArray<FUniqueNetIdRef> Players;
			for (FUniqueNetIdPtr* PlayerId : PlayerIds)
			{
				REQUIRE(PlayerId->IsValid());
				Players.Add(PlayerId->ToSharedRef());
			}
			return Leaderboards.ReadLeaderboards(Players, ReadObject);
		};
	}

	FLeaderboardsNullReadStep::FIssueRead ReadForFriends(int32 LocalUserNum)
	{
		return [LocalUserNum](IOnlineLeaderboards& Leaderboards, FOnlineLeaderboardReadRef& ReadObject)
		{
			return Leaderboards.ReadLeaderboardsForFriends(LocalUserNum, ReadObject);
		};
	}
}

LEADERBOARDS_NULL_TEST_CASE("SubsystemNull. Verify WriteLeaderboards and FlushLeaderboards then ReadLeaderboards returns the written row", "[writeleaderboards][flushleaderboards][readleaderboards]")
{
	using namespace LeaderboardsNullTests;
	if (GetSubsystem() != "NULL")
	{
		SKIP("Null semantics: row contents and rank come from OnlineSubsystemNull's in-memory leaderboards");
	}

	const int32 LocalUserNum = 0;
	FUniqueNetIdPtr LocalUserId = nullptr;
	FName LocalSessionName = TEXT("NullLeaderboardsSession");
	const FString LeaderboardName = TEXT("OSSTestsNull_WriteRead");
	FOnlineLeaderboardWrite WriteObject = MakeScoreWrite(LeaderboardName, 1234);

	GetLoginPipeline(1)
		.EmplaceStep<FIdentityGetUniquePlayerIdStep>(LocalUserNum, [&LocalUserId](FUniqueNetIdPtr InUserId) { LocalUserId = InUserId; })
		.EmplaceStep<FLeaderboardsWriteLeaderboardsStep>(LocalSessionName, &LocalUserId, WriteObject)
		.EmplaceStep<FLeaderboardsFlushLeaderboardsStep>(LocalSessionName)
		.EmplaceStep<FLeaderboardsNullReadStep>(MakeRead(LeaderboardName), true, ReadForPlayers({ &LocalUserId }),
			[&LocalUserId](FOnlineLeaderboardRead& ReadObject)
			{
				CHECK(ReadObject.ReadState == EOnlineAsyncTaskState::Done);
				REQUIRE(ReadObject.Rows.Num() == 1);
				const FOnlineStatsRow& Row = ReadObject.Rows[0];
				REQUIRE(Row.PlayerId.IsValid());
				CHECK(*Row.PlayerId == *LocalUserId);
				CHECK(Row.NickName == LocalUserId->ToString());
				CheckScore(Row, 1234);
				// Pins current Null behaviour: FOnlineLeaderboardsNull computes no rank, rows keep Rank -1; open question for the subsystem owner; UE-421737.
				CHECK(Row.Rank == -1);
			});

	RunToCompletion();
}

LEADERBOARDS_NULL_TEST_CASE("SubsystemNull. Verify a second WriteLeaderboards keeps the best value for an ascending leaderboard", "[writeleaderboards][readleaderboards]")
{
	using namespace LeaderboardsNullTests;
	if (GetSubsystem() != "NULL")
	{
		SKIP("Null semantics: OnlineSubsystemNull keeps the best Int32 value by SortMethod");
	}

	const int32 LocalUserNum = 0;
	FUniqueNetIdPtr LocalUserId = nullptr;
	FName LocalSessionName = TEXT("NullLeaderboardsSession");
	const FString LeaderboardName = TEXT("OSSTestsNull_KeepBest");
	FOnlineLeaderboardWrite FirstWrite = MakeScoreWrite(LeaderboardName, 50);
	FOnlineLeaderboardWrite WorseWrite = MakeScoreWrite(LeaderboardName, 80);
	FOnlineLeaderboardWrite BetterWrite = MakeScoreWrite(LeaderboardName, 20);

	GetLoginPipeline(1)
		.EmplaceStep<FIdentityGetUniquePlayerIdStep>(LocalUserNum, [&LocalUserId](FUniqueNetIdPtr InUserId) { LocalUserId = InUserId; })
		.EmplaceStep<FLeaderboardsWriteLeaderboardsStep>(LocalSessionName, &LocalUserId, FirstWrite)
		.EmplaceStep<FLeaderboardsWriteLeaderboardsStep>(LocalSessionName, &LocalUserId, WorseWrite)
		.EmplaceStep<FLeaderboardsFlushLeaderboardsStep>(LocalSessionName)
		.EmplaceStep<FLeaderboardsNullReadStep>(MakeRead(LeaderboardName), true, ReadForPlayers({ &LocalUserId }),
			[](FOnlineLeaderboardRead& ReadObject)
			{
				// Ascending: a higher score does not replace the stored 50.
				REQUIRE(ReadObject.Rows.Num() == 1);
				CheckScore(ReadObject.Rows[0], 50);
			})
		.EmplaceStep<FLeaderboardsWriteLeaderboardsStep>(LocalSessionName, &LocalUserId, BetterWrite)
		.EmplaceStep<FLeaderboardsFlushLeaderboardsStep>(LocalSessionName)
		.EmplaceStep<FLeaderboardsNullReadStep>(MakeRead(LeaderboardName), true, ReadForPlayers({ &LocalUserId }),
			[](FOnlineLeaderboardRead& ReadObject)
			{
				// Ascending: a lower score replaces it.
				REQUIRE(ReadObject.Rows.Num() == 1);
				CheckScore(ReadObject.Rows[0], 20);
			});

	RunToCompletion();
}

LEADERBOARDS_NULL_TEST_CASE("SubsystemNull. Verify ReadLeaderboardsForFriends with no friends returns the local user's row twice on Null (duplicate id)", "[writeleaderboards][readleaderboardsforfriends]")
{
	using namespace LeaderboardsNullTests;
	if (GetSubsystem() != "NULL")
	{
		SKIP("Null semantics: OnlineSubsystemNull has no friends list and reads the local user plus every row on the board");
	}

	const int32 LocalUserNum = 0;
	FUniqueNetIdPtr LocalUserId = nullptr;
	FName LocalSessionName = TEXT("NullLeaderboardsSession");
	const FString LeaderboardName = TEXT("OSSTestsNull_Friends");
	FOnlineLeaderboardWrite WriteObject = MakeScoreWrite(LeaderboardName, 77);

	// Null has no friends list: ReadLeaderboardsForFriends reads the local user plus every player with a row on the board (OnlineLeaderboardInterfaceNull.cpp:52-81).
	GetLoginPipeline(1)
		.EmplaceStep<FIdentityGetUniquePlayerIdStep>(LocalUserNum, [&LocalUserId](FUniqueNetIdPtr InUserId) { LocalUserId = InUserId; })
		.EmplaceStep<FLeaderboardsWriteLeaderboardsStep>(LocalSessionName, &LocalUserId, WriteObject)
		.EmplaceStep<FLeaderboardsFlushLeaderboardsStep>(LocalSessionName)
		.EmplaceStep<FLeaderboardsNullReadStep>(MakeRead(LeaderboardName), true, ReadForFriends(LocalUserNum),
			[&LocalUserId](FOnlineLeaderboardRead& ReadObject)
			{
				CHECK(ReadObject.ReadState == EOnlineAsyncTaskState::Done);
				// Pins current OnlineSubsystemNull behaviour (FOnlineLeaderboardsNull::ReadLeaderboardsForFriends adds the local id twice: pointer-compare AddUnique); open question for the subsystem owner; UE-421737. Update this case when Null dedupes by value.
				REQUIRE(ReadObject.Rows.Num() == 2);
				for (const FOnlineStatsRow& Row : ReadObject.Rows)
				{
					REQUIRE(Row.PlayerId.IsValid());
					CHECK(*Row.PlayerId == *LocalUserId);
					CheckScore(Row, 77);
					// Pins current Null behaviour: FOnlineLeaderboardsNull computes no rank, rows keep Rank -1; open question for the subsystem owner; UE-421737.
					CHECK(Row.Rank == -1);
				}
			});

	RunToCompletion();
}

LEADERBOARDS_NULL_TEST_CASE("SubsystemNull. Verify ReadLeaderboards on an unknown leaderboard name returns an empty row for the user", "[readleaderboards][readleaderboardsforfriends]")
{
	using namespace LeaderboardsNullTests;
	if (GetSubsystem() != "NULL")
	{
		SKIP("Null semantics: an unknown board succeeds with an empty row per player on Null; no contract for other services");
	}

	const int32 LocalUserNum = 0;
	// A local user slot that is never logged in by these tests.
	const int32 NotLoggedInUserNum = 7;
	FUniqueNetIdPtr LocalUserId = nullptr;
	const FString UnknownLeaderboardName = TEXT("OSSTestsNull_NeverWritten");

	GetLoginPipeline(1)
		.EmplaceStep<FIdentityGetUniquePlayerIdStep>(LocalUserNum, [&LocalUserId](FUniqueNetIdPtr InUserId) { LocalUserId = InUserId; })
		// Pins current Null behaviour: FOnlineLeaderboardsNull::ReadLeaderboards reports success on an unknown board with an empty Rank -1 row per player; open question for the subsystem owner; UE-421737.
		.EmplaceStep<FLeaderboardsNullReadStep>(MakeRead(UnknownLeaderboardName), true, ReadForPlayers({ &LocalUserId }),
			[&LocalUserId](FOnlineLeaderboardRead& ReadObject)
			{
				CHECK(ReadObject.ReadState == EOnlineAsyncTaskState::Done);
				REQUIRE(ReadObject.Rows.Num() == 1);
				const FOnlineStatsRow& Row = ReadObject.Rows[0];
				REQUIRE(Row.PlayerId.IsValid());
				CHECK(*Row.PlayerId == *LocalUserId);
				CHECK(Row.Columns.Num() == 0);
				CHECK(Row.Rank == -1);
			})
		// No players to read (no user at this slot, no rows on the board): the read reports failure (OnlineLeaderboardInterfaceNull.cpp:10-16,48).
		.EmplaceStep<FLeaderboardsNullReadStep>(MakeRead(UnknownLeaderboardName), false, ReadForFriends(NotLoggedInUserNum),
			[](FOnlineLeaderboardRead& ReadObject)
			{
				CHECK(ReadObject.ReadState == EOnlineAsyncTaskState::Failed);
				CHECK(ReadObject.Rows.Num() == 0);
			});

	RunToCompletion();
}

LEADERBOARDS_NULL_TEST_CASE("SubsystemNull. Verify WriteLeaderboards for an invalid user id does not change the logged in user's row", "[writeleaderboards][readleaderboards]")
{
	using namespace LeaderboardsNullTests;
	if (GetSubsystem() != "NULL")
	{
		SKIP("Null semantics: OnlineSubsystemNull accepts a write for any user id; no contract for other services");
	}

	const int32 LocalUserNum = 0;
	FUniqueNetIdPtr LocalUserId = nullptr;
	FUniqueNetIdPtr InvalidUserId = nullptr;
	FName LocalSessionName = TEXT("NullLeaderboardsSession");
	const FString LeaderboardName = TEXT("OSSTestsNull_InvalidUser");
	FOnlineLeaderboardWrite WriteObject = MakeScoreWrite(LeaderboardName, 99);

	GetLoginPipeline(1)
		.EmplaceStep<FIdentityGetUniquePlayerIdStep>(LocalUserNum, [&LocalUserId](FUniqueNetIdPtr InUserId) { LocalUserId = InUserId; })
		.EmplaceLambda([&InvalidUserId, &LocalSessionName, &WriteObject](IOnlineSubsystem* OnlineSubsystem)
		{
			IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
			REQUIRE(Identity.IsValid());
			InvalidUserId = Identity->CreateUniquePlayerId(FString());
			REQUIRE(InvalidUserId.IsValid());
			CHECK_FALSE(InvalidUserId->IsValid());

			IOnlineLeaderboardsPtr Leaderboards = OnlineSubsystem->GetLeaderboardsInterface();
			REQUIRE(Leaderboards.IsValid());
			// Pins current Null behaviour: FOnlineLeaderboardsNull::WriteLeaderboards does not validate the user id and returns true; open question for the subsystem owner; UE-421737.
			CHECK(Leaderboards->WriteLeaderboards(LocalSessionName, *InvalidUserId, WriteObject) == true);
		})
		.EmplaceStep<FLeaderboardsNullReadStep>(MakeRead(LeaderboardName), true, ReadForPlayers({ &LocalUserId }),
			[&LocalUserId](FOnlineLeaderboardRead& ReadObject)
			{
				// The logged in user only gets the empty placeholder row: the invalid-id write did not land on them.
				REQUIRE(ReadObject.Rows.Num() == 1);
				const FOnlineStatsRow& Row = ReadObject.Rows[0];
				REQUIRE(Row.PlayerId.IsValid());
				CHECK(*Row.PlayerId == *LocalUserId);
				CHECK(Row.Columns.Num() == 0);
				CHECK(Row.Rank == -1);
			})
		// Pins current Null behaviour: FOnlineLeaderboardsNull::WriteLeaderboards stores the invalid id's write and it reads back; open question for the subsystem owner; UE-421737.
		.EmplaceStep<FLeaderboardsNullReadStep>(MakeRead(LeaderboardName), true, ReadForPlayers({ &InvalidUserId }),
			[](FOnlineLeaderboardRead& ReadObject)
			{
				REQUIRE(ReadObject.Rows.Num() == 1);
				REQUIRE(ReadObject.Rows[0].PlayerId.IsValid());
				CHECK_FALSE(ReadObject.Rows[0].PlayerId->IsValid());
				CheckScore(ReadObject.Rows[0], 99);
			});

	RunToCompletion();
}

#endif // PLATFORM_DESKTOP
