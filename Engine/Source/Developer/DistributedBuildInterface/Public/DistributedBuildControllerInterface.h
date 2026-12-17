// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Memory/MemoryView.h"
#include "Memory/SharedBuffer.h"
#include "Logging/LogCategory.h"
#include "Logging/LogMacros.h"
#include "Logging/LogVerbosity.h"
#include "Misc/FileHelper.h"
#include "Modules/ModuleInterface.h"
#include "Features/IModularFeatures.h"
#include "Async/Async.h"
#include "Templates/Function.h"

// One declared output of a finished task. A controller can either capture the contents into Data or
// leave the file on disk with Data empty for Finalize to load; a produced output always reaches the
// consumer with its contents in Data.
struct FTaskOutputData
{
	FString Path;
	TArray<uint8> Data;
	bool bProduced = false;
};

// Context passed to an output's validator. Holds references to caller-owned data, so it must not
// outlive the validator call.
struct FOutputDataValidationContext
{
	FOutputDataValidationContext(const FTaskOutputData& InOutput, uint32 InExitCode)
		: Output(InOutput)
		, ExitCode(InExitCode)
	{
	}

	const FTaskOutputData& Output;
	uint32 ExitCode;
};

// Returns true if a produced output is semantically valid for the producing task type. Runs on every
// produced output when the task result is finalized; a rejected output is returned as not produced.
using FOutputDataValidator = TFunction<bool(const FOutputDataValidationContext& Context)>;

// A file the task is expected to write. Declared outputs come back in a completed task's result in
// declaration order; a cancelled or rejected task returns none.
struct FTaskOutputDescriptor
{
	FString Path;
	bool bRequired = true;				// Diagnostic only: a missing or rejected required output is logged when the result is finalized; consumers judge success from the returned outputs.
	FOutputDataValidator Validator;		// Optional; run on the produced contents when the result is finalized.

	// Called by FDistributedBuildTask::Finalize: loads the contents from Path when the controller
	// left the output on disk, then runs the optional Validator. A missing, unreadable, empty, or
	// rejected output becomes not produced with Data empty. Returns bProduced.
	bool LoadAndValidate(FTaskOutputData& Output, uint32 ExitCode) const
	{
		if (!Output.bProduced)
		{
			return false;
		}
		if (Output.Data.IsEmpty())
		{
			Output.bProduced = FFileHelper::LoadFileToArray(Output.Data, *Path) && !Output.Data.IsEmpty();
		}
		if (Output.bProduced && Validator && !Validator(FOutputDataValidationContext(Output, ExitCode)))
		{
			Output.bProduced = false;
		}
		if (!Output.bProduced)
		{
			Output.Data.Empty();
		}
		return Output.bProduced;
	}
};

using FTaskOutputDescriptors = TArray<FTaskOutputDescriptor, TInlineAllocator<1>>;
using FTaskOutputDataArray = TArray<FTaskOutputData, TInlineAllocator<1>>;

// An in-memory file the task opens by name at runtime. The producer must name it where the task
// expects to find it, uniquely across concurrent tasks.
struct FTaskVirtualSourceFile
{
	FString VirtualPath;
	FMemoryView Contents;
};

// Handler invoked on the host when a running task sends a message back through the controller's transport. The
// contents are opaque to the controller. Returns the number of bytes written into Response, or 0 when the message
// could not be handled, in which case the task carries on without a reply.
using FTaskMessageHandler = TFunction<int32(TConstArrayView<uint8> Request, TArrayView<uint8> Response)>;

struct FDistributedBuildTaskResult
{
	int32 ReturnCode;
	bool bCompleted;
	FTaskOutputDataArray Outputs;
};

struct FDistributedBuildStats
{
	uint32 MaxRemoteAgents = 0;
	uint32 MaxActiveAgentCores = 0;
};

// A shared compile input carried alongside a task, to be registered by the controller as a virtual file under its
// shared input root (see IDistributedBuildController::GetSharedInputVirtualFileRoot). Paths are session-stable and
// never reused for different contents, so the controller can deduplicate registrations across tasks by path.
struct FSharedInputDescriptor
{
	// Full virtual path the remote worker loads the file from.
	FString VirtualPath;

	// File contents. Null when a previous task already carried the bytes for this path, in which case the
	// controller is expected to still have the file registered.
	FSharedBuffer Bytes;

	// True for inputs that live for the whole session (a bounded set, registered once and kept). False for inputs
	// whose registration is tied to the lifetime of the object owning their contents: the controller keeps the file
	// registered until the release handle created for the path is destroyed (see CreateSharedInputReleaseHandle).
	bool bSessionPersistent = false;
};

struct FTaskCommandData
{
	FString Command;
	FString WorkingDirectory;
	FString InputFileName;
	FTaskOutputDescriptors Outputs;
	// Command-line arguments for the remote task. Positional args first (consumed
	// by index), flags after. Controllers must APPEND their own flags, never
	// prepend, to keep the positional prefix intact.
	FString ExtraCommandArgs;
	FString Description; 									// Optional string describing the task; can be used by the controller implementation for debug purposes (i.e. UBA breadcrumbs, or the display name when a single line)
	uint32 DispatcherPID = 0;
	FSharedBuffer InputFileData; 							// Optional contents of the input file, shared so task copies stay lightweight; only used if the controller supports virtual files
	TArray<FTaskVirtualSourceFile> VirtualSourceFiles;					// Optional in-memory files registered for the task; only used if the controller supports virtual files
	TSharedPtr<void> VirtualSourceFilesOwner;	// Optional shared pointer to opaque data keeping the memory referenced by VirtualSourceFiles alive
	TArray<FSharedInputDescriptor> SharedInputs;			// Optional externalized shared inputs referenced by this task; only used if the controller provides a shared input virtual file root
	TArray<FString> AdditionalOutputFolders; 				// Optional additional folder(s) which task may write artifacts to
	FString ProcessReuseKey;								// Non-empty key shared by tasks that use the same process-reuse protocol.
	bool bRequestLocalExecution = false;					// Request that the task run on the local machine (still through the controller). Advisory: controllers without placement control ignore it.
};

class IDistributedBuildController;

struct FDistributedBuildTask
{
	uint32 ID;
	FTaskCommandData CommandData;
	TPromise<FDistributedBuildTaskResult> Promise;

	FDistributedBuildTask(uint32 ID, const FTaskCommandData& CommandData, TPromise<FDistributedBuildTaskResult>&& Promise)
		: ID(ID)
		, CommandData(CommandData)
		, Promise(MoveTemp(Promise))
	{
	}

	/** Sets the promised task result to being incomplete, i.e. FDistributedBuildTaskResult::bCompleted=false. */
	void Cancel()
	{
		FDistributedBuildTaskResult Result;
		Result.ReturnCode = 0;
		Result.bCompleted = false;
		Promise.SetValue(MoveTemp(Result));
	}

	/**
	 * Sets the promised task result to being completed with the specified return code, after validating the
	 * outputs. Returns false if a required output was not produced. DiagnosticsController, when given, logs and
	 * records diagnostics for that case and must outlive the call: a controller passes itself from its own
	 * completion path, while a completion that can outlive its controller passes null and reports on its own.
	 */
	bool Finalize(int32 InReturnCode, FTaskOutputDataArray&& Outputs, IDistributedBuildController* DiagnosticsController = nullptr);
};

struct FTaskResponse
{
	uint32 ID;
	int32 ReturnCode;
};

// A completed-but-failed task result, for tasks a controller rejects at enqueue. Distinct from
// Cancel() so consumers treat the rejection as a failure rather than retrying the dispatch.
inline TFuture<FDistributedBuildTaskResult> MakeRejectedTaskFuture()
{
	TPromise<FDistributedBuildTaskResult> Promise;
	FDistributedBuildTaskResult Result;
	Result.ReturnCode = 1;
	Result.bCompleted = true;
	Promise.SetValue(MoveTemp(Result));
	return Promise.GetFuture();
}

class IDistributedBuildController : public IModuleInterface, public IModularFeature
{
public:

	virtual bool SupportsDynamicReloading() override { return false; }

	// Returns true if this distributed controller also supports local workers alongside remote workers. By default false.
	virtual bool SupportsLocalWorkers() { return false; }
	
	virtual bool RequiresRelativePaths() { return false; }

	// Override to return true if this distributed controller supports file virtualization; by doing so the distributed compilation thread will skip writing input files to disk
	// and instead populate FTaskCommandData::InputFileData and FTaskCommandData::VirtualSourceFiles, as well as reading results from memory instead of a file on disk
	virtual bool SupportsVirtualFiles() const { return false; }

	// Override to return the root directory under which session-stable shared input virtual files are created. A non-empty
	// root (only meaningful alongside SupportsVirtualFiles) opts in to externalized shared inputs: task dispatch populates
	// FTaskCommandData::SharedInputs with blobs the controller must register as virtual files, deduplicated by path, and
	// each job references them by path instead of carrying the shared data inline in the input file.
	virtual FString GetSharedInputVirtualFileRoot() const { return FString(); }

	// Override to return false to request that each compile job be dispatched as its own task. Only sensible when shared
	// inputs are externalized via virtual files (see GetSharedInputVirtualFileRoot), which removes the data-amortization
	// benefit batching exists for.
	virtual bool IsJobBatchingEnabled() const { return true; }

	// Creates an opaque handle tying a shared input virtual file's registration to the lifetime of the object owning
	// its contents: dispatch attaches the handle to that object, and once the last reference is released the
	// controller deletes the virtual file. A path whose handle was released is never registered again. Returns null
	// if the controller does not manage shared input virtual files.
	virtual TSharedPtr<void> CreateSharedInputReleaseHandle(const FString& VirtualPath) { return nullptr; }

	// Sets the maxmium number of local workers. Ignored if this controller does not support local workers.
	virtual void SetMaxLocalWorkers(int32 InMaxNumLocalWorkers) { /*dummy*/ }

	// Registers a folder holding task outputs which no other task ever reads back, letting a controller skip whatever
	// bookkeeping it does to make outputs visible to subsequent tasks. Must be called before InitializeController, and
	// is ignored by controllers which have no such bookkeeping.
	virtual void AddTransientOutputFolder(const FString& InFolder) { /*dummy*/ }

	// Registers the handler for messages sent by tasks while they run, letting a task ask the dispatcher for
	// something only the host knows. Ignored by controllers with no back-channel to a running task, whose tasks
	// then never receive a reply.
	virtual void SetTaskMessageHandler(FTaskMessageHandler Handler) { /*dummy*/ }

	virtual void InitializeController() = 0;
	
	// Returns true if the controller may be used.
	virtual bool IsSupported() = 0;

	// Returns the name of the controller. Used for logging purposes.
	virtual const FString GetName() = 0;

	virtual FString RemapPath(const FString& SourcePath) const { return SourcePath; }

	virtual void Tick(float DeltaSeconds){}

	// Returns a new file path to be used for writing input data to.
	virtual FString CreateUniqueFilePath() = 0;

	// Returns the distributed build statistics since the last call and resets its internal values. Returns false if there are no statistics provided.
	virtual bool PollStats(FDistributedBuildStats& OutStats) { return false; }

	// Called by a consumer when a task result could not be used, so the controller can record
	// implementation-specific diagnostics.
	virtual void SaveDiagnosticSnapshot() {}

	// The log category the controller's diagnostics are logged under.
	virtual const FLogCategoryBase* GetLogCategory() const { return nullptr; }

	// Launches a task. Returns a future which can be waited on for the results.
	virtual TFuture<FDistributedBuildTaskResult> EnqueueTask(const FTaskCommandData& CommandData) = 0;
	
	static const FName& GetModularFeatureType()
	{
		static FName FeatureTypeName = FName(TEXT("DistributedBuildController"));
		return FeatureTypeName;
	}
};

inline bool FDistributedBuildTask::Finalize(int32 InReturnCode, FTaskOutputDataArray&& Outputs, IDistributedBuildController* DiagnosticsController)
{
	checkf(Outputs.Num() == CommandData.Outputs.Num(), TEXT("Task outputs must mirror the declared outputs (%d vs %d)"), Outputs.Num(), CommandData.Outputs.Num());
	bool bMissingRequiredOutput = false;
	// A produced output always reaches the consumer validated.
	for (int32 Index = 0; Index < Outputs.Num() && Index < CommandData.Outputs.Num(); ++Index)
	{
		if (!CommandData.Outputs[Index].LoadAndValidate(Outputs[Index], InReturnCode) && CommandData.Outputs[Index].bRequired)
		{
			if (DiagnosticsController)
			{
				if (const FLogCategoryBase* LogCategory = DiagnosticsController->GetLogCategory(); LogCategory && !LogCategory->IsSuppressed(ELogVerbosity::Warning))
				{
					UE::Logging::DynamicLog(__FILE__, __LINE__, *LogCategory, ELogVerbosity::Warning, /*ProgramCounter*/ nullptr, "Required task output was not produced: %ls (task '%ls', exit code %u)", *CommandData.Outputs[Index].Path, *CommandData.Description, (uint32)InReturnCode);
				}
			}
			bMissingRequiredOutput = true;
		}
	}
	if (bMissingRequiredOutput && DiagnosticsController)
	{
		DiagnosticsController->SaveDiagnosticSnapshot();
	}
	FDistributedBuildTaskResult Result;
	Result.ReturnCode = InReturnCode;
	Result.bCompleted = true;
	Result.Outputs = MoveTemp(Outputs);
	Promise.SetValue(MoveTemp(Result));
	return !bMissingRequiredOutput;
}
