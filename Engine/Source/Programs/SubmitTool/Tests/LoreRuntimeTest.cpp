// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Covers the runtime and platform side of the Lore provider: loading and initialising the Lore SDK
// only for Lore, the provider rules for builds without Lore, the kill switch and Perforce settings,
// the headless submit and change request phases, cancellation and bounded waits, the branch name
// refresh, the change request limits, the result file cap and weak completions.

#if WITH_LOW_LEVEL_TESTS

#include "TestHarness.h"
#include "TestCommon/Expectations.h"

#include "LoreFakes.h"
#include "CommandLine/CmdLineParameters.h"
#include "CommandLine/SubmitToolProviderSelector.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/Event.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Logging/SubmitToolLog.h"
#include "Logic/Services/SubmitToolServiceProvider.h"
#include "Lore/CrowdReviewService.h"
#include "Lore/HeadlessSubmitOutcome.h"
#include "Lore/LoreChangelistService.h"
#include "Lore/LoreRuntime.h"
#include "Lore/SubmitToolLore.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Tasks/Task.h"

namespace LoreRuntimeTestHelpers
{
	struct FRuntimeScratchDir
	{
		FRuntimeScratchDir()
			: Path(FPaths::Combine(FPlatformProcess::UserTempDir(), TEXT("SubmitToolLoreRuntimeTest"), FGuid::NewGuid().ToString()))
		{
			FPaths::NormalizeDirectoryName(Path);
			IFileManager::Get().MakeDirectory(*Path, true);
		}
		~FRuntimeScratchDir()
		{
			IFileManager::Get().DeleteDirectory(*Path, false, true);
		}
		FString AddFile(const FString& InRelativePath, const FString& InContent = TEXT("x")) const
		{
			const FString FilePath = FPaths::Combine(Path, InRelativePath);
			FFileHelper::SaveStringToFile(InContent, *FilePath);
			return FilePath;
		}
		FString Path;
	};

	// Sets the environment the provider selector reads for the scope and restores it afterwards.
	struct FProviderEnvironment
	{
		FProviderEnvironment()
		{
			for (const TCHAR* Name : Names)
			{
				Saved.Add(FPlatformMisc::GetEnvironmentVariable(Name));
				FPlatformMisc::SetEnvironmentVar(Name, TEXT(""));
			}
		}
		~FProviderEnvironment()
		{
			for (int32 Index = 0; Index < Saved.Num(); ++Index)
			{
				FPlatformMisc::SetEnvironmentVar(Names[Index], *Saved[Index]);
			}
		}
		void Set(const TCHAR* InName, const TCHAR* InValue) const
		{
			FPlatformMisc::SetEnvironmentVar(InName, InValue);
		}
		static constexpr const TCHAR* Names[] = { TEXT("P4PORT"), TEXT("P4CLIENT"), TEXT("P4CONFIG"), TEXT("SUBMITTOOL_DISABLE_LORE") };
		TArray<FString> Saved;
	};

	FSubmitToolProviderSelection SelectFor(const FString& InRootDir, const TCHAR* InExtraArgs = TEXT(""))
	{
		FCommandLine::Set(*FString::Printf(TEXT("-root-dir=\"%s\" %s"), *InRootDir, InExtraArgs));
		return FSubmitToolProviderSelector::Select(FCmdLineParameters::Get(), InRootDir);
	}

	FString MakeLoreRoot(const FRuntimeScratchDir& InDir)
	{
		InDir.AddFile(TEXT(".lore/config.toml"), TEXT("# test marker\n"));
		return InDir.Path;
	}

	// A review service whose creation answers only when the test says so.
	class FDeferredReviewService final : public IReviewService
	{
	public:
		virtual void FetchReview(const OnGetReviewComplete& OnComplete) override {}
		virtual void CreateReview(const TArray<FString>& InReviewers, const OnCreateReviewComplete& OnComplete) override
		{
			++CreateCalls;
			Pending = OnComplete;
		}
		virtual void UpdateReviewDescription(const TDelegate<void(bool)>& OnComplete, const FString& InDescription) override {}
		virtual const TUniquePtr<FSwarmReview>& GetReview() const override { return Review; }
		virtual bool IsReviewStateKnown() const override { return true; }
		virtual bool IsReviewFetchInFlight() const override { return false; }
		virtual bool GetCurrentReviewUrl(FString& OutUrl) const override { return false; }
		virtual FString BuildReviewURL(const FString& InReviewId) const override { return InReviewId; }
		virtual void CancelOperations() override {}
		virtual bool IsRequestRunning() const override { return Pending.IsBound(); }
		virtual const TArray<FString> GetUsersInSwarmTag() const override { return TArray<FString>(); }
		virtual FReviewOutcome GetLastOutcome() const override { return FReviewOutcome(); }

		void Complete(bool bInSuccess)
		{
			const OnCreateReviewComplete Callback = Pending;
			Pending.Unbind();
			Callback.ExecuteIfBound(bInSuccess, FString());
		}

		OnCreateReviewComplete Pending;
		TUniquePtr<FSwarmReview> Review;
		int32 CreateCalls = 0;
	};

	// A changelist service on a root without a Lore marker: it never calls LoreCore.
	struct FChangelistFixture
	{
		explicit FChangelistFixture(const FString& InRootDir)
		{
			FCommandLine::Set(TEXT(""));
			Provider = MakeShared<FSubmitToolServiceProvider>();
			Review = MakeShared<FDeferredReviewService>();
			Provider->RegisterService<IReviewService>(Review.ToSharedRef());
			Changelist = MakeShared<FLoreChangelistService>(Parameters, InRootDir, Provider, ReadyCallback, RefreshCallback);
		}

		FSubmitToolParameters Parameters;
		FOnChangeListReadyDelegate ReadyCallback;
		FOnChangelistRefreshDelegate RefreshCallback;
		TSharedPtr<FSubmitToolServiceProvider> Provider;
		TSharedPtr<FDeferredReviewService> Review;
		TSharedPtr<FLoreChangelistService> Changelist;
	};

	FLoreParameters MakeReviewParameters()
	{
		FLoreParameters Parameters;
		Parameters.ReviewBaseBranch = TEXT("dev/review-base");
		Parameters.WebApiUrl = TEXT("https://web-api.example.com/rpc/");
		Parameters.RepositoryId = FString::ChrN(32, TEXT('0'));
		return Parameters;
	}

	// A change request service on a deferred fake transport that knows both branches.
	struct FDeferredReviewHarness
	{
		explicit FDeferredReviewHarness(const FLoreParameters& InParameters)
			: Transport(MakeShared<LoreTestFakes::FFakeLoreWebApiTransport>())
			, Access(LoreTestFakes::FFakeLoreWebApiAccess::Make(FString::ChrN(32, TEXT('1')), { { TEXT("dev/review-base"), FString::ChrN(32, TEXT('d')) }, { TEXT("user/feature"), FString::ChrN(32, TEXT('c')) } }))
		{
			Transport->bDefer = true;
			Service = MakeUnique<FCrowdReviewService>(InParameters, nullptr, Transport, LoreTestFakes::FFakeLoreWebApiAccess::MakeResolver(Access));
		}

		TSharedRef<LoreTestFakes::FFakeLoreWebApiTransport> Transport;
		TSharedRef<LoreTestFakes::FFakeLoreWebApiAccess> Access;
		TUniquePtr<FCrowdReviewService> Service;
	};
}

GROUP_AFTER_ALL("LoreRuntime")
{
	FCommandLine::Set(TEXT(""));
	FSubmitToolProviderSelector::SetLoreSupportedInBuild(true);
}

GROUP_TEST_CASE("LoreRuntime", "SubmitTool::Lore::Runtime::The SDK loads for Lore and a version mismatch is an error", "[SubmitTool][Lore]")
{
	CHECK_EQUALS(TEXT("matching build"), FLoreRuntime::EvaluateVersion(TEXT("0.12.1-nightly+abc"), TEXT("0.12.1-nightly")).IsEmpty(), true);
	CHECK_EQUALS(TEXT("exact version"), FLoreRuntime::EvaluateVersion(TEXT("0.12.1-nightly"), TEXT("0.12.1-nightly")).IsEmpty(), true);
	const FString Older = FLoreRuntime::EvaluateVersion(TEXT("0.11.0+abc"), TEXT("0.12.1-nightly"));
	CHECK_EQUALS(TEXT("older library refused"), Older.IsEmpty(), false);
	CHECK_EQUALS(TEXT("names both versions"), Older.Contains(TEXT("0.11.0+abc")) && Older.Contains(TEXT("0.12.1-nightly")), true);
	CHECK_EQUALS(TEXT("prefix of a longer version refused"), FLoreRuntime::EvaluateVersion(TEXT("0.12.10+abc"), TEXT("0.12.1")).IsEmpty(), false);
	CHECK_EQUALS(TEXT("no version refused"), FLoreRuntime::EvaluateVersion(TEXT(""), TEXT("0.12.1-nightly")).IsEmpty(), false);

	if (FLoreRuntime::IsCompiledIn())
	{
		FString Error;
		CHECK_EQUALS(*FString::Printf(TEXT("initialize: %s"), *Error), FLoreRuntime::Initialize(Error), true);
		CHECK_EQUALS(TEXT("no error"), Error.IsEmpty(), true);
		CHECK_EQUALS(TEXT("initialized"), FLoreRuntime::IsInitialized(), true);
		CHECK_EQUALS(TEXT("library named"), FLoreRuntime::GetLibraryName().IsEmpty(), false);
		FString Again;
		CHECK_EQUALS(TEXT("second call returns the first outcome"), FLoreRuntime::Initialize(Again), true);
	}
	else
	{
		FString Error;
		CHECK_EQUALS(TEXT("compiled out"), FLoreRuntime::Initialize(Error), false);
		CHECK_EQUALS(TEXT("says so"), Error.Contains(TEXT("no Lore support")), true);
	}
}

GROUP_TEST_CASE("LoreRuntime", "SubmitTool::Provider::A build without Lore support refuses Lore", "[SubmitTool][Lore]")
{
	using namespace LoreRuntimeTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	const FProviderEnvironment Environment;

	FSubmitToolProviderInputs Marker;
	Marker.bRootHasLoreMarker = true;
	Marker.RootDir = TEXT("/ws");
	Marker.bLoreSupported = false;
	FSubmitToolProviderSelection Selection = FSubmitToolProviderSelector::Select(Marker);
	CHECK_EQUALS(TEXT("marker: not Lore"), Selection.IsLore(), false);
	CHECK_EQUALS(TEXT("marker: session error"), Selection.SessionError.Contains(TEXT("no Lore support")), true);

	FSubmitToolProviderInputs Explicit = Marker;
	Explicit.bHasProvider = true;
	Explicit.ProviderValue = TEXT("lore");
	Selection = FSubmitToolProviderSelector::Select(Explicit);
	CHECK_EQUALS(TEXT("explicit: not Lore"), Selection.IsLore(), false);
	CHECK_EQUALS(TEXT("explicit: session error"), Selection.SessionError.Contains(TEXT("no Lore support")), true);

	FSubmitToolProviderInputs Perforce;
	Perforce.bLoreSupported = false;
	Perforce.bHasPerforceConnectionArgs = true;
	Selection = FSubmitToolProviderSelector::Select(Perforce);
	CHECK_EQUALS(TEXT("Perforce unaffected"), Selection.SessionError.IsEmpty() && !Selection.IsLore(), true);

	// The program sets the build flag; the command line path reads it.
	FRuntimeScratchDir Dir;
	const FString Root = MakeLoreRoot(Dir);
	FSubmitToolProviderSelector::SetLoreSupportedInBuild(false);
	Selection = SelectFor(Root);
	FSubmitToolProviderSelector::SetLoreSupportedInBuild(true);
	CHECK_EQUALS(TEXT("command line: not Lore"), Selection.IsLore(), false);
	CHECK_EQUALS(TEXT("command line: session error"), Selection.SessionError.Contains(TEXT("no Lore support")), true);
	CHECK_EQUALS(TEXT("command line: Lore again with support"), SelectFor(Root).IsLore(), true);
}

GROUP_TEST_CASE("LoreRuntime", "SubmitTool::Provider::SUBMITTOOL_DISABLE_LORE forces Perforce", "[SubmitTool][Lore]")
{
	using namespace LoreRuntimeTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	const FProviderEnvironment Environment;

	FSubmitToolProviderInputs Inputs;
	Inputs.bRootHasLoreMarker = true;
	Inputs.bLoreDisabled = true;
	FSubmitToolProviderSelection Selection = FSubmitToolProviderSelector::Select(Inputs);
	CHECK_EQUALS(TEXT("marker: Perforce"), Selection.IsLore(), false);
	CHECK_EQUALS_SENSITIVE(TEXT("marker: reason"), FString(FSubmitToolProviderSelector::GetReasonName(Selection.Reason)), FString(TEXT("disabled")));

	Inputs.bHasProvider = true;
	Inputs.ProviderValue = TEXT("lore");
	Selection = FSubmitToolProviderSelector::Select(Inputs);
	CHECK_EQUALS(TEXT("over -provider lore"), !Selection.IsLore() && Selection.Reason == ESubmitToolProviderReason::Disabled, true);
	CHECK_EQUALS(TEXT("no session error"), Selection.SessionError.IsEmpty(), true);

	Inputs.ProviderValue = TEXT("git");
	CHECK_EQUALS(TEXT("invalid value still a parameter error"), FSubmitToolProviderSelector::Select(Inputs).ParameterError.IsEmpty(), false);

	FRuntimeScratchDir Dir;
	const FString Root = MakeLoreRoot(Dir);
	CHECK_EQUALS(TEXT("env unset: Lore"), SelectFor(Root).IsLore(), true);
	Environment.Set(FSubmitToolProviderSelector::DisableLoreEnvVar, TEXT("1"));
	Selection = SelectFor(Root, TEXT("-provider=lore"));
	CHECK_EQUALS(TEXT("env 1: Perforce"), !Selection.IsLore() && Selection.Reason == ESubmitToolProviderReason::Disabled, true);
	Environment.Set(FSubmitToolProviderSelector::DisableLoreEnvVar, TEXT("0"));
	CHECK_EQUALS(TEXT("env 0: Lore"), SelectFor(Root).IsLore(), true);
}

GROUP_TEST_CASE("LoreRuntime", "SubmitTool::Provider::A Perforce config file wins over a Lore marker, the environment does not", "[SubmitTool][Lore]")
{
	using namespace LoreRuntimeTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	const FProviderEnvironment Environment;
	FRuntimeScratchDir Dir;
	const FString Root = MakeLoreRoot(Dir);

	FSubmitToolProviderSelection Selection = SelectFor(Root);
	CHECK_EQUALS(TEXT("marker alone: Lore"), Selection.IsLore(), true);
	CHECK_EQUALS_SENSITIVE(TEXT("marker alone: reason"), FString(FSubmitToolProviderSelector::GetReasonName(Selection.Reason)), FString(TEXT("lore-marker")));
	CHECK_EQUALS_SENSITIVE(TEXT("title text"), FSubmitToolProviderSelector::Describe(Selection), FString(TEXT("Lore")));

	// Machine-wide P4PORT/P4CLIENT are common on Lore users' machines too, so they must not hide the marker.
	Environment.Set(TEXT("P4PORT"), TEXT("ssl:perforce.example.com:1666"));
	Environment.Set(TEXT("P4CLIENT"), TEXT("example-client"));
	Selection = SelectFor(Root);
	CHECK_EQUALS(TEXT("marker + P4PORT/P4CLIENT: Lore"), Selection.IsLore(), true);
	CHECK_EQUALS_SENSITIVE(TEXT("marker + P4PORT/P4CLIENT: reason"), FString(FSubmitToolProviderSelector::GetReasonName(Selection.Reason)), FString(TEXT("lore-marker")));
	CHECK_EQUALS(TEXT("explicit perforce still wins"), SelectFor(Root, TEXT("-provider=perforce")).IsLore(), false);
	Environment.Set(TEXT("P4PORT"), TEXT(""));
	Environment.Set(TEXT("P4CLIENT"), TEXT(""));

	Dir.AddFile(TEXT(".p4config"), TEXT("P4CLIENT=example-client\n"));
	Selection = SelectFor(Root);
	CHECK_EQUALS(TEXT("marker + .p4config: Perforce"), Selection.IsLore(), false);
	CHECK_EQUALS_SENSITIVE(TEXT("marker + .p4config: reason"), FString(FSubmitToolProviderSelector::GetReasonName(Selection.Reason)), FString(TEXT("p4-config")));

	// P4CONFIG names the file; .p4config is then not the config file.
	Environment.Set(TEXT("P4CONFIG"), TEXT("p4.ini"));
	CHECK_EQUALS(TEXT("other P4CONFIG name: Lore"), SelectFor(Root).IsLore(), true);
	Dir.AddFile(TEXT("p4.ini"), TEXT("P4PORT=x\n"));
	CHECK_EQUALS_SENSITIVE(TEXT("named P4CONFIG file"), FString(FSubmitToolProviderSelector::GetReasonName(SelectFor(Root).Reason)), FString(TEXT("p4-config")));
	CHECK_EQUALS(TEXT("-cl still p4-args"), SelectFor(Root, TEXT("-cl=1")).Reason == ESubmitToolProviderReason::P4Args, true);
}

GROUP_TEST_CASE("LoreRuntime", "SubmitTool::Provider::The reason survives the Perforce settings filled in from the environment", "[SubmitTool][Lore]")
{
	using namespace LoreRuntimeTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	const FProviderEnvironment Environment;
	FRuntimeScratchDir Dir;
	const FString Root = MakeLoreRoot(Dir);
	Dir.AddFile(TEXT("p4config.txt"), TEXT("P4CLIENT=example-client\n"));
	CHECK_EQUALS(TEXT("p4config.txt counts"), SelectFor(Root).Reason == ESubmitToolProviderReason::P4Config, true);
	IFileManager::Get().Delete(*FPaths::Combine(Root, TEXT("p4config.txt")));

	Environment.Set(TEXT("P4PORT"), TEXT("x:1666"));
	FCommandLine::Set(*FString::Printf(TEXT("-root-dir=\"%s\""), *Root));
	FCmdLineParameters::Get().InitializeParameters();
	CHECK_EQUALS(TEXT("Lore: no -server filled in from P4PORT"), FCmdLineParameters::Get().Contains(FSubmitToolCmdLine::P4Server), false);
	CHECK_EQUALS(TEXT("Lore: lore-marker"), FCmdLineParameters::Get().GetProviderSelection().Reason == ESubmitToolProviderReason::LoreMarker, true);

	// On a plain root the filled-in -server must not turn the 'default' pick into 'p4-args' afterwards.
	FRuntimeScratchDir PlainDir;
	FCommandLine::Set(*FString::Printf(TEXT("-root-dir=\"%s\""), *PlainDir.Path));
	FCmdLineParameters::Get().InitializeParameters();
	CHECK_EQUALS(TEXT("-server filled in from P4PORT"), FCmdLineParameters::Get().Contains(FSubmitToolCmdLine::P4Server), true);
	// The engine's PreInit sets the same command line again.
	FCommandLine::Set(*FString(FCommandLine::Get()));
	CHECK_EQUALS_SENSITIVE(TEXT("still default"), FString(FSubmitToolProviderSelector::GetReasonName(FCmdLineParameters::Get().GetProviderSelection().Reason)), FString(TEXT("default")));
	FCommandLine::Set(TEXT(""));
}

GROUP_TEST_CASE("LoreRuntime", "SubmitTool::Headless::A pushed revision is submitted whatever the review phase does", "[SubmitTool][Lore]")
{
	// The submit callback was not seen within the wait, but the push succeeded.
	FHeadlessSubmitObservation Observation;
	Observation.bEnteredSubmitting = true;
	Observation.bLorePushed = true;
	FHeadlessSubmitOutcome Outcome = FHeadlessSubmitOutcomeMapper::Map(Observation);
	CHECK_EQUALS_SENSITIVE(TEXT("pushed: submitted"), FString(Outcome.Verdict), FString(TEXT("SUBMITTED")));
	CHECK_EQUALS(TEXT("pushed: exit 0"), static_cast<int32>(Outcome.ExitCode), 0);

	// The change request phase ran out of time and was stopped.
	Observation.bReviewAttempted = true;
	Observation.bReviewSucceeded = false;
	Outcome = FHeadlessSubmitOutcomeMapper::Map(Observation);
	CHECK_EQUALS_SENSITIVE(TEXT("review stopped"), FString(Outcome.Verdict), FString(TEXT("SUBMITTED_REVIEW_FAILED")));
	CHECK_EQUALS(TEXT("review stopped: exit 8"), static_cast<int32>(Outcome.ExitCode), 8);

	// Nothing pushed and the write still running: a timeout.
	Observation = FHeadlessSubmitObservation();
	Observation.bEnteredSubmitting = true;
	Observation.bLoreSubmitInFlight = true;
	CHECK_EQUALS_SENSITIVE(TEXT("in flight"), FString(FHeadlessSubmitOutcomeMapper::Map(Observation).Verdict), FString(TEXT("SUBMIT_TIMEOUT")));

	// Access, list, create and a second list; the edit only when a reused change request is updated (off
	// by default); a lookup and an assignment per reviewer, up to MaxReviewers.
	CHECK_EQUALS(TEXT("requests without reviewers"), FCrowdReviewService::GetMaxRequestsPerCreate(false, 0), 4);
	CHECK_EQUALS(TEXT("requests with the edit"), FCrowdReviewService::GetMaxRequestsPerCreate(true, 0), 5);
	CHECK_EQUALS(TEXT("requests with reviewers"), FCrowdReviewService::GetMaxRequestsPerCreate(false, 3), 10);
	CHECK_EQUALS(TEXT("reviewers capped"), FCrowdReviewService::GetMaxRequestsPerCreate(false, 500), 4 + 2 * FCrowdReviewService::MaxReviewers);
	CHECK_EQUALS(TEXT("phase deadline"), FHeadlessSubmitOutcomeMapper::GetReviewPhaseDeadlineSeconds(30.0, FCrowdReviewService::GetMaxRequestsPerCreate(false, 0)), 130.0);
	CHECK_EQUALS(TEXT("no request timeout"), FHeadlessSubmitOutcomeMapper::GetReviewPhaseDeadlineSeconds(0.0, 4), 490.0);
}

GROUP_TEST_CASE("LoreRuntime", "SubmitTool::Lore::Submit::With the split phase the submit completes at the push", "[SubmitTool][Lore]")
{
	using namespace LoreRuntimeTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	FLoreSubmitResult Pushed;
	Pushed.bCommitted = true;
	Pushed.bPushed = true;
	Pushed.Revision = TEXT("0123456789abcdef");

	{
		const FString NoRoot;
		FChangelistFixture Fixture(NoRoot);
		Fixture.Changelist->SetCompleteSubmitAtPush(true);
		Fixture.Changelist->OnCommitAndPushFinished(FLoreSubmitResult(Pushed), true);
		CHECK_EQUALS(TEXT("review requested"), Fixture.Review->CreateCalls, 1);
		CHECK_EQUALS(TEXT("submit complete while the review runs"), Fixture.Changelist->IsSubmitInFlight(), false);
		CHECK_EQUALS(TEXT("review phase in flight"), Fixture.Changelist->IsReviewPhaseInFlight(), true);
		Fixture.Review->Complete(false);
		CHECK_EQUALS(TEXT("review phase over"), Fixture.Changelist->IsReviewPhaseInFlight(), false);
		CHECK_EQUALS(TEXT("pushed revision kept"), Fixture.Changelist->GetLastSubmitResult().Revision, FString(TEXT("0123456789abcdef")));
	}
	{
		const FString NoRoot;
		FChangelistFixture Fixture(NoRoot);
		Fixture.Changelist->OnCommitAndPushFinished(FLoreSubmitResult(Pushed), true);
		CHECK_EQUALS(TEXT("GUI path: no separate phase"), Fixture.Changelist->IsReviewPhaseInFlight(), false);
		Fixture.Review->Complete(true);
	}
}

GROUP_TEST_CASE("LoreRuntime", "SubmitTool::Lore::CrowdReview::Cancelling a creation completes it as cancelled", "[SubmitTool][Lore]")
{
	using namespace LoreRuntimeTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	const FLoreParameters Parameters = MakeReviewParameters();
	FDeferredReviewHarness Harness(Parameters);
	FCrowdReviewService& Service = *Harness.Service;

	int32 Completions = 0;
	bool bResult = true;
	FString Error;
	Service.CreateReviewFor(TEXT("user/feature"), TEXT("Title\n\nBody"), {}, OnCreateReviewComplete::CreateLambda([&](bool bInResult, const FString& InError)
	{
		++Completions;
		bResult = bInResult;
		Error = InError;
	}));
	CHECK_EQUALS(TEXT("running"), Service.IsRequestRunning(), true);
	CHECK_EQUALS(TEXT("list sent"), Harness.Transport->Calls.Num(), 1);
	// Like an answer that was already on its way when the cancel came.
	const TArray<TPair<FOnLoreWebApiResponse, FLoreWebApiResponse>> Late = Harness.Transport->Pending;
	Service.CancelOperations();
	CHECK_EQUALS(TEXT("completed"), Completions, 1);
	CHECK_EQUALS(TEXT("failed"), bResult, false);
	CHECK_EQUALS(TEXT("says cancelled"), Error.Contains(TEXT("cancelled")), true);
	CHECK_EQUALS(TEXT("outcome attempted"), Service.GetLastOutcome().bAttempted, true);
	CHECK_EQUALS(TEXT("outcome failed"), Service.GetLastOutcome().bSucceeded, false);
	CHECK_EQUALS(TEXT("not running"), Service.IsRequestRunning(), false);
	CHECK_EQUALS(TEXT("requests cancelled"), Harness.Transport->CancelCalls > 0 && Harness.Transport->Pending.IsEmpty(), true);

	REQUIRE(Late.Num() == 1);
	FLoreWebApiResponse Empty;
	Empty.bConnected = true;
	Empty.Status = 200;
	Empty.Body = TEXT("{}");
	Late[0].Key(Empty);
	CHECK_EQUALS(TEXT("late answer dropped"), Completions, 1);
	CHECK_EQUALS(TEXT("no create after the cancel"), Harness.Transport->Calls.Num(), 1);
}

GROUP_TEST_CASE("LoreRuntime", "SubmitTool::Lore::Shutdown::Waits for Lore work are bounded", "[SubmitTool][Lore]")
{
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	// Started before the wait: a task that has not started would be run inline by Wait instead.
	FEventRef Started;
	const UE::Tasks::FTask Slow = UE::Tasks::Launch(UE_SOURCE_LOCATION, [&Started] { Started->Trigger(); FPlatformProcess::Sleep(3.0f); });
	Started->Wait();
	const double Start = FPlatformTime::Seconds();
	const bool bFinished = FLoreChangelistService::WaitForTaskBounded(Slow, 0.2, TEXT("status"));
	const double Elapsed = FPlatformTime::Seconds() - Start;
	CHECK_EQUALS(TEXT("gave up"), bFinished, false);
	CHECK_EQUALS(*FString::Printf(TEXT("within the bound (%.2f s)"), Elapsed), Elapsed < 2.0, true);
	CHECK_EQUALS(TEXT("finished task"), FLoreChangelistService::WaitForTaskBounded(Slow, 10.0, TEXT("status")), true);
	CHECK_EQUALS(TEXT("no task"), FLoreChangelistService::WaitForTaskBounded(UE::Tasks::FTask(), 0.0, TEXT("status")), true);

	const FString Writing = FLoreChangelistService::GetCloseWaitText(true);
	CHECK_EQUALS(TEXT("close text names Lore"), Writing.Contains(TEXT("Lore commit and push")) && Writing.Contains(TEXT("cannot be cancelled")), true);
	CHECK_EQUALS(TEXT("close text for status"), FLoreChangelistService::GetCloseWaitText(false).Contains(TEXT("Lore status")), true);
}

GROUP_TEST_CASE("LoreRuntime", "SubmitTool::Lore::Branch::The branch name follows each status", "[SubmitTool][Lore]")
{
	using namespace LoreRuntimeTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	FRuntimeScratchDir Dir;
	FSubmitToolLore SourceControl(Dir.Path);
	SourceControl.InitializeParameters(FSubmitToolParameters());
	CHECK_EQUALS(TEXT("unknown before the first status"), SourceControl.GetCurrentStreamName(), FString());

	FChangelistFixture Fixture(Dir.Path);
	FLoreWorkingState First;
	First.bIsValid = true;
	First.BranchName = TEXT("user/first");
	Fixture.Changelist->ApplyWorkingState(MoveTemp(First));
	CHECK_EQUALS(TEXT("first status"), SourceControl.GetCurrentStreamName(), FString(TEXT("user/first")));

	FLoreWorkingState Switched;
	Switched.bIsValid = true;
	Switched.BranchName = TEXT("user/switched");
	Fixture.Changelist->ApplyWorkingState(MoveTemp(Switched));
	CHECK_EQUALS(TEXT("after a branch switch"), SourceControl.GetCurrentStreamName(), FString(TEXT("user/switched")));

	FRuntimeScratchDir Other;
	CHECK_EQUALS(TEXT("other roots unaffected"), FSubmitToolLore(Other.Path).GetCurrentStreamName(), FString());
	CHECK_EQUALS(TEXT("no refresh running"), Fixture.Changelist->IsStatusInFlight(), false);
}

GROUP_TEST_CASE("LoreRuntime", "SubmitTool::Lore::Draft::The commit message comes back only on the revision it was written on", "[SubmitTool][Lore]")
{
	using namespace LoreRuntimeTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	FRuntimeScratchDir Dir;
	const FString DraftPath = FLoreChangelistService::GetDraftDescriptionPath(Dir.Path);
	const FString RevisionPath = FLoreChangelistService::GetDraftRevisionPath(Dir.Path);
	const auto MakeState = [](const TCHAR* InRevision)
	{
		FLoreWorkingState State;
		State.bIsValid = true;
		State.BranchName = TEXT("user/draft");
		State.BaseRevision = InRevision;
		return State;
	};
	const FString Message = TEXT("Draft title\n\nDraft body.");
	{
		FChangelistFixture Fixture(Dir.Path);
		CHECK_EQUALS(TEXT("no status yet"), Fixture.Changelist->RestoreDraftDescription().IsEmpty(), true);
		Fixture.Changelist->ApplyWorkingState(MakeState(TEXT("aaaa")));
		CHECK_EQUALS(TEXT("no draft yet"), Fixture.Changelist->RestoreDraftDescription().IsEmpty(), true);
		Fixture.Changelist->SetCLDescription(Message);
		Fixture.Changelist->UpdateP4CLDescription();
	}
	FString SavedRevision;
	FFileHelper::LoadFileToString(SavedRevision, *RevisionPath);
	CHECK_EQUALS_SENSITIVE(TEXT("revision saved with the draft"), SavedRevision, FString(TEXT("aaaa")));
	{
		FChangelistFixture Fixture(Dir.Path);
		// Before a status the draft stays off, so closing does not delete the file.
		CHECK_EQUALS(TEXT("not before a status"), Fixture.Changelist->RestoreDraftDescription().IsEmpty(), true);
	}
	{
		FChangelistFixture Fixture(Dir.Path);
		Fixture.Changelist->ApplyWorkingState(MakeState(TEXT("AAAA")));
		CHECK_EQUALS_SENSITIVE(TEXT("same revision"), Fixture.Changelist->RestoreDraftDescription(), Message);
		Fixture.Changelist->SetCLDescription(Message);
	}
	{
		FChangelistFixture Fixture(Dir.Path);
		Fixture.Changelist->ApplyWorkingState(MakeState(TEXT("bbbb")));
		CHECK_EQUALS(TEXT("another revision"), Fixture.Changelist->RestoreDraftDescription().IsEmpty(), true);
	}
	CHECK_EQUALS(TEXT("an empty description on another revision drops the draft"), IFileManager::Get().FileExists(*DraftPath) || IFileManager::Get().FileExists(*RevisionPath), false);

	// A draft saved before revisions were recorded is not restored.
	FFileHelper::SaveStringToFile(Message, *DraftPath);
	{
		FChangelistFixture Fixture(Dir.Path);
		Fixture.Changelist->ApplyWorkingState(MakeState(TEXT("aaaa")));
		CHECK_EQUALS(TEXT("no revision file"), Fixture.Changelist->RestoreDraftDescription().IsEmpty(), true);
	}
	IFileManager::Get().Delete(*DraftPath, false, false, true);
	IFileManager::Get().Delete(*RevisionPath, false, false, true);
}

GROUP_TEST_CASE("LoreRuntime", "SubmitTool::Lore::CrowdReview::Title and description are capped in UTF-8 bytes", "[SubmitTool][Lore]")
{
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	FString Title;
	FString Body;
	// Two-byte UTF-8 characters, so the cut must land on a character boundary.
	FCrowdReviewService::SplitDescription(FString::ChrN(800, TEXT('\u00e9')) + TEXT("\n\nBody"), Title, Body);
	const int32 TitleBytes = FTCHARToUTF8(*Title).Length();
	CHECK_EQUALS(*FString::Printf(TEXT("title bytes %d"), TitleBytes), TitleBytes <= FCrowdReviewService::MaxTitleBytes && TitleBytes > 990, true);
	CHECK_EQUALS(TEXT("title marked"), Title.EndsWith(FCrowdReviewService::TruncationEllipsis), true);
	CHECK_EQUALS(TEXT("short body kept"), Body, FString(TEXT("Body")));

	FCrowdReviewService::SplitDescription(TEXT("Title\n\n") + FString::ChrN(FCrowdReviewService::MaxDescriptionBytes / 2 + 100, TEXT('\u00e9')), Title, Body);
	const int32 BodyBytes = FTCHARToUTF8(*Body).Length();
	CHECK_EQUALS(*FString::Printf(TEXT("long body capped (%d bytes)"), BodyBytes), BodyBytes <= FCrowdReviewService::MaxDescriptionBytes && BodyBytes > FCrowdReviewService::MaxDescriptionBytes - 200, true);
	CHECK_EQUALS(TEXT("long body marked"), Body.EndsWith(FCrowdReviewService::TruncationMarker), true);

	const FString Exact = FString::ChrN(FCrowdReviewService::MaxDescriptionBytes, TEXT('b'));
	FCrowdReviewService::SplitDescription(TEXT("Title\n\n") + Exact, Title, Body);
	CHECK_EQUALS(TEXT("body at the limit kept"), Body, Exact);
}

GROUP_TEST_CASE("LoreRuntime", "SubmitTool::Lore::CrowdReview::No completion reaches a destroyed service", "[SubmitTool][Lore]")
{
	using namespace LoreRuntimeTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	const FLoreParameters Parameters = MakeReviewParameters();
	int32 Completions = 0;

	// An HTTP answer that outlived the service.
	FDeferredReviewHarness Harness(Parameters);
	Harness.Service->CreateReviewFor(TEXT("user/feature"), TEXT("Title\n\nBody"), {}, OnCreateReviewComplete::CreateLambda([&Completions](bool, const FString&) { ++Completions; }));
	CHECK_EQUALS(TEXT("list sent"), Harness.Transport->Calls.Num(), 1);
	const TArray<TPair<FOnLoreWebApiResponse, FLoreWebApiResponse>> Late = Harness.Transport->Pending;
	Harness.Service.Reset();
	REQUIRE(Late.Num() == 1);
	FLoreWebApiResponse Empty;
	Empty.bConnected = true;
	Empty.Status = 200;
	Empty.Body = TEXT("{}");
	Late[0].Key(Empty);
	CHECK_EQUALS(TEXT("no completion after destruction"), Completions, 0);
	CHECK_EQUALS(TEXT("no further request"), Harness.Transport->Calls.Num(), 1);

	// A token lookup that outlived the service.
	FDeferredReviewHarness Waiting(Parameters);
	Waiting.Access->bDefer = true;
	Waiting.Service->CreateReviewFor(TEXT("user/feature"), TEXT("Title\n\nBody"), {}, OnCreateReviewComplete::CreateLambda([&Completions](bool, const FString&) { ++Completions; }));
	Waiting.Service.Reset();
	CHECK_EQUALS(TEXT("late access answer"), Waiting.Access->CompleteNext(), true);
	CHECK_EQUALS(TEXT("no completion after the late access"), Completions, 0);
	CHECK_EQUALS(TEXT("no request after the late access"), Waiting.Transport->Calls.Num(), 0);
}

GROUP_TEST_CASE("LoreRuntime", "SubmitTool::Headless::result.files is capped", "[SubmitTool][Lore]")
{
	TArray<FSCFileRef> Files;
	for (int32 Index = 0; Index < 1005; ++Index)
	{
		Files.Add(MakeShared<FSCFile>(FString::Printf(TEXT("/ws/f%d.txt"), Index), FString::Printf(TEXT("//d/f%d.txt"), Index), ESCFileState::Edit, FString(), FString()));
	}
	TArray<TSharedPtr<FJsonValue>> Json;
	CHECK_EQUALS(TEXT("truncated"), FHeadlessSubmitOutcomeMapper::BuildResultFiles(Files, 1000, Json), true);
	CHECK_EQUALS(TEXT("1000 listed"), Json.Num(), 1000);
	Files.RemoveAt(3, Files.Num() - 3);
	CHECK_EQUALS(TEXT("small change not truncated"), FHeadlessSubmitOutcomeMapper::BuildResultFiles(Files, 1000, Json), false);
	CHECK_EQUALS(TEXT("all listed"), Json.Num(), 3);
	CHECK_EQUALS_SENSITIVE(TEXT("action value unchanged"), Json[0]->AsObject()->GetStringField(TEXT("action")), FString(TEXT("edit")));
}

#endif // WITH_LOW_LEVEL_TESTS
