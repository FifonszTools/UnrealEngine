// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

#include "TestDriver.h"
#include "OnlineSubsystemCatchHelper.h"

#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IMessageSanitizerInterface.h"
#include "Interfaces/OnlineExternalUIInterface.h"
#include "Interfaces/OnlineIdentityInterface.h"
#include "Interfaces/OnlineLeaderboardInterface.h"
#include "Interfaces/OnlinePurchaseInterface.h"
#include "Interfaces/OnlineSessionInterface.h"
#include "Interfaces/OnlineTitleFileInterface.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "OnlineError.h"
#include "OnlineSessionSettings.h"
#include "OnlineStats.h"
#include "OnlineSubsystem.h"

// Null-only OSSv1 cases for public calls that FOnlineSubsystemNull implements as no-ops or as "return false".
// Each case creates its own uniquely named Null instance (FNoOpScopedInstance), so it has its own Identity, Session and
// TitleFile state and does not depend on case order. [.NULL] keeps the cases from being generated for other subsystems,
// and each case also skips at runtime when it is not running on Null.
// Declaration order matters: the instance, then the local FTestDriver, so the driver is destroyed first.

#define SUBSYSTEMNULLNOOP_TAG "[subsystemnullnoop]"
#define EG_SUBSYSTEMNULLNOOP_TAG SUBSYSTEMNULLNOOP_TAG "[.NULL]"

#define SUBSYSTEMNULLNOOP_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, SUBSYSTEMNULLNOOP_TAG __VA_ARGS__)

#define SUBSYSTEMNULLNOOP_REQUIRE_NULL() \
	if (GetSubsystem() != TEXT("NULL")) \
	{ \
		SKIP("Null-only case: expectations pin FOnlineSubsystemNull no-op behaviour"); \
	}

namespace SubsystemNullNoOpTests
{
	// Seconds a step keeps ticking after its delegate first fired (to catch a second call) or while waiting for no call.
	constexpr double SettleSeconds = 0.5;
	// Extra ticks to wait after SettleSeconds has passed, in the same waits.
	constexpr int32 SettleTicks = 5;
	// Seconds from a step's start until it stops waiting for an expected delegate and fails.
	// FMessageSanitizerNull::SanitizeDisplayName completes 3 seconds after the call.
	constexpr double DeadlineSeconds = 10.0;

	/**
	 * Creates a uniquely named Null instance with OSSNull.SupportExternalUI set to bSupportExternalUI while the instance is
	 * created, then restores the cvar's value and set-by priority. ExtraCommandLine, if not empty, is put in front of the
	 * command line only while the instance is created. The instance is destroyed when this object goes out of scope.
	 */
	class FNoOpScopedInstance
	{
	public:
		explicit FNoOpScopedInstance(bool bSupportExternalUI, const FString& ExtraCommandLine = FString())
		{
			InstanceName = FString::Printf(TEXT("SubsystemNullNoOpTests_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
			FullName = FName(*FString::Printf(TEXT("NULL:%s"), *InstanceName));

			// FOnlineSubsystemNull::Init writes the [OnlineSubsystemNull] config into the statics behind the cvars once per process, so
			// the default Null instance is created first; otherwise that config write would overwrite the override below.
			bDefaultInstanceFound = IOnlineSubsystem::Get(FName(TEXT("NULL"))) != nullptr;

			IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("OSSNull.SupportExternalUI"));
			bFoundCVar = CVar != nullptr;
			if (!bDefaultInstanceFound || !bFoundCVar)
			{
				return;
			}

			const FString SavedCommandLine = FCommandLine::Get();
			if (!ExtraCommandLine.IsEmpty())
			{
				FCommandLine::Set(*(ExtraCommandLine + TEXT(" ") + SavedCommandLine));
			}
			ON_SCOPE_EXIT
			{
				if (!ExtraCommandLine.IsEmpty())
				{
					FCommandLine::Set(*SavedCommandLine);
				}
			};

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

		~FNoOpScopedInstance()
		{
			if (Subsystem != nullptr)
			{
				IOnlineSubsystem::Destroy(FullName);
			}
		}

		FNoOpScopedInstance(const FNoOpScopedInstance&) = delete;
		FNoOpScopedInstance& operator=(const FNoOpScopedInstance&) = delete;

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

	void RequireScopedInstance(const FNoOpScopedInstance& Instance)
	{
		REQUIRE(Instance.WasDefaultInstanceFound());
		REQUIRE(Instance.WasCVarFound());
		REQUIRE(Instance.WasCVarSet());
		REQUIRE(Instance.WasCVarRestored());
		REQUIRE(Instance.Get() != nullptr);
	}

	void RunOnInstance(const FNoOpScopedInstance& Instance, FTestDriver& Driver, FTestPipeline&& Pipeline)
	{
		REQUIRE(Driver.AddPipeline(MoveTemp(Pipeline), FPipelineTestContext(TEXT("NULL"), Instance.GetInstanceName())));
		Driver.RunToCompletion();
	}

	/** Logs in LocalUserNum on the instance (FOnlineIdentityNull::Login completes synchronously) and returns its id. */
	FUniqueNetIdPtr LoginLocalUser(IOnlineSubsystem* OnlineSubsystem, int32 LocalUserNum)
	{
		IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
		REQUIRE(Identity.IsValid());
		REQUIRE(Identity->Login(LocalUserNum, FOnlineAccountCredentials(TEXT("SubsystemNullNoOp"), TEXT("SubsystemNullNoOpUser"), TEXT("SubsystemNullNoOpToken"))));
		REQUIRE(Identity->GetLoginStatus(LocalUserNum) == ELoginStatus::LoggedIn);
		FUniqueNetIdPtr UserId = Identity->GetUniquePlayerId(LocalUserNum);
		REQUIRE(UserId.IsValid());
		REQUIRE(UserId->IsValid());
		return UserId;
	}

	/** Delegate count for a call whose delegate must not fire; shared with the bound lambda so it never captures the step. */
	struct FNoCallRecord
	{
		bool bCalled = false;
		int32 Count = 0;
	};

	/** Runs Call once (which binds a delegate counting into the record), then ticks for the settle time and checks the delegate never fired. */
	struct FExpectNoDelegateStep : public FTestPipeline::FStep
	{
		FExpectNoDelegateStep(TSharedRef<FNoCallRecord> InRecord, TFunction<void(IOnlineSubsystem*, TSharedRef<FNoCallRecord>)>&& InCall)
			: Record(InRecord)
			, Call(MoveTemp(InCall))
		{
		}

		virtual EContinuance Tick(IOnlineSubsystem* OnlineSubsystem) override
		{
			const double Now = FPlatformTime::Seconds();
			if (!Record->bCalled)
			{
				Record->bCalled = true;
				StartTime = Now;
				Call(OnlineSubsystem, Record);
				return EContinuance::ContinueStepping;
			}

			if (Now - StartTime < SettleSeconds || ++TicksWaited < SettleTicks)
			{
				return EContinuance::ContinueStepping;
			}
			CHECK(Record->Count == 0);
			return EContinuance::Done;
		}

	private:
		TSharedRef<FNoCallRecord> Record;
		TFunction<void(IOnlineSubsystem*, TSharedRef<FNoCallRecord>)> Call;
		double StartTime = 0.0;
		int32 TicksWaited = 0;
	};

	/**
	 * Base for a step that makes one call whose delegate must fire exactly once. On the first tick it calls Start; it then waits
	 * until GetCount() is non-zero (failing after DeadlineSeconds), keeps ticking for the settle time and checks GetCount() == 1.
	 * OnFinished runs whenever the step finishes after Start, on success or timeout.
	 */
	struct FAwaitOnceStep : public FTestPipeline::FStep
	{
		virtual EContinuance Tick(IOnlineSubsystem* OnlineSubsystem) override final
		{
			const double Now = FPlatformTime::Seconds();
			if (!bStarted)
			{
				bStarted = true;
				StartTime = Now;
				Start(OnlineSubsystem);
				return EContinuance::ContinueStepping;
			}

			if (GetCount() == 0)
			{
				if (Now - StartTime >= DeadlineSeconds)
				{
					FAIL_CHECK(Describe() << " did not fire within " << DeadlineSeconds << "s");
					OnFinished();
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
			CHECK(GetCount() == 1);
			OnFinished();
			return EContinuance::Done;
		}

	protected:
		/** Makes the call and binds the delegate that increments the count. */
		virtual void Start(IOnlineSubsystem* OnlineSubsystem) = 0;
		/** Number of times the delegate has fired so far. */
		virtual int32 GetCount() const = 0;
		/** Names the delegate in the timeout message. */
		virtual FString Describe() const = 0;
		/** Called when the step finishes after Start. */
		virtual void OnFinished() {}

	private:
		bool bStarted = false;
		double StartTime = 0.0;
		double FirstCallTime = 0.0;
		int32 TicksSinceFirstCall = 0;
	};

	/** What one SanitizeDisplayName call left behind; shared with the bound lambda so it never captures the step. */
	struct FSanitizeRecord
	{
		int32 Count = 0;
		bool bSuccess = false;
		FString Result;
	};

	/**
	 * Calls SanitizeDisplayName(DisplayName) on local user 0's sanitizer. Waits until the delegate fires (failing after
	 * DeadlineSeconds), then keeps ticking for the settle time and checks it fired once.
	 */
	struct FSanitizeDisplayNameStep : public FAwaitOnceStep
	{
		FSanitizeDisplayNameStep(const FString& InDisplayName, TSharedRef<FSanitizeRecord> InRecord)
			: DisplayName(InDisplayName)
			, Record(InRecord)
		{
		}

	protected:
		virtual void Start(IOnlineSubsystem* OnlineSubsystem) override
		{
			FString AuthTypeToExclude;
			IMessageSanitizerPtr Sanitizer = OnlineSubsystem->GetMessageSanitizer(0, AuthTypeToExclude);
			REQUIRE(Sanitizer.IsValid());
			TSharedRef<FSanitizeRecord> LocalRecord = Record;
			Sanitizer->SanitizeDisplayName(DisplayName, FOnMessageProcessed::CreateLambda(
				[LocalRecord](bool bInSuccess, const FString& InResult)
				{
					++LocalRecord->Count;
					LocalRecord->bSuccess = bInSuccess;
					LocalRecord->Result = InResult;
				}));
		}

		virtual int32 GetCount() const override { return Record->Count; }
		virtual FString Describe() const override { return TEXT("SanitizeDisplayName delegate"); }

	private:
		FString DisplayName;
		TSharedRef<FSanitizeRecord> Record;
	};

	/** What one QueryBlockedUser call returned; shared with the bound lambda. */
	struct FBlockedQueryRecord
	{
		int32 Count = 0;
		FBlockedQueryResult Result;
	};

	/** Title file state shared between the steps of the TitleFile case; shared with the bound lambda so it never captures the step. */
	struct FTitleFileRecord
	{
		// DLName of the enumerated file, set by the enumerate step.
		FString DLName;
		int32 ReadCount = 0;
		bool bReadSuccess = false;
		FString ReadName;
	};

	/**
	 * Binds OnReadFileComplete, calls ReadFile(Record->DLName) on the title file interface, waits until the delegate fires
	 * (failing after DeadlineSeconds), then keeps ticking for the settle time and checks it fired once. The delegate handle is
	 * cleared when the step finishes and, if the step stopped early, when it is destroyed.
	 */
	struct FReadTitleFileStep : public FAwaitOnceStep
	{
		explicit FReadTitleFileStep(TSharedRef<FTitleFileRecord> InRecord)
			: Record(InRecord)
		{
		}

		virtual ~FReadTitleFileStep()
		{
			ClearHandle();
		}

	protected:
		virtual void Start(IOnlineSubsystem* OnlineSubsystem) override
		{
			IOnlineTitleFilePtr TitleFile = OnlineSubsystem->GetTitleFileInterface();
			REQUIRE(TitleFile.IsValid());
			WeakTitleFile = TitleFile;
			TSharedRef<FTitleFileRecord> LocalRecord = Record;
			ReadHandle = TitleFile->AddOnReadFileCompleteDelegate_Handle(FOnReadFileCompleteDelegate::CreateLambda(
				[LocalRecord](bool bWasSuccessful, const FString& FileName)
				{
					++LocalRecord->ReadCount;
					LocalRecord->bReadSuccess = bWasSuccessful;
					LocalRecord->ReadName = FileName;
				}));
			REQUIRE(TitleFile->ReadFile(Record->DLName));
		}

		virtual int32 GetCount() const override { return Record->ReadCount; }
		virtual FString Describe() const override { return TEXT("OnReadFileComplete"); }
		virtual void OnFinished() override { ClearHandle(); }

	private:
		void ClearHandle()
		{
			if (ReadHandle.IsValid())
			{
				if (IOnlineTitleFilePtr TitleFile = WeakTitleFile.Pin())
				{
					TitleFile->ClearOnReadFileCompleteDelegate_Handle(ReadHandle);
				}
				ReadHandle.Reset();
			}
		}

		TSharedRef<FTitleFileRecord> Record;
		TWeakPtr<IOnlineTitleFile, ESPMode::ThreadSafe> WeakTitleFile;
		FDelegateHandle ReadHandle;
	};
}

SUBSYSTEMNULLNOOP_TEST_CASE("SubsystemNullNoOp. Verify ExternalUI CloseWebURL, ShowAccountUpgradeUI and ShowProfileUI return false and ShowProfileUI does not fire its delegate", EG_SUBSYSTEMNULLNOOP_TAG)
{
	SUBSYSTEMNULLNOOP_REQUIRE_NULL();

	SubsystemNullNoOpTests::FNoOpScopedInstance Instance(true);
	SubsystemNullNoOpTests::RequireScopedInstance(Instance);
	const FUniqueNetIdPtr UserId = SubsystemNullNoOpTests::LoginLocalUser(Instance.Get(), 0);

	TSharedRef<SubsystemNullNoOpTests::FNoCallRecord> ProfileRecord = MakeShared<SubsystemNullNoOpTests::FNoCallRecord>();
	TSharedRef<bool> bProfileReturn = MakeShared<bool>(true);

	FTestDriver LocalDriver;
	FTestPipeline LocalPipeline = LocalDriver.MakePipeline()
		.EmplaceLambda([UserId](IOnlineSubsystem* OnlineSubsystem)
			{
				// Positive control: the instance created with OSSNull.SupportExternalUI has an ExternalUI interface.
				IOnlineExternalUIPtr ExternalUI = OnlineSubsystem->GetExternalUIInterface();
				REQUIRE(ExternalUI.IsValid());
				// Pins current FOnlineExternalUINull::CloseWebURL behaviour: returns false; open question for the subsystem owner.
				CHECK_FALSE(ExternalUI->CloseWebURL());
				// Pins current FOnlineExternalUINull::ShowAccountUpgradeUI behaviour: returns false; open question for the subsystem owner.
				CHECK_FALSE(ExternalUI->ShowAccountUpgradeUI(*UserId));
			})
		.EmplaceStep<SubsystemNullNoOpTests::FExpectNoDelegateStep>(ProfileRecord,
			[UserId, bProfileReturn](IOnlineSubsystem* OnlineSubsystem, TSharedRef<SubsystemNullNoOpTests::FNoCallRecord> Record)
			{
				IOnlineExternalUIPtr ExternalUI = OnlineSubsystem->GetExternalUIInterface();
				REQUIRE(ExternalUI.IsValid());
				*bProfileReturn = ExternalUI->ShowProfileUI(*UserId, *UserId, FOnProfileUIClosedDelegate::CreateLambda([Record]() { ++Record->Count; }));
			})
		.EmplaceLambda([bProfileReturn](IOnlineSubsystem*)
			{
				// Pins current FOnlineExternalUINull::ShowProfileUI behaviour: returns false and never fires its delegate; open question for the subsystem owner.
				CHECK_FALSE(*bProfileReturn);
			});

	SubsystemNullNoOpTests::RunOnInstance(Instance, LocalDriver, MoveTemp(LocalPipeline));
}

SUBSYSTEMNULLNOOP_TEST_CASE("SubsystemNullNoOp. Verify Session PingSearchResults and both SendSessionInviteToFriends overloads return false and leave the session in place", EG_SUBSYSTEMNULLNOOP_TAG)
{
	SUBSYSTEMNULLNOOP_REQUIRE_NULL();

	SubsystemNullNoOpTests::FNoOpScopedInstance Instance(false);
	SubsystemNullNoOpTests::RequireScopedInstance(Instance);
	IOnlineSubsystem* OnlineSubsystem = Instance.Get();
	const int32 LocalUserNum = 0;
	const FUniqueNetIdPtr UserId = SubsystemNullNoOpTests::LoginLocalUser(OnlineSubsystem, LocalUserNum);

	IOnlineSessionPtr Session = OnlineSubsystem->GetSessionInterface();
	REQUIRE(Session.IsValid());

	const FName SessionName(*FString::Printf(TEXT("SubsystemNullNoOpSession_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	FOnlineSessionSettings Settings;
	Settings.NumPublicConnections = 2;
	Settings.bShouldAdvertise = false;
	Settings.bIsLANMatch = false;
	// Not advertised and not LAN, so FOnlineSessionNull::CreateSession completes synchronously without a LAN beacon.
	REQUIRE(Session->CreateSession(LocalUserNum, SessionName, Settings));
	ON_SCOPE_EXIT
	{
		if (Session->GetNamedSession(SessionName) != nullptr)
		{
			Session->DestroySession(SessionName);
		}
	};
	REQUIRE(Session->GetNamedSession(SessionName) != nullptr);

	const TArray<FUniqueNetIdRef> Friends = { UserId.ToSharedRef() };

	// Pins current FOnlineSessionNull::PingSearchResults behaviour: returns false; open question for the subsystem owner.
	CHECK_FALSE(Session->PingSearchResults(FOnlineSessionSearchResult()));
	// Pins current FOnlineSessionNull::SendSessionInviteToFriends behaviour: both overloads return false; open question for the subsystem owner.
	CHECK_FALSE(Session->SendSessionInviteToFriends(LocalUserNum, SessionName, Friends));
	CHECK_FALSE(Session->SendSessionInviteToFriends(*UserId, SessionName, Friends));

	// Positive control: the session the case created is still there.
	CHECK(Session->GetNamedSession(SessionName) != nullptr);

	TSharedRef<int32> DestroyCount = MakeShared<int32>(0);
	TSharedRef<bool> bDestroySuccess = MakeShared<bool>(false);
	CHECK(Session->DestroySession(SessionName, FOnDestroySessionCompleteDelegate::CreateLambda(
		[DestroyCount, bDestroySuccess](FName, bool bWasSuccessful)
		{
			++*DestroyCount;
			*bDestroySuccess = bWasSuccessful;
		})));
	// FOnlineSessionNull::DestroySession completes synchronously for a non-LAN session.
	CHECK(*DestroyCount == 1);
	CHECK(*bDestroySuccess);
	CHECK(Session->GetNamedSession(SessionName) == nullptr);
}

SUBSYSTEMNULLNOOP_TEST_CASE("SubsystemNullNoOp. Verify TitleFile DeleteCachedFiles with and without bSkipEnumerated leaves the read file contents and GetFileList unchanged", EG_SUBSYSTEMNULLNOOP_TAG)
{
	SUBSYSTEMNULLNOOP_REQUIRE_NULL();

	// FOnlineTitleFileNull reads -TitleFileLocalPath= when the instance is created; with no path EnumerateFiles fails, so the
	// case points a new instance at its own directory holding one file.
	const FString LocalDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir() / FString::Printf(TEXT("SubsystemNullNoOpTitleFile_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	const FString TitleFileName(TEXT("SubsystemNullNoOpTitleFile.ini"));
	const FTCHARToUTF8 ContentUtf8(TEXT("[SubsystemNullNoOp]\nValue=1\n"));
	const TArray<uint8> WrittenBytes((const uint8*)ContentUtf8.Get(), ContentUtf8.Length());
	REQUIRE(IFileManager::Get().MakeDirectory(*LocalDir, true));
	ON_SCOPE_EXIT{ IFileManager::Get().DeleteDirectory(*LocalDir, false, true); };
	REQUIRE(FFileHelper::SaveArrayToFile(WrittenBytes, *(LocalDir / TitleFileName)));

	SubsystemNullNoOpTests::FNoOpScopedInstance Instance(false, FString::Printf(TEXT("-TitleFileLocalPath=\"%s\""), *LocalDir));
	SubsystemNullNoOpTests::RequireScopedInstance(Instance);

	TSharedRef<SubsystemNullNoOpTests::FTitleFileRecord> Record = MakeShared<SubsystemNullNoOpTests::FTitleFileRecord>();

	FTestDriver LocalDriver;
	FTestPipeline LocalPipeline = LocalDriver.MakePipeline()
		.EmplaceLambda([Record, TitleFileName](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineTitleFilePtr TitleFile = OnlineSubsystem->GetTitleFileInterface();
				REQUIRE(TitleFile.IsValid());

				TSharedRef<int32> EnumerateCount = MakeShared<int32>(0);
				TSharedRef<bool> bEnumerateSuccess = MakeShared<bool>(false);
				FDelegateHandle EnumerateHandle = TitleFile->AddOnEnumerateFilesCompleteDelegate_Handle(FOnEnumerateFilesCompleteDelegate::CreateLambda(
					[EnumerateCount, bEnumerateSuccess](bool bWasSuccessful, const FString&)
					{
						++*EnumerateCount;
						*bEnumerateSuccess = bWasSuccessful;
					}));
				const bool bEnumerateReturn = TitleFile->EnumerateFiles();
				TitleFile->ClearOnEnumerateFilesCompleteDelegate_Handle(EnumerateHandle);

				// Positive control: FOnlineTitleFileNull::EnumerateFiles completes synchronously and lists the one file in the directory.
				CHECK(bEnumerateReturn);
				CHECK(*EnumerateCount == 1);
				CHECK(*bEnumerateSuccess);
				TArray<FCloudFileHeader> Files;
				TitleFile->GetFileList(Files);
				REQUIRE(Files.Num() == 1);
				CHECK(Files[0].FileName == TitleFileName);
				// FOnlineTitleFileNull::ReadFile, OnReadFileComplete and GetFileContents name the file by the header's DLName (its full path), not FileName.
				Record->DLName = Files[0].DLName;
				REQUIRE_FALSE(Record->DLName.IsEmpty());
			})
		.EmplaceStep<SubsystemNullNoOpTests::FReadTitleFileStep>(Record)
		.EmplaceLambda([Record, TitleFileName, WrittenBytes](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineTitleFilePtr TitleFile = OnlineSubsystem->GetTitleFileInterface();
				REQUIRE(TitleFile.IsValid());

				// Positive control: ReadFile completed and filled the cache that GetFileContents reads with the bytes on disk.
				CHECK(Record->bReadSuccess);
				CHECK(Record->ReadName == Record->DLName);
				TArray<uint8> ContentsBefore;
				REQUIRE(TitleFile->GetFileContents(Record->DLName, ContentsBefore));
				CHECK(ContentsBefore == WrittenBytes);

				// Pins current FOnlineTitleFileNull::DeleteCachedFiles behaviour: a no-op for both values of bSkipEnumerated, so the read file
				// stays cached; open question for the subsystem owner.
				TitleFile->DeleteCachedFiles(false);
				TArray<uint8> ContentsAfterNoSkip;
				CHECK(TitleFile->GetFileContents(Record->DLName, ContentsAfterNoSkip));
				CHECK(ContentsAfterNoSkip == WrittenBytes);
				TArray<FCloudFileHeader> FilesAfterNoSkip;
				TitleFile->GetFileList(FilesAfterNoSkip);
				REQUIRE(FilesAfterNoSkip.Num() == 1);
				CHECK(FilesAfterNoSkip[0].FileName == TitleFileName);

				TitleFile->DeleteCachedFiles(true);
				TArray<uint8> ContentsAfterSkip;
				CHECK(TitleFile->GetFileContents(Record->DLName, ContentsAfterSkip));
				CHECK(ContentsAfterSkip == WrittenBytes);
				TArray<FCloudFileHeader> FilesAfterSkip;
				TitleFile->GetFileList(FilesAfterSkip);
				REQUIRE(FilesAfterSkip.Num() == 1);
				CHECK(FilesAfterSkip[0].FileName == TitleFileName);
			});

	SubsystemNullNoOpTests::RunOnInstance(Instance, LocalDriver, MoveTemp(LocalPipeline));
}

SUBSYSTEMNULLNOOP_TEST_CASE("SubsystemNullNoOp. Verify Leaderboards FreeStats leaves the rows of a read object unchanged", EG_SUBSYSTEMNULLNOOP_TAG)
{
	SUBSYSTEMNULLNOOP_REQUIRE_NULL();

	SubsystemNullNoOpTests::FNoOpScopedInstance Instance(false);
	SubsystemNullNoOpTests::RequireScopedInstance(Instance);
	// Positive control: Null provides a Leaderboards interface and Identity can create the row ids.
	IOnlineLeaderboardsPtr Leaderboards = Instance.Get()->GetLeaderboardsInterface();
	REQUIRE(Leaderboards.IsValid());
	IOnlineIdentityPtr Identity = Instance.Get()->GetIdentityInterface();
	REQUIRE(Identity.IsValid());
	const FUniqueNetIdPtr FirstId = Identity->CreateUniquePlayerId(TEXT("SubsystemNullNoOpRowA"));
	const FUniqueNetIdPtr SecondId = Identity->CreateUniquePlayerId(TEXT("SubsystemNullNoOpRowB"));
	REQUIRE(FirstId.IsValid());
	REQUIRE(SecondId.IsValid());

	const FString ColumnName(TEXT("SubsystemNullNoOpScore"));
	FOnlineLeaderboardReadRef ReadObject = MakeShared<FOnlineLeaderboardRead>();
	ReadObject->ReadState = EOnlineAsyncTaskState::Done;
	{
		FOnlineStatsRow& Row = ReadObject->Rows.Emplace_GetRef(TEXT("SubsystemNullNoOpA"), FirstId.ToSharedRef());
		Row.Rank = 1;
		Row.Columns.Add(ColumnName, FVariantData((int32)200));
	}
	{
		FOnlineStatsRow& Row = ReadObject->Rows.Emplace_GetRef(TEXT("SubsystemNullNoOpB"), SecondId.ToSharedRef());
		Row.Rank = 2;
		Row.Columns.Add(ColumnName, FVariantData((int32)100));
	}

	// Pins current FOnlineLeaderboardsNull::FreeStats behaviour: a no-op that leaves the rows in place; open question for the subsystem owner.
	Leaderboards->FreeStats(*ReadObject);

	CHECK(ReadObject->ReadState == EOnlineAsyncTaskState::Done);
	REQUIRE(ReadObject->Rows.Num() == 2);
	const FString ExpectedNames[] = { TEXT("SubsystemNullNoOpA"), TEXT("SubsystemNullNoOpB") };
	const FUniqueNetIdPtr ExpectedIds[] = { FirstId, SecondId };
	const int32 ExpectedRanks[] = { 1, 2 };
	const int32 ExpectedScores[] = { 200, 100 };
	for (int32 Index = 0; Index < 2; ++Index)
	{
		CAPTURE(Index);
		const FOnlineStatsRow& Row = ReadObject->Rows[Index];
		CHECK(Row.NickName == ExpectedNames[Index]);
		REQUIRE(Row.PlayerId.IsValid());
		CHECK(*Row.PlayerId == *ExpectedIds[Index]);
		CHECK(Row.Rank == ExpectedRanks[Index]);
		const FVariantData* Score = Row.Columns.Find(ColumnName);
		REQUIRE(Score != nullptr);
		int32 ScoreValue = 0;
		Score->GetValue(ScoreValue);
		CHECK(ScoreValue == ExpectedScores[Index]);
	}
}

SUBSYSTEMNULLNOOP_TEST_CASE("SubsystemNullNoOp. Verify Purchase FinalizeReceiptValidationInfo leaves the validation string unchanged and does not fire its delegate", EG_SUBSYSTEMNULLNOOP_TAG)
{
	SUBSYSTEMNULLNOOP_REQUIRE_NULL();

	SubsystemNullNoOpTests::FNoOpScopedInstance Instance(false);
	SubsystemNullNoOpTests::RequireScopedInstance(Instance);
	const FUniqueNetIdPtr UserId = SubsystemNullNoOpTests::LoginLocalUser(Instance.Get(), 0);

	const FString OriginalInfo(TEXT("SubsystemNullNoOpReceiptValidationInfo"));
	TSharedRef<FString> ValidationInfo = MakeShared<FString>(OriginalInfo);
	TSharedRef<SubsystemNullNoOpTests::FNoCallRecord> FinalizeRecord = MakeShared<SubsystemNullNoOpTests::FNoCallRecord>();

	FTestDriver LocalDriver;
	FTestPipeline LocalPipeline = LocalDriver.MakePipeline()
		.EmplaceLambda([](IOnlineSubsystem* OnlineSubsystem)
			{
				// Positive control: Null provides a Purchase interface.
				REQUIRE(OnlineSubsystem->GetPurchaseInterface().IsValid());
			})
		.EmplaceStep<SubsystemNullNoOpTests::FExpectNoDelegateStep>(FinalizeRecord,
			[UserId, ValidationInfo](IOnlineSubsystem* OnlineSubsystem, TSharedRef<SubsystemNullNoOpTests::FNoCallRecord> Record)
			{
				IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
				REQUIRE(Purchase.IsValid());
				Purchase->FinalizeReceiptValidationInfo(*UserId, *ValidationInfo, FOnFinalizeReceiptValidationInfoComplete::CreateLambda(
					[Record](const FOnlineError&, const FString&) { ++Record->Count; }));
			})
		.EmplaceLambda([ValidationInfo, OriginalInfo](IOnlineSubsystem*)
			{
				// Pins current FOnlinePurchaseNull::FinalizeReceiptValidationInfo behaviour: an empty body that leaves the string as passed in
				// and never fires its delegate; open question for the subsystem owner.
				CHECK(ValidationInfo->Equals(OriginalInfo, ESearchCase::CaseSensitive));
			});

	SubsystemNullNoOpTests::RunOnInstance(Instance, LocalDriver, MoveTemp(LocalPipeline));
}

SUBSYSTEMNULLNOOP_TEST_CASE("SubsystemNullNoOp. Verify MessageSanitizer ResetBlockedUserCache does not change the QueryBlockedUser result", EG_SUBSYSTEMNULLNOOP_TAG)
{
	SUBSYSTEMNULLNOOP_REQUIRE_NULL();

	SubsystemNullNoOpTests::FNoOpScopedInstance Instance(false);
	SubsystemNullNoOpTests::RequireScopedInstance(Instance);

	const FString DisplayName(TEXT("SubsystemNullNoOp dirty name"));
	const FString OtherIdStr(TEXT("SubsystemNullNoOpBlockedQueryUser"));
	const FString OtherPlatform(TEXT("SubsystemNullNoOpPlatform"));
	TSharedRef<SubsystemNullNoOpTests::FSanitizeRecord> BeforeReset = MakeShared<SubsystemNullNoOpTests::FSanitizeRecord>();
	TSharedRef<SubsystemNullNoOpTests::FSanitizeRecord> AfterReset = MakeShared<SubsystemNullNoOpTests::FSanitizeRecord>();

	FTestDriver LocalDriver;
	FTestPipeline LocalPipeline = LocalDriver.MakePipeline()
		.EmplaceStep<SubsystemNullNoOpTests::FSanitizeDisplayNameStep>(DisplayName, BeforeReset)
		.EmplaceLambda([BeforeReset](IOnlineSubsystem*)
			{
				// Positive control (first half): FMessageSanitizerNull::SanitizeDisplayName completes with success and masks "dirty".
				CHECK(BeforeReset->Count == 1);
				CHECK(BeforeReset->bSuccess);
				CHECK(BeforeReset->Result.Equals(TEXT("SubsystemNullNoOp d***y name"), ESearchCase::CaseSensitive));
			})
		.EmplaceLambda([OtherIdStr, OtherPlatform](IOnlineSubsystem* OnlineSubsystem)
			{
				FString AuthTypeToExclude;
				IMessageSanitizerPtr Sanitizer = OnlineSubsystem->GetMessageSanitizer(0, AuthTypeToExclude);
				REQUIRE(Sanitizer.IsValid());

				// FMessageSanitizerNull::QueryBlockedUser fires its delegate synchronously, so each record is complete when the call returns.
				TSharedRef<SubsystemNullNoOpTests::FBlockedQueryRecord> BeforeQuery = MakeShared<SubsystemNullNoOpTests::FBlockedQueryRecord>();
				Sanitizer->QueryBlockedUser(0, OtherIdStr, OtherPlatform, FOnQueryUserBlockedResponse::CreateLambda(
					[BeforeQuery](const FBlockedQueryResult& InResult)
					{
						++BeforeQuery->Count;
						BeforeQuery->Result = InResult;
					}));
				CHECK(BeforeQuery->Count == 1);
				CHECK(BeforeQuery->Result.UserId == OtherIdStr);
				CHECK_FALSE(BeforeQuery->Result.bIsBlocked);

				// Pins current FMessageSanitizerNull::ResetBlockedUserCache behaviour: a no-op, so the next QueryBlockedUser gives the same result;
				// open question for the subsystem owner.
				Sanitizer->ResetBlockedUserCache();

				TSharedRef<SubsystemNullNoOpTests::FBlockedQueryRecord> AfterQuery = MakeShared<SubsystemNullNoOpTests::FBlockedQueryRecord>();
				Sanitizer->QueryBlockedUser(0, OtherIdStr, OtherPlatform, FOnQueryUserBlockedResponse::CreateLambda(
					[AfterQuery](const FBlockedQueryResult& InResult)
					{
						++AfterQuery->Count;
						AfterQuery->Result = InResult;
					}));
				CHECK(AfterQuery->Count == 1);
				CHECK(AfterQuery->Result.UserId == BeforeQuery->Result.UserId);
				CHECK(AfterQuery->Result.bIsBlocked == BeforeQuery->Result.bIsBlocked);
				CHECK(AfterQuery->Result.bIsBlockedNonFriends == BeforeQuery->Result.bIsBlockedNonFriends);
			})
		.EmplaceStep<SubsystemNullNoOpTests::FSanitizeDisplayNameStep>(DisplayName, AfterReset)
		.EmplaceLambda([BeforeReset, AfterReset](IOnlineSubsystem*)
			{
				// Positive control (second half): the sanitizer still works after the reset and gives the same result.
				CHECK(AfterReset->Count == 1);
				CHECK(AfterReset->bSuccess == BeforeReset->bSuccess);
				CHECK(AfterReset->Result.Equals(BeforeReset->Result, ESearchCase::CaseSensitive));
			});

	SubsystemNullNoOpTests::RunOnInstance(Instance, LocalDriver, MoveTemp(LocalPipeline));
}

SUBSYSTEMNULLNOOP_TEST_CASE("SubsystemNullNoOp. Verify Identity GetUserAccount for the logged-in user returns the fixed Null real and display names", EG_SUBSYSTEMNULLNOOP_TAG)
{
	SUBSYSTEMNULLNOOP_REQUIRE_NULL();

	SubsystemNullNoOpTests::FNoOpScopedInstance Instance(false);
	SubsystemNullNoOpTests::RequireScopedInstance(Instance);
	const FUniqueNetIdPtr UserId = SubsystemNullNoOpTests::LoginLocalUser(Instance.Get(), 0);

	TSharedPtr<FUserOnlineAccount> Account = Instance.Get()->GetIdentityInterface()->GetUserAccount(*UserId);
	REQUIRE(Account.IsValid());
	// Positive control: the account is the logged-in user's.
	CHECK(*Account->GetUserId() == *UserId);
	// Pins current FUserOnlineAccountNull::GetRealName and GetDisplayName behaviour: fixed values; open question for the subsystem owner.
	CHECK(Account->GetRealName().Equals(TEXT("DummyRealName"), ESearchCase::CaseSensitive));
	CHECK(Account->GetDisplayName().Equals(TEXT("DummyDisplayName"), ESearchCase::CaseSensitive));
}

#endif // PLATFORM_DESKTOP
