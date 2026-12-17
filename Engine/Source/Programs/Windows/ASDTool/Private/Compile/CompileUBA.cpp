// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "CompilePipeline.h"
#include "CompileProtocol.h"
#include "Commands/ASDToolCommands.h"
#include "Setup/ASDCompileJobList.h"
#include "Utils/ASDToolUtil.h"
#include "DistributedBuildControllerInterface.h"
#include "Features/IModularFeatures.h"
#include "Modules/ModuleManager.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif
#include "Misc/Paths.h"
#include "Async/Future.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Tasks/Task.h"

namespace ASDTool
{
IDistributedBuildController* AcquireUbaController(FString& OutError)
{
	FModuleManager::Get().LoadModule(TEXT("DesktopPlatform"));
	if (!FModuleManager::Get().LoadModule(FName(TEXT("UbaController"))))
	{
		OutError = TEXT("failed to load UbaController module");
		return nullptr;
	}
	TArray<IDistributedBuildController*> Controllers = IModularFeatures::Get().GetModularFeatureImplementations<IDistributedBuildController>(IDistributedBuildController::GetModularFeatureType());
	for (IDistributedBuildController* Controller : Controllers)
	{
		if (Controller && Controller->IsSupported())
		{
			// Order matters: SupportsVirtualFiles() reports the state of the dispatcher thread
			// that InitializeController() creates, so querying first would always answer false.
			// A controller rejected here stays initialized -- IDistributedBuildController has no
			// teardown entry point, and re-initializing one trips an ensure. Module shutdown
			// owns the lifetime.
			Controller->InitializeController();
			if (!Controller->SupportsVirtualFiles())
			{
				continue;
			}
			UE_LOGF(LogASDTool, Display, "UBA: using controller '%ls'", *Controller->GetName());
			return Controller;
		}
	}
	OutError = TEXT("no supported virtual-file IDistributedBuildController found");
	return nullptr;
}

static bool IsSqliteOutput(TConstArrayView<uint8> Data)
{
	static const uint8 Magic[16] = {'S','Q','L','i','t','e',' ','f','o','r','m','a','t',' ','3',0};
	return Data.Num() >= UE_ARRAY_COUNT(Magic) && FMemory::Memcmp(Data.GetData(), Magic, sizeof(Magic)) == 0;
}

// Outputs come back in declaration order, but a path lookup keeps that order from being load-bearing.
static TArray<uint8>* FindProducedOutput(FDistributedBuildTaskResult& Result, const FString& Path)
{
	FTaskOutputData* Output = Result.Outputs.FindByPredicate(
		[&Path](const FTaskOutputData& Candidate)
		{
			return Candidate.Path == Path;
		});
	if (Output && Output->bProduced && !Output->Data.IsEmpty())
	{
		return &Output->Data;
	}
	return nullptr;
}

// Slots are allocated before enqueue and never moved. Each callback writes exactly one slot.
struct FUbaBatch
{
	int32 BatchIndex = INDEX_NONE;
	FString RequestId;
	FString BatchId;
	FString OutputPath;
	FString ReportPath;
	TArray<FString> ExpectedKeys;
	FTaskCommandData Command;
	FDistributedBuildTaskResult Result{0, false, {}};
	UE::Tasks::FTaskEvent Complete{TEXT("ASD UBA batch complete")};

	~FUbaBatch()
	{
		Complete.Trigger();
	}
};
struct FUbaDispatchState
{
	IDistributedBuildController* Controller = nullptr;
	FString TempDir;
	FString ReportPath;
	FString RequestId;
	FString Error;
	int32 NumRequested = 0;
	bool bShardsInMemory = true;
	TArray<TUniquePtr<FUbaBatch>> Batches;
	UE::Tasks::FTaskEvent SubmittedAndComplete{TEXT("ASD UBA submission sealed and drained")};
};

static FString QuoteCommandLineArgument(const FString& Argument)
{
	FString Quoted(TEXT("\""));
	int32 BackslashCount = 0;
	for (TCHAR Character : Argument)
	{
		if (Character == TEXT('\\'))
		{
			++BackslashCount;
			continue;
		}

		const int32 EscapedBackslashCount = Character == TEXT('"') ? BackslashCount * 2 + 1 : BackslashCount;
		for (int32 Index = 0; Index < EscapedBackslashCount; ++Index)
		{
			Quoted.AppendChar(TEXT('\\'));
		}
		Quoted.AppendChar(Character);
		BackslashCount = 0;
	}
	for (int32 Index = 0; Index < BackslashCount * 2; ++Index)
	{
		Quoted.AppendChar(TEXT('\\'));
	}
	Quoted.AppendChar(TEXT('"'));
	return Quoted;
}

static FString BuildCompileArgs(const FString& SODBPath, const FUbaBatch& Batch,
	const ASDCore::FASDCompileJobItem& Job, const ASDCore::FApplicationDesc& Common, bool bSubset)
{
	FString Args = FString::Printf(
		TEXT("compileworker -traceautostart=0 -notracethreading -SODBPath=%s -OutputPath=%s -Plugin=%s -AdapterFamily=%s -ABI=%llu -Name=%s -ExeFilename=%s -AppVersion=%llu -Engine=%s -EngineVersion=%llu -RequestId=%s -BatchId=%s"),
		*QuoteCommandLineArgument(SODBPath), *QuoteCommandLineArgument(Batch.OutputPath),
		*QuoteCommandLineArgument(Job.PluginDLL), *QuoteCommandLineArgument(Job.AdapterFamily), Job.ABI,
		*QuoteCommandLineArgument(Common.AppName), *QuoteCommandLineArgument(Common.ExeFilename), Common.AppVersion,
		*QuoteCommandLineArgument(Common.EngineName), Common.EngineVersion,
		*QuoteCommandLineArgument(Batch.RequestId), *QuoteCommandLineArgument(Batch.BatchId));
	if (bSubset)
	{
		Args += FString::Printf(TEXT(" -SelectionPath=%s"), *QuoteCommandLineArgument(Batch.Command.InputFileName));
	}
	return Args;
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FASDUBACommandLineEscapingTest, "System.ASD.UBA.CommandLineEscaping",
	EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FASDUBACommandLineEscapingTest::RunTest(const FString& Parameters)
{
	FString Input = TEXT("Game");
	Input.AppendChar(TEXT('\\'));
	Input.AppendChar(TEXT('"'));
	Input += TEXT(" -CmdLineFile=secrets.txt");

	FString Expected = TEXT("\"Game");
	for (int32 Index = 0; Index < 3; ++Index)
	{
		Expected.AppendChar(TEXT('\\'));
	}
	Expected += TEXT("\" -CmdLineFile=secrets.txt\"");
	TestEqual(TEXT("Embedded quotes cannot terminate the worker argument"), QuoteCommandLineArgument(Input), Expected);

	FString TrailingBackslash = TEXT("path");
	TrailingBackslash.AppendChar(TEXT('\\'));
	Expected = TEXT("\"path\\\\\"");
	TestEqual(TEXT("Trailing backslashes cannot escape the closing quote"), QuoteCommandLineArgument(TrailingBackslash), Expected);
	return true;
}
#endif

static bool PrepareBatches(FUbaDispatchState& State, const TArray<FSODBEntry>& Entries,
	TConstArrayView<int32> Indices, const FSharedSODBSplit& Split,
	const ASDCore::FASDCompileJobItem& Job, const ASDCore::FApplicationDesc& Common)
{
	TArray<int32> ValidatedIndices;
	if (!ResolveCompileSelection(Entries, nullptr, ValidatedIndices, State.Error))
	{
		return false;
	}
	TSet<int32> Requested;
	for (int32 Index : Indices)
	{
		if (!Entries.IsValidIndex(Index) || Requested.Contains(Index))
		{
			State.Error = TEXT("Invalid or duplicate compile index");
			return false;
		}
		Requested.Add(Index);
	}
	TSet<int32> Coverage;
	for (const TArray<int32>& Batch : Split.Batches)
	{
		for (int32 Index : Batch)
		{
			if (!Entries.IsValidIndex(Index) || Coverage.Contains(Index))
			{
				State.Error = TEXT("Shared SODB split has invalid or duplicate membership");
				return false;
			}
			Coverage.Add(Index);
		}
	}
	if (Split.Dir.IsEmpty() || Coverage.Num() != Entries.Num())
	{
		State.Error = TEXT("UBA requires a complete shared SODB split");
		return false;
	}
	for (int32 BatchIndex = 0; BatchIndex < Split.Batches.Num(); ++BatchIndex)
	{
		const TArray<int32>& Members = Split.Batches[BatchIndex];
		TArray<FString> ExpectedKeys;
		for (int32 Index : Members)
		{
			if (Requested.Contains(Index))
			{
				ExpectedKeys.Add(GroupKeyToString(Entries[Index].Key));
			}
		}
		if (ExpectedKeys.IsEmpty())
		{
			continue;
		}
		TUniquePtr<FUbaBatch> Batch = MakeUnique<FUbaBatch>();
		Batch->ExpectedKeys = MoveTemp(ExpectedKeys);
		Batch->BatchIndex = BatchIndex;
		Batch->RequestId = State.RequestId;
		Batch->BatchId = FString::FromInt(BatchIndex);
		Batch->OutputPath = State.TempDir / FString::Printf(TEXT("batch_%d.psdb"), BatchIndex);
		Batch->ReportPath = Batch->OutputPath + TEXT(".report.json");
		FTaskCommandData& Command = Batch->Command;
		Command.Command = FPlatformProcess::ExecutablePath();
		Command.WorkingDirectory = FPaths::GetPath(Command.Command);
		Command.DispatcherPID = FPlatformProcess::GetCurrentProcessId();
		FTaskOutputDescriptor& ShardOutput = Command.Outputs.AddDefaulted_GetRef();
		ShardOutput.Path = Batch->OutputPath;
		// A failing worker still reports per-key outcomes without a shard; the collect pass judges the shard itself.
		ShardOutput.bRequired = false;
		ShardOutput.Validator = [](const FOutputDataValidationContext& Context)
		{
			return Context.ExitCode == 0 && IsSqliteOutput(Context.Output.Data);
		};
		// The report has no validator so that a failed worker's per-key outcomes still reach the host.
		FTaskOutputDescriptor& ReportOutput = Command.Outputs.AddDefaulted_GetRef();
		ReportOutput.Path = Batch->ReportPath;
		// Undeclared outputs such as the worker's .err sentinel are still written here.
		Command.AdditionalOutputFolders.Add(State.TempDir);
		// Never register the shared SODB as a task's primary virtual input.
		Command.InputFileName = State.TempDir / FString::Printf(TEXT("batch_%d.request.json"), BatchIndex);
		const bool bSubset = Batch->ExpectedKeys.Num() != Members.Num();
		if (bSubset)
		{
			FCompileRequest Request{Batch->RequestId, Batch->BatchId, Batch->ExpectedKeys};
			TArray<uint8> RequestBytes;
			if (!SerializeCompileRequest(Request, RequestBytes, State.Error))
			{
				return false;
			}
			Command.InputFileData = MakeSharedBufferFromArray(MoveTemp(RequestBytes));
		}
		else
		{
			// Full batch: no selection option; the unique dummy input remains virtual.
			const uint8 Dummy = 0;
			Command.InputFileData = FSharedBuffer::Clone(MakeMemoryView(&Dummy, 1));
		}
		const FString SODBPath = Split.Dir / FString::Printf(TEXT("batch_%d.sodb"), BatchIndex);
		if (!FPaths::FileExists(SODBPath))
		{
			State.Error = FString::Printf(TEXT("Missing shared batch SODB: %s"), *SODBPath);
			return false;
		}
		Command.ExtraCommandArgs = BuildCompileArgs(SODBPath, *Batch, Job, Common, bSubset);
		Command.Description = FString::Printf(TEXT("ASD UBA %s batch %d"), *Job.AdapterFamily, BatchIndex);
		State.Batches.Add(MoveTemp(Batch));
	}
	return true;
}

static void MarkFatal(FCompileDispatchResult& Result, const FString& Stage, const FString& Error)
{
	MarkCompileReportFatal(Result.Report, Stage, Error);
	UE_LOGF(LogASDTool, Error, "UBA %ls: %ls", *Stage, *Error);
}

static FCompileDispatchResult CollectUbaResults(FUbaDispatchState& State)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(CompileUBA_Collect);
	FCompileDispatchResult Result;
	Result.UbaTempDir = State.TempDir;
	Result.Report.RequestId = State.RequestId;
	Result.Report.BatchId = TEXT("job");
	Result.Report.NumRequested = State.NumRequested;
	if (!State.Error.IsEmpty())
	{
		MarkFatal(Result, TEXT("dispatch"), State.Error);
	}
	for (TUniquePtr<FUbaBatch>& BatchPtr : State.Batches)
	{
		FUbaBatch& Batch = *BatchPtr;
		FCompileReport Report;
		FString Error;
		// A cancelled batch returns no outputs; completion is checked before interpreting a missing report.
		if (!Batch.Result.bCompleted)
		{
			MarkFatal(Result, TEXT("dispatch"), FString::Printf(TEXT("Batch %d was cancelled before completing"), Batch.BatchIndex));
			continue;
		}
		const TArray<uint8>* ReportBytes = FindProducedOutput(Batch.Result, Batch.ReportPath);
		if (!ReportBytes)
		{
			MarkFatal(Result, TEXT("report"), FString::Printf(TEXT("Required compile report is missing: %s"), *Batch.ReportPath));
			continue;
		}
		if (!ParseCompileReport(*ReportBytes, Report, Error)
			|| !ValidateCompileReportData(Report, Batch.RequestId, Batch.BatchId, Batch.ExpectedKeys, Error))
		{
			MarkFatal(Result, TEXT("report"), Error);
			continue;
		}
		// Retain trustworthy observed outcomes even if finalization or a late process exit failed.
		Result.Report.NumFailed += Report.NumFailed;
		Result.Report.NumSkippedUnsupported += Report.NumSkippedUnsupported;
		Result.Report.Outcomes.Append(MoveTemp(Report.Outcomes));
		if (Report.bFatal)
		{
			MarkFatal(Result, Report.FatalStage, Report.Error);
			continue;
		}
		if (Batch.Result.ReturnCode != 0)
		{
			MarkFatal(Result, TEXT("dispatch"), FString::Printf(TEXT("Batch %d did not complete successfully (exit code %d)"), Batch.BatchIndex, Batch.Result.ReturnCode));
			continue;
		}
		// The shard validator rejects anything that is not SQLite, so a missing output also covers an invalid one.
		TArray<uint8>* ShardBytes = FindProducedOutput(Batch.Result, Batch.OutputPath);
		if (!ShardBytes)
		{
			MarkFatal(Result, TEXT("capture"), TEXT("Missing or invalid finalized PSDB shard"));
			continue;
		}
		if (Report.NumSucceeded == 0)
		{
			continue;
		}
		if (State.bShardsInMemory)
		{
			Result.ShardPSDBBytes.Add(MoveTemp(*ShardBytes));
		}
		else
		{
			if (!FFileHelper::SaveArrayToFile(*ShardBytes, *Batch.OutputPath))
			{
				MarkFatal(Result, TEXT("capture"), TEXT("Could not save finalized PSDB shard"));
				continue;
			}
			Result.ShardPSDBPaths.Add(Batch.OutputPath);
		}
		Result.Report.NumSucceeded += Report.NumSucceeded;
	}
	if (Result.Report.bFatal)
	{
		Result.ShardPSDBBytes.Reset();
		Result.ShardPSDBPaths.Reset();
		if (State.Controller)
		{
			State.Controller->SaveDiagnosticSnapshot();
		}
	}
	if (!WriteCompileReport(State.ReportPath, Result.Report))
	{
		MarkFatal(Result, TEXT("report"), TEXT("Could not write required aggregate compile report"));
	}
	UE_LOGF(LogASDTool, Display, "  [UBA] %d batches: %d compiled, %d unsupported, %d failed; fatal=%d",
		State.Batches.Num(), Result.Report.NumSucceeded, Result.Report.NumSkippedUnsupported, Result.Report.NumFailed, Result.Report.bFatal);
	return Result;
}

UE::Tasks::TTask<FCompileDispatchResult> CompileUBA(IDistributedBuildController& Controller,
	const TArray<FSODBEntry>& SODBEntries, TConstArrayView<int32> IndicesToCompile,
	const ASDCore::FASDCompileJobItem& Job, const ASDCore::FApplicationDesc& Common,
	const FCompileOptions& Options, const FSharedSODBSplit& SharedSplit)
{
	// Dispatch only: batch preparation, request serialization and enqueue. The compile itself runs
	// remotely and is accounted for under CompileUBA_Collect, which waits on the batch results.
	TRACE_CPUPROFILER_EVENT_SCOPE(CompileUBA_Submit);
	TSharedRef<FUbaDispatchState> State = MakeShared<FUbaDispatchState>();
	State->Controller = &Controller;
	State->RequestId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	State->ReportPath = MakeCompileReportPath(Job.OutputPath, Options.PassName);
	State->NumRequested = IndicesToCompile.Num();
	State->bShardsInMemory = Options.bShardsInMemory;
	// Transient shards stay under the run-owned Temp root and the per-job backend leaf.
	State->TempDir = MakeCompileTempDirectory(Options, Job, TEXT("uba"));
	if (!Controller.SupportsVirtualFiles())
	{
		State->Error = TEXT("UBA compilation requires virtual file support");
	}
	else if (!IFileManager::Get().MakeDirectory(*State->TempDir, true))
	{
		State->Error = TEXT("Could not create UBA temporary directory");
	}
	else if (!IndicesToCompile.IsEmpty())
	{
		PrepareBatches(*State, SODBEntries, IndicesToCompile, SharedSplit, Job, Common);
	}
	// Register dependencies before any Then; callbacks may execute inline and invalidate Future.
	for (const TUniquePtr<FUbaBatch>& Batch : State->Batches)
	{
		State->SubmittedAndComplete.AddPrerequisites(UE::Tasks::Prerequisites(Batch->Complete));
	}
	UE::Tasks::TTask<FCompileDispatchResult> Completion = UE::Tasks::Launch(TEXT("ASD collect UBA results"),
		[State]() { return CollectUbaResults(*State); }, UE::Tasks::Prerequisites(State->SubmittedAndComplete));
	bool bEnqueueFailed = !State->Error.IsEmpty();
	for (int32 Index = 0; Index < State->Batches.Num(); ++Index)
	{
		FUbaBatch& Batch = *State->Batches[Index];
		if (bEnqueueFailed)
		{
			Batch.Complete.Trigger();
			continue;
		}
		TFuture<FDistributedBuildTaskResult> Future = Controller.EnqueueTask(Batch.Command);
		if (!Future.IsValid())
		{
			State->Error = TEXT("UBA rejected a batch enqueue");
			bEnqueueFailed = true;
			Batch.Complete.Trigger();
			continue;
		}
		Future.Then([State, Index](TFuture<FDistributedBuildTaskResult> Ready)
		{
			// Only move the already-ready result and signal; no IO/merge on controller thread.
			FUbaBatch& Completed = *State->Batches[Index];
			Completed.Result = Ready.Consume();
			Completed.Complete.Trigger();
		});
	}
	State->SubmittedAndComplete.Trigger();
	return Completion;
}
} // namespace ASDTool
