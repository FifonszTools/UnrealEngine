// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

#include "TestDriver.h"
#include "TestUtilities.h"

#include "OnlineSubsystemCatchHelper.h"
#include "Interfaces/OnlineIdentityInterface.h"
#include "Interfaces/OnlineSessionInterface.h"

// Null-only OSSv1 FindFriendSession cases, one per overload. [.NULL] keeps them from being generated for
// other subsystems, and each case also skips at runtime when it is not running on Null.
// FOnlineSessionNull::FindFriendSession fires OnFindFriendSessionComplete inside the call, so the delegate
// record is checked right after the call returns and the delegates are cleared in the same step.
// Friend ids are made up with CreateUniquePlayerId: Null has no friends backend, so no real friend lookup
// happens, and a second Null local user has the same account id as the first, so it would not be a distinct friend.

#define SESSION_TAG "[suite_session]"
#define EG_SESSION_FINDFRIEND_NULL_TAG SESSION_TAG "[sessionnullfindfriend][.NULL]"

#define SESSION_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, SESSION_TAG __VA_ARGS__)

#define SESSION_FINDFRIEND_NULL_REQUIRE_NULL() \
	if (GetSubsystem() != TEXT("NULL")) \
	{ \
		SKIP("Null-only case: expectations pin FOnlineSessionNull behaviour"); \
	}

namespace SessionNullFindFriendTests
{
	/** Local user slot whose delegate list is watched to show the call reports to no other slot. */
	static constexpr int32 OtherLocalUserNum = 1;

	/** What an OnFindFriendSessionComplete delegate reported. */
	struct FDelegateRecord
	{
		int32 NumCalls = 0;
		int32 LocalUserNum = INDEX_NONE;
		bool bWasSuccessful = true;
		int32 NumResults = INDEX_NONE;
	};

	/** Builds a delegate that counts calls and stores the last arguments in Record. */
	static FOnFindFriendSessionCompleteDelegate MakeRecordingDelegate(const TSharedRef<FDelegateRecord>& Record)
	{
		return FOnFindFriendSessionCompleteDelegate::CreateLambda([Record](int32 LocalUserNum, bool bWasSuccessful, const TArray<FOnlineSessionSearchResult>& Results)
			{
				++Record->NumCalls;
				Record->LocalUserNum = LocalUserNum;
				Record->bWasSuccessful = bWasSuccessful;
				Record->NumResults = Results.Num();
			});
	}

	/** Makes a valid made-up friend id that differs from LocalUserId. */
	static FUniqueNetIdPtr MakeFriendId(IOnlineIdentityPtr IdentityInt, const FUniqueNetId& LocalUserId, const TCHAR* Prefix)
	{
		const FString IdString = FString::Printf(TEXT("%s_%s"), Prefix, *FTestUtilities::GetUniqueTestString());
		FUniqueNetIdPtr FriendId = IdentityInt->CreateUniquePlayerId(IdString);
		REQUIRE(FriendId.IsValid());
		CHECK(FriendId->IsValid());
		CHECK(FriendId->ToString() == IdString);
		CHECK(!(*FriendId == LocalUserId));
		return FriendId;
	}

	/**
	 * Watches OnFindFriendSessionComplete for ExpectedLocalUserNum and OtherLocalUserNum, runs Call (one
	 * FindFriendSession overload), clears both delegates, then checks that Call returned false and the delegate
	 * fired exactly once inside the call for ExpectedLocalUserNum with false and no results, and never for the other slot.
	 */
	static void CheckFindFriendFailsOnce(IOnlineSession& SessionInt, int32 ExpectedLocalUserNum, TFunctionRef<bool()> Call)
	{
		TSharedRef<FDelegateRecord> Record = MakeShared<FDelegateRecord>();
		TSharedRef<FDelegateRecord> OtherRecord = MakeShared<FDelegateRecord>();
		FDelegateHandle Handle = SessionInt.AddOnFindFriendSessionCompleteDelegate_Handle(ExpectedLocalUserNum, MakeRecordingDelegate(Record));
		FDelegateHandle OtherHandle = SessionInt.AddOnFindFriendSessionCompleteDelegate_Handle(OtherLocalUserNum, MakeRecordingDelegate(OtherRecord));

		const bool bResult = Call();
		SessionInt.ClearOnFindFriendSessionCompleteDelegate_Handle(ExpectedLocalUserNum, Handle);
		SessionInt.ClearOnFindFriendSessionCompleteDelegate_Handle(OtherLocalUserNum, OtherHandle);

		CHECK(bResult == false);
		CHECK(Record->NumCalls == 1);
		CHECK(Record->LocalUserNum == ExpectedLocalUserNum);
		CHECK(Record->bWasSuccessful == false);
		CHECK(Record->NumResults == 0);
		CHECK(OtherRecord->NumCalls == 0);
	}
}

SESSION_TEST_CASE("SubsystemNull. Verify FindFriendSession by local user number returns false and reports failure with no results once", EG_SESSION_FINDFRIEND_NULL_TAG)
{
	SESSION_FINDFRIEND_NULL_REQUIRE_NULL();

	const int32 LocalUserNum = 0;

	GetLoginPipeline(1)
		.EmplaceLambda([LocalUserNum](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				IOnlineIdentityPtr IdentityInt = OnlineSubsystem->GetIdentityInterface();
				REQUIRE(SessionInt.IsValid());
				REQUIRE(IdentityInt.IsValid());

				// Positive control: the logged-in local user has a valid id.
				FUniqueNetIdPtr LocalUserId = IdentityInt->GetUniquePlayerId(LocalUserNum);
				REQUIRE(LocalUserId.IsValid());
				CHECK(LocalUserId->IsValid());
				CHECK(IdentityInt->GetLoginStatus(LocalUserNum) == ELoginStatus::LoggedIn);

				FUniqueNetIdPtr FriendId = SessionNullFindFriendTests::MakeFriendId(IdentityInt, *LocalUserId, TEXT("NullFindFriendNum"));

				// Pins current FOnlineSessionNull::FindFriendSession (local user number) behaviour (unsupported: delegate fired with false and no results inside the call); open question for the subsystem owner.
				SessionNullFindFriendTests::CheckFindFriendFailsOnce(*SessionInt, LocalUserNum, [&SessionInt, LocalUserNum, &FriendId]()
					{
						return SessionInt->FindFriendSession(LocalUserNum, *FriendId);
					});
			});

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify FindFriendSession by local user id returns false and reports failure with no results once for local user 0", EG_SESSION_FINDFRIEND_NULL_TAG)
{
	SESSION_FINDFRIEND_NULL_REQUIRE_NULL();

	const int32 LocalUserNum = 0;

	GetLoginPipeline(1)
		.EmplaceLambda([LocalUserNum](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				IOnlineIdentityPtr IdentityInt = OnlineSubsystem->GetIdentityInterface();
				REQUIRE(SessionInt.IsValid());
				REQUIRE(IdentityInt.IsValid());

				// Positive control: the logged-in local user has a valid id.
				FUniqueNetIdPtr LocalUserId = IdentityInt->GetUniquePlayerId(LocalUserNum);
				REQUIRE(LocalUserId.IsValid());
				CHECK(LocalUserId->IsValid());
				CHECK(IdentityInt->GetLoginStatus(*LocalUserId) == ELoginStatus::LoggedIn);

				FUniqueNetIdPtr FriendId = SessionNullFindFriendTests::MakeFriendId(IdentityInt, *LocalUserId, TEXT("NullFindFriendId"));

				// Pins current FOnlineSessionNull::FindFriendSession (local user id) behaviour (unsupported: delegate fired for local user 0 with false and no results inside the call); open question for the subsystem owner.
				SessionNullFindFriendTests::CheckFindFriendFailsOnce(*SessionInt, 0, [&SessionInt, &LocalUserId, &FriendId]()
					{
						return SessionInt->FindFriendSession(*LocalUserId, *FriendId);
					});
			});

	RunToCompletion();
}

SESSION_TEST_CASE("SubsystemNull. Verify FindFriendSession by local user id and friend list returns false and reports failure with no results once for local user 0", EG_SESSION_FINDFRIEND_NULL_TAG)
{
	SESSION_FINDFRIEND_NULL_REQUIRE_NULL();

	const int32 LocalUserNum = 0;

	GetLoginPipeline(1)
		.EmplaceLambda([LocalUserNum](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineSessionPtr SessionInt = OnlineSubsystem->GetSessionInterface();
				IOnlineIdentityPtr IdentityInt = OnlineSubsystem->GetIdentityInterface();
				REQUIRE(SessionInt.IsValid());
				REQUIRE(IdentityInt.IsValid());

				// Positive control: the logged-in local user has a valid id.
				FUniqueNetIdPtr LocalUserId = IdentityInt->GetUniquePlayerId(LocalUserNum);
				REQUIRE(LocalUserId.IsValid());
				CHECK(LocalUserId->IsValid());
				CHECK(IdentityInt->GetLoginStatus(*LocalUserId) == ELoginStatus::LoggedIn);

				FUniqueNetIdPtr FirstFriendId = SessionNullFindFriendTests::MakeFriendId(IdentityInt, *LocalUserId, TEXT("NullFindFriendListA"));
				FUniqueNetIdPtr SecondFriendId = SessionNullFindFriendTests::MakeFriendId(IdentityInt, *LocalUserId, TEXT("NullFindFriendListB"));
				CHECK(!(*FirstFriendId == *SecondFriendId));
				TArray<FUniqueNetIdRef> FriendList;
				FriendList.Add(FirstFriendId.ToSharedRef());
				FriendList.Add(SecondFriendId.ToSharedRef());

				// Pins current FOnlineSessionNull::FindFriendSession (friend list) behaviour (unsupported: delegate fired once for local user 0 with false and no results inside the call); open question for the subsystem owner.
				SessionNullFindFriendTests::CheckFindFriendFailsOnce(*SessionInt, 0, [&SessionInt, &LocalUserId, &FriendList]()
					{
						return SessionInt->FindFriendSession(*LocalUserId, FriendList);
					});
			});

	RunToCompletion();
}

#endif // PLATFORM_DESKTOP
