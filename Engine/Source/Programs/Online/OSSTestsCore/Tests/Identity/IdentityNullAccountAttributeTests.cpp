// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

// Null-only OSSv1 user account attribute cases: GetUserAttribute, SetUserAttribute and GetAuthAttribute on the
// FUserOnlineAccountNull that Identity GetUserAccount returns for the logged-in local user. The values asserted here
// are the ones FUserOnlineAccountNull produces, so IDENTITY_NULL_ONLY_TAG keeps these cases off other subsystems and
// each case also starts with IDENTITY_NULL_ONLY_GUARD().

#include "CoreMinimal.h"
#include "TestDriver.h"

#include "OnlineSubsystemCatchHelper.h"
#include "Helpers/Identity/IdentityNullGettersHelper.h"
#include "Helpers/Identity/IdentityNullLoginHelper.h"

#define IDENTITY_TAG "[suite_identity]"
#define EG_IDENTITY_ATTRNULL_TAG IDENTITY_TAG "[identityattrnull]" IDENTITY_NULL_ONLY_TAG

#define IDENTITY_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, IDENTITY_TAG __VA_ARGS__)

namespace IdentityNullAccountAttributeTests
{
	// Local user every case logs in and reads the account of.
	const int32 TestLocalUserNum = 0;
	// Test account whose credentials every case logs in with.
	const int32 TestAccountIndex = 0;

	// Preset into out values so a call that must not write them can be checked.
	const TCHAR* const UnchangedMarker = TEXT("IdentityAttrNullUnchangedMarker");
	const TCHAR* const ValueA = TEXT("IdentityAttrNullValueA");
	const TCHAR* const ValueB = TEXT("IdentityAttrNullValueB");
	const TCHAR* const ValueC = TEXT("IdentityAttrNullValueC");

	/** Account that Identity GetUserAccount returns for the id of LocalUserNum, or null. */
	TSharedPtr<FUserOnlineAccount> GetLocalUserAccount(IOnlineSubsystem* OnlineSubsystem, int32 LocalUserNum)
	{
		IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
		if (!Identity.IsValid())
		{
			return nullptr;
		}
		FUniqueNetIdPtr PlayerId = Identity->GetUniquePlayerId(LocalUserNum);
		if (!PlayerId.IsValid())
		{
			return nullptr;
		}
		return Identity->GetUserAccount(*PlayerId);
	}

	/**
	 * Logs TestLocalUserNum in from a clean state with the first of Credentials, fetches and requires that user's account,
	 * runs Checks on it, then logs out.
	 */
	void RunOnLoggedInAccount(const FString& Subsystem, const TArray<FOnlineAccountCredentials>& Credentials, TFunction<void(IOnlineSubsystem*, FUserOnlineAccount&)>&& Checks)
	{
		REQUIRE(Credentials.Num() >= 1);
		TSharedRef<FIdentityNullLoginRecord> LoginRecord = MakeShared<FIdentityNullLoginRecord>();
		TSharedRef<FIdentityNullLoginRecord> LogoutRecord = MakeShared<FIdentityNullLoginRecord>();

		FTestDriver LocalDriver;
		FTestPipeline LocalPipeline = LocalDriver.MakePipeline()
			.EmplaceStep<FIdentityNullEnsureAllLoggedOutStep>()
			.EmplaceStep<FIdentityNullLoginOpStep>(EIdentityNullLoginOp::Login, TestLocalUserNum, TestLocalUserNum, true, LoginRecord, Credentials[0])
			.EmplaceLambda([LoginRecord, Checks = MoveTemp(Checks)](IOnlineSubsystem* OnlineSubsystem)
				{
					REQUIRE(LoginRecord->bReturnValue);
					REQUIRE(LoginRecord->bCompleteWasSuccessful);
					TSharedPtr<FUserOnlineAccount> Account = GetLocalUserAccount(OnlineSubsystem, TestLocalUserNum);
					REQUIRE(Account.IsValid());
					Checks(OnlineSubsystem, *Account);
				})
			.EmplaceStep<FIdentityNullLoginOpStep>(EIdentityNullLoginOp::Logout, TestLocalUserNum, TestLocalUserNum, true, LogoutRecord)
			.EmplaceLambda([LogoutRecord](IOnlineSubsystem* OnlineSubsystem)
				{
					CHECK(LogoutRecord->bReturnValue);
					CHECK(LogoutRecord->bCompleteWasSuccessful);
					CHECK(OnlineSubsystem->GetIdentityInterface()->GetUniquePlayerId(TestLocalUserNum) == nullptr);
				});

		REQUIRE(LocalDriver.AddPipeline(MoveTemp(LocalPipeline), Subsystem));
		LocalDriver.RunToCompletion();
	}
}

IDENTITY_TEST_CASE("Null: Verify account GetUserAttribute for a name never set returns false and leaves the out value unchanged", EG_IDENTITY_ATTRNULL_TAG)
{
	IDENTITY_NULL_ONLY_GUARD();
	using namespace IdentityNullAccountAttributeTests;

	RunOnLoggedInAccount(GetSubsystem(), GetCredentials(TestAccountIndex, 1), [](IOnlineSubsystem*, FUserOnlineAccount& Account)
		{
			FString Value = UnchangedMarker;
			CHECK_FALSE(Account.GetUserAttribute(TEXT("IdentityAttrNull_NeverSet"), Value));
			CHECK(Value == FString(UnchangedMarker));

			// Positive control: FOnlineIdentityNull::Login stores USER_ATTR_ID on the account, set to the account's user id.
			FString IdValue = UnchangedMarker;
			CHECK(Account.GetUserAttribute(USER_ATTR_ID, IdValue));
			CHECK(IdValue == Account.GetUserId()->ToString());
		});
}

IDENTITY_TEST_CASE("Null: Verify account SetUserAttribute for a new name returns true and GetUserAttribute then returns the value", EG_IDENTITY_ATTRNULL_TAG)
{
	IDENTITY_NULL_ONLY_GUARD();
	using namespace IdentityNullAccountAttributeTests;

	RunOnLoggedInAccount(GetSubsystem(), GetCredentials(TestAccountIndex, 1), [](IOnlineSubsystem*, FUserOnlineAccount& Account)
		{
			const FString Name = TEXT("IdentityAttrNull_SetNew");

			FString Value = UnchangedMarker;
			CHECK_FALSE(Account.GetUserAttribute(Name, Value));

			CHECK(Account.SetUserAttribute(Name, ValueA));
			Value = UnchangedMarker;
			CHECK(Account.GetUserAttribute(Name, Value));
			CHECK(Value == FString(ValueA));
		});
}

IDENTITY_TEST_CASE("Null: Verify account SetUserAttribute with the value already stored returns false and keeps the value", EG_IDENTITY_ATTRNULL_TAG)
{
	IDENTITY_NULL_ONLY_GUARD();
	using namespace IdentityNullAccountAttributeTests;

	RunOnLoggedInAccount(GetSubsystem(), GetCredentials(TestAccountIndex, 1), [](IOnlineSubsystem*, FUserOnlineAccount& Account)
		{
			const FString Name = TEXT("IdentityAttrNull_SameValue");

			// Positive control: the first set of the value reports a change.
			CHECK(Account.SetUserAttribute(Name, ValueA));
			// The interface documents the return value as "True, if the data has been changed"; setting the same value changes nothing.
			CHECK_FALSE(Account.SetUserAttribute(Name, ValueA));

			FString Value = UnchangedMarker;
			CHECK(Account.GetUserAttribute(Name, Value));
			CHECK(Value == FString(ValueA));
		});
}

IDENTITY_TEST_CASE("Null: Verify account SetUserAttribute with a different value returns true and replaces the value", EG_IDENTITY_ATTRNULL_TAG)
{
	IDENTITY_NULL_ONLY_GUARD();
	using namespace IdentityNullAccountAttributeTests;

	RunOnLoggedInAccount(GetSubsystem(), GetCredentials(TestAccountIndex, 1), [](IOnlineSubsystem*, FUserOnlineAccount& Account)
		{
			const FString Name = TEXT("IdentityAttrNull_Replace");

			CHECK(Account.SetUserAttribute(Name, ValueA));
			FString Value = UnchangedMarker;
			CHECK(Account.GetUserAttribute(Name, Value));
			CHECK(Value == FString(ValueA));

			CHECK(Account.SetUserAttribute(Name, ValueB));
			Value = UnchangedMarker;
			CHECK(Account.GetUserAttribute(Name, Value));
			CHECK(Value == FString(ValueB));
		});
}

IDENTITY_TEST_CASE("Null: Verify account user attributes with different names are independent", EG_IDENTITY_ATTRNULL_TAG)
{
	IDENTITY_NULL_ONLY_GUARD();
	using namespace IdentityNullAccountAttributeTests;

	RunOnLoggedInAccount(GetSubsystem(), GetCredentials(TestAccountIndex, 1), [](IOnlineSubsystem*, FUserOnlineAccount& Account)
		{
			const FString FirstName = TEXT("IdentityAttrNull_IndependentFirst");
			const FString SecondName = TEXT("IdentityAttrNull_IndependentSecond");

			CHECK(Account.SetUserAttribute(FirstName, ValueA));

			// Setting the first name does not create the second.
			FString SecondValue = UnchangedMarker;
			CHECK_FALSE(Account.GetUserAttribute(SecondName, SecondValue));
			CHECK(SecondValue == FString(UnchangedMarker));

			// Setting the second name does not change the first.
			CHECK(Account.SetUserAttribute(SecondName, ValueC));
			FString FirstValue = UnchangedMarker;
			CHECK(Account.GetUserAttribute(FirstName, FirstValue));
			CHECK(FirstValue == FString(ValueA));
			SecondValue = UnchangedMarker;
			CHECK(Account.GetUserAttribute(SecondName, SecondValue));
			CHECK(SecondValue == FString(ValueC));
		});
}

IDENTITY_TEST_CASE("Null: Verify a user attribute set on the account is seen through a second GetUserAccount call, which returns the same account object", EG_IDENTITY_ATTRNULL_TAG)
{
	IDENTITY_NULL_ONLY_GUARD();
	using namespace IdentityNullAccountAttributeTests;

	RunOnLoggedInAccount(GetSubsystem(), GetCredentials(TestAccountIndex, 1), [](IOnlineSubsystem* OnlineSubsystem, FUserOnlineAccount& FirstAccount)
		{
			const FString Name = TEXT("IdentityAttrNull_SecondLookup");

			FString Value = UnchangedMarker;
			CHECK_FALSE(FirstAccount.GetUserAttribute(Name, Value));
			CHECK(FirstAccount.SetUserAttribute(Name, ValueA));

			TSharedPtr<FUserOnlineAccount> SecondAccount = GetLocalUserAccount(OnlineSubsystem, TestLocalUserNum);
			REQUIRE(SecondAccount.IsValid());
			// Pins current FOnlineIdentityNull::GetUserAccount behaviour: it returns the cached shared account, not a copy.
			CHECK(SecondAccount.Get() == &FirstAccount);

			Value = UnchangedMarker;
			CHECK(SecondAccount->GetUserAttribute(Name, Value));
			CHECK(Value == FString(ValueA));
		});
}

IDENTITY_TEST_CASE("Null: Verify account GetAuthAttribute returns false for a name Null never sets, even when a user attribute has that name", EG_IDENTITY_ATTRNULL_TAG)
{
	IDENTITY_NULL_ONLY_GUARD();
	using namespace IdentityNullAccountAttributeTests;

	RunOnLoggedInAccount(GetSubsystem(), GetCredentials(TestAccountIndex, 1), [](IOnlineSubsystem*, FUserOnlineAccount& Account)
		{
			const FString Name = TEXT("IdentityAttrNull_AuthNeverSet");

			// Pins current FUserOnlineAccountNull::GetAuthAttribute behaviour: it reads AdditionalAuthData, which FOnlineIdentityNull never fills.
			FString AuthValue = UnchangedMarker;
			CHECK_FALSE(Account.GetAuthAttribute(Name, AuthValue));
			CHECK(AuthValue == FString(UnchangedMarker));

			// Positive control: the same name set as a user attribute is readable as a user attribute, and auth attributes stay separate.
			CHECK(Account.SetUserAttribute(Name, ValueA));
			FString UserValue = UnchangedMarker;
			CHECK(Account.GetUserAttribute(Name, UserValue));
			CHECK(UserValue == FString(ValueA));
			AuthValue = UnchangedMarker;
			CHECK_FALSE(Account.GetAuthAttribute(Name, AuthValue));
			CHECK(AuthValue == FString(UnchangedMarker));
		});
}

#endif // PLATFORM_DESKTOP
