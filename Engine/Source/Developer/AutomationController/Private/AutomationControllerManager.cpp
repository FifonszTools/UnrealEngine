// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AutomationControllerManager.h"
#include "IAutomationControllerModule.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Misc/AutomationEvent.h"
#include "Containers/Utf8String.h"
#include "CoreMinimal.h"
#include "HAL/FileManager.h"
#include "Misc/CommandLine.h"
#include "Misc/Paths.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/AutomationTest.h"
#include "Misc/App.h"
#include "IAutomationReport.h"
#include "AutomationWorkerMessages.h"
#include "IMessageContext.h"
#include "MessageEndpoint.h"
#include "MessageEndpointBuilder.h"
#include "Modules/ModuleManager.h"
#include "ImageComparer.h"
#include "AutomationControllerSettings.h"
#include "Interfaces/IScreenShotToolsModule.h"
#include "Serialization/JsonSerializer.h"
#include "JsonObjectConverter.h"
#include "Misc/EngineVersion.h"
#include "Misc/FileHelper.h"
#include "PlatformHttp.h"
#include "AutomationTelemetry.h"
#include "AssetRegistry/AssetRegistryModule.h"

#if WITH_EDITOR
#include "AssetEditorMessages.h"
#include "Logging/MessageLog.h"
#include "Tests/AutomationCommon.h"
#endif
#include "Async/ParallelFor.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AutomatedTestResults)

// these strings are parsed by Gauntlet (AutomationLogParser) so make sure changes are replicated there!
#define AutomationTestStarting		"Test Started. Name={%ls} Path={%ls}"
#define AutomationStateFormat		"Test Completed. Result={%ls} Name={%ls} Path={%ls}"

#define BeginEventsFormat			"BeginEvents: %ls"
#define EndEventsFormat				"EndEvents: %ls"

DEFINE_LOG_CATEGORY_STATIC(LogAutomationController, Log, All)

void FAutomationResultEmitter::EmitTestStarted(const FString& Name, const FString& Path)
{
	UE_LOGF(LogAutomationController, Display, AutomationTestStarting, *Name, *Path);
}

void FAutomationResultEmitter::EmitTestCompleted(const FString& State, const FString& Name, const FString& Path)
{
	UE_LOGF(LogAutomationController, Display, AutomationStateFormat, *State, *Name, *Path);
}

void FAutomationResultEmitter::EmitBeginEvents(const FString& Path)
{
	UE_LOGF(LogAutomationController, Log, BeginEventsFormat, *Path);
}

void FAutomationResultEmitter::EmitEndEvents(const FString& Path)
{
	UE_LOGF(LogAutomationController, Log, EndEventsFormat, *Path);
}

void FAutomationResultEmitter::EmitEntry(const FAutomationExecutionEntry& Entry)
{
	switch (Entry.Event.Type)
	{
	case EAutomationEventType::Error:
		UE_LOGF(LogAutomationController, Error, "%ls", *Entry.ToString());
		break;
	case EAutomationEventType::Warning:
		UE_LOGF(LogAutomationController, Warning, "%ls", *Entry.ToString());
		break;
	default:
		UE_LOGF(LogAutomationController, Log, "%ls", *Entry.ToString());
		break;
	}
}

#define LOCTEXT_NAMESPACE "AutomationTesting"

void FAutomatedTestPassResults::AddTestResult(const IAutomationReportPtr& TestReport)
{
	LLM_SCOPE_BYNAME(TEXT("AutomationTest/Report"));
	const FString& FullTestPath = TestReport->GetFullTestPath();
	if (!TestsMapIndex.Contains(FullTestPath))
	{
		FAutomatedTestResult TestResult;
		TestResult.Test = TestReport;
		TestResult.TestDisplayName = TestReport->GetDisplayName();
		TestResult.FullTestPath = FullTestPath;
		TestResult.Tags = TestReport->GetTagsArray();

		TestsMapIndex.Add(FullTestPath, Tests.Num());
		Tests.Add(TestResult);
		NotRun++;
	}
}

FAutomatedTestResult& FAutomatedTestPassResults::GetTestResult(const IAutomationReportPtr& TestReport)
{
	const FString& FullTestPath = TestReport->GetFullTestPath();
	check(TestsMapIndex.Contains(FullTestPath));
	return Tests[TestsMapIndex[FullTestPath]];
}

void FAutomatedTestPassResults::ReBuildTestsMapIndex()
{
	LLM_SCOPE_BYNAME(TEXT("AutomationTest/Report"));
	TestsMapIndex.Empty();
	uint32 Index = 0;
	for (const FAutomatedTestResult& TestResult : Tests)
	{
		TestsMapIndex.Add(TestResult.FullTestPath, Index++);
	}
}

bool FAutomatedTestPassResults::ReflectResultStateToReport(IAutomationReportPtr& TestReport)
{
	const FString& FullTestPath = TestReport->GetFullTestPath();
	if (TestsMapIndex.Contains(FullTestPath))
	{
		FAutomatedTestResult& TestResult = Tests[TestsMapIndex[FullTestPath]];
		if (TestResult.State == EAutomationState::InProcess)
		{
			// Marking incomplete test from previous pass as failure.
			TestResult.AddEvent(EAutomationEventType::Error, TEXT("Test did not run until completion. The test exited prematurely."));
			TestResult.State = EAutomationState::Fail;
			InProcess--;
			Failed++;
		}
		TestReport->SetState(TestResult.State);
		TestResult.Test = TestReport;
		return true;
	}
	return false;
}

void FAutomatedTestPassResults::UpdateTestResultStatus(const IAutomationReportPtr& TestReport, EAutomationState State, bool bHasWarning)
{
	FAutomatedTestResult& TestResult = GetTestResult(TestReport);
	if (TestResult.State == State)
		return;

	// Book keeping
	// from transient states
	switch (TestResult.State)
	{
	case EAutomationState::InProcess:
		InProcess--;
		break;
	case EAutomationState::NotRun:
		NotRun--;
		break;
	}
	// to new state
	switch (State)
	{
	case EAutomationState::Success:
		if (bHasWarning)
		{
			SucceededWithWarnings++;
		}
		else
		{
			Succeeded++;
		}
		break;
	case EAutomationState::Fail:
		Failed++;
		break;
	case EAutomationState::InProcess:
		TestResult.DateTime = FDateTime::UtcNow();
		InProcess++;
		break;
	case EAutomationState::NotRun:
		NotRun++;
		break;
	case EAutomationState::Skipped:
		// Those are not counted
		break;
	}
	// commit the change
	TestResult.State = State;
}

void FAutomatedTestPassResults::RecomputeSummary()
{
	Succeeded = 0;
	SucceededWithWarnings = 0;
	Failed = 0;
	NotRun = 0;
	InProcess = 0;
	TotalDuration = 0;
	for (const FAutomatedTestResult& Test : Tests)
	{
		switch (Test.State)
		{
		case EAutomationState::Success:
			(Test.GetWarningTotal() > 0 ? SucceededWithWarnings : Succeeded)++;
			break;
		case EAutomationState::Fail:
			Failed++;
			break;
		case EAutomationState::NotRun:
			NotRun++;
			break;
		case EAutomationState::InProcess:
			InProcess++;
			break;
		case EAutomationState::Skipped:
			// Those are not counted
			break;
		}
		TotalDuration += Test.Duration;
	}
}

FAutomationControllerManager::FAutomationControllerManager()
{

	UAutomationControllerSettings* Settings = UAutomationControllerSettings::StaticClass()->GetDefaultObject<UAutomationControllerSettings>();

	if (Settings->CheckTestIntervalSeconds > 0.0f)
	{
		CheckTestIntervalSeconds = Settings->CheckTestIntervalSeconds;
	}
	
	if (Settings->GameInstanceLostTimerSeconds > 0.0f)
	{
		GameInstanceLostTimerSeconds = Settings->GameInstanceLostTimerSeconds;
	}

	if (Settings->LostResultPongCount > 0)
	{
		LostResultPongCount = Settings->LostResultPongCount;
	}

	if (Settings->RetiredDeviceProbeIntervalSeconds > 0.0f)
	{
		RetiredDeviceProbeIntervalSeconds = Settings->RetiredDeviceProbeIntervalSeconds;
	}

	bKeepPIEOpen = Settings->bKeepPIEOpen;
	bSortTestsByFailure = Settings->bSortTestsByFailure;
	bPruneLogsOnSuccess = Settings->bPruneLogsOnSuccess;
	
	FString DeveloperPath;
	FParse::Value(FCommandLine::Get(), TEXT("ReportOutputPath="), ReportExportPath, false);
	FParse::Value(FCommandLine::Get(), TEXT("DisplayReportOutputPath="), ReportURLPath, false);
	FParse::Value(FCommandLine::Get(), TEXT("DeveloperReportOutputPath="), DeveloperPath, false);

	if (ReportExportPath.Len())
	{
		UE_LOGF(LogAutomationController, Warning, "Argument -ReportOutputPath= is now -ReportExportPath=. Please update your command line!");
	}

	if (ReportURLPath.Len())
	{
		UE_LOGF(LogAutomationController, Warning, "Argument -DisplayReportOutputPath= is now -ReportURL=. Please update your command line!");
	}

	if (DeveloperPath.Len())
	{
		UE_LOGF(LogAutomationController, Warning, "Argument -DeveloperReportOutputPath= is now -DeveloperReport (no value). Please update your command line!");
	}

	// read values with new names
	FParse::Value(FCommandLine::Get(), TEXT("ReportExportPath="), ReportExportPath, false);
	FParse::Value(FCommandLine::Get(), TEXT("ReportURL="), ReportURLPath, false);
	bool bUseDeveloperPath = DeveloperPath.Len() > 0 || FParse::Param(FCommandLine::Get(), TEXT("DeveloperReport"));

	if (ReportExportPath.Len() && bUseDeveloperPath)
	{
		ReportExportPath = ReportExportPath / TEXT("dev") / FString(FPlatformProcess::UserName()).ToLower();
	}
	if (ReportExportPath.Len())
	{
		// One spelling for the containment tests below: duplicate and trailing separators go, a leading double separator (UNC) stays.
		FPaths::NormalizeDirectoryName(ReportExportPath);
		if (ReportExportPath.StartsWith(TEXT("//")))
		{
			ReportExportPath.RightChopInline(1, EAllowShrinking::No);
			FPaths::RemoveDuplicateSlashes(ReportExportPath);
			ReportExportPath = TEXT("/") + MoveTemp(ReportExportPath);
		}
		else
		{
			FPaths::RemoveDuplicateSlashes(ReportExportPath);
		}
		FPaths::NormalizeDirectoryName(ReportExportPath);
		if (ReportExportPath.IsEmpty())
		{
			// A bare root keeps its one separator, which NormalizeDirectoryName strips.
			ReportExportPath = TEXT("/");
		}
	}
	if (ReportExportPath.Len() && FPaths::IsUnderDirectory(ReportExportPath, FPaths::AutomationTransientDir()))
	{
		// Every worker's session reset (FAutomationTestFramework::ResetTests) deletes the transient folder, so a journal opened there
		// would be unlinked under the pass. The report stays where it was asked for, without a journal (rule 7 in AutomationPassJournal.h).
		bReportUnderTransientDir = true;
		UE_LOGF(LogAutomationController, Error, "The report path '%ls' is under the automation transient folder, which every test session reset clears; the pass keeps no journal there and renders index.json before every test, as before the journal.", *ReportExportPath);
	}
		
	if (ReportURLPath.Len() && bUseDeveloperPath)
	{
		DeveloperReportUrl = ReportURLPath / TEXT("dev") / FString(FPlatformProcess::UserName()).ToLower() / TEXT("index.html");
	}

	bResumeRunTest = FParse::Param(FCommandLine::Get(), TEXT("ResumeRunTest"));
	FParse::Value(FCommandLine::Get(), TEXT("ReportSnapshotIntervalSeconds="), SnapshotIntervalSeconds);
}

bool FAutomationControllerManager::IsReadyForTests()
{
	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry");

	if (AssetRegistryModule.Get().IsLoadingAssets())
	{
		return false;
	}

#if WITH_EDITOR && !UE_BUILD_SHIPPING && WITH_AUTOMATION_TESTS
	if (InteractiveFrameRateCheck == nullptr)
	{
		InteractiveFrameRateCheck = MakeShared<FWaitForInteractiveFrameRate>();
	}

	if (!InteractiveFrameRateCheck->Update())
	{
		return false;
	}

	InteractiveFrameRateCheck = nullptr;
#endif // WITH_EDITOR
	return true;
}

void FAutomationControllerManager::RequestAvailableWorkers(const FGuid& SessionId)
{
	//invalidate previous tests
	++ExecutionCount;
	DeviceClusterManager.Reset();
	WorkersReportingDispatchId.Reset();
	WorkersAnsweringDuplicates.Reset();

	ControllerResetDelegate.Broadcast();

	// Don't allow reports to be exported
	bTestResultsAvailable = false;

	//store off active session ID to reject messages that come in from different sessions
	ActiveSessionId = SessionId;

#if WITH_AUTOMATION_WORKER
	// In lightweight boot modes (such as Fuel) AutomationWorker is not loaded at startup;
	// ensure the local worker is loaded before publishing FindWorkers for our own session.
	if (SessionId == FApp::GetSessionId())
	{
		static const FName AutomationWorkerModuleName(TEXT("AutomationWorker"));
		if (!FModuleManager::Get().IsModuleLoaded(AutomationWorkerModuleName))
		{
			FModuleManager::Get().LoadModule(AutomationWorkerModuleName);
		}
	}
#endif

	//EAutomationTestFlags_FilterMask

	//TODO AUTOMATION - include change list, game, etc, or remove when launcher is integrated
	int32 ChangelistNumber = 10000;
	FString ProcessName = TEXT("instance_name");

	MessageEndpoint->Publish(FMessageEndpoint::MakeMessage<FAutomationWorkerFindWorkers>(ChangelistNumber, FApp::GetProjectName(), ProcessName, SessionId), EMessageScope::Network);

	// Reset the check test timers
	LastTimeUpdateTicked = FPlatformTime::Seconds();
	CheckTestTimer = 0.f;

	IScreenShotToolsModule& ScreenShotModule = FModuleManager::LoadModuleChecked<IScreenShotToolsModule>("ScreenShotComparisonTools");
	ScreenshotManager = ScreenShotModule.GetScreenShotManager();
}

void FAutomationControllerManager::RequestTests()
{
	//invalidate incoming results
	ExecutionCount++;
	//reset the number of responses we have received
	RefreshTestResponses = 0;

	ReportManager.Empty();

	for ( int32 ClusterIndex = 0; ClusterIndex < DeviceClusterManager.GetNumClusters(); ++ClusterIndex )
	{
		int32 DevicesInCluster = DeviceClusterManager.GetNumDevicesInCluster(ClusterIndex);
		if ( DevicesInCluster > 0 )
		{
			FMessageAddress MessageAddress = DeviceClusterManager.GetDeviceMessageAddress(ClusterIndex, 0);

			UE_LOGF(LogAutomationController, Log, "Requesting test list from %ls", *MessageAddress.ToString());

			//issue tests on appropriate platforms
			SendMessage(
				FMessageEndpoint::MakeMessage<FAutomationWorkerRequestTests>(bDeveloperDirectoryIncluded, RequestedTestFlags),
				FAutomationWorkerRequestTests::StaticStruct(),
				MessageAddress);
		}
	}
}

static bool IsFinishedAutomationState(const EAutomationState State)
{
	return State == EAutomationState::Success || State == EAutomationState::Fail || State == EAutomationState::Skipped;
}

/** Pre-increments a counter whose values go on the wire, skipping zero, which there means none. */
static uint32 NextNonZero(uint32& Counter)
{
	if (++Counter == 0)
	{
		++Counter;
	}
	return Counter;
}

namespace
{
	/** Removes everything under Directory except the folders on the way to KeptPath and KeptPath's own report files (nested or not). */
	void ClearDirectoryExcept(const FString& Directory, const FString& KeptPath)
	{
		TArray<FString> Entries;
		IFileManager::Get().IterateDirectory(*Directory, [&Entries](const TCHAR* Entry, bool /*bIsDirectory*/) { Entries.Add(FString(Entry)); return true; });
		if (FPaths::IsUnderDirectory(Directory, KeptPath) && FPaths::IsUnderDirectory(KeptPath, Directory))
		{
			// This folder is the report path: its own report files stay, anything else is scratch from the previous run and goes.
			const FString JournalName = FAutomationPassJournal::FileName;
			const TArray<FString> ReportOwned = { TEXT("index.html"), TEXT("index.json"), TEXT("index.json.tmp"), JournalName, JournalName + TEXT(".stale"), TEXT("imageCompare") };
			for (const FString& Entry : Entries)
			{
				const FString Name = FPaths::GetCleanFilename(Entry);
				if (ReportOwned.ContainsByPredicate([&Name](const FString& Owned) { return Owned.Equals(Name, ESearchCase::IgnoreCase); }))
				{
					continue;
				}
				if (IFileManager::Get().DirectoryExists(*Entry))
				{
					IFileManager::Get().DeleteDirectory(*Entry, false, true);
				}
				else
				{
					IFileManager::Get().Delete(*Entry, false, true, true);
				}
			}
			return;
		}
		for (const FString& Entry : Entries)
		{
			if (FPaths::IsUnderDirectory(KeptPath, Entry))
			{
				// A folder on the way to the report path is cleared around it in turn.
				ClearDirectoryExcept(Entry, KeptPath);
			}
			else if (IFileManager::Get().DirectoryExists(*Entry))
			{
				IFileManager::Get().DeleteDirectory(*Entry, false, true);
			}
			else
			{
				IFileManager::Get().Delete(*Entry, false, true, true);
			}
		}
	}
}

void FAutomationControllerManager::RunTests(const bool bInIsLocalSession)
{
	ExecutionCount++;
	CurrentTestPass = 0;
	ReportManager.SetCurrentTestPass(CurrentTestPass);
	ClusterDistributionMask = 0;
	bTestResultsAvailable = false;
	TestRunningArray.Empty();
	bIsLocalSession = bInIsLocalSession;

	// Reset the check test timers
	LastTimeUpdateTicked = FPlatformTime::Seconds();
	CheckTestTimer = 0.f;

#if WITH_EDITOR
	FMessageLog AutomationEditorLog("AutomationTestingLog");
	FString NewPageName = FString::Printf(TEXT("-----Test Run %d----"), ExecutionCount);
	FText NewPageNameText = FText::FromString(*NewPageName);
	AutomationEditorLog.Open();
	AutomationEditorLog.NewPage(NewPageNameText);
	AutomationEditorLog.Info(NewPageNameText);
#endif
	//reset all tests
	ReportManager.ResetForExecution(NumTestPasses);

	// Register all tests that we'll need to be exported as json report
	bRequiresReportGeneration = (TestReportGeneratedDelegate.IsBound() || !ReportExportPath.IsEmpty());
	if (bRequiresReportGeneration)
	{
		JsonTestPassResults.IsRequired = true;
		TArray<IAutomationReportPtr> TestsToRun = ReportManager.GetEnabledTestReports();

		// Load previous test results
		bool bResumedFromJournal = false;
		bool bSeedAllKnownResults = false;
		bContinuesPreviousPass = false;
		int32 JournalLastSeq = 0;
		TSet<FString> ReflectedTestPaths;
		FAutomatedTestPassResults JournalOnly;
		if (bResumeRunTest)
		{
			if (!ReportExportPath.IsEmpty())
			{
				bResumedFromJournal = LoadPassResultsForResume(TestsToRun, JournalLastSeq, ReflectedTestPaths, bSeedAllKnownResults, JournalOnly);
				bContinuesPreviousPass = bResumedFromJournal || bSeedAllKnownResults;
			}
			else
			{
				UE_LOGF(LogAutomationController, Warning, "Cannot load previous test results. Report export path not provided.");
			}
		}

		for (IAutomationReportPtr& TestReport : TestsToRun)
		{
			JsonTestPassResults.AddTestResult(TestReport);
		}

		if (!ReportExportPath.IsEmpty())
		{
			// Get the html index written down as soon as possible so once results are updated, they can be reviewed.
			GenerateTestPassHtmlIndex();

			// Open the pass journal (rule 1 in AutomationPassJournal.h). A resumed pass appends to the one it continues, then writes what
			// this process knows and the journal does not before the first test.
			bJournalFaulted = false;
			bFirstSnapshotRendered = false;
			LastSnapshotTime = 0.0;
			if (!bResumedFromJournal)
			{
				// A new journal is a new pass: the previous pass state goes first. A pass that continues from a snapshot alone keeps that
				// snapshot as the base of the new journal (rules 1 and 2 in AutomationPassJournal.h).
				FAutomationPassJournal::ClearPassState(ReportExportPath, /*bKeepSnapshot*/ bSeedAllKnownResults);
				if (!bSeedAllKnownResults || JsonTestPassResults.JournalPassId.IsEmpty())
				{
					const bool bContinuesUnidentifiedSnapshot = bSeedAllKnownResults;
					JsonTestPassResults.JournalPassId = FGuid::NewGuid().ToString(EGuidFormats::DigitsLower);
					if (bContinuesUnidentifiedSnapshot)
					{
						// A snapshot with no id is rendered again under the new id, naming no record, so it pairs with the journal from its
						// first record (rule 1 in AutomationPassJournal.h).
						FString Json;
						JsonTestPassResults.JournalSeq = 0;
						if (!(GenerateJsonTestPassSummary(JsonTestPassResults, Json) && SaveJsonTestPassSummary(Json)))
						{
							// A crash before the seeds below would otherwise leave the results in a snapshot that pairs with no journal
							// (rule 2 in AutomationPassJournal.h), so the pass runs without one.
							UE_LOGF(LogAutomationController, Error, "index.json under '%ls' could not take the new pass id; the pass runs without a journal.", *ReportExportPath);
							PassJournal.NoteUnopenable(ReportExportPath, 0);
							OnJournalFault(TEXT("passId"));
						}
					}
				}
				JournalLastSeq = FAutomationPassJournal::ReadSnapshotSeq(ReportExportPath);
			}
			if (!bResumedFromJournal && FPaths::FileExists(FAutomationPassJournal::GetPath(ReportExportPath)))
			{
				// Opening over a journal that could not be set aside would truncate records no snapshot holds. The pass runs without one,
				// under the file's id and past its numbers, so its renders outrank the file (rule 7 in AutomationPassJournal.h).
				PassJournal.NoteUnopenable(ReportExportPath, JournalLastSeq);
				FString StalePassId;
				if (FAutomationPassJournal::ReadPassId(ReportExportPath, StalePassId) && !StalePassId.IsEmpty())
				{
					JsonTestPassResults.JournalPassId = StalePassId;
				}
				if (!bJournalFaulted)
				{
					UE_LOGF(LogAutomationController, Error, "The pass journal under '%ls' could not be set aside at the start of the pass; the pass runs without a journal.", *ReportExportPath);
					OnJournalFault(TEXT("journal in the way"));
				}
			}
			if (bReportUnderTransientDir && !bJournalFaulted)
			{
				// No journal where every worker's session reset deletes the folder: the open file would be unlinked under the pass, or on
				// Windows survive the reset's delete alone in an emptied folder (rule 7 in AutomationPassJournal.h).
				PassJournal.NoteUnopenable(ReportExportPath, JournalLastSeq);
				OnJournalFault(TEXT("transient report path"));
			}
			if (!bJournalFaulted && PassJournal.Open(ReportExportPath, bResumedFromJournal, JournalLastSeq))
			{
				if (!PassJournal.WriteHeader(FAutomationPassJournal::MakeHeader(JsonTestPassResults, ReportExportPath)))
				{
					OnJournalFault(TEXT("header"));
				}
				if (bResumeRunTest)
				{
					for (const FAutomatedTestResult& Test : JsonTestPassResults.Tests)
					{
						// Every test whose result differs from what the journal alone holds is written, as is every test the reflection just
						// marked as failed (rule 1 in AutomationPassJournal.h). The comparison is by state and by entry and artifact counts.
						const FAutomatedTestResult* InJournal = JournalOnly.FindTestResult(Test.FullTestPath);
						const bool bBeyondPlan = Test.State != EAutomationState::NotRun || Test.GetEntries().Num() > 0 || Test.GetArtifacts().Num() > 0;
						const bool bJournalAgrees = InJournal
							? InJournal->State == Test.State && InJournal->GetEntries().Num() == Test.GetEntries().Num() && InJournal->GetArtifacts().Num() == Test.GetArtifacts().Num()
							: !bBeyondPlan;
						const bool bReflected = ReflectedTestPaths.Contains(Test.FullTestPath);
						const bool bWrite = bReflected || !bJournalAgrees;
						if (bWrite && !bJournalFaulted && !PassJournal.WriteTestResult(Test, JsonTestPassResults.TotalDuration))
						{
							OnJournalFault(TEXT("testResult"));
						}
					}
					if (JsonTestPassResults.ComparisonExported && !JournalOnly.ComparisonExported && !bJournalFaulted
						&& !PassJournal.WriteComparisonExport(JsonTestPassResults.ComparisonExportDirectory))
					{
						OnJournalFault(TEXT("comparisonExport"));
					}
				}
			}
			else if (!bJournalFaulted)
			{
				// The journal could not be opened and stays at the path. The pass runs without one, under the file's id so that its renders
				// outrank the file (rules 2 and 7 in AutomationPassJournal.h).
				FString StalePassId;
				if (FAutomationPassJournal::ReadPassId(ReportExportPath, StalePassId) && !StalePassId.IsEmpty())
				{
					JsonTestPassResults.JournalPassId = StalePassId;
				}
				OnJournalFault(TEXT("header"));
			}
		}
	}

	// Runs restored by a resumed test pass already have a final state and won't be executed, so count them as completed
	NumTestRunsCompleted = 0;
	NumTestRunsTotal = 0;
	for (const IAutomationReportPtr& TestReport : ReportManager.GetEnabledTestReports())
	{
		for (int32 ClusterIndex = 0; ClusterIndex < DeviceClusterManager.GetNumClusters(); ++ClusterIndex)
		{
			if (TestReport->IsSupported(ClusterIndex))
			{
				for (int32 PassIndex = 0; PassIndex < NumTestPasses; ++PassIndex)
				{
					++NumTestRunsTotal;
					NumTestRunsCompleted += IsFinishedAutomationState(TestReport->GetState(ClusterIndex, PassIndex)) ? 1 : 0;
				}
			}
		}
	}

	for ( int32 ClusterIndex = 0; ClusterIndex < DeviceClusterManager.GetNumClusters(); ++ClusterIndex )
	{
		//enable each device cluster
		ClusterDistributionMask |= ( 1 << ClusterIndex );

		//for each device in this cluster
		for ( int32 DeviceIndex = 0; DeviceIndex < DeviceClusterManager.GetNumDevicesInCluster(ClusterIndex); ++DeviceIndex )
		{
			//mark the device as idle
			DeviceClusterManager.SetTest(ClusterIndex, DeviceIndex, NULL);

			// Send command to start test session and reset tests (delete local files, etc)
			FMessageAddress MessageAddress = DeviceClusterManager.GetDeviceMessageAddress(ClusterIndex, DeviceIndex);
			UE_LOGF(LogAutomationController, Log, "Sending StartTestSession to %ls", *MessageAddress.ToString());

			SendMessage(
				FMessageEndpoint::MakeMessage<FAutomationWorkerStartTestSession>(),
				FAutomationWorkerStartTestSession::StaticStruct(),
				MessageAddress);

			StartedTestSessionWorkerInstanceIdSet.Add(DeviceClusterManager.GetClusterGameInstanceId(ClusterIndex, DeviceIndex));

			// Store devices info into the json report.
			if (JsonTestPassResults.IsRequired)
			{
				const FAutomationDeviceInfo& DeviceInfo = DeviceClusterManager.GetDeviceInfo(ClusterIndex, DeviceIndex);
				JsonTestPassResults.Devices.Add(DeviceInfo);
				if (!bJournalFaulted && PassJournal.IsOpen() && !PassJournal.WriteDevice(DeviceInfo))
				{
					OnJournalFault(TEXT("device"));
				}
			}
		}
	}

	// Clear the logs and transient folders. Reports can be manually cleared by the user in the UI if they so desire
	// A folder that holds the report path is cleared around it, so a file a test appends to does not carry over from the previous run.
	// FPaths::IsUnderDirectory compares spellings, so a report path that reaches a folder through a link is found another way: a marker
	// file is written into the report path and the folder's own tree is searched for it, which finds a report folder anywhere inside the
	// folder whatever path reached it and gives its spelling inside the folder. A folder is cleared whole only once the report path has
	// been ruled out of it: without a marker or a completed search it is left as it is.
	const FString MarkerName = FString::Printf(TEXT(".report-%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
	const bool bHaveMarker = !ReportExportPath.IsEmpty() && FFileHelper::SaveStringToFile(FString(), *(ReportExportPath / MarkerName));
	for (const FString& ScratchDir : { FPaths::AutomationLogDir(), FPaths::AutomationTransientDir() })
	{
		FString ReportPathInScratch;
		bool bSearchCompleted = false;
		if (!ReportExportPath.IsEmpty() && FPaths::IsUnderDirectory(ReportExportPath, ScratchDir))
		{
			ReportPathInScratch = ReportExportPath;
		}
		else if (bHaveMarker)
		{
			// True once every entry was visited; false when the search stopped at the marker or the folder could not be read.
			bSearchCompleted = IFileManager::Get().IterateDirectoryRecursively(*ScratchDir, [&MarkerName, &ReportPathInScratch](const TCHAR* Entry, bool bIsDirectory)
			{
				if (!bIsDirectory && FPaths::GetCleanFilename(Entry) == MarkerName)
				{
					ReportPathInScratch = FPaths::GetPath(Entry);
					return false;
				}
				return true;
			});
		}
		if (!ReportPathInScratch.IsEmpty())
		{
			UE_LOGF(LogAutomationController, Display, "Clearing %ls around the report path '%ls'", *ScratchDir, *ReportPathInScratch);
			ClearDirectoryExcept(ScratchDir, ReportPathInScratch);
			if (!bContinuesPreviousPass)
			{
				// A fresh pass drops the previous pass's comparison exports. A continued pass keeps them, since its results refer to them.
				IFileManager::Get().DeleteDirectory(*(ReportPathInScratch / TEXT("imageCompare")), false, true);
			}
			continue;
		}
		if (!ReportExportPath.IsEmpty() && !bSearchCompleted)
		{
			if (IFileManager::Get().DirectoryExists(*ScratchDir))
			{
				UE_LOGF(LogAutomationController, Warning, "%ls is left as it is: the report path could not be ruled out of it.", *ScratchDir);
			}
			continue;
		}
		UE_LOGF(LogAutomationController, Display, "Clearing %ls", *ScratchDir);
		IFileManager::Get().DeleteDirectory(*ScratchDir, false, true);
	}
	if (bHaveMarker)
	{
		IFileManager::Get().Delete(*(ReportExportPath / MarkerName), false, true, true);
	}
	if (!bJournalFaulted && PassJournal.IsOpen() && !FPaths::FileExists(FAutomationPassJournal::GetPath(ReportExportPath)))
	{
		// The journal left its path all the same (another process removed it). The pass continues without a journal (rule 7 in
		// AutomationPassJournal.h) and the render makes the report folder again. Windows keeps an open file through the delete, so this is
		// a Linux and Mac case.
		UE_LOGF(LogAutomationController, Error, "The pass journal under '%ls' is gone after the scratch folders were cleared; the pass continues without a journal.", *ReportExportPath);
		OnJournalFault(TEXT("unlinked"));
	}


	// Inform the UI we are running tests
	if ( ClusterDistributionMask != 0 )
	{
		SetControllerStatus(EAutomationControllerModuleState::Running);
	}
}

void FAutomationControllerManager::StopTests()
{
	bTestResultsAvailable = false;
	ClusterDistributionMask = 0;

	ReportManager.StopRunningTests();

	// Inform the UI we have stopped running tests
	if ( DeviceClusterManager.HasActiveDevice() )
	{
		for (int32 ClusterIndex = 0; ClusterIndex < DeviceClusterManager.GetNumClusters(); ++ClusterIndex)
		{
			//for each device in this cluster
			for (int32 DeviceIndex = 0; DeviceIndex < DeviceClusterManager.GetNumDevicesInCluster(ClusterIndex); ++DeviceIndex)
			{
				//mark the device as idle
				DeviceClusterManager.SetTest(ClusterIndex, DeviceIndex, NULL);

				// Send command to reset tests (delete local files, etc)
				FMessageAddress MessageAddress = DeviceClusterManager.GetDeviceMessageAddress(ClusterIndex, DeviceIndex);

				// Names every request issued so far, so a copy still in flight is not started for a run that has ended.
				FenceWorker(MessageAddress, NextDispatchId, true);
			}
		}

		SetControllerStatus(EAutomationControllerModuleState::Ready);
	}
	else
	{
		SetControllerStatus(EAutomationControllerModuleState::Disabled);
	}

	TestRunningArray.Empty();

	// A stopped pass renders no further snapshot. The journal stays as the record of what ran.
	PassJournal.Close();
	bSnapshotPending = false;

	StopStartedTestSessions();

	// Close play window
#if WITH_EDITOR
	if (!bKeepPIEOpen)
	{
		GetAutomationControllerRequestEndPlayMapDelegate().ExecuteIfBound();
	}
#endif
}

FAutomationControllerRequestEndPlayMapDelegate& GetAutomationControllerRequestEndPlayMapDelegate()
{
	static FAutomationControllerRequestEndPlayMapDelegate Delegate;
	return Delegate;
}

void FAutomationControllerManager::Init()
{
	extern void EmptyLinkFunctionForStaticInitializationAutomationExecCmd();
	EmptyLinkFunctionForStaticInitializationAutomationExecCmd();

	AutomationTestState = EAutomationControllerModuleState::Disabled;
	bTestResultsAvailable = false;
	bSendAnalytics = FParse::Param(FCommandLine::Get(), TEXT("SendAutomationAnalytics"));
	RequestedTestFlags = EAutomationTestFlags::SmokeFilter | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::ProductFilter | EAutomationTestFlags::PerfFilter;
}

void FAutomationControllerManager::RequestLoadAsset(const FString& InAssetName)
{
#if WITH_EDITOR
	MessageEndpoint->Publish(FMessageEndpoint::MakeMessage<FAssetEditorRequestOpenAsset>(InAssetName), EMessageScope::Process);
#endif
}

void FAutomationControllerManager::Tick()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AutomationController_Tick);
	ProcessAvailableTasks();
	ProcessComparisonQueue();
	TickPassSnapshot();
}

void FAutomationControllerManager::ReportImageComparisonResult(const FAutomationWorkerImageComparisonResults& Result)
{
	// Attach to the test the screenshot was taken for: comparisons resolve asynchronously, so the device's current test may not be it, and
	// the device can have gone offline entirely. The request carries everything needed, so it is resolved without the device.
	const int32 RunningIndex = FindTestRunningIndex(Result.DispatchId);

	int32 ClusterIndex = INDEX_NONE;
	TSharedPtr<IAutomationReport> Report;
	if (RunningIndex != INDEX_NONE)
	{
		ClusterIndex = TestRunningArray[RunningIndex].ClusterIndex;
		Report = TestRunningArray[RunningIndex].OwnerReport;
	}
	else
	{
		// Older workers cannot name the request, so they keep the previous device-keyed behaviour.
		int32 DeviceIndex = INDEX_NONE;
		if (Result.DispatchId != 0 || !DeviceClusterManager.FindDevice(Result.InstanceId, ClusterIndex, DeviceIndex))
		{
			UE_LOGF(LogAutomationController, Warning, "Discarding an image comparison that belongs to no test the controller is running");
			return;
		}

		Report = DeviceClusterManager.GetTest(ClusterIndex, DeviceIndex);
	}

	if (Report.IsValid())
	{
		// Record the artifacts for the test.
		TMap<FString, FString> LocalFiles;

		FString ScreenshotResultsFolder = FPaths::AutomationReportsDir();

		// Paths in the result are relative to the automation report directory. Any of them can be empty:
		// approved/difference have nothing to point at for a new screenshot, and a passing comparison
		// writes no report files at all unless Automation.GeneratePassingReports is on. Only record the
		// ones we actually have - combining an empty path yields the bare report directory, which then
		// surfaces downstream as an artifact reference with no filename.
		if (Result.ReportIncomingFilePath.Len())
		{
			LocalFiles.Add(ComparisonFileTypes::Unapproved, FPaths::Combine(ScreenshotResultsFolder, Result.ReportIncomingFilePath));
		}

		if (Result.ReportComparisonFilePath.Len())
		{
			LocalFiles.Add(ComparisonFileTypes::Difference, FPaths::Combine(ScreenshotResultsFolder, Result.ReportComparisonFilePath));
		}

		// Don't copy reference if the images are similar.
		if (!Result.bSimilar)
		{
			if (Result.ReportApprovedFilePath.Len())
			{
				LocalFiles.Add(ComparisonFileTypes::Approved, FPaths::Combine(ScreenshotResultsFolder, Result.ReportApprovedFilePath));
			}
		}

		// Nothing was written for this comparison, so there is no artifact to attach. Reporting one anyway
		// would leave an empty attachment in the test report.
		if (!LocalFiles.IsEmpty())
		{
			Report->AddArtifact(ClusterIndex, CurrentTestPass, FAutomationArtifact(Result.UniqueId, Result.ScreenshotPath, EAutomationArtifactType::Comparison, LocalFiles));
		}
	}
	else
	{
		UE_LOGF(LogAutomationController, Error, "Cannot generate screenshot report for screenshot %ls as report is missing", *Result.IncomingFilePath);
	}
}

void FAutomationControllerManager::ProcessComparisonQueue()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AutomationController_ProcessComparisonQueue);
	TSharedPtr<FComparisonEntry> Entry;
	if ( ComparisonQueue.Peek(Entry) )
	{
		if ( Entry->PendingComparison.IsReady() )
		{
			const bool Dequeued = ComparisonQueue.Dequeue(Entry);
			check(Dequeued);

			FImageComparisonResult Result = Entry->PendingComparison.Get();
			FAutomationWorkerImageComparisonResults ResultMessage(
				Entry->InstanceId,
				Result.ComparisonId,
				Result.ScreenshotPath,
				Result.IsNew(),
				Result.AreSimilar(),
				Result.MaxLocalDifference,
				Result.GlobalDifference,
				Result.ErrorMessage.ToString(),
				Result.IncomingFilePath,
				Result.ReportComparisonFilePath,
				Result.ReportApprovedFilePath,
				Result.ReportIncomingFilePath
			);
			ResultMessage.DispatchId = Entry->DispatchId;

			// Send the message back to the automation worker letting it know the results of the comparison test.
			{
				FAutomationWorkerImageComparisonResults* Message = FMessageEndpoint::MakeMessage<FAutomationWorkerImageComparisonResults>(ResultMessage);

				UE_LOGF(LogAutomationController, Log, "Sending ImageComparisonResult to %ls (IsNew=%d, AreSimilar=%d)",
					*Entry->Sender.ToString()
					, Result.IsNew()
					, Result.AreSimilar()
					);
				SendMessage(Message, Message->StaticStruct(), Entry->Sender);
			}

			if (!Result.bSkipAttachingImages)
			{
				ReportImageComparisonResult(ResultMessage);
			}
		}
	}
}

void FAutomationControllerManager::ProcessAvailableTasks()
{
	// Distribute tasks
	if ( ClusterDistributionMask != 0 )
	{
		// For each device cluster
		for ( int32 ClusterIndex = 0; ClusterIndex < DeviceClusterManager.GetNumClusters(); ++ClusterIndex )
		{
			bool bAllTestsComplete = true;

			// If any of the devices were valid
			if ( ( ClusterDistributionMask & ( 1 << ClusterIndex ) ) && DeviceClusterManager.GetNumDevicesInCluster(ClusterIndex) > 0 )
			{
				ExecuteNextTask(ClusterIndex, bAllTestsComplete);
			}

			//if we're all done running our tests
			if ( bAllTestsComplete )
			{
				//we don't need to test this cluster anymore
				ClusterDistributionMask &= ~( 1 << ClusterIndex );
			}
		}

		// Once per pass, not per cluster: a cluster already out of the mask passed the check above too and ended the run again.
		TryCompleteTestRun();
	}

	if ( bIsLocalSession == false )
	{
		// Update the test status for timeouts if this is not a local session
		UpdateTests();
	}
}

void FAutomationControllerManager::CompleteTestRun()
{
	ProcessResults();

	// Close play window
#if WITH_EDITOR
	if (!bKeepPIEOpen)
	{
		GetAutomationControllerRequestEndPlayMapDelegate().ExecuteIfBound();
	}
#endif

	// Notify the workers about stopping the session.
	StopStartedTestSessions();

	//Notify the graphical layout we are done processing results.
	TestsCompleteDelegate.Broadcast();

	// Decided here rather than in the retirement branch, so a run that ends on a late verdict reports it the same way.
	if ( !DeviceClusterManager.HasActiveDevice() )
	{
		UE_LOGF(LogAutomationController, Display, "Module disabled");
		SetControllerStatus(EAutomationControllerModuleState::Disabled);
	}
}

void FAutomationControllerManager::TryCompleteTestRun()
{
	// Only CompleteTestRun and StopTests clear the Running state, so when several drops in one pass find the mask empty the run still ends once.
	// A request never outlives its device (HandleWorkerOfflineMessage fails them first), so an empty mask means nothing is in flight.
	if ( AutomationTestState == EAutomationControllerModuleState::Running && !IsDistributingTests() )
	{
		CompleteTestRun();
	}
}

void FAutomationControllerManager::ReportTestResults()
{
	UE_LOGF(LogAutomationController, Log, "Test Pass Results:");
	for ( int32 i = 0; i < JsonTestPassResults.Tests.Num(); i++ )
	{
		UE_LOGF(LogAutomationController, Log, "%ls: %ls", *JsonTestPassResults.Tests[i].TestDisplayName, *AutomationStateToString(JsonTestPassResults.Tests[i].State));
	}
}

void FAutomationControllerManager::SetTestResults(const TSharedPtr<IAutomationReport>& Report, const int32 ClusterIndex, const FAutomationTestResults& Results)
{
	// Multi-participant tests and late timeouts can report the same run more than once
	const bool bWasFinished = IsFinishedAutomationState(Report->GetState(ClusterIndex, CurrentTestPass));
	Report->SetResults(ClusterIndex, CurrentTestPass, Results);
	if (!bWasFinished && IsFinishedAutomationState(Results.State))
	{
		++NumTestRunsCompleted;
	}
}

void FAutomationControllerManager::CollectTestResults(TSharedPtr<IAutomationReport> Report, const FAutomationTestResults& Results)
{
	if (JsonTestPassResults.IsRequired)
	{
		JsonTestPassResults.UpdateTestResultStatus(Report, Results.State, Results.GetWarningTotal() > 0);
		FAutomatedTestResult& TestResult = JsonTestPassResults.GetTestResult(Report);
		TestResult.SetEvents(Results.GetEntries(), Results.GetWarningTotal(), Results.GetErrorTotal());
		TestResult.SetArtifacts(Results.Artifacts);
		TestResult.Duration = Results.Duration;
		
		if (TestResult.DeviceInstance.IsEmpty())
		{
			TestResult.DeviceInstance = { Results.GameInstance };
		}

		JsonTestPassResults.TotalDuration += Results.Duration;
		const bool bComparisonExportedBefore = JsonTestPassResults.ComparisonExported;

		// Only save the artifacts if there is a valid ReportExportPath
		if (!ReportExportPath.IsEmpty())
		{
			FString ArtifactDirName = TEXT("imageCompare");
			if (FEngineVersion::Current().GetChangelist() != 0)
			{
				ArtifactDirName = ArtifactDirName / FString::FromInt(FEngineVersion::Current().GetChangelist());
			}
			FString ArtifactExportPath = ReportExportPath / ArtifactDirName;

			// Copy new artifacts to Report export path
			FCriticalSection CS;
			for (FAutomationArtifact& Artifact : TestResult.GetArtifacts())
			{
				TArray<FString> Keys;
				Artifact.LocalFiles.GetKeys(Keys);

				ParallelFor(Keys.Num(), [&](int32 Index)
					{
						const FString& Key = Keys[Index];
						FString Path = Artifact.LocalFiles[Key];
						FPaths::MakePathRelativeTo(Path, *FPaths::AutomationReportsDir());
						Path = ArtifactDirName / Path;
						{
							FScopeLock Lock(&CS);
							Artifact.Files.Add(Key, MoveTemp(Path));
						}
						if (Artifact.Type == EAutomationArtifactType::Comparison && Key == ComparisonFileTypes::Unapproved)
						{
							// Trigger the copy of screenshot comparison artifacts only once, using 'Unapproved' key file as cue (since it is always generated)
							bool bOnlyGeneratedFiles = Keys.Num() < 3;
							FScreenshotExportResult ExportResult = ScreenshotManager->ExportScreenshotComparisonResult(Artifact.Name, ArtifactExportPath, bOnlyGeneratedFiles);

							FScopeLock Lock(&CS);
							if (!JsonTestPassResults.ComparisonExported && ExportResult.Success)
							{
								JsonTestPassResults.ComparisonExported = ExportResult.Success;
								JsonTestPassResults.ComparisonExportDirectory = ExportResult.ExportPath;
							}
						}
					});
			}
		}

		// The result is journaled once the artifact paths are final, one record per test path as in index.json (a test run on several
		// clusters keeps the last result to finish). The export it completed rides on the same record, so no crash can part them.
		if (!bJournalFaulted && PassJournal.IsOpen())
		{
			const FString* NewExport = (JsonTestPassResults.ComparisonExported && !bComparisonExportedBefore) ? &JsonTestPassResults.ComparisonExportDirectory : nullptr;
			if (!PassJournal.WriteTestResult(TestResult, JsonTestPassResults.TotalDuration, NewExport))
			{
				OnJournalFault(TEXT("testResult"));
			}
		}
		bSnapshotPending = true;
	}
}

bool FAutomationControllerManager::GenerateJsonTestPassSummary(FAutomatedTestPassResults& SerializedPassResults, FString& OutTestReportJson)
{
	UE_LOGF(LogAutomationController, Display, "Converting results to json object...");
	SerializedPassResults.ReportCreatedOn = FDateTime::UtcNow();
	// The counters are recounted from the table, one entry per test path, so every renderer agrees with a fold of the journal.
	// The pass total accumulates per execution and is kept as it is.
	const float PassTotalDuration = SerializedPassResults.TotalDuration;
	SerializedPassResults.RecomputeSummary();
	SerializedPassResults.TotalDuration = PassTotalDuration;

	if (FJsonObjectConverter::UStructToJsonObjectString(SerializedPassResults, OutTestReportJson))
	{
		return true;
	}
	else
	{
		UE_LOGF(LogAutomationController, Error, "Failed to convert test results to json object - No report will be generated.");
	}
		
	return false;
}

bool FAutomationControllerManager::SaveJsonTestPassSummary(const FString& TestReportJson)
{
	if (!TestReportJson.IsEmpty())
	{
		FString ReportFileName = ReportExportPath / TEXT("index.json");
		// The report folder is made first, so a render after the folder was removed recreates it.
		IFileManager::Get().MakeDirectory(*ReportExportPath, true);
		// Written to a temp file and moved into place, so no reader sees a partial document (rule 5 in AutomationPassJournal.h). A crash
		// between the delete and the rename leaves index.json.tmp complete for the next reader's FinishInterruptedSnapshot.
		const FString TempFileName = ReportFileName + TEXT(".tmp");
		const int32 WriteAttempts = 3;
		const float SleepBetweenAttempts = 0.05f;

		for (int32 Attempt = 1; Attempt <= WriteAttempts; ++Attempt)
		{
			if (FFileHelper::SaveStringToFile(TestReportJson, *TempFileName, FFileHelper::EEncodingOptions::ForceUTF8)
				&& IFileManager::Get().Move(*ReportFileName, *TempFileName, /*Replace*/ true, /*EvenIfReadOnly*/ true, /*Attributes*/ false, /*bDoNotRetryOrError*/ true))
			{
				UE_LOGF(LogAutomationController, Display, "Successfully wrote json results file!");
				return true;
			}

			FPlatformProcess::Sleep(SleepBetweenAttempts);
		}
		IFileManager::Get().Delete(*TempFileName, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true);

		// Last resort after the replacement failed, with the previous file removed or standing. An in-place write leaves a torn file only
		// if this process dies during it or the disk is full, the risk every write took before the journal.
		if (FFileHelper::SaveStringToFile(TestReportJson, *ReportFileName, FFileHelper::EEncodingOptions::ForceUTF8))
		{
			UE_LOGF(LogAutomationController, Warning, "Wrote test report json to '%ls' in place after the replacement failed.", *ReportFileName);
			return true;
		}
		UE_LOGF(LogAutomationController, Warning, "Failed to write test report json to '%ls' after 3 attempts; the previous index.json stands, is torn by the last write, or none does.", *ReportFileName);
	}
	else
	{
		UE_LOGF(LogAutomationController, Error, "Json is empty. No test results report has been generated.");
	}

	return false;
}

void FAutomationControllerManager::BroadcastJsonTestPassSummary(const FString& TestReportJson)
{
	if (!TestReportGeneratedDelegate.IsBound())
	{
		return;
	}

	if (!TestReportJson.IsEmpty())
	{
		TestReportGeneratedDelegate.Broadcast(TestReportJson);
	}
	else
	{
		UE_LOGF(LogAutomationController, Error, "Json is empty. No test results report has been broadcast.");
	}
}

bool FAutomationControllerManager::GenerateTestPassHtmlIndex()
{
	UE_LOGF(LogAutomationController, Display, "Loading results html template...");

	FString ReportTemplate;
	if (FFileHelper::LoadFileToString(ReportTemplate, *(FPaths::EngineContentDir() / TEXT("Automation/Report-Template.html"))))
	{		
		FString ReportFileName = ReportExportPath / TEXT("index.html");
		const int32 WriteAttempts = 3;
		const float SleepBetweenAttempts = 0.05f;

		for (int32 Attempt = 1; Attempt <= WriteAttempts; ++Attempt)
		{
			if (FFileHelper::SaveStringToFile(ReportTemplate, *ReportFileName, FFileHelper::EEncodingOptions::ForceUTF8))
			{
				UE_LOGF(LogAutomationController, Display, "Successfully wrote html results file!");
				return true;
			}

			FPlatformProcess::Sleep(SleepBetweenAttempts);
		}

		UE_LOGF(LogAutomationController, Warning, "Failed to write test report html to '%ls' after 3 attempts - No report will be generated.", *ReportFileName);
	}
	else
	{
		UE_LOGF(LogAutomationController, Error, "Failed to load test report html template - No report will be generated.");
	}
	
	return false;
}

bool FAutomationControllerManager::LoadPassResultsForResume(TArray<IAutomationReportPtr> TestReports, int32& OutJournalLastSeq, TSet<FString>& OutReflectedTestPaths, bool& bOutSeedAllKnownResults, FAutomatedTestPassResults& OutJournalOnly)
{
	LLM_SCOPE_BYNAME(TEXT("AutomationTest/Report"));
	OutJournalLastSeq = 0;
	OutReflectedTestPaths.Reset();
	bOutSeedAllKnownResults = false;
	// The fold of the journal alone, for the caller to seed what the journal lacks. Empty without a readable journal.
	OutJournalOnly = FAutomatedTestPassResults();
	// bOutSeedAllKnownResults is true when the pass continues from a snapshot alone: the snapshot is kept as the base of a new journal.
	// A read that fails is tried again: the writer has just died and a scanner may still hold the file.
	auto ReadWithRetries = [](TFunctionRef<bool()> Read)
	{
		for (int32 Attempt = 1; Attempt <= 5; ++Attempt)
		{
			if (Read())
			{
				return true;
			}
			if (Attempt < 5)
			{
				FPlatformProcess::Sleep(0.2f);
			}
		}
		return false;
	};

	// A replacement of index.json cut between its delete and its rename is finished first (rule 5 in AutomationPassJournal.h).
	FAutomationPassJournal::FinishInterruptedSnapshot(ReportExportPath);

	// Parsed into temporaries and adopted only on success, so a damaged file cannot leave the pass half loaded.
	const FString ReportFileName = ReportExportPath / TEXT("index.json");
	FAutomatedTestPassResults Snapshot;
	bool bHaveSnapshot = false;
	if (FPaths::FileExists(ReportFileName))
	{
		FString Json;
		if (!FFileHelper::LoadFileToString(Json, *ReportFileName))
		{
			UE_LOGF(LogAutomationController, Error, "Failed to read json results file '%ls'.", *ReportFileName);
		}
		else if (!FJsonObjectConverter::JsonObjectStringToUStruct(Json, &Snapshot))
		{
			UE_LOGF(LogAutomationController, Error, "Failed to load json results file '%ls'.", *ReportFileName);
		}
		else
		{
			bHaveSnapshot = true;
		}
	}

	// The pass resumes from the newest snapshot plus the journal records above it (rule 3 in AutomationPassJournal.h).
	FAutomatedTestPassResults Loaded;
	bool bAppendToJournal = false;
	const bool bJournalExists = FPaths::FileExists(FAutomationPassJournal::GetPath(ReportExportPath));
	FString JournalPassId;
	bool bJournalHasHeader = bJournalExists && ReadWithRetries([&]() { return FAutomationPassJournal::ReadPassId(ReportExportPath, JournalPassId); });
	if (bJournalExists && !bJournalHasHeader)
	{
		// The header read may have hit a briefly unreadable file. A fold that succeeds names the pass all the same.
		FAutomatedTestPassResults Probe;
		int32 ProbeLastSeq = 0;
		if (ReadWithRetries([&]() { Probe = FAutomatedTestPassResults(); return FAutomationPassJournal::Load(ReportExportPath, Probe, ProbeLastSeq); }))
		{
			JournalPassId = Probe.JournalPassId;
			bJournalHasHeader = true;
		}
	}
	if (bJournalHasHeader && bHaveSnapshot && (Snapshot.JournalPassId.IsEmpty() || JournalPassId != Snapshot.JournalPassId))
	{
		// A snapshot with another id or none is no base for this journal (rule 2 in AutomationPassJournal.h).
		UE_LOGF(LogAutomationController, Warning, "index.json under '%ls' belongs to pass '%ls' and the journal to pass '%ls'; the snapshot is ignored and the journal is folded.",
			*ReportExportPath, *Snapshot.JournalPassId, *JournalPassId);
		bHaveSnapshot = false;
	}
	// A journal with no readable header pairs with no snapshot (rule 2 in AutomationPassJournal.h) and fails the Load below.
	if (bJournalHasHeader && bHaveSnapshot)
	{
		// The records above the snapshot's number are replayed over it, whoever rendered it (rules 3 and 5 in AutomationPassJournal.h).
		int32 DroppedLines = 0;
		int32 MissingRecords = 0;
		int32 LastSeq = 0;
		if (ReadWithRetries([&]() { Loaded = Snapshot; return FAutomationPassJournal::Replay(ReportExportPath, Loaded, Snapshot.JournalSeq, LastSeq, &DroppedLines, &MissingRecords); }))
		{
			OutJournalLastSeq = FMath::Max(LastSeq, Snapshot.JournalSeq);
			bAppendToJournal = true;
			int32 JournalOnlyLastSeq = 0;
			int32 JournalOnlyMissing = 0;
			ReadWithRetries([&]() { OutJournalOnly = FAutomatedTestPassResults(); return FAutomationPassJournal::Load(ReportExportPath, OutJournalOnly, JournalOnlyLastSeq, nullptr, &JournalOnlyMissing); });
			UE_LOGF(LogAutomationController, Display, "Resuming from index.json at journal record %d with %d journal record(s) after it: %d test(s), %d unreadable line(s), %d missing record(s) above it, %d missing in the journal.",
				Snapshot.JournalSeq, FMath::Max(0, LastSeq - Snapshot.JournalSeq), Loaded.Tests.Num(), DroppedLines, MissingRecords, JournalOnlyMissing);
		}
		else
		{
			UE_LOGF(LogAutomationController, Warning, "The pass journal under '%ls' could not be read after 5 attempts; resuming from index.json alone with a new journal, and the journal is set aside.", *ReportExportPath);
			Loaded = Snapshot;
			bOutSeedAllKnownResults = true;
		}
	}
	else if (bJournalExists)
	{
		int32 DroppedLines = 0;
		int32 MissingRecords = 0;
		if (ReadWithRetries([&]() { Loaded = FAutomatedTestPassResults(); return FAutomationPassJournal::Load(ReportExportPath, Loaded, OutJournalLastSeq, &DroppedLines, &MissingRecords); }))
		{
			bAppendToJournal = true;
			OutJournalOnly = Loaded;
			UE_LOGF(LogAutomationController, Display, "Resuming from the pass journal: %d record(s), %d test(s), %d unreadable line(s), %d missing record(s).", OutJournalLastSeq, Loaded.Tests.Num(), DroppedLines, MissingRecords);
		}
		else if (bHaveSnapshot)
		{
			UE_LOGF(LogAutomationController, Warning, "The pass journal under '%ls' has no readable header; resuming from index.json with a new journal, and the journal is set aside.", *ReportExportPath);
			Loaded = Snapshot;
			bOutSeedAllKnownResults = true;
		}
		else
		{
			UE_LOGF(LogAutomationController, Warning, "Cannot load previous test results under '%ls': the pass journal has no readable header and there is no index.json.", *ReportExportPath);
			return false;
		}
	}
	else if (bHaveSnapshot)
	{
		UE_LOGF(LogAutomationController, Display, "Successfully loaded json results file.");
		Loaded = Snapshot;
		bOutSeedAllKnownResults = true;
	}
	else
	{
		UE_LOGF(LogAutomationController, Warning, "Cannot load previous test results. ReportFileName '%ls' was not found.", *ReportFileName);
		return false;
	}

	JsonTestPassResults = MoveTemp(Loaded);
	JsonTestPassResults.IsRequired = true;
	JsonTestPassResults.ReBuildTestsMapIndex();

	// Reflect Test Result Status on Report Status
	// A test the previous process left in flight is marked as failed by the reflection and reported to the caller for journaling.
	TSet<FString> InFlightBefore;
	for (const FAutomatedTestResult& Test : JsonTestPassResults.Tests)
	{
		if (Test.State == EAutomationState::InProcess)
		{
			InFlightBefore.Add(Test.FullTestPath);
		}
	}
	for (IAutomationReportPtr& TestReport : TestReports)
	{
		if (!JsonTestPassResults.ReflectResultStateToReport(TestReport))
		{
			UE_LOGF(LogAutomationController, Warning, "No match to test '%ls' in json results.", *TestReport->GetFullTestPath());
		}
	}
	for (const FAutomatedTestResult& Test : JsonTestPassResults.Tests)
	{
		if (Test.State != EAutomationState::InProcess && InFlightBefore.Contains(Test.FullTestPath))
		{
			OutReflectedTestPaths.Add(Test.FullTestPath);
		}
	}

	return bAppendToJournal;
}

bool FAutomationControllerManager::RenderPassSnapshot()
{
	if (ReportExportPath.IsEmpty())
	{
		return false;
	}
	FString Json;
	JsonTestPassResults.JournalSeq = PassJournal.GetLastSeq();
	const bool bRendered = GenerateJsonTestPassSummary(JsonTestPassResults, Json) && SaveJsonTestPassSummary(Json);
	if (bRendered)
	{
		PassJournal.WriteSnapshot(TEXT("index.json"));
		bSnapshotPending = false;
		if (bJournalFaulted)
		{
			// A journal file still at the path is older than this snapshot and is set aside (rule 7 in AutomationPassJournal.h).
			PassJournal.Abandon();
		}
	}
	// A render that failed stays pending and is tried again after the next interval, not on every tick.
	LastSnapshotTime = FPlatformTime::Seconds();
	return bRendered;
}

void FAutomationControllerManager::OnJournalFault(const TCHAR* Record)
{
	if (bJournalFaulted)
	{
		return;
	}
	bJournalFaulted = true;
	UE_LOGF(LogAutomationController, Error, "Journal mode ends at '%ls': index.json is rendered now and before every test for the rest of the pass, as it was before the journal, and the journal file is set aside once a render succeeds.", Record);
	// The journal stays the newest record until a render succeeds and sets it aside (rule 7 in AutomationPassJournal.h).
	PassJournal.Close();
	if (!RenderPassSnapshot())
	{
		UE_LOGF(LogAutomationController, Error, "index.json could not be rendered after the journal fault; the journal stays in place, closed, until a render succeeds.");
	}
}

void FAutomationControllerManager::TickPassSnapshot()
{
	// Rendering needs no journal: a faulted pass still keeps index.json within the interval.
	if (!bSnapshotPending || ReportExportPath.IsEmpty() || SnapshotIntervalSeconds <= 0.0)
	{
		return;
	}
	if (FPlatformTime::Seconds() - LastSnapshotTime >= SnapshotIntervalSeconds)
	{
		RenderPassSnapshot();
	}
}

FString FAutomationControllerManager::SlugString(const FString& DisplayString) const
{
	FString GeneratedName = DisplayString;

	// Convert the display label, which may consist of just about any possible character, into a
	// suitable name for a UObject (remove whitespace, certain symbols, etc.)
	{
		for ( int32 BadCharacterIndex = 0; BadCharacterIndex < UE_ARRAY_COUNT(INVALID_OBJECTNAME_CHARACTERS) - 1; ++BadCharacterIndex )
		{
			const TCHAR TestChar[2] = { INVALID_OBJECTNAME_CHARACTERS[BadCharacterIndex], 0 };
			const int32 NumReplacedChars = GeneratedName.ReplaceInline(TestChar, TEXT(""));
		}
	}

	return GeneratedName;
}

FString FAutomationControllerManager::GetReportOutputPath() const
{
	return ReportExportPath;
}

void FAutomationControllerManager::ExecuteNextTask( int32 ClusterIndex, OUT bool& bAllTestsCompleted )
{
	bool bTestThatRequiresMultiplePraticipantsHadEnoughParticipants = false;
	TArray< IAutomationReportPtr > TestsRunThisPass;

	// For each device in this cluster
	int32 NumDevicesInCluster = DeviceClusterManager.GetNumDevicesInCluster( ClusterIndex );
	for ( int32 DeviceIndex = 0; DeviceIndex < NumDevicesInCluster; ++DeviceIndex )
	{
		// A retired device is neither available nor something to wait on; counting it as working below would stall completion forever.
		if ( !DeviceClusterManager.DeviceEnabled(ClusterIndex, DeviceIndex) )
		{
			continue;
		}

		// If this device is idle
		if ( !DeviceClusterManager.GetTest(ClusterIndex, DeviceIndex).IsValid() )
		{
			// Get the next test that should be worked on
			TSharedPtr< IAutomationReport > NextTest = ReportManager.GetNextReportToExecute(bAllTestsCompleted, ClusterIndex, CurrentTestPass, NumDevicesInCluster);
			if ( NextTest.IsValid() )
			{
				// Get the status of the test
				EAutomationState TestState = NextTest->GetState(ClusterIndex, CurrentTestPass);
				if (TestState == EAutomationState::NotRun)
				{
					// Reserve this device for the test
					DeviceClusterManager.SetTest(ClusterIndex, DeviceIndex, NextTest);
					TestsRunThisPass.Add(NextTest);

					// If we now have enough devices reserved for the test, run it!
					// By index so each participant carries its own device; one shared identity sends liveness, results and retirement to the wrong one.
					TArray<int32> ReservedDeviceIndices = DeviceClusterManager.GetDeviceIndicesReservedForTest(ClusterIndex, NextTest);
					if (ReservedDeviceIndices.Num() == NextTest->GetNumParticipantsRequired())
					{
						TArray<FString> GameInstances;

						// Reserve the devices first, so the record that precedes the request names them (rule 8 in AutomationPassJournal.h).
						for (int32 AddressIndex = 0; AddressIndex < ReservedDeviceIndices.Num(); ++AddressIndex)
						{
							const int32 ParticipantDeviceIndex = ReservedDeviceIndices[AddressIndex];
							const FAutomationDeviceInfo& DeviceInfo = DeviceClusterManager.GetDeviceInfo(ClusterIndex, ParticipantDeviceIndex);
							FAutomationTestResults TestResults;
							TestResults.GameInstance = DeviceInfo.Instance.ToString();
							TestResults.State = EAutomationState::InProcess;
							GameInstances.Add(TestResults.GameInstance);
							NextTest->SetResults(ClusterIndex, CurrentTestPass, TestResults);
						}

						UE_LOGF(LogAutomationController, Display, AutomationTestStarting, *NextTest->GetDisplayName(), *NextTest->GetFullTestPath());

						if (JsonTestPassResults.IsRequired)
						{
							JsonTestPassResults.UpdateTestResultStatus(NextTest, EAutomationState::InProcess);
							FAutomatedTestResult& TestResult = JsonTestPassResults.GetTestResult(NextTest);
							TestResult.DeviceInstance = GameInstances;

							// One appended line names the in-flight test for a crash-time reader.
							FAutomationPassJournalTestStarted Started;
							Started.FullTestPath = TestResult.FullTestPath;
							Started.DeviceInstance = GameInstances;
							Started.DateTime = TestResult.DateTime;
							// The record precedes the first snapshot, so that snapshot covers it (rule 8 in AutomationPassJournal.h).
							if (!bJournalFaulted && PassJournal.IsOpen() && !PassJournal.WriteTestStarted(Started))
							{
								OnJournalFault(TEXT("testStarted"));
							}
							// LastSnapshotTime is 0 before the first render attempt, when a young system's clock may read less than the interval.
							const bool bTimerCannotRetry = SnapshotIntervalSeconds <= 0.0 || LastSnapshotTime <= 0.0 || FPlatformTime::Seconds() - LastSnapshotTime >= SnapshotIntervalSeconds;
							if (bJournalFaulted || (!bFirstSnapshotRendered && bTimerCannotRetry))
							{
								// The first snapshot is rendered at the first dispatch, with the devices known and the test in flight. Without a
								// journal every dispatch renders one (rule 7 in AutomationPassJournal.h).
								if (RenderPassSnapshot())
								{
									bFirstSnapshotRendered = true;
								}
							}
							bSnapshotPending = true;
						}

						// Send it to each device
						for (int32 AddressIndex = 0; AddressIndex < ReservedDeviceIndices.Num(); ++AddressIndex)
						{
							const int32 ParticipantDeviceIndex = ReservedDeviceIndices[AddressIndex];
							const FAutomationDeviceInfo& DeviceInfo = DeviceClusterManager.GetDeviceInfo(ClusterIndex, ParticipantDeviceIndex);

							// Mark the device as busy
							FMessageAddress DeviceAddress = DeviceClusterManager.GetDeviceMessageAddress(ClusterIndex, ParticipantDeviceIndex);

							// Send the test to the device for execution!
							UE_LOGF(LogAutomationController, Log, "Sending RunTest %ls to %ls", *NextTest->GetDisplayName(), *DeviceAddress.ToString());

							const uint32 DispatchId = NextNonZero(NextDispatchId);

							FAutomationWorkerRunTests Request(ExecutionCount, AddressIndex, NextTest->GetCommand(), NextTest->GetDisplayName(),
								NextTest->GetFullTestPath(), bSendAnalytics, bPruneLogsOnSuccess, DispatchId);
							Request.ReplyHoldSeconds = GameInstanceLostTimerSeconds + ReplyHoldCheckIntervals * CheckTestIntervalSeconds;
							Request.StopThroughDispatchId = WorkerFences.FindRef(DeviceAddress);
							SendMessage(FMessageEndpoint::MakeMessage<FAutomationWorkerRunTests>(Request), FAutomationWorkerRunTests::StaticStruct(),
								DeviceAddress);

							// Track the request, keeping the report it was sent for so results land on the right test whatever the device holds by then.
							FTestRunningInfo RunningInfo(DeviceAddress, DeviceInfo.Instance, NextTest, DispatchId, ClusterIndex);
							RunningInfo.SentRequest = MoveTemp(Request);
							RunningInfo.DispatchPingSequence = PingSequence;
							TestRunningArray.Add(MoveTemp(RunningInfo));
						}

						NextTest->ResetNetworkCommandResponses();
					}
				}
			}
		}
		else
		{
			// At least one device is still working
			bAllTestsCompleted = false;
		}
	}

	// Ensure any tests we have attempted to run on this pass had enough participants to successfully run.
	for ( int32 TestIndex = 0; TestIndex < TestsRunThisPass.Num(); TestIndex++ )
	{
		IAutomationReportPtr CurrentTest = TestsRunThisPass[TestIndex];

		if ( CurrentTest->GetNumDevicesRunningTest() != CurrentTest->GetNumParticipantsRequired() )
		{
			// Counted against the devices that can actually take work, as the selection loop skips retired ones. Counting those too
			// would leave the test reserved on the devices it did get, never dispatched, and never released.
			const int32 AvailableDevices = DeviceClusterManager.GetNumActiveDevicesInCluster(ClusterIndex);
			if ( AvailableDevices < CurrentTest->GetNumParticipantsRequired() )
			{
				FAutomationTestResults TestResults;
				TestResults.State = EAutomationState::Skipped;
				TestResults.AddEvent(FAutomationEvent(EAutomationEventType::Warning, FString::Printf(TEXT("Skipped because the test needed %d devices to participate, Only had %d available."), CurrentTest->GetNumParticipantsRequired(), AvailableDevices)));

				SetTestResults(CurrentTest, ClusterIndex, TestResults);
				CollectTestResults(CurrentTest, TestResults);
				DeviceClusterManager.ResetAllDevicesRunningTest(ClusterIndex, CurrentTest);
			}
		}
	}

	//Check to see if we finished a pass
	if ( bAllTestsCompleted && CurrentTestPass < NumTestPasses - 1 )
	{
		CurrentTestPass++;
		ReportManager.SetCurrentTestPass(CurrentTestPass);
		bAllTestsCompleted = false;
	}
}


void FAutomationControllerManager::Startup()
{
	MessageEndpoint = FMessageEndpoint::Builder("FAutomationControllerModule")
		.Handling<FAutomationWorkerFindWorkersResponse>(this, &FAutomationControllerManager::HandleFindWorkersResponseMessage)
		.Handling<FAutomationWorkerPong>(this, &FAutomationControllerManager::HandlePongMessage)
		.Handling<FAutomationWorkerRequestNextNetworkCommand>(this, &FAutomationControllerManager::HandleRequestNextNetworkCommandMessage)
		.Handling<FAutomationWorkerRequestTestsReplyComplete>(this, &FAutomationControllerManager::HandleRequestTestsReplyCompleteMessage)
		.Handling<FAutomationWorkerRunTestsReply>(this, &FAutomationControllerManager::HandleRunTestsReplyMessage)
		.Handling<FAutomationWorkerScreenImage>(this, &FAutomationControllerManager::HandleReceivedScreenShot)
		.Handling<FAutomationWorkerImageComparisonResults>(this, &FAutomationControllerManager::HandleReceivedComparisonResult)
		.Handling<FAutomationWorkerTestDataRequest>(this, &FAutomationControllerManager::HandleTestDataRequest)
		.Handling<FAutomationWorkerWorkerOffline>(this, &FAutomationControllerManager::HandleWorkerOfflineMessage)
		.Handling<FAutomationWorkerTelemetryData>(this, &FAutomationControllerManager::HandleReceivedTelemetryData);

	if ( MessageEndpoint.IsValid() )
	{
		MessageEndpoint->Subscribe<FAutomationWorkerWorkerOffline>();
	}

	ClusterDistributionMask = 0;
	ExecutionCount = 0;
	bDeveloperDirectoryIncluded = false;
	RequestedTestFlags = EAutomationTestFlags::SmokeFilter | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::ProductFilter | EAutomationTestFlags::PerfFilter;

	NumTestPasses = 1;

	//Default to machine name
	DeviceGroupFlags = 0;
	ToggleDeviceGroupFlag(EAutomationDeviceGroupTypes::MachineName);
}

void FAutomationControllerManager::Shutdown()
{
	PassJournal.Close();
	MessageEndpoint.Reset();
	ShutdownDelegate.Broadcast();
	RemoveCallbacks();
}

void FAutomationControllerManager::RemoveCallbacks()
{
	ShutdownDelegate.Clear();
	TestsAvailableDelegate.Clear();
	TestsRefreshedDelegate.Clear();
	TestsCompleteDelegate.Clear();
	TestReportGeneratedDelegate.Clear();
}

void FAutomationControllerManager::SetTestNames(const FGuid& AutomationWorkerInstanceId, TArray<FAutomationTestInfo>& TestInfo)
{
	int32 DeviceClusterIndex = INDEX_NONE;
	int32 DeviceIndex = INDEX_NONE;

	// Find the device that requested these tests
	if ( DeviceClusterManager.FindDevice(AutomationWorkerInstanceId, DeviceClusterIndex, DeviceIndex) )
	{
		// Sort tests by display name
		struct FCompareAutomationTestInfo
		{
			FORCEINLINE bool operator()(const FAutomationTestInfo& A, const FAutomationTestInfo& B) const
			{
				return A.GetDisplayName() < B.GetDisplayName();
			}
		};

		TestInfo.Sort(FCompareAutomationTestInfo());

		// Add each test to the collection
		for ( int32 TestIndex = 0; TestIndex < TestInfo.Num(); ++TestIndex )
		{
			// Ensure our test exists. If not, add it
			ReportManager.EnsureReportExists(TestInfo[TestIndex], DeviceClusterIndex, NumTestPasses);
		}
	}
	else
	{
		//todo automation - make sure to report error if the device was not discovered correctly
	}

	// Note the response
	RefreshTestResponses++;

	// If we have received all the responses we expect to
	if ( RefreshTestResponses == DeviceClusterManager.GetNumClusters() )
	{
		TestsRefreshedDelegate.Broadcast();
	}
}

void FAutomationControllerManager::ProcessResults()
{
	bHasErrors = false;
	bHasWarning = false;
	bHasLogs = false;

	ReportsWithErrorsCount = 0;
	ErrorTotal = 0;

	TArray< TSharedPtr< IAutomationReport > > TestReports = GetEnabledReports();

	if ( TestReports.Num() )
	{
		bTestResultsAvailable = true;

		for ( int32 Index = 0; Index < TestReports.Num(); Index++ )
		{
			CheckChildResult(TestReports[Index]);
		}
	}

	if ( JsonTestPassResults.IsRequired )
	{
		UE_LOGF(LogAutomationController, Display, "Exporting Automation Report.");

		FAutomatedTestPassResults SerializedPassResults = JsonTestPassResults;

		if (bSortTestsByFailure)
		{
			// Sort result by failure to improve readability (disabled by default)
			SerializedPassResults.Tests.StableSort([](const FAutomatedTestResult& A, const FAutomatedTestResult& B) {
				if (A.GetErrorTotal() > 0)
				{
					if (B.GetErrorTotal() > 0)
						return (A.FullTestPath < B.FullTestPath);
					else
						return true;
				}
				else if (B.GetErrorTotal() > 0)
				{
					return false;
				}

				if (A.State == EAutomationState::Skipped)
				{
					if (B.State == EAutomationState::Skipped)
						return  (A.FullTestPath < B.FullTestPath);
					else
						return true;
				}
				else if (B.State == EAutomationState::Skipped)
				{
					return false;
				}

				if (A.GetWarningTotal() > 0)
				{
					if (B.GetWarningTotal() > 0)
						return (A.FullTestPath < B.FullTestPath);
					else
						return true;
				}
				else if (B.GetWarningTotal() > 0)
				{
					return false;
				}

				return A.FullTestPath < B.FullTestPath;
			});
		}

		if (bRequiresReportGeneration)
		{
			// Generate Json
			FString Json;
			SerializedPassResults.JournalSeq = PassJournal.GetLastSeq();
			if (GenerateJsonTestPassSummary(SerializedPassResults, Json))
			{
				if (!ReportExportPath.IsEmpty())
				{
					FDateTime StepTime = FDateTime::Now();
					UE_LOGF(LogAutomationController, Log, "Writing reports to %ls...", *ReportExportPath);

					if (SaveJsonTestPassSummary(Json))
					{
						PassJournal.WriteSnapshot(TEXT("index.json"));
						if (bJournalFaulted)
						{
							// A journal file still at the path is set aside, as after every render (rule 7 in AutomationPassJournal.h).
							PassJournal.Abandon();
						}
					}
					UE_LOGF(LogAutomationController, Log, "Exported report to '%ls' in %.02f Seconds", *ReportExportPath, (FDateTime::Now() - StepTime).GetTotalSeconds());
				}

				if (TestReportGeneratedDelegate.IsBound())
				{
					BroadcastJsonTestPassSummary(Json);
				}
			}
			else
			{
				UE_LOGF(LogAutomationController, Error, "Failed to serialize test results into json. No test results report can be generated.");
			}
		}

		if (!ReportURLPath.IsEmpty())
		{
			UE_LOGF(LogAutomationController, Display, "Report can be viewed in a browser at '%ls'", DeveloperReportUrl.IsEmpty() ? *ReportURLPath : *DeveloperReportUrl);

			if (!DeveloperReportUrl.IsEmpty())
			{
				UE_LOGF(LogAutomationController, Display, "Launching Report URL %ls.", *DeveloperReportUrl);

				FPlatformProcess::LaunchURL(*DeveloperReportUrl, nullptr, nullptr);
			}
		}

		UE_LOGF(LogAutomationController, Display, "Report can be opened in the editor at '%ls'", ReportExportPath.IsEmpty() ? *FPaths::ConvertRelativePathToFull(FPaths::AutomationReportsDir()) : *ReportExportPath);
	}

	// Then clean our array for the next pass.
	PassJournal.Close();
	JsonTestPassResults.ClearAllEntries();
	// A snapshot still pending from the last result must not render the cleared state over the final report.
	bSnapshotPending = false;

	SetControllerStatus(EAutomationControllerModuleState::Ready);
}

void FAutomationControllerManager::CheckChildResult(TSharedPtr<IAutomationReport> InReport)
{
	TArray<TSharedPtr<IAutomationReport> >& ChildReports = InReport->GetChildReports();

	if ( ChildReports.Num() > 0 )
	{
		for ( int32 Index = 0; Index < ChildReports.Num(); Index++ )
		{
			CheckChildResult(ChildReports[Index]);
		}
	}
	else if ( ( bHasErrors && bHasWarning && bHasLogs ) == false && InReport->IsEnabled() )
	{
		for ( int32 ClusterIndex = 0; ClusterIndex < GetNumDeviceClusters(); ++ClusterIndex )
		{
			FAutomationTestResults TestResults = InReport->GetResults(ClusterIndex, CurrentTestPass);

			if ( TestResults.GetErrorTotal() > 0 )
			{
				bHasErrors = true;
			}
			if ( TestResults.GetWarningTotal() )
			{
				bHasWarning = true;
			}
			if ( TestResults.GetLogTotal() )
			{
				bHasLogs = true;
			}
		}
	}

	if ( ChildReports.Num() == 0 && InReport->IsEnabled() )
	{
		int32 ClustersWithErrors = 0;
		for ( int32 ClusterIndex = 0; ClusterIndex < GetNumDeviceClusters(); ++ClusterIndex )
		{
			const FAutomationTestResults& TestResults = InReport->GetResults(ClusterIndex, CurrentTestPass);

			ClustersWithErrors += (TestResults.GetErrorTotal() > 0);
			ErrorTotal += TestResults.GetErrorTotal();
		}
		ReportsWithErrorsCount += (ClustersWithErrors > 0);
	}
}

void FAutomationControllerManager::SetControllerStatus(EAutomationControllerModuleState::Type InAutomationTestState)
{
	if ( InAutomationTestState != AutomationTestState )
	{
		// Inform the UI if the test state has changed
		AutomationTestState = InAutomationTestState;
		TestsAvailableDelegate.Broadcast(AutomationTestState);
	}
}

int32 FAutomationControllerManager::FindTestRunningIndex(uint32 InDispatchId) const
{
	if (InDispatchId == 0)
	{
		return INDEX_NONE;
	}

	for ( int32 Index = 0; Index < TestRunningArray.Num(); Index++ )
	{
		if ( TestRunningArray[Index].DispatchId == InDispatchId )
		{
			return Index;
		}
	}

	return INDEX_NONE;
}

void FAutomationControllerManager::RemoveTestRunningByInstance(const FGuid& OwnerInstanceId)
{
	for ( int32 Index = 0; Index < TestRunningArray.Num(); Index++ )
	{
		if ( TestRunningArray[Index].OwnerInstanceId == OwnerInstanceId )
		{
			TestRunningArray.RemoveAt(Index);
			break;
		}
	}
}

uint32 FAutomationControllerManager::FindDispatchIdForWorker(const FMessageAddress& WorkerAddress, const TSharedPtr<IAutomationReport>& Report) const
{
	for (const FTestRunningInfo& RunningInfo : TestRunningArray)
	{
		if (RunningInfo.OwnerMessageAddress == WorkerAddress && RunningInfo.OwnerReport == Report)
		{
			return RunningInfo.DispatchId;
		}
	}
	return 0;
}

void FAutomationControllerManager::RemoveTestRunning(uint32 InDispatchId)
{
	// Keyed on the request: a device can hold a second one by the time the first replies, and removing by device drops the wrong entry.
	const int32 Index = FindTestRunningIndex(InDispatchId);
	if (Index != INDEX_NONE)
	{
		TestRunningArray.RemoveAt(Index);
	}
}

void FAutomationControllerManager::AddPingResult(const FGuid& ResponderInstanceId)
{
	for ( int32 Index = 0; Index < TestRunningArray.Num(); Index++ )
	{
		if (TestRunningArray[Index].OwnerInstanceId == ResponderInstanceId)
		{
			TestRunningArray[Index].LastPingTime = 0;
			break;
		}
	}
}

void FAutomationControllerManager::ResetDevicePingTimes()
{
	for ( int32 Index = 0; Index < TestRunningArray.Num(); Index++ )
	{
		TestRunningArray[Index].LastPingTime = 0;
	}
}

void FAutomationControllerManager::FailRunningRequest(const int32 Index, const FString& Reason)
{
	// Copied out first, as the entry is dropped at the end.
	const FGuid OwnerInstanceId = TestRunningArray[Index].OwnerInstanceId;
	const int32 ClusterIndex = TestRunningArray[Index].ClusterIndex;

	// The request records its own report, which stays right even if the device has moved on.
	TSharedPtr<IAutomationReport> Report = TestRunningArray[Index].OwnerReport;
	check(Report.IsValid());

	bHasErrors = true;

	++ReportsWithErrorsCount;
	++ErrorTotal;

	int32 FoundClusterIndex = INDEX_NONE;
	int32 DeviceIndex = INDEX_NONE;
	const bool bDeviceKnown = DeviceClusterManager.FindDevice(OwnerInstanceId, FoundClusterIndex, DeviceIndex);

	FAutomationTestResults TestResults;
	TestResults.State = EAutomationState::Fail;
	FString DeviceName = TEXT("unknown");
	if (bDeviceKnown)
	{
		TestResults.GameInstance = DeviceClusterManager.GetClusterGameInstanceId(FoundClusterIndex, DeviceIndex).ToString();
		DeviceName = DeviceClusterManager.GetClusterDeviceName(FoundClusterIndex, DeviceIndex);
	}
	// ReportAutomationResult below logs these against the test, so they are not logged again here.
	TestResults.AddEvent(FAutomationEvent(EAutomationEventType::Error, Reason));
	TestResults.AddEvent(FAutomationEvent(EAutomationEventType::Info, FString::Printf(TEXT("Device: %s"), *DeviceName)));

	// Set the results
	SetTestResults(Report, ClusterIndex, TestResults);
	bTestResultsAvailable = true;

	const FAutomationTestResults& FinalResults = Report->GetResults(ClusterIndex, CurrentTestPass);

	// Report the verdict as the reply path does; without it the failure reaches the json report but never the log.
	ReportAutomationResult(Report, ClusterIndex, CurrentTestPass);

	// Gather all of the data relevant to this test for our json reporting.
	CollectTestResults(Report, FinalResults);

	// Drop the test, as a device left holding one is never selectable again.
	if (bDeviceKnown)
	{
		DeviceClusterManager.SetTest(FoundClusterIndex, DeviceIndex, NULL);
	}

	TestRunningArray.RemoveAt(Index);
}

void FAutomationControllerManager::ResendRunningRequest(const int32 Index)
{
	FTestRunningInfo& RunningInfo = TestRunningArray[Index];
	RunningInfo.bRequestResent = true;
	// The verdict counts only pongs answering pings sent after the re-send that report the copy received, so the count starts over.
	RunningInfo.ResendPingSequence = PingSequence;
	const int32 IdlePongs = RunningInfo.NotRunningPongCount;
	RunningInfo.NotRunningPongCount = 0;

	UE_LOGF(LogAutomationController, Display, "Re-sending RunTest %ls to %ls after %d pongs without it",
		*RunningInfo.SentRequest.BeautifiedTestName, *RunningInfo.OwnerMessageAddress.ToString(), IdlePongs);
	FAutomationWorkerRunTests* Request = FMessageEndpoint::MakeMessage<FAutomationWorkerRunTests>(RunningInfo.SentRequest);
	Request->bResend = true;
	Request->StopThroughDispatchId = WorkerFences.FindRef(RunningInfo.OwnerMessageAddress);
	SendMessage(Request, FAutomationWorkerRunTests::StaticStruct(), RunningInfo.OwnerMessageAddress);
}

void FAutomationControllerManager::SendPing(const FMessageAddress& WorkerAddress)
{
	FAutomationWorkerPing* Ping = FMessageEndpoint::MakeMessage<FAutomationWorkerPing>();
	Ping->PingSequence = NextNonZero(PingSequence);
	Ping->StopThroughDispatchId = WorkerFences.FindRef(WorkerAddress);
	SendMessage(Ping, FAutomationWorkerPing::StaticStruct(), WorkerAddress);
}

uint32 FAutomationControllerManager::RaiseFence(const FMessageAddress& WorkerAddress, uint32 ThroughDispatchId)
{
	// Nothing issued yet means nothing to fence, and no entry to carry.
	if (ThroughDispatchId == 0)
	{
		return WorkerFences.FindRef(WorkerAddress);
	}
	uint32& Fence = WorkerFences.FindOrAdd(WorkerAddress);
	if (Fence == 0 || IsLaterDispatchId(ThroughDispatchId, Fence))
	{
		Fence = ThroughDispatchId;
	}
	return Fence;
}

void FAutomationControllerManager::FenceWorker(const FMessageAddress& WorkerAddress, uint32 ThroughDispatchId, bool bEndOfRun)
{
	UE_LOGF(LogAutomationController, Log, "Sending StopTests to %ls through request %u", *WorkerAddress.ToString(), ThroughDispatchId);
	FAutomationWorkerStopTests* StopMessage = FMessageEndpoint::MakeMessage<FAutomationWorkerStopTests>();
	StopMessage->bOnlyOwnRequests = true;
	StopMessage->bEndOfRun = bEndOfRun;
	StopMessage->StopThroughDispatchId = RaiseFence(WorkerAddress, ThroughDispatchId);
	SendMessage(StopMessage, FAutomationWorkerStopTests::StaticStruct(), WorkerAddress);
}

bool FAutomationControllerManager::ShouldResend(const FTestRunningInfo& RunningInfo) const
{
	// One more chance a third of the way to the verdict, so a configured count still leaves the re-send time to be answered.
	// Never for a test that needs several participants: the others have run or given up by now, so a late start would run it alone.
	return !RunningInfo.bRequestResent && RunningInfo.bWorkerReportedIdle
		&& RunningInfo.OwnerReport.IsValid() && RunningInfo.OwnerReport->GetNumParticipantsRequired() <= 1
		&& RunningInfo.SentRequest.ExecutionCount == ExecutionCount
		&& WorkersAnsweringDuplicates.Contains(RunningInfo.OwnerMessageAddress)
		&& RunningInfo.NotRunningPongCount > LostResultPongCount / 3;
}

void FAutomationControllerManager::UpdateTests()
{
	const double kIgnoreAsFrameHitchDelta = 2.0f;
	const double TickDelta = FPlatformTime::Seconds() - LastTimeUpdateTicked;

	LastTimeUpdateTicked = FPlatformTime::Seconds();

	// If this tick was very long then don't check the health of tests. If we've been blocked for a while on a load and ping responses haven't yet been processed
	// then otherwise might add a delta to the ping time that causes the test to look like it's timed out.
	if (TickDelta < kIgnoreAsFrameHitchDelta)
	{
		ProbeRetiredDevices(TickDelta);

		CheckTestTimer += TickDelta;
		if (CheckTestTimer > CheckTestIntervalSeconds)
		{
			for ( int32 Index = 0; Index < TestRunningArray.Num(); Index++ )
			{
				FTestRunningInfo& RunningInfo = TestRunningArray[Index];
				RunningInfo.LastPingTime += CheckTestTimer;
				if (RunningInfo.bRequestResent)
				{
					RunningInfo.SecondsSinceResend += CheckTestTimer;
				}

				if (ShouldResend(RunningInfo))
				{
					ResendRunningRequest(Index);
				}

				// Derived, not latched, so a pong reporting the worker running it takes it back; a re-send no pong reported received is lost too.
				const bool bResendLost = RunningInfo.bRequestResent && !RunningInfo.bResendReceived
					&& RunningInfo.PongsSinceResend > LostResultPongCount
					&& RunningInfo.SecondsSinceResend > LostResultPongCount * CheckTestIntervalSeconds;
				const bool bResultLost = RunningInfo.NotRunningPongCount > LostResultPongCount || bResendLost;
				if (RunningInfo.LastPingTime > GameInstanceLostTimerSeconds || bResultLost)
				{
					const int32 ClusterIndex = RunningInfo.ClusterIndex;
					// Looked up to retire it below; FailRunningRequest writes the verdict whether or not the device is still known.
					int32 FoundClusterIndex = INDEX_NONE;
					int32 DeviceIndex = INDEX_NONE;
					const bool bDeviceKnown = DeviceClusterManager.FindDevice(RunningInfo.OwnerInstanceId, FoundClusterIndex, DeviceIndex);

					const FString Reason = !bDeviceKnown
						? FString(TEXT("Device went offline before reporting a result"))
						: bResultLost
							? FString(RunningInfo.bStartConfirmed
								? TEXT("Device ran the test but its result never arrived")
								: TEXT("Device never ran the test and reported no result"))
							: FString::Printf(TEXT("Timeout waiting for device after %.1f seconds"), GameInstanceLostTimerSeconds);
					// A copy in flight must not run for a written verdict; an older build reads StopTests as stop-all, so gets the fence on a ping.
					if (WorkersAnsweringDuplicates.Contains(RunningInfo.OwnerMessageAddress))
					{
						FenceWorker(RunningInfo.OwnerMessageAddress, RunningInfo.DispatchId, false);
					}
					else
					{
						RaiseFence(RunningInfo.OwnerMessageAddress, RunningInfo.DispatchId);
						SendPing(RunningInfo.OwnerMessageAddress);
					}
					FailRunningRequest(Index--, Reason);

					// Only retire a device that stopped answering; one that answered but lost the request stays in service.
					if (bDeviceKnown && !bResultLost)
					{
						DeviceClusterManager.DisableDevice(FoundClusterIndex, DeviceIndex);
					}

					// With no active device left there is nothing to distribute to; otherwise only a cluster left without one leaves the mask.
					if ( DeviceClusterManager.HasActiveDevice() == false )
					{
						ClusterDistributionMask = 0;
					}
					else
					{
						UE_LOGF(LogAutomationController, Display, "Module not disabled. Keep looking.");
						if ( DeviceClusterManager.GetNumActiveDevicesInCluster(ClusterIndex) == 0 )
						{
							ClusterDistributionMask &= ~( 1 << ClusterIndex );
						}
					}
					// ProcessAvailableTasks only ends a run from a cluster still in the mask, so one whose last cluster left here ends here.
					TryCompleteTestRun();
				}
				else
				{
					SendPing(RunningInfo.OwnerMessageAddress);
				}
			}
			CheckTestTimer = 0.f;
		}
	}
	else
	{
		UE_LOGF(LogAutomationController, Log, "Ignoring very large delta of %.02f seconds in calls to FAutomationControllerManager::Tick() and not penalizing unresponsive tests", TickDelta);
	}
}

void FAutomationControllerManager::StopStartedTestSessions()
{
	int32 ClusterIndex = INDEX_NONE;
	int32 DeviceIndex = INDEX_NONE;

	// Notify the workers about stopping the session.
	TSet<FMessageAddress> Notified;
	for (const auto& WorkerInstanceId : StartedTestSessionWorkerInstanceIdSet)
	{
		if (DeviceClusterManager.FindDevice(WorkerInstanceId, ClusterIndex, DeviceIndex))
		{
			const FMessageAddress MessageAddress = DeviceClusterManager.GetDeviceMessageAddress(ClusterIndex, DeviceIndex);
			UE_LOGF(LogAutomationController, Log, "Sending StopTestSession to %ls", *MessageAddress.ToString());
			FAutomationWorkerStopTestSession* StopSession = FMessageEndpoint::MakeMessage<FAutomationWorkerStopTestSession>();
			StopSession->StopThroughDispatchId = WorkerFences.FindRef(MessageAddress);
			SendMessage(StopSession, FAutomationWorkerStopTestSession::StaticStruct(), MessageAddress);
			Notified.Add(MessageAddress);
		}
	}

	// A worker fenced during the run but found after the session started gets the same repeat, on a ping.
	for (const TPair<FMessageAddress, uint32>& Fence : WorkerFences)
	{
		if (!Notified.Contains(Fence.Key))
		{
			SendPing(Fence.Key);
		}
	}
}

void FAutomationControllerManager::SendMessage(FAutomationWorkerMessageBase* Message, UScriptStruct* TypeInfo, const FMessageAddress& ControllerAddress)
{
	check(nullptr != Message);

	Message->InstanceId = FApp::GetInstanceId();
	MessageEndpoint->Send(
		Message,
		TypeInfo,
		EMessageFlags::Reliable, // Enables UdpMessaging acknowledges and retransmits; TcpMessaging ignores the flag.
		nullptr,
		TArrayBuilder<FMessageAddress>().Add(ControllerAddress),
		FTimespan::Zero(),
		FDateTime::MaxValue());
}

const bool FAutomationControllerManager::ExportReport(uint32 FileExportTypeMask)
{
	return ReportManager.ExportReport(FileExportTypeMask, GetNumDeviceClusters());
}

bool FAutomationControllerManager::IsTestRunnable(IAutomationReportPtr InReport) const
{
	bool bIsRunnable = false;

	for ( int32 ClusterIndex = 0; ClusterIndex < GetNumDeviceClusters(); ++ClusterIndex )
	{
		if ( InReport->IsSupported(ClusterIndex) )
		{
			if ( GetNumDevicesInCluster(ClusterIndex) >= InReport->GetNumParticipantsRequired() )
			{
				bIsRunnable = true;
				break;
			}
		}
	}

	return bIsRunnable;
}

/* FAutomationControllerModule callbacks
 *****************************************************************************/

void FAutomationControllerManager::HandleFindWorkersResponseMessage(const FAutomationWorkerFindWorkersResponse& Message, const TSharedRef<IMessageContext>& Context)
{
	UE_LOGF(LogAutomationController, Log, "Received FindWorkersResponseMessage from %ls", *Context->GetSender().ToString());

	if ( Message.SessionId == ActiveSessionId )
	{
		DeviceClusterManager.AddDeviceFromMessage(Context->GetSender(), Message, DeviceGroupFlags);
	}

	if (AutomationTestState == EAutomationControllerModuleState::Running)
	{
		UE_LOGF(LogAutomationController, Verbose, "Already running test. Don't request tests from %ls", *Context->GetSender().ToString());
		return;
	}

	RequestTests();

	SetControllerStatus(EAutomationControllerModuleState::Ready);
}

void FAutomationControllerManager::ProbeRetiredDevices( const double DeltaSeconds )
{
	// Nothing else pings a retired device, so without this one that recovers stays silent and can never be brought back.
	if (!IsDistributingTests())
	{
		return;
	}

	TimeSinceRetiredDeviceProbe += DeltaSeconds;
	if (TimeSinceRetiredDeviceProbe < RetiredDeviceProbeIntervalSeconds)
	{
		return;
	}

	TimeSinceRetiredDeviceProbe = 0;

	for ( int32 ClusterIndex = 0; ClusterIndex < DeviceClusterManager.GetNumClusters(); ++ClusterIndex )
	{
		const int32 NumDevices = DeviceClusterManager.GetNumDevicesInCluster(ClusterIndex);
		for ( int32 DeviceIndex = 0; DeviceIndex < NumDevices; ++DeviceIndex )
		{
			if (!DeviceClusterManager.DeviceEnabled(ClusterIndex, DeviceIndex))
			{
				SendPing(DeviceClusterManager.GetDeviceMessageAddress(ClusterIndex, DeviceIndex));
			}
		}
	}
}

void FAutomationControllerManager::HandlePongMessage( const FAutomationWorkerPong& Message, const TSharedRef<IMessageContext>& Context )
{
	DeviceClusterManager.UpdateDeviceFromMessage(Context->GetSender(), Message);
	AddPingResult(Message.InstanceId);

	// From the worker's own declaration, not from seeing it run something: one whose first request was lost never runs anything.
	if (Message.bReportsDispatchId)
	{
		WorkersReportingDispatchId.Add(Context->GetSender());
	}
	if (Message.bAnswersDuplicateRequests)
	{
		WorkersAnsweringDuplicates.Add(Context->GetSender());
	}

	// A request the worker keeps saying it is not running has no result coming, and its pings hold the lost-instance timeout off.
	const bool bWorkerReportsRequests = WorkersReportingDispatchId.Contains(Context->GetSender());
	for ( int32 Index = 0; Index < TestRunningArray.Num(); Index++ )
	{
		FTestRunningInfo& RunningInfo = TestRunningArray[Index];
		if (RunningInfo.OwnerMessageAddress != Context->GetSender())
		{
			continue;
		}
		// A pong answering a ping sent before this request went out says nothing about it, late as it may arrive; one answering a ping sent
		// before the re-send says nothing about the re-send.
		if (Message.PingSequence != 0 && !IsLaterDispatchId(Message.PingSequence, RunningInfo.DispatchPingSequence))
		{
			continue;
		}
		// Pongs are read in ping order: one overtaken in transit by a later pong is stale and says nothing newer than what is known.
		if (Message.PingSequence != 0)
		{
			if (RunningInfo.LastPongPingSequence != 0 && !IsLaterDispatchId(Message.PingSequence, RunningInfo.LastPongPingSequence))
			{
				continue;
			}
			RunningInfo.LastPongPingSequence = Message.PingSequence;
		}
		const bool bBeforeResend = RunningInfo.bRequestResent && Message.PingSequence != 0
			&& !IsLaterDispatchId(Message.PingSequence, RunningInfo.ResendPingSequence);
		// Named as this controller's own: dispatch ids are per controller, so another's can collide with it.
		const bool bRunningThisRequest = RunningInfo.DispatchId == Message.CurrentDispatchId
			&& (Message.bRunningYourRequest || !Message.bAnswersDuplicateRequests);
		if (bRunningThisRequest)
		{
			RunningInfo.bStartConfirmed = true;
			RunningInfo.bWorkerReportedIdle = false;
			RunningInfo.NotRunningPongCount = 0;
			// Running it takes the lost-re-send conclusion back as well, from the first pong after the re-send that says so.
			if (!bBeforeResend)
			{
				RunningInfo.PongsSinceResend = 0;
				RunningInfo.SecondsSinceResend = 0.0;
			}
		}
		else if (bWorkerReportsRequests)
		{
			// A finished request whose reply never arrived still counts toward the re-send, which the worker answers from that reply.
			RunningInfo.bStartConfirmed |= RunningInfo.DispatchId == Message.LastCompletedDispatchId;
			RunningInfo.bWorkerReportedIdle = !Message.bRunningATest;
			if (RunningInfo.bRequestResent)
			{
				// After the re-send only a pong reporting the copy received counts.
				if (bBeforeResend)
				{
					continue;
				}
				RunningInfo.PongsSinceResend++;
				const bool bReceived = Message.bLastReceivedWasResend && Message.LastReceivedDispatchId != 0
					&& !IsLaterDispatchId(RunningInfo.DispatchId, Message.LastReceivedDispatchId);
				RunningInfo.bResendReceived |= bReceived;
				if (!bReceived)
				{
					continue;
				}
			}
			RunningInfo.NotRunningPongCount++;
		}
	}

	// Back to work only when a build that can answer reports itself idle: zero means idle or busy for one that cannot, and handing it
	// another test puts two on it at once. Gated on distribution so an idle pong after the run has finished does not re-arm a cluster.
	if (Message.bReportsDispatchId && Message.CurrentDispatchId == 0 && IsDistributingTests())
	{
		int32 ClusterIndex = INDEX_NONE;
		int32 DeviceIndex = INDEX_NONE;
		if (DeviceClusterManager.FindDevice(Message.InstanceId, ClusterIndex, DeviceIndex)
			&& DeviceClusterManager.EnableDevice(ClusterIndex, DeviceIndex))
		{
			// Nothing else ever restores a cluster bit, so the device would be available but never asked to do anything.
			ClusterDistributionMask |= (1 << ClusterIndex);

			const FString DeviceName = DeviceClusterManager.GetClusterDeviceName(ClusterIndex, DeviceIndex);
			UE_LOGF(LogAutomationController, Display, "Returning idle device %ls to service after it answered a ping again.", *DeviceName);
		}
	}
}

void FAutomationControllerManager::HandleReceivedScreenShot(const FAutomationWorkerScreenImage& Message, const TSharedRef<IMessageContext>& Context)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AutomationController_ReceivedScreenShot);
	UE_LOGF(LogAutomationController, Log, "ReceivedScreenShot for %ls (%dx%d) from %ls", *Message.Metadata.TestName, Message.Metadata.Width, Message.Metadata.Height, *Context->GetSender().ToString());
	DeviceClusterManager.UpdateDeviceFromMessage(Context->GetSender(), Message);

	bool bTree = true;

	FString OutputSubFolder = FPaths::Combine(Message.Metadata.Context, Message.Metadata.ScreenShotName);
	FString OutputFolder = FPaths::Combine(FPaths::AutomationTransientDir(), FPaths::GetPath(Message.ScreenShotName));

	FString IncomingFileName = FPaths::Combine(OutputFolder,FPaths::GetCleanFilename(Message.ScreenShotName));
	FString TraceFileName = FPaths::ChangeExtension(IncomingFileName, TEXT(".rdc"));

	FString DirectoryPath = FPaths::GetPath(IncomingFileName);

	if (!IFileManager::Get().MakeDirectory(*DirectoryPath, bTree))
	{
		UE_LOGF(LogAutomationController, Error, "Failed to create directory %ls for incoming screenshot", *DirectoryPath);
		return;
	}
	
	if (!FFileHelper::SaveArrayToFile(Message.ScreenImage, *IncomingFileName))
	{
		uint32 WriteErrorCode = FPlatformMisc::GetLastError();
		TCHAR WriteErrorBuffer[2048];
		FPlatformMisc::GetSystemErrorMessage(WriteErrorBuffer, 2048, WriteErrorCode);
		UE_LOGF(LogAutomationController, Warning, "Fail to save screenshot to %ls. WriteError: %u (%ls)", *IncomingFileName, WriteErrorCode, WriteErrorBuffer);
		return;
	}

	if (Message.FrameTrace.Num() > 0)
	{
		if (!FFileHelper::SaveArrayToFile(Message.FrameTrace, *TraceFileName))
		{
			uint32 WriteErrorCode = FPlatformMisc::GetLastError();
			TCHAR WriteErrorBuffer[2048];
			FPlatformMisc::GetSystemErrorMessage(WriteErrorBuffer, 2048, WriteErrorCode);
			UE_LOGF(LogAutomationController, Warning, "Faild to save frame trace to %ls. WriteError: %u (%ls)", *TraceFileName, WriteErrorCode, WriteErrorBuffer);
		}
	}

	// TODO Automation There is identical code in, Engine\Source\Runtime\AutomationWorker\Private\AutomationWorkerModule.cpp,
	// need to move this code into common area.

	FString Json;
	if ( FJsonObjectConverter::UStructToJsonObjectString(Message.Metadata, Json) )
	{
		FString MetadataPath = FPaths::ChangeExtension(IncomingFileName, TEXT("json"));
		FFileHelper::SaveStringToFile(Json, *MetadataPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	// compare the incoming image and throw it away afterwards (note - there will be a copy in the report)
	TSharedRef<FComparisonEntry> Comparison = MakeShareable(new FComparisonEntry());
	Comparison->Sender = Context->GetSender();
	Comparison->InstanceId = Message.InstanceId;
	Comparison->DispatchId = Message.DispatchId;
	Comparison->PendingComparison = ScreenshotManager->CompareScreenshotAsync(IncomingFileName, Message.Metadata, EScreenShotCompareOptions::DiscardImage);

	ComparisonQueue.Enqueue(Comparison);
}

void FAutomationControllerManager::HandleReceivedComparisonResult(const FAutomationWorkerImageComparisonResults& Message, const TSharedRef<IMessageContext>& Context)
{
	DeviceClusterManager.UpdateDeviceFromMessage(Context->GetSender(), Message);
	ReportImageComparisonResult(Message);
}

void FAutomationControllerManager::HandleTestDataRequest(const FAutomationWorkerTestDataRequest& Message, const TSharedRef<IMessageContext>& Context)
{
	UE_LOGF(LogAutomationController, Log, "Received TestDataRequest from %ls", *Context->GetSender().ToString());
	DeviceClusterManager.UpdateDeviceFromMessage(Context->GetSender(), Message);

	const FString TestDataRoot = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / TEXT("Test"));
	const FString DataFile = Message.DataType / Message.DataPlatform / Message.DataTestName / Message.DataName + TEXT(".json");
	const FString DataFullPath = TestDataRoot / DataFile;

	// Generate the folder for the data if it doesn't exist.
	const bool bTree = true;
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(DataFile), bTree);

	bool bIsNew = true;
	FString ResponseJsonData = Message.JsonData;

	if ( FPaths::FileExists(DataFullPath) )
	{
		if ( FFileHelper::LoadFileToString(ResponseJsonData, *DataFullPath) )
		{
			bIsNew = false;
		}
		else
		{
			// TODO Error
		}
	}

	if ( bIsNew )
	{

		FString IncomingTestData = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("Data/"), DataFile);

		if ( FFileHelper::SaveStringToFile(Message.JsonData, *IncomingTestData) )
		{
			//TODO Anything extra to do here?
		}
		else
		{
			//TODO What do we do if this fails?
		}
	}

	FAutomationWorkerTestDataResponse* ResponseMessage = FMessageEndpoint::MakeMessage<FAutomationWorkerTestDataResponse>();
	ResponseMessage->bIsNew = bIsNew;
	ResponseMessage->JsonData = ResponseJsonData;

	SendMessage(ResponseMessage, ResponseMessage->StaticStruct(), Context->GetSender());
}

void FAutomationControllerManager::HandlePerformanceDataRequest(const FAutomationWorkerPerformanceDataRequest& Message, const TSharedRef<IMessageContext>& Context)
{
	//TODO Read/Performance data.
	UE_LOGF(LogAutomationController, Log, "Received PerformanceDataRequest from %ls", *Context->GetSender().ToString());

	FAutomationWorkerPerformanceDataResponse* ResponseMessage = FMessageEndpoint::MakeMessage<FAutomationWorkerPerformanceDataResponse>();
	ResponseMessage->bSuccess = true;
	ResponseMessage->ErrorMessage = TEXT("");

	SendMessage(ResponseMessage, ResponseMessage->StaticStruct(), Context->GetSender());
}

void FAutomationControllerManager::HandleRequestNextNetworkCommandMessage(const FAutomationWorkerRequestNextNetworkCommand& Message, const TSharedRef<IMessageContext>& Context)
{
	UE_LOGF(LogAutomationController, Log, "Received RequestNextNetworkCommandMessage from %ls", *Context->GetSender().ToString());
	DeviceClusterManager.UpdateDeviceFromMessage(Context->GetSender(), Message);

	// Harvest iteration of running the tests this result came from (stops stale results from being committed to subsequent runs)
	if ( Message.ExecutionCount == ExecutionCount )
	{
		// Find the device id for the address
		int32 ClusterIndex;
		int32 DeviceIndex;

		// A worker that went offline is removed from its cluster, so a message still in flight from it cannot assume it is there.
		if (!DeviceClusterManager.FindDevice(Message.InstanceId, ClusterIndex, DeviceIndex))
		{
			return;
		}

		// Count this against the test it came from; crediting whatever the device holds now would advance a test on an unrelated response.
		const int32 RunningIndex = FindTestRunningIndex(Message.DispatchId);
		if (Message.DispatchId != 0 && RunningIndex == INDEX_NONE)
		{
			UE_LOGF(LogAutomationController, Warning, "Ignoring a network command response for a test the controller is no longer running");
			return;
		}

		// A worker that cannot name the request falls back to the device's current test, as this did before.
		TSharedPtr<IAutomationReport> Report = RunningIndex != INDEX_NONE
			? TestRunningArray[RunningIndex].OwnerReport
			: DeviceClusterManager.GetTest(ClusterIndex, DeviceIndex);
		if (!Report.IsValid())
		{
			return;
		}

		// Increment network command responses
		bool bAllResponsesReceived = Report->IncrementNetworkCommandResponses();

		// Test if we've accumulated all responses AND this was the result for the round of test running AND we're still running tests
		if ( bAllResponsesReceived && ( ClusterDistributionMask & ( 1 << ClusterIndex ) ) )
		{
			// Reset the counter
			Report->ResetNetworkCommandResponses();

			// For every device in this networked test
			TArray<FMessageAddress> DeviceAddresses = DeviceClusterManager.GetDevicesReservedForTest(ClusterIndex, Report);
			check(DeviceAddresses.Num() == Report->GetNumParticipantsRequired());

			// Send it to each device
			for ( int32 AddressIndex = 0; AddressIndex < DeviceAddresses.Num(); ++AddressIndex )
			{
				//send "next command message" to worker
				FAutomationWorkerNextNetworkCommandReply* NextCommand = FMessageEndpoint::MakeMessage<FAutomationWorkerNextNetworkCommandReply>();
				NextCommand->DispatchId = FindDispatchIdForWorker(DeviceAddresses[AddressIndex], Report);
				SendMessage(NextCommand, FAutomationWorkerNextNetworkCommandReply::StaticStruct(), DeviceAddresses[AddressIndex]);
			}
		}
	}
}

void FAutomationControllerManager::HandleRequestTestsReplyCompleteMessage(const FAutomationWorkerRequestTestsReplyComplete& Message, const TSharedRef<IMessageContext>& Context)
{
	UE_LOGF(LogAutomationController, Log, "Received RequestTestsReplyCompleteMessage from %ls", *Context->GetSender().ToString());
	DeviceClusterManager.UpdateDeviceFromMessage(Context->GetSender(), Message);

	LLM_SCOPE_BYNAME(TEXT("AutomationTest/Controller"));
	TArray<FAutomationTestInfo> TestInfo;
	TestInfo.Reset(Message.Tests.Num());
	for (const FAutomationWorkerSingleTestReply& SingleTestReply : Message.Tests)
	{
		FAutomationTestInfo NewTest = SingleTestReply.GetTestInfo();
		TestInfo.Add(NewTest);
	}

	UE_LOGF(LogAutomationController, Log, "%d tests available on %ls", TestInfo.Num(), *Context->GetSender().ToString());

	SetTestNames(Message.InstanceId, TestInfo);
}

void FAutomationControllerManager::HandleReceivedTelemetryData(const FAutomationWorkerTelemetryData& Message, const TSharedRef<IMessageContext>& Context)
{
	DeviceClusterManager.UpdateDeviceFromMessage(Context->GetSender(), Message);
	FAutomationTelemetry::HandleAddTelemetry(Message);
}

void FAutomationControllerManager::ReportAutomationResult(const TSharedPtr<IAutomationReport> InReport, int32 ClusterIndex, int32 PassIndex)
{

	FName CategoryName = "LogAutomationController";
#if WITH_EDITOR
	FMessageLog AutomationEditorLog("AutomationTestingLog");
	// we log these messages ourselves for non-editor platforms so suppress this.
	AutomationEditorLog.SuppressLoggingToOutputLog(true);
	AutomationEditorLog.Open();
#endif

	const FAutomationTestResults& Results = InReport->GetResults(ClusterIndex, PassIndex);
	const FString StateString = AutomationStateToString(Results.State);

	// write results to editor panel
#if WITH_EDITOR
	FFormatNamedArguments Arguments;
	Arguments.Add(TEXT("TestName"), FText::FromString(InReport->GetFullTestPath()));
	Arguments.Add(TEXT("Result"), FText::FromString(StateString));
	TSharedRef<FTextToken> Token = FTextToken::Create(FText::Format(LOCTEXT("TestSuccessOrFailure", "Test '{TestName}' completed with result '{Result}'"), Arguments));
	
	if (Results.State == EAutomationState::Success)
	{
		AutomationEditorLog.Info()->AddToken(Token);
	}
	else if (Results.State == EAutomationState::Skipped)
	{
		AutomationEditorLog.Warning()->AddToken(Token);
	}
	else
	{
		AutomationEditorLog.Error()->AddToken(Token);
	}
#endif

	// Now log
	FUtf8String ResultString = FUtf8String::Printf(AutomationStateFormat, *StateString, *InReport->GetDisplayName(), *InReport->GetFullTestPath());
	if (Results.State == EAutomationState::Fail)
	{
		UE_LOGF(LogAutomationController, Error, "%s", *ResultString);
	}
	else
	{
		UE_LOGF(LogAutomationController, Display, "%s", *ResultString);
	}

	// bracket these for easy parsing
	UE_LOGF(LogAutomationController, Log, BeginEventsFormat, *InReport->GetFullTestPath());

	for (const FAutomationExecutionEntry& Entry : Results.GetEntries())
	{
#if WITH_EDITOR
		TSharedRef<FTextToken> TextToken = FTextToken::Create(FText::FromString(Entry.ToStringFormattedEditorLog()), false);
#endif
		switch (Entry.Event.Type)
		{
		case EAutomationEventType::Info:
			UE_LOGF(LogAutomationController, Log, "%ls", *Entry.ToString());
#if WITH_EDITOR
			AutomationEditorLog.Info()->AddToken(TextToken);
#endif
			break;
		case EAutomationEventType::Warning:
			UE_LOGF(LogAutomationController, Warning, "%ls", *Entry.ToString());
#if WITH_EDITOR
			AutomationEditorLog.Warning()->AddToken(TextToken);
#endif
			break;
		case EAutomationEventType::Error:
			UE_LOGF(LogAutomationController, Error, "%ls", *Entry.ToString());
#if WITH_EDITOR
			AutomationEditorLog.Error()->AddToken(TextToken);
#endif
			break;
		}
	}

	UE_LOGF(LogAutomationController, Log, EndEventsFormat, *InReport->GetFullTestPath());

	#undef AutomationSuccessFormat
	#undef AutomationFailureFormat
	#undef BeginEventsFormat
	#undef EndEventsFormat
}


void FAutomationControllerManager::HandleRunTestsReplyMessage(const FAutomationWorkerRunTestsReply& Message, const TSharedRef<IMessageContext>& Context)
{
	DeviceClusterManager.UpdateDeviceFromMessage(Context->GetSender(), Message);

	// If we should commit these results
	if ( Message.ExecutionCount == ExecutionCount )
	{
		// ExecutionCount is the same for every test in a run, so only DispatchId says which request this answers. Older workers leave it unset.
		const int32 RunningIndex = FindTestRunningIndex(Message.DispatchId);
		if (Message.DispatchId != 0 && RunningIndex == INDEX_NONE)
		{
			// Already given up on: committing would write onto whatever the device holds now, and freeing it would take a live test away.
			UE_LOGF(LogAutomationController, Warning, "Discarding a result for '%ls' that arrived after the controller stopped waiting for it", *Message.TestName);
			return;
		}

		FAutomationTestResults TestResults;

		TestResults.State = Message.State;
		TestResults.Duration = Message.Duration;

		// Mark device as back on the market
		int32 ClusterIndex;
		int32 DeviceIndex;

		// A worker that went offline is removed from its cluster, so a message still in flight from it cannot assume it is there.
		if (!DeviceClusterManager.FindDevice(Message.InstanceId, ClusterIndex, DeviceIndex))
		{
			return;
		}
		TestResults.GameInstance = DeviceClusterManager.GetClusterGameInstanceId(ClusterIndex, DeviceIndex).ToString();
		TestResults.SetEvents(Message.Entries, Message.WarningTotal, Message.ErrorTotal);

		// The request's own report owns these results. Workers that cannot name the request keep the previous device-keyed behaviour.
		TSharedPtr<IAutomationReport> Report = RunningIndex != INDEX_NONE
			? TestRunningArray[RunningIndex].OwnerReport
			: DeviceClusterManager.GetTest(ClusterIndex, DeviceIndex);
		if (Report.IsValid())
		{
			SetTestResults(Report, ClusterIndex, TestResults);

			const FAutomationTestResults& FinalResults = Report->GetResults(ClusterIndex, CurrentTestPass);

			ReportAutomationResult(Report, ClusterIndex, CurrentTestPass);

			// Gather all of the data relevant to this test for our json reporting.
			CollectTestResults(Report, FinalResults);
		}

		// Device is now good to go, unless it has already moved on to something else
		if (DeviceClusterManager.GetTest(ClusterIndex, DeviceIndex) == Report)
		{
			DeviceClusterManager.SetTest(ClusterIndex, DeviceIndex, NULL);
		}
	}

	// Remove the running test
	if (Message.DispatchId != 0)
	{
		RemoveTestRunning(Message.DispatchId);
	}
	else
	{
		RemoveTestRunningByInstance(Message.InstanceId);
	}
}

void FAutomationControllerManager::HandleWorkerOfflineMessage( const FAutomationWorkerWorkerOffline& Message, const TSharedRef<IMessageContext>& Context )
{
	// Failed before the device goes, so a request never outlives its device: nothing can answer them any more, and a run would
	// otherwise wait on them for the lost-instance timeout, or for ever in a local session, which never times a request out.
	for ( int32 Index = 0; Index < TestRunningArray.Num(); Index++ )
	{
		if ( TestRunningArray[Index].OwnerInstanceId == Message.InstanceId )
		{
			FailRunningRequest(Index--, TEXT("Device went offline before reporting a result"));
		}
	}

	DeviceClusterManager.Remove(Message.InstanceId);
	// Its address dies with it; a worker that comes back has a new one.
	WorkerFences.Remove(Context->GetSender());
}

bool FAutomationControllerManager::IsDeviceGroupFlagSet( EAutomationDeviceGroupTypes::Type InDeviceGroup ) const
{
	const uint32 FlagMask = 1 << InDeviceGroup;
	return (DeviceGroupFlags & FlagMask) > 0;
}

void FAutomationControllerManager::ToggleDeviceGroupFlag( EAutomationDeviceGroupTypes::Type InDeviceGroup )
{
	const uint32 FlagMask = 1 << InDeviceGroup;
	DeviceGroupFlags = DeviceGroupFlags ^ FlagMask;
}

void FAutomationControllerManager::UpdateDeviceGroups( )
{
	DeviceClusterManager.ReGroupDevices( DeviceGroupFlags );

	// Update the reports in case the number of clusters changed
	int32 NumOfClusters = DeviceClusterManager.GetNumClusters();
	ReportManager.ClustersUpdated(NumOfClusters);
}

void FAutomationControllerManager::ResetAutomationTestTimeout(const TCHAR* Reason)
{
	//GLog->Logf(ELogVerbosity::Display, TEXT("Resetting automation test timeout: %s"), Reason);
	LastTimeUpdateTicked = FPlatformTime::Seconds();
}

#undef LOCTEXT_NAMESPACE
