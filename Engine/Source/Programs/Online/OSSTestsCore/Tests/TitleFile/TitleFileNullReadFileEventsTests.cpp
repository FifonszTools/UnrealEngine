// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#if PLATFORM_DESKTOP

#include "TestDriver.h"
#include "OnlineSubsystemCatchHelper.h"
#include "Helpers/TitleFile/TitleFileNullHelper.h"

#include "Interfaces/OnlineTitleFileInterface.h"
#include "Misc/CommandLine.h"

#define TITLEFILE_EVENTS_SUITE_TAG "[suite_titlefile]"
#define TITLEFILE_EVENTS_NULL_TAG "[titlefilenull_events][.NULL]"

#define TITLEFILE_EVENTS_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, TITLEFILE_EVENTS_SUITE_TAG __VA_ARGS__)

// Every case gets its own folder (FTitleFileNullTestFolder) and its own Null instance (FTitleFileNullScopedInstance),
// so no case shares title file state with another.
// Declaration order: folder, instance, FEventBindings (if used), then the local FTestDriver; destroyed in reverse, so bindings are removed before the instance is destroyed.

namespace TitleFileNullReadFileEventsTests
{
	/** Ticks a wait step keeps running after the awaited OnReadFileComplete count is reached, so a late extra call is counted. */
	constexpr double ReadFileEventsSettleSeconds = 1.0;

	/** Calls seen by the bound IOnlineTitleFile delegates; shared with the bound lambdas so they never capture a step. */
	struct FEventCounts
	{
		int32 NumComplete = 0;
		int32 NumCompleteSuccess = 0;
		TArray<FString> CompleteNames;
		/** Expected 0 on Null: FOnlineTitleFileNull never fires OnReadFileProgress (pinned). */
		int32 NumProgress = 0;
		/** Expected 0 on Null: FOnlineTitleFileNull never fires OnTitleFileAnalyticsEvent for ReadFile (pinned; bound after EnumerateFiles, so enumeration is not observed). */
		int32 NumAnalytics = 0;
	};

	/**
	 * Delegate handles bound on one title file interface, removed by Unbind or on destruction.
	 * Declare it after the FTitleFileNullScopedInstance so it is destroyed first: it holds the title file interface and must clear its handles while the subsystem exists.
	 */
	struct FEventBindings
	{
		TSharedRef<FEventCounts> Counts = MakeShared<FEventCounts>();
		IOnlineTitleFilePtr TitleFile;
		FDelegateHandle CompleteHandle;
		FDelegateHandle ProgressHandle;
		FDelegateHandle AnalyticsHandle;

		~FEventBindings()
		{
			Unbind();
		}

		void Bind(const IOnlineTitleFilePtr& InTitleFile)
		{
			REQUIRE(InTitleFile.IsValid());
			TitleFile = InTitleFile;
			TSharedRef<FEventCounts> LocalCounts = Counts;
			CompleteHandle = TitleFile->AddOnReadFileCompleteDelegate_Handle(FOnReadFileCompleteDelegate::CreateLambda(
				[LocalCounts](bool bWasSuccessful, const FString& FileName)
				{
					++LocalCounts->NumComplete;
					LocalCounts->NumCompleteSuccess += bWasSuccessful ? 1 : 0;
					LocalCounts->CompleteNames.Add(FileName);
				}));
			ProgressHandle = TitleFile->AddOnReadFileProgressDelegate_Handle(FOnReadFileProgressDelegate::CreateLambda(
				[LocalCounts](const FString&, uint64)
				{
					++LocalCounts->NumProgress;
				}));
			AnalyticsHandle = TitleFile->AddOnTitleFileAnalyticsEventDelegate_Handle(FOnTitleFileAnalyticsEventDelegate::CreateLambda(
				[LocalCounts](const FString&, const TArray<FAnalyticsEventAttribute>&)
				{
					++LocalCounts->NumAnalytics;
				}));
		}

		void Unbind()
		{
			if (TitleFile.IsValid())
			{
				TitleFile->ClearOnReadFileCompleteDelegate_Handle(CompleteHandle);
				TitleFile->ClearOnReadFileProgressDelegate_Handle(ProgressHandle);
				TitleFile->ClearOnTitleFileAnalyticsEventDelegate_Handle(AnalyticsHandle);
				TitleFile.Reset();
			}
		}
	};

	IOnlineTitleFile& GetTitleFile(IOnlineSubsystem* OnlineSubsystem)
	{
		REQUIRE(OnlineSubsystem != nullptr);
		IOnlineTitleFilePtr TitleFile = OnlineSubsystem->GetTitleFileInterface();
		REQUIRE(TitleFile.IsValid());
		return *TitleFile;
	}

	void RequireScopedInstance(const FTitleFileNullTestFolder& Folder, const FTitleFileNullScopedInstance& Instance)
	{
		REQUIRE(Instance.WasCommandLineSet());
		REQUIRE(Instance.WasCommandLineRestored());
		REQUIRE(Instance.Get() != nullptr);
		REQUIRE(FString(FCommandLine::Get()) == Instance.GetSavedCommandLine());
		REQUIRE(!FString(FCommandLine::Get()).Contains(Folder.GetFolder()));
	}

	void RunOnInstance(const FTitleFileNullScopedInstance& Instance, FTestDriver& Driver, FTestPipeline&& Pipeline)
	{
		REQUIRE(Driver.AddPipeline(MoveTemp(Pipeline), FPipelineTestContext(TEXT("NULL"), Instance.GetInstanceName())));
		Driver.RunToCompletion();
	}

	/**
	 * Waits until the counted OnReadFileComplete has fired at least MinComplete times in total, then keeps ticking for
	 * ReadFileEventsSettleSeconds so a further call would be counted. Fails after TitleFileNullStepDeadlineSeconds if the
	 * count is not reached. The caller checks the counts.
	 */
	struct FWaitForReadFileCompleteStep : public FTestPipeline::FStep
	{
		FWaitForReadFileCompleteStep(TSharedRef<FEventCounts> InCounts, int32 InMinComplete)
			: Counts(MoveTemp(InCounts))
			, MinComplete(InMinComplete)
		{
		}

		virtual EContinuance Tick(IOnlineSubsystem* OnlineSubsystem) override
		{
			const double Now = FPlatformTime::Seconds();
			if (StartTime == 0.0)
			{
				StartTime = Now;
			}
			if (Counts->NumComplete < MinComplete)
			{
				if (Now - StartTime >= TitleFileNullStepDeadlineSeconds)
				{
					FAIL_CHECK("OnReadFileComplete fired " << Counts->NumComplete << " time(s), expected at least " << MinComplete);
					return EContinuance::Done;
				}
				return EContinuance::ContinueStepping;
			}
			if (ReachedTime == 0.0)
			{
				ReachedTime = Now;
			}
			return Now - ReachedTime < ReadFileEventsSettleSeconds ? EContinuance::ContinueStepping : EContinuance::Done;
		}

	private:
		TSharedRef<FEventCounts> Counts;
		int32 MinComplete = 1;
		double StartTime = 0.0;
		double ReachedTime = 0.0;
	};
}

TITLEFILE_EVENTS_TEST_CASE("Verify Null TitleFile ReadFile called twice before any tick returns true both times and completes once", TITLEFILE_EVENTS_NULL_TAG)
{
	if (GetSubsystem() != TEXT("NULL")) { SKIP("Null-only case: reads the per-case folder through FOnlineTitleFileNull."); }

	FTitleFileNullTestFolder Folder;
	REQUIRE(Folder.IsValid());
	FTitleFileNullScopedInstance Instance(Folder.GetFolder());
	TitleFileNullReadFileEventsTests::RequireScopedInstance(Folder, Instance);

	const FTitleFileNullTestFile& FileA = Folder.GetFile(TEXT("TitleFileNullTests_A.ini"));
	REQUIRE(FileA.Contents.Num() > 0);

	TitleFileNullReadFileEventsTests::FEventBindings Bindings;
	FString DLName;

	{
		FTestDriver LocalDriver;
		FTestPipeline LocalPipeline = LocalDriver.MakePipeline()
			.EmplaceStep<FTitleFileNullEnumerateFilesStep>(Folder)
			.EmplaceLambda([&Bindings, &DLName, &FileA](IOnlineSubsystem* OnlineSubsystem)
				{
					IOnlineTitleFile& TitleFile = TitleFileNullReadFileEventsTests::GetTitleFile(OnlineSubsystem);
					DLName = TitleFileNullFindDLName(TitleFile, FileA.FileName);
					REQUIRE(!DLName.IsEmpty());
					Bindings.Bind(OnlineSubsystem->GetTitleFileInterface());

					CHECK(TitleFile.ReadFile(DLName));
					// Pins current FOnlineTitleFileNull::ReadFile behaviour: a call while the read of that file is in progress returns true and starts no second read (OnlineTitleFileNull.cpp:256-259).
					CHECK(TitleFile.ReadFile(DLName));
				})
			.EmplaceStep<TitleFileNullReadFileEventsTests::FWaitForReadFileCompleteStep>(Bindings.Counts, 1)
			.EmplaceLambda([&Bindings, &DLName, &FileA](IOnlineSubsystem* OnlineSubsystem)
				{
					const TitleFileNullReadFileEventsTests::FEventCounts& Counts = *Bindings.Counts;
					CHECK(Counts.NumComplete == 1);
					CHECK(Counts.NumCompleteSuccess == 1);
					REQUIRE(Counts.CompleteNames.Num() == 1);
					CHECK(Counts.CompleteNames[0] == DLName);
					// See FEventCounts.
					CHECK(Counts.NumProgress == 0);
					CHECK(Counts.NumAnalytics == 0);

					IOnlineTitleFile& TitleFile = TitleFileNullReadFileEventsTests::GetTitleFile(OnlineSubsystem);
					TArray<uint8> Contents;
					CHECK(TitleFile.GetFileContents(DLName, Contents));
					CHECK(Contents == FileA.Contents);

					// The completed read set the file back to Done, so a third call starts a fresh read.
					CHECK(TitleFile.ReadFile(DLName));
				})
			.EmplaceStep<TitleFileNullReadFileEventsTests::FWaitForReadFileCompleteStep>(Bindings.Counts, 2)
			.EmplaceLambda([&Bindings, &DLName, &FileA](IOnlineSubsystem* OnlineSubsystem)
				{
					Bindings.Unbind();
					const TitleFileNullReadFileEventsTests::FEventCounts& Counts = *Bindings.Counts;
					// Exactly one more complete: the third call's read, and no stray read left from the first two calls.
					CHECK(Counts.NumComplete == 2);
					CHECK(Counts.NumCompleteSuccess == 2);
					CHECK(Counts.CompleteNames == TArray<FString>({ DLName, DLName }));
					// See FEventCounts.
					CHECK(Counts.NumProgress == 0);
					CHECK(Counts.NumAnalytics == 0);

					TArray<uint8> Contents;
					CHECK(TitleFileNullReadFileEventsTests::GetTitleFile(OnlineSubsystem).GetFileContents(DLName, Contents));
					CHECK(Contents == FileA.Contents);
				});
		TitleFileNullReadFileEventsTests::RunOnInstance(Instance, LocalDriver, MoveTemp(LocalPipeline));
	}
}

TITLEFILE_EVENTS_TEST_CASE("Verify Null TitleFile ReadFile of two files fires each complete delegate once and no progress or analytics event", TITLEFILE_EVENTS_NULL_TAG)
{
	if (GetSubsystem() != TEXT("NULL")) { SKIP("Null-only case: reads the per-case folder through FOnlineTitleFileNull."); }

	FTitleFileNullTestFolder Folder;
	REQUIRE(Folder.IsValid());
	FTitleFileNullScopedInstance Instance(Folder.GetFolder());
	TitleFileNullReadFileEventsTests::RequireScopedInstance(Folder, Instance);

	const FTitleFileNullTestFile& FileA = Folder.GetFile(TEXT("TitleFileNullTests_A.ini"));
	const FTitleFileNullTestFile& FileB = Folder.GetFile(TEXT("TitleFileNullTests_B.txt"));
	REQUIRE(FileA.Contents.Num() > 0);
	REQUIRE(FileB.Contents.Num() > 0);

	TitleFileNullReadFileEventsTests::FEventBindings Bindings;
	FString DLNameA;
	FString DLNameB;

	{
		FTestDriver LocalDriver;
		FTestPipeline LocalPipeline = LocalDriver.MakePipeline()
			.EmplaceStep<FTitleFileNullEnumerateFilesStep>(Folder)
			.EmplaceLambda([&Bindings, &DLNameA, &DLNameB, &FileA, &FileB](IOnlineSubsystem* OnlineSubsystem)
				{
					IOnlineTitleFile& TitleFile = TitleFileNullReadFileEventsTests::GetTitleFile(OnlineSubsystem);
					DLNameA = TitleFileNullFindDLName(TitleFile, FileA.FileName);
					DLNameB = TitleFileNullFindDLName(TitleFile, FileB.FileName);
					REQUIRE(!DLNameA.IsEmpty());
					REQUIRE(!DLNameB.IsEmpty());
					Bindings.Bind(OnlineSubsystem->GetTitleFileInterface());

					// Both reads start before any tick, so FOnlineTitleFileNull::Tick finishes and removes two tasks (OnlineTitleFileNull.cpp:284-303).
					CHECK(TitleFile.ReadFile(DLNameA));
					CHECK(TitleFile.ReadFile(DLNameB));
				})
			.EmplaceStep<TitleFileNullReadFileEventsTests::FWaitForReadFileCompleteStep>(Bindings.Counts, 2)
			.EmplaceLambda([&Bindings, &DLNameA, &DLNameB, &FileA, &FileB](IOnlineSubsystem* OnlineSubsystem)
				{
					Bindings.Unbind();
					IOnlineTitleFile& TitleFile = TitleFileNullReadFileEventsTests::GetTitleFile(OnlineSubsystem);

					// Positive control: the counters bound on this instance saw both completes, once each, in either order.
					const TitleFileNullReadFileEventsTests::FEventCounts& Counts = *Bindings.Counts;
					CHECK(Counts.NumComplete == 2);
					CHECK(Counts.NumCompleteSuccess == 2);
					REQUIRE(Counts.CompleteNames.Num() == 2);
					TArray<FString> SortedCompleteNames = Counts.CompleteNames;
					SortedCompleteNames.Sort();
					TArray<FString> SortedDLNames = { DLNameA, DLNameB };
					SortedDLNames.Sort();
					CHECK(SortedCompleteNames == SortedDLNames);
					// See FEventCounts.
					CHECK(Counts.NumProgress == 0);
					CHECK(Counts.NumAnalytics == 0);

					TArray<uint8> Contents;
					CHECK(TitleFile.GetFileContents(DLNameA, Contents));
					CHECK(Contents == FileA.Contents);
					CHECK(TitleFile.GetFileContents(DLNameB, Contents));
					CHECK(Contents == FileB.Contents);
				});
		TitleFileNullReadFileEventsTests::RunOnInstance(Instance, LocalDriver, MoveTemp(LocalPipeline));
	}
}

#endif // PLATFORM_DESKTOP
