// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

#include "TestDriver.h"
#include "OnlineSubsystemCatchHelper.h"

#include "HAL/IConsoleManager.h"
#include "Interfaces/OnlineExternalUIInterface.h"
#include "Interfaces/OnlineIdentityInterface.h"
#include "Misc/Guid.h"
#include "OnlineError.h"
#include "OnlineSubsystem.h"

// Null-only OSSv1 ExternalUI cases: what FOnlineExternalUINull does today.
// FOnlineSubsystemNull only creates its ExternalUI interface when OSSNull.SupportExternalUI is set at Init, and no OSSTests
// config sets it, so every case creates its own uniquely named Null instance with the cvar set only while the instance is
// created (FExternalUINullScopedInstance). Each case therefore has its own Identity state and does not depend on case order.
// Declaration order matters: the instance, then the local FTestDriver, so the driver is destroyed first.

#define EXTERNALUI_TAG "[suite_externalui]"
#define EXTERNALUI_NULL_TAG EXTERNALUI_TAG "[externaluinull][.NULL]"

#define EXTERNALUI_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, EXTERNALUI_TAG __VA_ARGS__)

static_assert(MAX_LOCAL_PLAYERS > 2, "The ShowLoginUI cases need a local user other than 0 and 1");

namespace ExternalUINullTests
{
	// Local user for ShowLoginUI: MAX_LOCAL_PLAYERS - 1 (3 on desktop), not 0 or 1 which the OSSTests login helpers use,
	// and not 0 which FOnlineIdentityNull logs in at startup when bAutoLoginAtStartup is set.
	constexpr int32 LoginUILocalUserNum = MAX_LOCAL_PLAYERS - 1;

	// Seconds a step keeps ticking after its delegate first fired (to catch a second call) or while waiting for no call.
	constexpr double SettleSeconds = 0.5;
	// Extra ticks to wait after SettleSeconds has passed, in the same waits; FOnlineExternalUINull::ShowLoginUI completes two ticks after the call.
	constexpr int32 SettleTicks = 5;
	// Seconds from a step's start until it stops waiting for an expected delegate and fails.
	constexpr double DeadlineSeconds = 5.0;

	/**
	 * Creates a uniquely named Null instance with OSSNull.SupportExternalUI set to bSupportExternalUI while the instance is
	 * created, then restores the cvar's value and set-by priority. The instance is destroyed when this object goes out of scope.
	 */
	class FExternalUINullScopedInstance
	{
	public:
		explicit FExternalUINullScopedInstance(bool bSupportExternalUI)
		{
			InstanceName = FString::Printf(TEXT("ExternalUINullTests_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
			FullName = FName(*FString::Printf(TEXT("NULL:%s"), *InstanceName));

			// FOnlineSubsystemNull::Init writes the [OnlineSubsystemNull] config into the statics behind the cvars once per process, so
			// the default Null instance is created first; otherwise that config write would overwrite the override below.
			bDefaultInstanceFound = IOnlineSubsystem::Get(FName(TEXT("NULL"))) != nullptr;

			IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("OSSNull.SupportExternalUI"));
			bFoundCVar = CVar != nullptr;
			if (bDefaultInstanceFound && bFoundCVar)
			{
				// Limit: this saves and restores the cvar's own copy. If config sets [OnlineSubsystemNull] bSupportExternalUI=True, the
				// restore cannot put that value back into the static (no Engine ini sets it today).
				const bool bSaved = CVar->GetBool();
				const EConsoleVariableFlags SavedSetBy = (EConsoleVariableFlags)(CVar->GetFlags() & ECVF_SetByMask);
				CVar->Set(bSupportExternalUI, SavedSetBy);
				bCVarSet = CVar->GetBool() == bSupportExternalUI;
				if (bCVarSet)
				{
					Subsystem = IOnlineSubsystem::Get(FullName);
				}
				CVar->Set(bSaved, SavedSetBy);
				bCVarRestored = CVar->GetBool() == bSaved && (CVar->GetFlags() & ECVF_SetByMask) == SavedSetBy;
			}
		}

		~FExternalUINullScopedInstance()
		{
			if (Subsystem != nullptr)
			{
				IOnlineSubsystem::Destroy(FullName);
			}
		}

		FExternalUINullScopedInstance(const FExternalUINullScopedInstance&) = delete;
		FExternalUINullScopedInstance& operator=(const FExternalUINullScopedInstance&) = delete;

		IOnlineSubsystem* Get() const { return Subsystem; }
		const FString& GetInstanceName() const { return InstanceName; }
		bool WasDefaultInstanceFound() const { return bDefaultInstanceFound; }
		bool WasCVarFound() const { return bFoundCVar; }
		bool WasCVarSet() const { return bCVarSet; }
		bool WasCVarRestored() const { return bCVarRestored; }

	private:
		FString InstanceName;
		FName FullName;
		IOnlineSubsystem* Subsystem = nullptr;
		bool bDefaultInstanceFound = false;
		bool bFoundCVar = false;
		bool bCVarSet = false;
		bool bCVarRestored = false;
	};

	void RequireScopedInstance(const FExternalUINullScopedInstance& Instance)
	{
		// With OSSNull.ForceShowLoginUIUserChange on, FOnlineExternalUINull::ShowLoginUI logs in LocalUserNum + 1 instead, which
		// LoginInternal rejects for LoginUILocalUserNum. OSSNull.RequireShowLoginUI does not affect ShowLoginUI (it passes "ShowLoginUI" credentials).
		// Limit: this reads the cvar's own copy, so it cannot see [OnlineSubsystemNull] bForceShowLoginUIUserChange set in config
		// (FOnlineSubsystemNull::Init writes that into the static OnlineExternalUINull.cpp reads).
		IConsoleVariable* ForceUserChangeCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("OSSNull.ForceShowLoginUIUserChange"));
		{
			INFO("OSSNull.ForceShowLoginUIUserChange must exist and be off for these cases");
			REQUIRE(ForceUserChangeCVar != nullptr);
		}
		{
			INFO("OSSNull.ForceShowLoginUIUserChange is on: ShowLoginUI would log in LocalUserNum + 1, so these cases cannot run");
			REQUIRE_FALSE(ForceUserChangeCVar->GetBool());
		}

		REQUIRE(Instance.WasDefaultInstanceFound());
		REQUIRE(Instance.WasCVarFound());
		REQUIRE(Instance.WasCVarSet());
		REQUIRE(Instance.WasCVarRestored());
		REQUIRE(Instance.Get() != nullptr);
	}

	void RunOnInstance(const FExternalUINullScopedInstance& Instance, FTestDriver& Driver, FTestPipeline&& Pipeline)
	{
		REQUIRE(Driver.AddPipeline(MoveTemp(Pipeline), FPipelineTestContext(TEXT("NULL"), Instance.GetInstanceName())));
		Driver.RunToCompletion();
	}

	/** What one ShowLoginUI call left behind; shared with the bound lambda so it never captures the step. */
	struct FShowLoginUIRecord
	{
		bool bReturnValue = false;
		int32 CountWhenCallReturned = INDEX_NONE;
		int32 Count = 0;
		FUniqueNetIdPtr UserId;
		int32 ControllerIndex = INDEX_NONE;
		bool bWasSuccessful = false;
	};

	/**
	 * Calls ShowLoginUI for LocalUserNum and records the result. Fails at once if it returns false, waits until the delegate
	 * fires (failing after DeadlineSeconds), then keeps ticking for the settle time and checks it fired exactly once.
	 */
	struct FShowLoginUIStep : public FTestPipeline::FStep
	{
		FShowLoginUIStep(int32 InLocalUserNum, TSharedRef<FShowLoginUIRecord> InRecord)
			: LocalUserNum(InLocalUserNum)
			, Record(InRecord)
		{
		}

		virtual EContinuance Tick(IOnlineSubsystem* OnlineSubsystem) override
		{
			const double Now = FPlatformTime::Seconds();
			if (!bCalled)
			{
				IOnlineExternalUIPtr ExternalUI = OnlineSubsystem->GetExternalUIInterface();
				REQUIRE(ExternalUI.IsValid());

				TSharedRef<FShowLoginUIRecord> LocalRecord = Record;
				bCalled = true;
				StartTime = Now;
				Record->bReturnValue = ExternalUI->ShowLoginUI(LocalUserNum, false, false, FOnLoginUIClosedDelegate::CreateLambda(
					[LocalRecord](FUniqueNetIdPtr InUserId, const int InControllerIndex, const FOnlineError& InError)
					{
						++LocalRecord->Count;
						LocalRecord->UserId = InUserId;
						LocalRecord->ControllerIndex = InControllerIndex;
						LocalRecord->bWasSuccessful = InError.WasSuccessful();
					}));
				Record->CountWhenCallReturned = Record->Count;
				if (!Record->bReturnValue)
				{
					FAIL_CHECK("ShowLoginUI returned false for LocalUserNum " << LocalUserNum);
					return EContinuance::Done;
				}
				return EContinuance::ContinueStepping;
			}

			if (Record->Count == 0)
			{
				if (Now - StartTime >= DeadlineSeconds)
				{
					FAIL_CHECK("ShowLoginUI delegate did not fire within " << DeadlineSeconds << "s for LocalUserNum " << LocalUserNum);
					return EContinuance::Done;
				}
				return EContinuance::ContinueStepping;
			}

			if (FirstCallTime == 0.0)
			{
				FirstCallTime = Now;
			}
			if (Now - FirstCallTime < SettleSeconds || ++TicksSinceFirstCall < SettleTicks)
			{
				return EContinuance::ContinueStepping;
			}

			CHECK(Record->Count == 1);
			return EContinuance::Done;
		}

	private:
		int32 LocalUserNum;
		TSharedRef<FShowLoginUIRecord> Record;
		bool bCalled = false;
		double StartTime = 0.0;
		double FirstCallTime = 0.0;
		int32 TicksSinceFirstCall = 0;
	};

	/** Return values and delegate counts of the Show* calls that take a closed delegate; shared with the lambdas. */
	struct FDelegateShowsRecord
	{
		bool bCalled = false;
		bool bShowWebURL = false;
		bool bShowAccountCreationUI = false;
		bool bShowStoreUI = false;
		bool bShowSendMessageUI = false;
		int32 ShowWebURLCount = 0;
		int32 ShowAccountCreationUICount = 0;
		int32 ShowStoreUICount = 0;
		int32 ShowSendMessageUICount = 0;
	};

	/** Calls ShowWebURL, ShowAccountCreationUI, ShowStoreUI and ShowSendMessageUI for LocalUserNum, then ticks for the settle time. */
	struct FDelegateShowsStep : public FTestPipeline::FStep
	{
		FDelegateShowsStep(int32 InLocalUserNum, TSharedRef<FDelegateShowsRecord> InRecord)
			: LocalUserNum(InLocalUserNum)
			, Record(InRecord)
		{
		}

		virtual EContinuance Tick(IOnlineSubsystem* OnlineSubsystem) override
		{
			const double Now = FPlatformTime::Seconds();
			if (!Record->bCalled)
			{
				IOnlineExternalUIPtr ExternalUI = OnlineSubsystem->GetExternalUIInterface();
				REQUIRE(ExternalUI.IsValid());

				TSharedRef<FDelegateShowsRecord> LocalRecord = Record;
				Record->bCalled = true;
				StartTime = Now;
				Record->bShowWebURL = ExternalUI->ShowWebURL(TEXT("https://localhost/ExternalUINullTests"), FShowWebUrlParams(), FOnShowWebUrlClosedDelegate::CreateLambda(
					[LocalRecord](const FString&) { ++LocalRecord->ShowWebURLCount; }));
				Record->bShowAccountCreationUI = ExternalUI->ShowAccountCreationUI(LocalUserNum, FOnAccountCreationUIClosedDelegate::CreateLambda(
					[LocalRecord](const int, const FOnlineAccountCredentials&, const FOnlineError&) { ++LocalRecord->ShowAccountCreationUICount; }));
				Record->bShowStoreUI = ExternalUI->ShowStoreUI(LocalUserNum, FShowStoreParams(), FOnShowStoreUIClosedDelegate::CreateLambda(
					[LocalRecord](bool) { ++LocalRecord->ShowStoreUICount; }));
				Record->bShowSendMessageUI = ExternalUI->ShowSendMessageUI(LocalUserNum, FShowSendMessageParams(), FOnShowSendMessageUIClosedDelegate::CreateLambda(
					[LocalRecord](bool) { ++LocalRecord->ShowSendMessageUICount; }));
				return EContinuance::ContinueStepping;
			}

			if (Now - StartTime < SettleSeconds || ++TicksWaited < SettleTicks)
			{
				return EContinuance::ContinueStepping;
			}
			return EContinuance::Done;
		}

	private:
		int32 LocalUserNum;
		TSharedRef<FDelegateShowsRecord> Record;
		double StartTime = 0.0;
		int32 TicksWaited = 0;
	};

	/** Checks the ShowLoginUI record: true, not fired inside the call, fired once for LocalUserNum with success and the id Identity now reports. */
	void CheckShowLoginUISucceeded(IOnlineSubsystem* OnlineSubsystem, int32 LocalUserNum, const FShowLoginUIRecord& Record)
	{
		CHECK(Record.bReturnValue);
		CHECK(Record.CountWhenCallReturned == 0);
		CHECK(Record.Count == 1);
		CHECK(Record.ControllerIndex == LocalUserNum);
		CHECK(Record.bWasSuccessful);
		REQUIRE(Record.UserId.IsValid());
		CHECK(Record.UserId->IsValid());

		IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
		REQUIRE(Identity.IsValid());
		CHECK(Identity->GetLoginStatus(LocalUserNum) == ELoginStatus::LoggedIn);
		FUniqueNetIdPtr PlayerId = Identity->GetUniquePlayerId(LocalUserNum);
		REQUIRE(PlayerId.IsValid());
		CHECK(*PlayerId == *Record.UserId);
	}

	/** Logs out LocalUserNum (FOnlineIdentityNull::Logout completes synchronously) and checks it is NotLoggedIn. */
	void LogoutAndCheck(IOnlineSubsystem* OnlineSubsystem, int32 LocalUserNum)
	{
		IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
		REQUIRE(Identity.IsValid());
		CHECK(Identity->Logout(LocalUserNum));
		CHECK(Identity->GetLoginStatus(LocalUserNum) == ELoginStatus::NotLoggedIn);
		CHECK(Identity->GetUniquePlayerId(LocalUserNum) == nullptr);
	}

	void RequireNotLoggedIn(IOnlineSubsystem* OnlineSubsystem, int32 LocalUserNum)
	{
		IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
		REQUIRE(Identity.IsValid());
		REQUIRE(Identity->GetLoginStatus(LocalUserNum) == ELoginStatus::NotLoggedIn);
		REQUIRE(Identity->GetUniquePlayerId(LocalUserNum) == nullptr);
	}
}

EXTERNALUI_TEST_CASE("Verify Null GetExternalUIInterface is valid on an instance created with OSSNull.SupportExternalUI set, and null on one created without it", EXTERNALUI_NULL_TAG)
{
	if (GetSubsystem() != TEXT("NULL")) { SKIP("Null-only case: checks FOnlineSubsystemNull's OSSNull.SupportExternalUI switch."); }

	ExternalUINullTests::FExternalUINullScopedInstance WithExternalUI(true);
	ExternalUINullTests::RequireScopedInstance(WithExternalUI);
	ExternalUINullTests::FExternalUINullScopedInstance WithoutExternalUI(false);
	ExternalUINullTests::RequireScopedInstance(WithoutExternalUI);

	// Pins current FOnlineSubsystemNull::Init behaviour: the ExternalUI interface exists only when OSSNull.SupportExternalUI is set; open question for the subsystem owner.
	CHECK(WithExternalUI.Get()->GetExternalUIInterface().IsValid());
	CHECK_FALSE(WithoutExternalUI.Get()->GetExternalUIInterface().IsValid());
	// Both instances still have an Identity interface.
	CHECK(WithExternalUI.Get()->GetIdentityInterface().IsValid());
	CHECK(WithoutExternalUI.Get()->GetIdentityInterface().IsValid());
}

EXTERNALUI_TEST_CASE("Verify Null ShowLoginUI returns true, completes once on a later tick with the local user and its new id, and logs that user in", EXTERNALUI_NULL_TAG)
{
	if (GetSubsystem() != TEXT("NULL")) { SKIP("Null-only case: FOnlineExternalUINull::ShowLoginUI runs a Null Identity login."); }

	ExternalUINullTests::FExternalUINullScopedInstance Instance(true);
	ExternalUINullTests::RequireScopedInstance(Instance);
	const int32 LocalUserNum = ExternalUINullTests::LoginUILocalUserNum;
	TSharedRef<ExternalUINullTests::FShowLoginUIRecord> LoginRecord = MakeShared<ExternalUINullTests::FShowLoginUIRecord>();

	{
		FTestDriver LocalDriver;
		FTestPipeline LocalPipeline = LocalDriver.MakePipeline()
			.EmplaceLambda([LocalUserNum](IOnlineSubsystem* OnlineSubsystem)
				{
					// The local user is not logged in before ShowLoginUI.
					ExternalUINullTests::RequireNotLoggedIn(OnlineSubsystem, LocalUserNum);
				})
			.EmplaceStep<ExternalUINullTests::FShowLoginUIStep>(LocalUserNum, LoginRecord)
			.EmplaceLambda([LocalUserNum, LoginRecord](IOnlineSubsystem* OnlineSubsystem)
				{
					// FOnlineExternalUINull::ShowLoginUI calls FOnlineIdentityNull::LoginInternal on the next tick and the delegate on the tick after.
					ExternalUINullTests::CheckShowLoginUISucceeded(OnlineSubsystem, LocalUserNum, *LoginRecord);
					ExternalUINullTests::LogoutAndCheck(OnlineSubsystem, LocalUserNum);
				});

		ExternalUINullTests::RunOnInstance(Instance, LocalDriver, MoveTemp(LocalPipeline));
	}
}

EXTERNALUI_TEST_CASE("Verify Null ShowWebURL, ShowAccountCreationUI, ShowStoreUI and ShowSendMessageUI return false and do not fire their delegate, while ShowLoginUI completes", EXTERNALUI_NULL_TAG)
{
	if (GetSubsystem() != TEXT("NULL")) { SKIP("Null-only case: pins FOnlineExternalUINull return values."); }

	ExternalUINullTests::FExternalUINullScopedInstance Instance(true);
	ExternalUINullTests::RequireScopedInstance(Instance);
	const int32 LocalUserNum = ExternalUINullTests::LoginUILocalUserNum;
	TSharedRef<ExternalUINullTests::FShowLoginUIRecord> LoginRecord = MakeShared<ExternalUINullTests::FShowLoginUIRecord>();
	TSharedRef<ExternalUINullTests::FDelegateShowsRecord> ShowsRecord = MakeShared<ExternalUINullTests::FDelegateShowsRecord>();

	{
		FTestDriver LocalDriver;
		FTestPipeline LocalPipeline = LocalDriver.MakePipeline()
			.EmplaceLambda([LocalUserNum](IOnlineSubsystem* OnlineSubsystem) { ExternalUINullTests::RequireNotLoggedIn(OnlineSubsystem, LocalUserNum); })
			// Positive control: ShowLoginUI's delegate fires once on this instance (Null delivers it a few ticks after the call, within DeadlineSeconds).
			.EmplaceStep<ExternalUINullTests::FShowLoginUIStep>(LocalUserNum, LoginRecord)
			.EmplaceLambda([LocalUserNum, LoginRecord](IOnlineSubsystem* OnlineSubsystem)
				{
					ExternalUINullTests::CheckShowLoginUISucceeded(OnlineSubsystem, LocalUserNum, *LoginRecord);
				})
			.EmplaceStep<ExternalUINullTests::FDelegateShowsStep>(LocalUserNum, ShowsRecord)
			.EmplaceLambda([LocalUserNum, ShowsRecord](IOnlineSubsystem* OnlineSubsystem)
				{
					REQUIRE(ShowsRecord->bCalled);
					// Pins current FOnlineExternalUINull::ShowWebURL behaviour: returns false and never calls the delegate; open question for the subsystem owner.
					CHECK_FALSE(ShowsRecord->bShowWebURL);
					CHECK(ShowsRecord->ShowWebURLCount == 0);
					// Pins current FOnlineExternalUINull::ShowAccountCreationUI behaviour: returns false and never calls the delegate; open question for the subsystem owner.
					CHECK_FALSE(ShowsRecord->bShowAccountCreationUI);
					CHECK(ShowsRecord->ShowAccountCreationUICount == 0);
					// Pins current FOnlineExternalUINull::ShowStoreUI behaviour: returns false and never calls the delegate; open question for the subsystem owner.
					CHECK_FALSE(ShowsRecord->bShowStoreUI);
					CHECK(ShowsRecord->ShowStoreUICount == 0);
					// Pins current FOnlineExternalUINull::ShowSendMessageUI behaviour: returns false and never calls the delegate; open question for the subsystem owner.
					CHECK_FALSE(ShowsRecord->bShowSendMessageUI);
					CHECK(ShowsRecord->ShowSendMessageUICount == 0);

					ExternalUINullTests::LogoutAndCheck(OnlineSubsystem, LocalUserNum);
				});

		ExternalUINullTests::RunOnInstance(Instance, LocalDriver, MoveTemp(LocalPipeline));
	}
}

EXTERNALUI_TEST_CASE("Verify Null ShowFriendsUI, ShowInviteUI, ShowAchievementsUI and ShowLeaderboardUI return false, while ShowLoginUI returns true", EXTERNALUI_NULL_TAG)
{
	if (GetSubsystem() != TEXT("NULL")) { SKIP("Null-only case: pins FOnlineExternalUINull return values."); }

	ExternalUINullTests::FExternalUINullScopedInstance Instance(true);
	ExternalUINullTests::RequireScopedInstance(Instance);
	const int32 LocalUserNum = ExternalUINullTests::LoginUILocalUserNum;
	TSharedRef<ExternalUINullTests::FShowLoginUIRecord> LoginRecord = MakeShared<ExternalUINullTests::FShowLoginUIRecord>();

	{
		FTestDriver LocalDriver;
		FTestPipeline LocalPipeline = LocalDriver.MakePipeline()
			.EmplaceLambda([LocalUserNum](IOnlineSubsystem* OnlineSubsystem) { ExternalUINullTests::RequireNotLoggedIn(OnlineSubsystem, LocalUserNum); })
			// Positive control: ShowLoginUI on the same interface returns true and logs the user in.
			.EmplaceStep<ExternalUINullTests::FShowLoginUIStep>(LocalUserNum, LoginRecord)
			.EmplaceLambda([LocalUserNum, LoginRecord](IOnlineSubsystem* OnlineSubsystem)
				{
					ExternalUINullTests::CheckShowLoginUISucceeded(OnlineSubsystem, LocalUserNum, *LoginRecord);

					IOnlineExternalUIPtr ExternalUI = OnlineSubsystem->GetExternalUIInterface();
					REQUIRE(ExternalUI.IsValid());
					// Pins current FOnlineExternalUINull::ShowFriendsUI behaviour: returns false; open question for the subsystem owner.
					CHECK_FALSE(ExternalUI->ShowFriendsUI(LocalUserNum));
					// Pins current FOnlineExternalUINull::ShowInviteUI behaviour: returns false; open question for the subsystem owner.
					CHECK_FALSE(ExternalUI->ShowInviteUI(LocalUserNum, NAME_GameSession));
					// Pins current FOnlineExternalUINull::ShowAchievementsUI behaviour: returns false; open question for the subsystem owner.
					CHECK_FALSE(ExternalUI->ShowAchievementsUI(LocalUserNum));
					// Pins current FOnlineExternalUINull::ShowLeaderboardUI behaviour: returns false; open question for the subsystem owner.
					CHECK_FALSE(ExternalUI->ShowLeaderboardUI(TEXT("ExternalUINullTests_Leaderboard")));

					ExternalUINullTests::LogoutAndCheck(OnlineSubsystem, LocalUserNum);
				});

		ExternalUINullTests::RunOnInstance(Instance, LocalDriver, MoveTemp(LocalPipeline));
	}
}

#endif // PLATFORM_DESKTOP
