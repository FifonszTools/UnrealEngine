// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"
#include "TestDriver.h"

#include "OnlineSubsystemCatchHelper.h"

#include "Interfaces/OnlineLeaderboardInterface.h"
#include "Misc/ScopeExit.h"
#include "Helpers/Identity/IdentityGetUniquePlayerIdHelper.h"
#include "Helpers/Leaderboards/LeaderboardsNullReadHelper.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

// Null-only cases for the leaderboard calls OnlineSubsystemNull does not support
// (ReadLeaderboardsAroundRank, ReadLeaderboardsAroundUser, WriteOnlinePlayerRatings).
// On every other subsystem they SKIP.

#define LEADERBOARDS_UNSUPPORTED_SUITE_TAG "[suite_leaderboards]"
#define LEADERBOARDS_UNSUPPORTED_NULL_TAG "[leaderboardsunsupportednull]"

#define LEADERBOARDS_UNSUPPORTED_NULL_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, LEADERBOARDS_UNSUPPORTED_SUITE_TAG LEADERBOARDS_UNSUPPORTED_NULL_TAG __VA_ARGS__)

namespace LeaderboardsNullUnsupportedTests
{
	const FString ScoreStat = TEXT("Scores");

	FOnlineLeaderboardReadRef MakeRead(const FString& LeaderboardName)
	{
		FOnlineLeaderboardReadRef ReadObject = MakeShared<FOnlineLeaderboardRead, ESPMode::ThreadSafe>();
		ReadObject->LeaderboardName = LeaderboardName;
		ReadObject->SortedColumn = ScoreStat;
		ReadObject->ColumnMetadata.Add(FColumnMetaData(ScoreStat, EOnlineKeyValuePairDataType::Int32));
		return ReadObject;
	}

	FLeaderboardsNullReadStep::FIssueRead ReadForPlayer(FUniqueNetIdPtr* PlayerId)
	{
		return [PlayerId](IOnlineLeaderboards& Leaderboards, FOnlineLeaderboardReadRef& ReadObject)
		{
			REQUIRE(PlayerId->IsValid());
			return Leaderboards.ReadLeaderboards({ PlayerId->ToSharedRef() }, ReadObject);
		};
	}

	/** Positive control: the read for the logged in user succeeded and returned that user's (empty) row. */
	void CheckControlRead(const FOnlineLeaderboardRead& ReadObject, const FUniqueNetIdPtr& LocalUserId)
	{
		CHECK(ReadObject.ReadState == EOnlineAsyncTaskState::Done);
		REQUIRE(ReadObject.Rows.Num() == 1);
		const FOnlineStatsRow& Row = ReadObject.Rows[0];
		REQUIRE(Row.PlayerId.IsValid());
		REQUIRE(LocalUserId.IsValid());
		CHECK(*Row.PlayerId == *LocalUserId);
		CHECK(Row.Columns.Num() == 0);
	}

	/**
	 * Issues a leaderboard read call that is expected to return false. Null returns false synchronously, so right after
	 * the call (and again one tick later) it checks OnLeaderboardReadComplete did not fire and the read object was not
	 * touched (ReadState NotStarted, no rows, LeaderboardName, SortedColumn and ColumnMetadata count as before the call).
	 * Null logs the expected "not supported" line on LogOnlineLeaderboard at Warning; the step caps that category at
	 * Error (never making it louder) around the call only, restored with ON_SCOPE_EXIT.
	 * The delegate captures only a shared counter, never this step, and is cleared when the step ends or is destroyed.
	 */
	struct FLeaderboardsNullUnsupportedReadStep : public FTestPipeline::FStep
	{
		using FIssueRead = TFunction<bool(IOnlineLeaderboards&, FOnlineLeaderboardReadRef&)>;

		FLeaderboardsNullUnsupportedReadStep(FOnlineLeaderboardReadRef InReadObject, FIssueRead&& InIssueRead)
			: ReadObject(InReadObject)
			, IssueRead(MoveTemp(InIssueRead))
		{
		}

		virtual ~FLeaderboardsNullUnsupportedReadStep()
		{
			ClearReadDelegate();
		}

		virtual EContinuance Tick(IOnlineSubsystem* OnlineSubsystem) override
		{
			if (!bIssued)
			{
				bIssued = true;
				OnlineLeaderboardsPtr = OnlineSubsystem->GetLeaderboardsInterface();
				REQUIRE(OnlineLeaderboardsPtr.IsValid());

				TSharedRef<int32> LocalNumCalls = NumCalls;
				ReadCompleteHandle = OnlineLeaderboardsPtr->AddOnLeaderboardReadCompleteDelegate_Handle(
					FOnLeaderboardReadCompleteDelegate::CreateLambda([LocalNumCalls](bool)
					{
						++(*LocalNumCalls);
					}));

				SavedLeaderboardName = ReadObject->LeaderboardName;
				SavedSortedColumn = ReadObject->SortedColumn;
				SavedNumColumnMetadata = ReadObject->ColumnMetadata.Num();

				bool bResult = true;
				{
					const ELogVerbosity::Type SavedVerbosity = LogOnlineLeaderboard.GetVerbosity();
					ON_SCOPE_EXIT{ LogOnlineLeaderboard.SetVerbosity(SavedVerbosity); };
					LogOnlineLeaderboard.SetVerbosity(FMath::Min(SavedVerbosity, ELogVerbosity::Error));
					bResult = IssueRead(*OnlineLeaderboardsPtr, ReadObject);
				}
				CHECK(bResult == false);
				CheckUntouched();
				return EContinuance::ContinueStepping;
			}

			CheckUntouched();
			ClearReadDelegate();
			return EContinuance::Done;
		}

	private:
		void CheckUntouched() const
		{
			CHECK(*NumCalls == 0);
			CHECK(ReadObject->ReadState == EOnlineAsyncTaskState::NotStarted);
			CHECK(ReadObject->Rows.Num() == 0);
			CHECK(ReadObject->LeaderboardName == SavedLeaderboardName);
			CHECK(ReadObject->SortedColumn == SavedSortedColumn);
			CHECK(ReadObject->ColumnMetadata.Num() == SavedNumColumnMetadata);
		}

		void ClearReadDelegate()
		{
			if (OnlineLeaderboardsPtr.IsValid() && ReadCompleteHandle.IsValid())
			{
				OnlineLeaderboardsPtr->ClearOnLeaderboardReadCompleteDelegate_Handle(ReadCompleteHandle);
				ReadCompleteHandle.Reset();
			}
		}

		FOnlineLeaderboardReadRef ReadObject;
		FIssueRead IssueRead;
		IOnlineLeaderboardsPtr OnlineLeaderboardsPtr;
		FDelegateHandle ReadCompleteHandle;
		TSharedRef<int32> NumCalls = MakeShared<int32>(0);
		FString SavedLeaderboardName;
		FString SavedSortedColumn;
		int32 SavedNumColumnMetadata = 0;
		bool bIssued = false;
	};
}

LEADERBOARDS_UNSUPPORTED_NULL_TEST_CASE("SubsystemNull. Verify ReadLeaderboardsAroundRank returns false without a callback, then ReadLeaderboards succeeds", "")
{
	using namespace LeaderboardsNullUnsupportedTests;
	if (GetSubsystem() != "NULL")
	{
		SKIP("Null semantics: OnlineSubsystemNull does not support ReadLeaderboardsAroundRank");
	}

	const int32 LocalUserNum = 0;
	FUniqueNetIdPtr LocalUserId = nullptr;
	FOnlineLeaderboardReadRef ReadObject = MakeRead(TEXT("OSSTestsNullUnsupported_AroundRank"));

	GetLoginPipeline(1)
		.EmplaceStep<FIdentityGetUniquePlayerIdStep>(LocalUserNum, [&LocalUserId](FUniqueNetIdPtr InUserId) { LocalUserId = InUserId; })
		// Pins current FOnlineLeaderboardsNull::ReadLeaderboardsAroundRank behaviour (logs not supported, returns false); open question for the subsystem owner.
		.EmplaceStep<FLeaderboardsNullUnsupportedReadStep>(ReadObject,
			[](IOnlineLeaderboards& Leaderboards, FOnlineLeaderboardReadRef& InReadObject)
			{
				return Leaderboards.ReadLeaderboardsAroundRank(1, 5, InReadObject);
			})
		// Positive control: a normal read on the same object succeeds in the same case, so the false above is the call's own result.
		.EmplaceStep<FLeaderboardsNullReadStep>(ReadObject, true, ReadForPlayer(&LocalUserId),
			[&LocalUserId](FOnlineLeaderboardRead& InReadObject)
			{
				CheckControlRead(InReadObject, LocalUserId);
			});

	RunToCompletion();
}

LEADERBOARDS_UNSUPPORTED_NULL_TEST_CASE("SubsystemNull. Verify ReadLeaderboardsAroundUser returns false without a callback, then ReadLeaderboards succeeds", "")
{
	using namespace LeaderboardsNullUnsupportedTests;
	if (GetSubsystem() != "NULL")
	{
		SKIP("Null semantics: OnlineSubsystemNull does not support ReadLeaderboardsAroundUser");
	}

	const int32 LocalUserNum = 0;
	FUniqueNetIdPtr LocalUserId = nullptr;
	FOnlineLeaderboardReadRef ReadObject = MakeRead(TEXT("OSSTestsNullUnsupported_AroundUser"));

	GetLoginPipeline(1)
		.EmplaceStep<FIdentityGetUniquePlayerIdStep>(LocalUserNum, [&LocalUserId](FUniqueNetIdPtr InUserId) { LocalUserId = InUserId; })
		// Pins current FOnlineLeaderboardsNull::ReadLeaderboardsAroundUser behaviour (logs not supported, returns false); open question for the subsystem owner.
		.EmplaceStep<FLeaderboardsNullUnsupportedReadStep>(ReadObject,
			[&LocalUserId](IOnlineLeaderboards& Leaderboards, FOnlineLeaderboardReadRef& InReadObject)
			{
				REQUIRE(LocalUserId.IsValid());
				return Leaderboards.ReadLeaderboardsAroundUser(LocalUserId.ToSharedRef(), 5, InReadObject);
			})
		// Positive control: a normal read on the same object succeeds in the same case, so the false above is the call's own result.
		.EmplaceStep<FLeaderboardsNullReadStep>(ReadObject, true, ReadForPlayer(&LocalUserId),
			[&LocalUserId](FOnlineLeaderboardRead& InReadObject)
			{
				CheckControlRead(InReadObject, LocalUserId);
			});

	RunToCompletion();
}

LEADERBOARDS_UNSUPPORTED_NULL_TEST_CASE("SubsystemNull. Verify WriteOnlinePlayerRatings returns false, then ReadLeaderboards succeeds", "")
{
	using namespace LeaderboardsNullUnsupportedTests;
	if (GetSubsystem() != "NULL")
	{
		SKIP("Null semantics: OnlineSubsystemNull does not support WriteOnlinePlayerRatings");
	}

	const int32 LocalUserNum = 0;
	FUniqueNetIdPtr LocalUserId = nullptr;
	const FName LocalSessionName = TEXT("NullLeaderboardsUnsupportedSession");

	GetLoginPipeline(1)
		.EmplaceStep<FIdentityGetUniquePlayerIdStep>(LocalUserNum, [&LocalUserId](FUniqueNetIdPtr InUserId) { LocalUserId = InUserId; })
		.EmplaceLambda([&LocalSessionName](IOnlineSubsystem* OnlineSubsystem)
		{
			IOnlineLeaderboardsPtr Leaderboards = OnlineSubsystem->GetLeaderboardsInterface();
			REQUIRE(Leaderboards.IsValid());
			TArray<FOnlinePlayerScore> PlayerScores;
			PlayerScores.AddDefaulted();
			// Pins current FOnlineLeaderboardsNull::WriteOnlinePlayerRatings behaviour (no-op, returns false); open question for the subsystem owner.
			CHECK(Leaderboards->WriteOnlinePlayerRatings(LocalSessionName, 0, PlayerScores) == false);
		})
		// Positive control: a normal read succeeds in the same case, so the false above is the call's own result.
		.EmplaceStep<FLeaderboardsNullReadStep>(MakeRead(TEXT("OSSTestsNullUnsupported_Ratings")), true, ReadForPlayer(&LocalUserId),
			[&LocalUserId](FOnlineLeaderboardRead& InReadObject)
			{
				CheckControlRead(InReadObject, LocalUserId);
			});

	RunToCompletion();
}

#endif // PLATFORM_DESKTOP
