// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

#include "TestDriver.h"
#include "OnlineSubsystemCatchHelper.h"
#include "Helpers/Identity/IdentityNullLoginHelper.h"

#include "Interfaces/OnlineIdentityInterface.h"
#include "Misc/Guid.h"
#include "OnlineSubsystem.h"

// Null-only OSSv1 Identity cases: local user num <-> platform user id mapping, GetPlatformUserIdFromUniqueNetId, and the
// IOnlineIdentity defaults FOnlineIdentityNull keeps (ClearCachedAuthToken, GetSponsorUniquePlayerId, GetLinkedAccountAuthToken).
// Every case runs on its own uniquely named Null instance: Null can give several local users the same id, and Logout of one of
// them removes the shared cached account, so logging a user in and out on the shared instance could change what another local
// user there reports. A private instance also keeps the cases independent of case order.
// Declaration order matters: the instance, then the local FTestDriver, so the driver is destroyed first.

#define IDENTITY_TAG "[suite_identity]"
#define IDENTITY_NULL_MAPPING_TAG IDENTITY_TAG "[identity_null_mapping][.NULL]"

#define IDENTITY_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, IDENTITY_TAG __VA_ARGS__)

static_assert(MAX_LOCAL_PLAYERS > 2, "The mapping cases need a local user other than 0 and 1");

namespace IdentityNullMappingTests
{
	// Local user these cases log in: MAX_LOCAL_PLAYERS - 1, not 0 or 1 which the OSSTests login helpers use,
	// and not 0 which FOnlineIdentityNull logs in at startup when bAutoLoginAtStartup is set.
	constexpr int32 MappingLocalUserNum = MAX_LOCAL_PLAYERS - 1;

	/** Creates a uniquely named Null instance; it is destroyed when this object goes out of scope. */
	class FIdentityNullMappingScopedInstance
	{
	public:
		FIdentityNullMappingScopedInstance()
		{
			InstanceName = FString::Printf(TEXT("IdentityNullMappingTests_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
			FullName = FName(*FString::Printf(TEXT("NULL:%s"), *InstanceName));
			Subsystem = IOnlineSubsystem::Get(FullName);
		}

		~FIdentityNullMappingScopedInstance()
		{
			if (Subsystem != nullptr)
			{
				IOnlineSubsystem::Destroy(FullName);
			}
		}

		FIdentityNullMappingScopedInstance(const FIdentityNullMappingScopedInstance&) = delete;
		FIdentityNullMappingScopedInstance& operator=(const FIdentityNullMappingScopedInstance&) = delete;

		IOnlineSubsystem* Get() const { return Subsystem; }
		const FString& GetInstanceName() const { return InstanceName; }

	private:
		FString InstanceName;
		FName FullName;
		IOnlineSubsystem* Subsystem = nullptr;
	};

	void RunOnInstance(const FIdentityNullMappingScopedInstance& Instance, FTestDriver& Driver, FTestPipeline&& Pipeline)
	{
		REQUIRE(Instance.Get() != nullptr);
		REQUIRE(Instance.Get()->GetIdentityInterface().IsValid());
		REQUIRE(Driver.AddPipeline(MoveTemp(Pipeline), FPipelineTestContext(TEXT("NULL"), Instance.GetInstanceName())));
		Driver.RunToCompletion();
	}

	void RequireNotLoggedIn(IOnlineSubsystem* OnlineSubsystem, int32 LocalUserNum)
	{
		IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
		REQUIRE(Identity.IsValid());
		REQUIRE(Identity->GetUniquePlayerId(LocalUserNum) == nullptr);
		REQUIRE(Identity->GetLoginStatus(LocalUserNum) == ELoginStatus::NotLoggedIn);
	}

	/** Checks the Login record for LocalUserNum succeeded and that Identity reports the same id, LoggedIn. */
	void RequireLoggedIn(IOnlineSubsystem* OnlineSubsystem, int32 LocalUserNum, const FIdentityNullLoginRecord& LoginRecord)
	{
		CHECK(LoginRecord.bReturnValue);
		CHECK(LoginRecord.CompleteLocalUserNum == LocalUserNum);
		REQUIRE(LoginRecord.bCompleteWasSuccessful);
		REQUIRE(LoginRecord.CompleteUserId.IsValid());

		IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
		REQUIRE(Identity.IsValid());
		FUniqueNetIdPtr PlayerId = Identity->GetUniquePlayerId(LocalUserNum);
		REQUIRE(PlayerId.IsValid());
		REQUIRE(PlayerId->IsValid());
		CHECK(*PlayerId == *LoginRecord.CompleteUserId);
		REQUIRE(Identity->GetLoginStatus(LocalUserNum) == ELoginStatus::LoggedIn);
	}

	void CheckLoggedOut(IOnlineSubsystem* OnlineSubsystem, int32 LocalUserNum, const FIdentityNullLoginRecord& LogoutRecord)
	{
		CHECK(LogoutRecord.bReturnValue);
		CHECK(LogoutRecord.CompleteLocalUserNum == LocalUserNum);
		CHECK(LogoutRecord.bCompleteWasSuccessful);
		IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
		REQUIRE(Identity.IsValid());
		CHECK(Identity->GetUniquePlayerId(LocalUserNum) == nullptr);
		CHECK(Identity->GetLoginStatus(LocalUserNum) == ELoginStatus::NotLoggedIn);
	}

	/**
	 * Builds the pipeline the logged-in cases share: checks LocalUserNum is not logged in, logs it in with Credentials and checks
	 * the result, runs Body (and AfterBody as a separate step when set), then logs LocalUserNum out and checks the result.
	 */
	FTestPipeline MakeLoggedInPipeline(FTestDriver& Driver, int32 LocalUserNum, const FOnlineAccountCredentials& Credentials,
		TUniqueFunction<void(IOnlineSubsystem*)> Body, TUniqueFunction<void(IOnlineSubsystem*)> AfterBody = nullptr)
	{
		TSharedRef<FIdentityNullLoginRecord> LoginRecord = MakeShared<FIdentityNullLoginRecord>();
		TSharedRef<FIdentityNullLoginRecord> LogoutRecord = MakeShared<FIdentityNullLoginRecord>();

		FTestPipeline Pipeline = Driver.MakePipeline()
			.EmplaceLambda([LocalUserNum](IOnlineSubsystem* OnlineSubsystem) { RequireNotLoggedIn(OnlineSubsystem, LocalUserNum); })
			.EmplaceStep<FIdentityNullLoginOpStep>(EIdentityNullLoginOp::Login, LocalUserNum, LocalUserNum, true, LoginRecord, Credentials)
			.EmplaceLambda([LocalUserNum, LoginRecord](IOnlineSubsystem* OnlineSubsystem) { RequireLoggedIn(OnlineSubsystem, LocalUserNum, *LoginRecord); })
			.EmplaceLambda(MoveTemp(Body));
		if (AfterBody)
		{
			Pipeline.EmplaceLambda(MoveTemp(AfterBody));
		}
		Pipeline.EmplaceStep<FIdentityNullLoginOpStep>(EIdentityNullLoginOp::Logout, LocalUserNum, LocalUserNum, true, LogoutRecord)
			.EmplaceLambda([LocalUserNum, LogoutRecord](IOnlineSubsystem* OnlineSubsystem) { CheckLoggedOut(OnlineSubsystem, LocalUserNum, *LogoutRecord); });
		return Pipeline;
	}

	/** What one GetLinkedAccountAuthToken call left behind; shared with the bound lambda so it never captures a step. */
	struct FLinkedAccountAuthCallRecord
	{
		int32 Count = 0;
		int32 CountWhenCallReturned = INDEX_NONE;
		int32 LocalUserNum = INDEX_NONE;
		bool bWasSuccessful = true;
		FExternalAuthToken LinkedResult;
	};
}

IDENTITY_TEST_CASE("Null: Verify Identity GetLocalUserNumFromPlatformUserId round-trips GetPlatformUserIdFromLocalUserNum for every local user and maps PLATFORMUSERID_NONE to INDEX_NONE", IDENTITY_NULL_MAPPING_TAG)
{
	if (GetSubsystem() != TEXT("NULL")) { SKIP("Null-only case: pins the IOnlineIdentity mapping FOnlineIdentityNull keeps."); }

	IdentityNullMappingTests::FIdentityNullMappingScopedInstance Instance;

	FTestDriver LocalDriver;
	FTestPipeline LocalPipeline = LocalDriver.MakePipeline()
		.EmplaceLambda([](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
				REQUIRE(Identity.IsValid());

				TArray<FPlatformUserId> PlatformUserIds;
				for (int32 LocalUserNum = 0; LocalUserNum < MAX_LOCAL_PLAYERS; ++LocalUserNum)
				{
					INFO("LocalUserNum " << LocalUserNum);
					const FPlatformUserId PlatformUserId = Identity->GetPlatformUserIdFromLocalUserNum(LocalUserNum);
					CHECK(PlatformUserId.IsValid());
					CHECK(Identity->GetLocalUserNumFromPlatformUserId(PlatformUserId) == LocalUserNum);
					PlatformUserIds.Add(PlatformUserId);
				}

				for (int32 First = 0; First < PlatformUserIds.Num(); ++First)
				{
					for (int32 Second = First + 1; Second < PlatformUserIds.Num(); ++Second)
					{
						INFO("LocalUserNums " << First << " and " << Second);
						CHECK(PlatformUserIds[First] != PlatformUserIds[Second]);
					}
				}

				// Pins current IOnlineIdentity::GetLocalUserNumFromPlatformUserId behaviour (FOnlineIdentityNull keeps it): an invalid platform user maps to INDEX_NONE.
				CHECK(Identity->GetLocalUserNumFromPlatformUserId(PLATFORMUSERID_NONE) == INDEX_NONE);
				// IOnlineIdentity::GetPlatformUserIdFromLocalUserNum returns PLATFORMUSERID_NONE outside [0, MAX_LOCAL_PLAYERS).
				CHECK(Identity->GetPlatformUserIdFromLocalUserNum(MAX_LOCAL_PLAYERS) == PLATFORMUSERID_NONE);
				CHECK(Identity->GetPlatformUserIdFromLocalUserNum(INDEX_NONE) == PLATFORMUSERID_NONE);
			});

	IdentityNullMappingTests::RunOnInstance(Instance, LocalDriver, MoveTemp(LocalPipeline));
}

IDENTITY_TEST_CASE("Null: Verify Identity GetPlatformUserIdFromUniqueNetId maps a logged-in id to its lowest local user and an unknown id to PLATFORMUSERID_NONE", IDENTITY_NULL_MAPPING_TAG)
{
	if (GetSubsystem() != TEXT("NULL")) { SKIP("Null-only case: pins FOnlineIdentityNull::GetPlatformUserIdFromUniqueNetId."); }

	IdentityNullMappingTests::FIdentityNullMappingScopedInstance Instance;
	const int32 LocalUserNum = IdentityNullMappingTests::MappingLocalUserNum;
	TArray<FOnlineAccountCredentials> AccountCreds = GetCredentials(0, 1);
	REQUIRE(AccountCreds.Num() >= 1);

	FTestDriver LocalDriver;
	FTestPipeline LocalPipeline = IdentityNullMappingTests::MakeLoggedInPipeline(LocalDriver, LocalUserNum, AccountCreds[0],
		[LocalUserNum](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
				FUniqueNetIdPtr PlayerId = Identity->GetUniquePlayerId(LocalUserNum);
				REQUIRE(PlayerId.IsValid());

				// Null gives every local user the same stable id on a first desktop instance (FOnlineIdentityNull::GenerateRandomUserId),
				// and FOnlineIdentityNull::GetPlatformUserIdFromUniqueNetId returns the first local user holding an equal id, so expect the lowest match.
				int32 LowestMatch = LocalUserNum;
				for (int32 Candidate = LocalUserNum - 1; Candidate >= 0; --Candidate)
				{
					FUniqueNetIdPtr CandidateId = Identity->GetUniquePlayerId(Candidate);
					if (CandidateId.IsValid() && *CandidateId == *PlayerId)
					{
						LowestMatch = Candidate;
					}
				}

				const FPlatformUserId MappedPlatformUserId = Identity->GetPlatformUserIdFromUniqueNetId(*PlayerId);
				CHECK(MappedPlatformUserId.IsValid());
				CHECK(MappedPlatformUserId == Identity->GetPlatformUserIdFromLocalUserNum(LowestMatch));

				// An id no local user holds maps to PLATFORMUSERID_NONE.
				FUniqueNetIdPtr UnknownId = Identity->CreateUniquePlayerId(FGuid::NewGuid().ToString());
				REQUIRE(UnknownId.IsValid());
				REQUIRE(UnknownId->IsValid());
				CHECK(*UnknownId != *PlayerId);
				CHECK(Identity->GetPlatformUserIdFromUniqueNetId(*UnknownId) == PLATFORMUSERID_NONE);
			});

	IdentityNullMappingTests::RunOnInstance(Instance, LocalDriver, MoveTemp(LocalPipeline));
}

IDENTITY_TEST_CASE("Null: Verify Identity ClearCachedAuthToken does not log the user out or drop the cached account", IDENTITY_NULL_MAPPING_TAG)
{
	if (GetSubsystem() != TEXT("NULL")) { SKIP("Null-only case: pins the IOnlineIdentity::ClearCachedAuthToken default FOnlineIdentityNull keeps."); }

	IdentityNullMappingTests::FIdentityNullMappingScopedInstance Instance;
	const int32 LocalUserNum = IdentityNullMappingTests::MappingLocalUserNum;
	TArray<FOnlineAccountCredentials> AccountCreds = GetCredentials(0, 1);
	REQUIRE(AccountCreds.Num() >= 1);

	FTestDriver LocalDriver;
	FTestPipeline LocalPipeline = IdentityNullMappingTests::MakeLoggedInPipeline(LocalDriver, LocalUserNum, AccountCreds[0],
		[LocalUserNum](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
				FUniqueNetIdPtr PlayerId = Identity->GetUniquePlayerId(LocalUserNum);
				REQUIRE(PlayerId.IsValid());

				// FOnlineIdentityNull::GetAuthToken returns a constant for any user with a cached account, so an equal token after the
				// call shows the id and cached account are still there, not whether a token cache was cleared.
				const FString AuthBefore = Identity->GetAuthToken(LocalUserNum);
				REQUIRE_FALSE(AuthBefore.IsEmpty());

				// Pins current IOnlineIdentity::ClearCachedAuthToken behaviour (FOnlineIdentityNull keeps the default): a no-op; open question for the subsystem owner.
				Identity->ClearCachedAuthToken(*PlayerId);

				REQUIRE(Identity->GetUserAccount(*PlayerId).IsValid());
				CHECK(Identity->GetAuthToken(LocalUserNum) == AuthBefore);
				CHECK(Identity->GetLoginStatus(LocalUserNum) == ELoginStatus::LoggedIn);
				FUniqueNetIdPtr PlayerIdAfter = Identity->GetUniquePlayerId(LocalUserNum);
				REQUIRE(PlayerIdAfter.IsValid());
				CHECK(*PlayerIdAfter == *PlayerId);
			});

	IdentityNullMappingTests::RunOnInstance(Instance, LocalDriver, MoveTemp(LocalPipeline));
}

IDENTITY_TEST_CASE("Null: Verify Identity GetSponsorUniquePlayerId returns null for every local user, including a logged-in one", IDENTITY_NULL_MAPPING_TAG)
{
	if (GetSubsystem() != TEXT("NULL")) { SKIP("Null-only case: pins the IOnlineIdentity::GetSponsorUniquePlayerId default FOnlineIdentityNull keeps."); }

	IdentityNullMappingTests::FIdentityNullMappingScopedInstance Instance;
	const int32 LocalUserNum = IdentityNullMappingTests::MappingLocalUserNum;
	TArray<FOnlineAccountCredentials> AccountCreds = GetCredentials(0, 1);
	REQUIRE(AccountCreds.Num() >= 1);

	FTestDriver LocalDriver;
	FTestPipeline LocalPipeline = IdentityNullMappingTests::MakeLoggedInPipeline(LocalDriver, LocalUserNum, AccountCreds[0],
		[LocalUserNum](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
				// Positive control: the logged-in user has a valid id from GetUniquePlayerId.
				FUniqueNetIdPtr PlayerId = Identity->GetUniquePlayerId(LocalUserNum);
				REQUIRE(PlayerId.IsValid());
				CHECK(PlayerId->IsValid());

				// Pins current IOnlineIdentity::GetSponsorUniquePlayerId behaviour (FOnlineIdentityNull keeps the default): always null; open question for the subsystem owner.
				for (int32 Candidate = 0; Candidate < MAX_LOCAL_PLAYERS; ++Candidate)
				{
					INFO("LocalUserNum " << Candidate);
					CHECK(Identity->GetSponsorUniquePlayerId(Candidate) == nullptr);
				}
			});

	IdentityNullMappingTests::RunOnInstance(Instance, LocalDriver, MoveTemp(LocalPipeline));
}

IDENTITY_TEST_CASE("Null: Verify Identity GetLinkedAccountAuthToken calls its delegate once before returning with failure and an empty token for a logged-in user", IDENTITY_NULL_MAPPING_TAG)
{
	if (GetSubsystem() != TEXT("NULL")) { SKIP("Null-only case: pins the IOnlineIdentity::GetLinkedAccountAuthToken default FOnlineIdentityNull keeps."); }

	IdentityNullMappingTests::FIdentityNullMappingScopedInstance Instance;
	const int32 LocalUserNum = IdentityNullMappingTests::MappingLocalUserNum;
	TArray<FOnlineAccountCredentials> AccountCreds = GetCredentials(0, 1);
	REQUIRE(AccountCreds.Num() >= 1);

	TSharedRef<IdentityNullMappingTests::FLinkedAccountAuthCallRecord> CallRecord = MakeShared<IdentityNullMappingTests::FLinkedAccountAuthCallRecord>();

	FTestDriver LocalDriver;
	FTestPipeline LocalPipeline = IdentityNullMappingTests::MakeLoggedInPipeline(LocalDriver, LocalUserNum, AccountCreds[0],
		[LocalUserNum, CallRecord](IOnlineSubsystem* OnlineSubsystem)
			{
				// Positive control: the user is logged in and has a non-empty auth token from GetAuthToken.
				IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
				CHECK_FALSE(Identity->GetAuthToken(LocalUserNum).IsEmpty());

				Identity->GetLinkedAccountAuthToken(LocalUserNum, FString(), IOnlineIdentity::FOnGetLinkedAccountAuthTokenCompleteDelegate::CreateLambda(
					[CallRecord](int32 InLocalUserNum, bool bInWasSuccessful, const FExternalAuthToken& InLinkedResult)
					{
						++CallRecord->Count;
						CallRecord->LocalUserNum = InLocalUserNum;
						CallRecord->bWasSuccessful = bInWasSuccessful;
						CallRecord->LinkedResult = InLinkedResult;
					}));
				CallRecord->CountWhenCallReturned = CallRecord->Count;

				// Pins current IOnlineIdentity::GetLinkedAccountAuthToken behaviour (FOnlineIdentityNull keeps the default): calls the delegate
				// synchronously with failure and an empty FExternalAuthToken; open question for the subsystem owner.
				CHECK(CallRecord->CountWhenCallReturned == 1);
				CHECK(CallRecord->LocalUserNum == LocalUserNum);
				CHECK_FALSE(CallRecord->bWasSuccessful);
				CHECK_FALSE(CallRecord->LinkedResult.HasTokenData());
				CHECK_FALSE(CallRecord->LinkedResult.HasTokenString());
				CHECK_FALSE(CallRecord->LinkedResult.IsValid());
			},
		[CallRecord](IOnlineSubsystem*)
			{
				// No further call on a later tick.
				CHECK(CallRecord->Count == 1);
			});

	IdentityNullMappingTests::RunOnInstance(Instance, LocalDriver, MoveTemp(LocalPipeline));
}

#endif // PLATFORM_DESKTOP
