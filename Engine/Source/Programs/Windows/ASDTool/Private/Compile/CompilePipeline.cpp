// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CompilePipeline.h"
#include "Compile/CompilerContext.h"

#include <atomic>
#include "Commands/ASDToolCommands.h"

#include "Publish/OnDemandExport.h"
#include "Publish/PSDBPublication.h"
#include "Setup/ASDCompileJobList.h"
#include "Setup/ASDPublishPlan.h"
#include "Setup/CompileInputs.h"
#include "DDCCacheKey.h"
#include "ASDFiles/PSDBFile.h"
#include "ASDFiles/SODBFile.h"
#include "Utils/ASDShaderIndex.h"
#include "Utils/ASDToolUtil.h"
#include "ASDCompression.h"
#include "ASDPSDBManifest.h"
#include "ASDUtils.h"
#include "DistributedBuildControllerInterface.h"

#include "Async/Async.h"
#include "Async/ParallelFor.h"
#include "Tasks/Pipe.h"
#include "Tasks/Task.h"
#include "Containers/SharedString.h"
#include "HAL/PlatformTime.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "HAL/CriticalSection.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

// DDC headers for the cache phases.
#include "DerivedDataCache.h"
#include "DerivedDataCacheKey.h"
#include "DerivedDataCachePolicy.h"
#include "DerivedDataCacheRecord.h"
#include "DerivedDataRequestOwner.h"
#include "DerivedDataRequestTypes.h"
#include "DerivedDataValueId.h"

namespace ASDTool
{

static std::atomic<bool> GProfileVersionMismatch = false;

void MarkCompileReportFatal(FCompileReport& Report, const FString& Stage, const FString& Error)
{
	Report.bFatal = true;
	Report.FatalStage = Stage;
	if (!Report.Error.IsEmpty())
	{
		Report.Error += TEXT("; ");
	}
	Report.Error += Error;
}

FString MakeCompileTempDirectory(const FCompileOptions& Options, const ASDCore::FASDCompileJobItem& Job, const TCHAR* BackendName)
{
	checkf(!Options.TempRoot.IsEmpty() && Options.JobIndex != INDEX_NONE, TEXT("Compile temp options were not initialized"));
	const FString BackendLeaf = Options.PassName.IsEmpty() ? FString(BackendName) : FString(BackendName) + TEXT("_") + Options.PassName;
	return MakeCompileJobTempDirectory(Options.TempRoot, Job.AdapterFamily, Job.ABI, Options.JobIndex, *BackendLeaf);
}

FString MakeCompileReportPath(const FString& OutputPath, const FString& PassName)
{
	const FString ReportPass = PassName.IsEmpty() ? TEXT("primary") : PassName;
	return OutputPath + TEXT(".") + ReportPass + TEXT(".report.json");
}

void ReportProfileVersionMismatch(uint64 ShardVersion, uint64 ExpectedVersion, const FString& ShardPath)
{
	UE_LOGF(LogASDTool, Error,
		"Application profile version mismatch in shard '%ls': shard=%llu, host=%llu. "
		"The shard was compiled against a different profile and cannot be merged.",
		*ShardPath, (unsigned long long)ShardVersion, (unsigned long long)ExpectedVersion);
	GProfileVersionMismatch.store(true, std::memory_order_relaxed);
}

bool HasProfileVersionMismatch()
{
	// All compile tasks have joined before this is queried, so the task graph supplies the
	// ordering; relaxed atomics are sufficient for this run-level failure latch.
	return GProfileVersionMismatch.load(std::memory_order_relaxed);
}


using ASDCore::FASDCompileJobList;
using ASDCore::FASDCompileJobItem;
using ASDCore::FApplicationDesc;

// ================================================================================================
// Parse helpers
// ================================================================================================

bool ParseCompileBackend(const FString& Text, ECompileBackend& OutBackend)
{
	if (Text.Equals(TEXT("InProcess"), ESearchCase::IgnoreCase))
	{
		OutBackend = ECompileBackend::InProcess;
		return true;
	}
	if (Text.Equals(TEXT("Exe"), ESearchCase::IgnoreCase))
	{
		OutBackend = ECompileBackend::Exe;
		return true;
	}
	return false;
}

const TCHAR* DispatchModeToString(EDispatchMode Mode)
{
	switch (Mode)
	{
	case EDispatchMode::Local:
		return TEXT("Local");
	case EDispatchMode::UBA:
		return TEXT("UBA");
	default:
		return TEXT("Unknown");
	}
}

// ================================================================================================
// Cross-job pipeline (UE::Tasks).
//
// Phase A starts overlapping DDC existence queries. Each job dispatches its miss compile
// when its query completes. Bulk hit downloads wait until all existence queries finish
// so they do not compete for the same DDC HTTP connections.
// Phase B: fetch hits alongside compilation -> merge and serialize -> compress -> write.
// DDC waiters poll on dedicated threads; UBA signals task dependencies from completion callbacks.
// Merge waits for fetch and compile, and submits DDC puts without waiting for them.
// Drain waits through WriteTask, then waits for DDC puts before publishing the manifest.
// ================================================================================================

/** Per-job cache keys and compile indices, populated during planning and existence checks. */
struct FCompilePlan
{
	// Hit-only cache keys for LaunchFetch.
	TArray<UE::DerivedData::FCacheKey>              CachedKeys;
	// Shared SODB entry index for each CachedKeys element.
	TArray<int32>                                   HitIndices;
	// 8-byte SODB key -> cache key for the misses. Lets us recover the cache key for any
	// compiled entry by looking up its GroupKey prefix when building DDC puts.
	TMap<TArray<uint8>, UE::DerivedData::FCacheKey> MissSodbKeyToCacheKey;
	// Indices into the shared SODB entry array of the entries to compile (the misses).
	TArray<int32>                                   IndicesToCompile;
	int32 NumTotalPSOs  = 0;
	int32 NumHits       = 0;
	int32 NumMisses     = 0;
	bool  bCacheEnabled = false;
	// -DDCFetchOnly: fetch hits, put nothing, and never back-fill a remote node.
	bool  bFetchOnly    = false;
};

/** Decoded cache hits plus the hits that must be compiled because their fetch or decode failed. */
struct FFetchResult
{
	TArray<FPSDBEntry> Entries;
	// Shared SODB entry indices of confirmed hits that were not decoded, for any reason.
	TArray<int32> RecoveryIndices;
	int32 NumCanceled     = 0;
	int32 NumFailed       = 0; // Non-Ok responses other than cancellation, including evictions after the existence query.
	int32 NumDecodeFailed = 0;
	bool  bTimedOut       = false;
};

/** Updated by potentially concurrent DDC callbacks; read after PutOwner.Wait(). */
struct FDDCPutStats
{
	std::atomic<int32> Requested{0};
	std::atomic<int32> Succeeded{0};
	std::atomic<int32> Failed{0}; // Includes canceled requests.
	std::atomic<int32> Skipped{0}; // Compiled entries not put (mismatched arrays or unmappable key).
};

/** All state for one in-flight job. Heap-allocated; its address must stay stable for the task
 *  and DDC-callback captures. */
struct FJobState
{
	const FASDCompileJobItem* Job = nullptr;
	int32 JobIndex = INDEX_NONE;

	// Shared SODB entries. This strong ref pins the (path-keyed, shared across jobs) array while
	// the job is in flight; released at the end of the merge task.
	TSharedPtr<const TArray<FSODBEntry>> SODBEntries;

	// Full 0..N-1 UBA split for this SODBPath, shared across adapter jobs. Null when not UBA.
	const FSharedSODBSplit* SharedSplit = nullptr;

	FCompilePlan  Plan;
	FPSDBMetadata Metadata;
	TArray64<uint8> SerializedPSDB;
	TArray64<uint8> CompressedPSDB;
	FString UbaTempDir;
	FString SerializeTempDir;

	// Merge consumes the decoded cache hits and compile result after both tasks complete.
	UE::Tasks::TTask<FFetchResult> FetchTask;
	UE::Tasks::TTask<FCompileDispatchResult> CompileTask;

	// Compile of the hits that were not fetched or decoded. Invalid when there was nothing to recover.
	UE::Tasks::TTask<FCompileDispatchResult> RecoveryCompileTask;
	TArray<int32> RecoveryIndices;
	FString RecoveryUbaTempDir;

	// Phase A exists: ExistsTask completes when hits/misses are split and CompileTask launched.
	// The FRequestOwner lives on the waiter thread (same shape as LaunchFetch), not here.
	UE::Tasks::FTask ExistsTask;
	TArray<UE::DerivedData::FCacheKey> ExistsKeys;
	TArray<uint8> ExistsIsHit;
	double ExistsQueryStart = 0.0;
	double ExistsKeySeconds = 0.0;
	bool bExistsCacheMissing = false;

	// Timestamp task launched when compile is dispatched (after exists). CompileSeconds is
	// dispatch -> compile complete, not inflated by DDC exists. Merge prerequisites this + FetchTimed.
	UE::Tasks::FTask CompileTimed;

	// Completion is stable before scheduling starts, even while downstream tasks are created.
	UE::Tasks::FTaskEvent Complete{ UE_SOURCE_LOCATION };

	// Graph nodes built in ScheduleJobFinalization (Phase B).
	UE::Tasks::FTask MergeTask;
	UE::Tasks::FTask CompressTask;
	UE::Tasks::FTask WriteTask;

	// Install-on-demand export: the job's library when it is one (points into the config), the merged entries
	// until the blob task takes them, the blobs and the compressor until the export task writes them, then the TOC
	// of the container written next to the job. Such a job writes no PSDB file: ArtifactId and ArtifactSize are the TOC's.
	const ShaderIndex::FLibraryAssignment* OnDemandLibrary = nullptr;
	TArray<FPSDBEntry> OnDemandEntries;
	OnDemandExport::FContainerExport OnDemandContainer;
	TUniquePtr<OnDemandExport::IBlobCompressor> OnDemandCompressor;
	double OnDemandExportStart = 0.0;
	bool   bOnDemandBlobsOk = false;
	bool   bOnDemandTrainOk = false;
	FString OnDemandTocPath;
	UE::Tasks::FTask ExportBlobsTask;
	UE::Tasks::FTask TrainTask;
	UE::Tasks::FTask ExportTask;
	bool   bExportOk = false;

	// Results / stats for the end-of-run summary.
	FDDCPutStats PutStats;
	bool   bProfileOk   = false;
	bool   bPlanOk      = false;
	bool   bSerializeOk = false;
	bool   bCompressOk  = false;
	bool   bWriteOk     = false;
	bool   bPartial     = false; // Deterministic omissions are accepted; transient or unaccounted gaps are not.
	bool   bIdentityOk  = false;
	FIoHash SODBId;
	FIoHash PSDBId;
	int64   PSDBSize    = 0;
	FIoHash ArtifactId;
	int64   ArtifactSize = 0;
	int32  NumCompiled  = 0;
	FCompileReport Report;
	bool   bValidateCompileReport = true;
	int32  NumDecoded   = 0;       // Successfully decoded cache entries.
	int32  NumRecovered = 0;       // Hits that were not decoded and were accounted for by the recovery compile.
	int32  NumWritten   = 0;
	int32  NumTransientFailed = 0; // CompilerFailure outcomes with transient HRESULTs.
	int32  NumDeterministicOmitted = 0; // MalformedInput and non-transient CompilerFailure; unsupported counted separately.
	double SubmitTime     = 0.0;   // compile dispatch origin (after exists)
	double FetchSeconds   = 0.0;   // LaunchFetch kick -> fetch complete (wall)
	double CompileSeconds = 0.0;   // primary dispatch -> compile complete (wall, includes dispatcher queue time)
	double RecoverySeconds = 0.0;  // recovery dispatch -> compile complete (wall, may overlap primary)
	double MergeSeconds    = 0.0;  // in-memory SQLite serialize, plus the on-demand blob payloads
	double CompressSeconds = 0.0;  // Kraken only, 0 when -NoCompress; on demand: dictionary training and blob compression
	double WriteSeconds    = 0.0;  // disk write + hash of the published file; on demand: the container
};

// ================================================================================================
// Step 0 -- Read every SODB up front (shared, immutable snapshots).
// ================================================================================================

/** Read each unique SODB once. Jobs share immutable snapshots held for the whole run.
 *  A failed read maps to null and its jobs fail at plan time. */
static TMap<FString, TSharedPtr<const TArray<FSODBEntry>>> ReadAllSODBs(
	const FASDCompileJobList& JobList,
	TMap<FString, FIoHash>& OutSODBIds)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ReadAllSODBs);
	TMap<FString, TSharedPtr<const TArray<FSODBEntry>>> Cache;
	for (const FASDCompileJobItem& Job : JobList.Jobs)
	{
		if (Cache.Contains(Job.SODBPath))
		{
			continue;
		}

		// Hash before reading, after the same in-place decompression HashSODB does in setup, so the
		// identity covers exactly the bytes setup hashed even if the read path touches the file.
		FIoHash SODBId;
		int64 SODBSize = 0;
		if (!ASDCore::DecompressFileInPlace(Job.SODBPath, ASDCore::SODBCompressedMagic)
			|| !ASDCore::HashFileContents(Job.SODBPath, SODBId, SODBSize))
		{
			UE_LOGF(LogASDTool, Error, "Failed to hash SODB: %ls", *Job.SODBPath);
			Cache.Add(Job.SODBPath, nullptr);
			continue;
		}

		TSharedPtr<TArray<FSODBEntry>> Entries = MakeShared<TArray<FSODBEntry>>();
		if (ReadSODBEntries(Job.SODBPath, *Entries))
		{
			OutSODBIds.Add(Job.SODBPath, SODBId);
			Cache.Add(Job.SODBPath, Entries);
		}
		else
		{
			UE_LOGF(LogASDTool, Error, "Failed to read SODB entries from: %ls", *Job.SODBPath);
			Cache.Add(Job.SODBPath, nullptr);
		}
	}
	return Cache;
}

struct FVerifiedCompileInputs
{
	TMap<FString, TSharedPtr<const TArray<FSODBEntry>>> SODBCache;
	TMap<FString, FIoHash> SODBIds;
	TArray<uint64> AppProfileVersions;
	TArray<uint64> CompilerVersions;
};

static bool VerifyCompileJobInputs(
	const FASDCompileJobList& JobList,
	FVerifiedCompileInputs& OutVerifiedInputs)
{
	OutVerifiedInputs.SODBCache = ReadAllSODBs(JobList, OutVerifiedInputs.SODBIds);
	OutVerifiedInputs.AppProfileVersions.SetNum(JobList.Jobs.Num());
	OutVerifiedInputs.CompilerVersions.SetNum(JobList.Jobs.Num());

	FToolCompileIdentity ToolIdentity;
	FString ToolIdentityError;
	if (!GetToolCompileIdentity(ToolIdentity, ToolIdentityError))
	{
		UE_LOGF(LogASDTool, Error, "CompilePSDBs: %ls", *ToolIdentityError);
		return false;
	}
	const FIoHash& CompilerDllHash = ToolIdentity.CompilerDllHash;
	// Only for the mismatch message below.
	const FString CompilerDll = FindAgilitySDKFile(TEXT("D3D12StateObjectCompiler.dll"));

	TMap<FString, FIoHash> PluginDllHashes;
	TMap<FString, uint64> ProfileVersions;
	TMap<FString, uint64> CompilerVersions;
	for (int32 JobIndex = 0; JobIndex < JobList.Jobs.Num(); ++JobIndex)
	{
		const FASDCompileJobItem& Job = JobList.Jobs[JobIndex];
		const FIoHash* ActualSODBId = OutVerifiedInputs.SODBIds.Find(Job.SODBPath);
		const TSharedPtr<const TArray<FSODBEntry>>* SODBEntries = OutVerifiedInputs.SODBCache.Find(Job.SODBPath);
		if (ActualSODBId == nullptr || SODBEntries == nullptr || !SODBEntries->IsValid())
		{
			const FString ExpectedSODBId = LexToString(Job.SODBId);
			UE_LOGF(LogASDTool, Error,
				"CompilePSDBs: SODB identity unavailable for job %d (%ls abi %llu) at '%ls': expected %ls",
				JobIndex, *Job.AdapterFamily, Job.ABI, *Job.SODBPath, *ExpectedSODBId);
			return false;
		}
		if (*ActualSODBId != Job.SODBId)
		{
			const FString ExpectedSODBId = LexToString(Job.SODBId);
			const FString ActualSODBIdString = LexToString(*ActualSODBId);
			UE_LOGF(LogASDTool, Error,
				"CompilePSDBs: SODB identity mismatch for job %d (%ls abi %llu) at '%ls': expected %ls, actual %ls",
				JobIndex, *Job.AdapterFamily, Job.ABI, *Job.SODBPath, *ExpectedSODBId, *ActualSODBIdString);
			return false;
		}

		FIoHash PluginDllHash;
		if (const FIoHash* CachedHash = PluginDllHashes.Find(Job.PluginDLL))
		{
			PluginDllHash = *CachedHash;
		}
		else
		{
			int64 PluginDllSize = 0;
			if (Job.PluginDLL.IsEmpty() || !ASDCore::HashFileContents(Job.PluginDLL, PluginDllHash, PluginDllSize))
			{
				const FString ExpectedPluginHash = LexToString(Job.PluginDllHash);
				UE_LOGF(LogASDTool, Error,
					"CompilePSDBs: could not hash plugin DLL for job %d (%ls abi %llu, SODB '%ls') at '%ls'; expected %ls",
					JobIndex, *Job.AdapterFamily, Job.ABI, *Job.SODBName, *Job.PluginDLL, *ExpectedPluginHash);
				return false;
			}
			PluginDllHashes.Add(Job.PluginDLL, PluginDllHash);
		}
		if (PluginDllHash != Job.PluginDllHash)
		{
			const FString ExpectedPluginHash = LexToString(Job.PluginDllHash);
			const FString ActualPluginHash = LexToString(PluginDllHash);
			UE_LOGF(LogASDTool, Error,
				"CompilePSDBs: plugin DLL identity mismatch for job %d (%ls abi %llu, SODB '%ls') at '%ls': expected %ls, actual %ls",
				JobIndex, *Job.AdapterFamily, Job.ABI, *Job.SODBName, *Job.PluginDLL, *ExpectedPluginHash, *ActualPluginHash);
			return false;
		}

		if (CompilerDllHash != Job.CompilerDllHash)
		{
			const FString ExpectedCompilerHash = LexToString(Job.CompilerDllHash);
			const FString ActualCompilerHash = LexToString(CompilerDllHash);
			UE_LOGF(LogASDTool, Error,
				"CompilePSDBs: compiler DLL identity mismatch for job %d (%ls abi %llu, SODB '%ls') at '%ls': expected %ls, actual %ls",
				JobIndex, *Job.AdapterFamily, Job.ABI, *Job.SODBName, *CompilerDll, *ExpectedCompilerHash, *ActualCompilerHash);
			return false;
		}

		const FString ProfileKey = Job.PluginDLL + TEXT("|") + Job.AdapterFamily + TEXT("|") + LexToString(Job.ABI);
		uint64 ActualProfileVersion = 0;
		uint64 CompilerVersion = 0;
		if (const uint64* CachedVersion = ProfileVersions.Find(ProfileKey))
		{
			ActualProfileVersion = *CachedVersion;
			CompilerVersion = CompilerVersions.FindChecked(ProfileKey);
		}
		else
		{
			FString ProfileError;
			if (!QueryApplicationProfileVersion(Job, JobList.AppDesc, ActualProfileVersion, ProfileError, &CompilerVersion))
			{
				UE_LOGF(LogASDTool, Error,
					"CompilePSDBs: application profile query failed for job %d (%ls abi %llu, SODB '%ls'): %ls",
					JobIndex, *Job.AdapterFamily, Job.ABI, *Job.SODBName, *ProfileError);
				return false;
			}
			ProfileVersions.Add(ProfileKey, ActualProfileVersion);
			CompilerVersions.Add(ProfileKey, CompilerVersion);
		}

		if (ActualProfileVersion != Job.AppProfileVersion)
		{
			UE_LOGF(LogASDTool, Error,
				"CompilePSDBs: application profile version mismatch for job %d (%ls abi %llu, SODB '%ls'): expected %llu, actual %llu",
				JobIndex, *Job.AdapterFamily, Job.ABI, *Job.SODBName,
				static_cast<unsigned long long>(Job.AppProfileVersion),
				static_cast<unsigned long long>(ActualProfileVersion));
			return false;
		}
		OutVerifiedInputs.AppProfileVersions[JobIndex] = ActualProfileVersion;
		OutVerifiedInputs.CompilerVersions[JobIndex] = CompilerVersion;
	}
	return true;
}

// ================================================================================================
// Step 1 -- Plan: compute DDC keys on the shared SODB entries, existence check, split
// hits/misses. Entries are never copied -- everything downstream works on indices.
// ================================================================================================

static void ComputeCacheKeysParallel(
	const TArray<FSODBEntry>&            SODBEntries,
	const FIoHash&                       GlobalInputHash,
	TArray<UE::DerivedData::FCacheKey>&  OutKeys)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ComputeCacheKeysParallel);
	OutKeys.SetNum(SODBEntries.Num());
	ParallelFor(SODBEntries.Num(), [&SODBEntries, &GlobalInputHash, &OutKeys](int32 i)
	{
		OutKeys[i] = ComposePSODecCacheKey(GlobalInputHash, SODBEntries[i]);
	});
}

/** Query key existence without downloading data. A dedicated waiter polls completion and
 *  requests cancellation after five minutes, then drains callbacks before signaling completion.
 *  Unresolved keys become misses; a missing cache falls back to a full compile. */
static void KickExistenceCheck(FJobState& S, UE::Tasks::FTaskEvent ExistsDone)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(DDC_ExistsKick);
	using namespace UE::DerivedData;

	S.ExistsIsHit.SetNumZeroed(S.ExistsKeys.Num());
	S.Plan.NumHits = 0;
	S.bExistsCacheMissing = false;

	if (S.ExistsKeys.IsEmpty())
	{
		ExistsDone.Trigger();
		return;
	}

	ICache* Cache = TryGetCache();
	if (!Cache)
	{
		UE_LOGF(LogASDTool, Warning, "DDC: cache not available, skipping cache lookups");
		S.bExistsCacheMissing = true;
		ExistsDone.Trigger();
		return;
	}

	static const UE::FSharedString RequestName(TEXTVIEW("ASDPSDB.Exists"));

	TArray<FCacheGetRequest> Requests;
	Requests.Reserve(S.ExistsKeys.Num());
	for (int32 i = 0; i < S.ExistsKeys.Num(); ++i)
	{
		FCacheGetRequest R;
		R.Name     = RequestName;
		R.Key      = S.ExistsKeys[i];
		R.Policy   = FCacheRecordPolicy(ECachePolicy::Query | ECachePolicy::SkipData | ECachePolicy::SkipMeta);
		R.UserData = (uint64)i;
		Requests.Add(MoveTemp(R));
	}

	TUniquePtr<FRequestOwner> Owner = MakeUnique<FRequestOwner>(EPriority::Normal);
	Cache->Get(Requests, *Owner, [&S](FCacheGetResponse&& Response)
	{
		const int32 i = (int32)Response.UserData;
		if (Response.Status == EStatus::Ok)
		{
			S.ExistsIsHit[i] = 1;
		}
	});

	// Signal completion only after callbacks finish. Unresolved keys remain misses.
	constexpr double ExistsTimeoutSec = 5.0 * 60.0;
	const int32 NumKeys = Requests.Num();
	Async(EAsyncExecution::Thread, [Owner = MoveTemp(Owner), ExistsDone, ExistsTimeoutSec, NumKeys]() mutable
	{
		ON_SCOPE_EXIT
		{
			ExistsDone.Trigger();
		};
		TRACE_CPUPROFILER_EVENT_SCOPE(DDC_ExistsWait);
		const double Deadline = FPlatformTime::Seconds() + ExistsTimeoutSec;
		while (!Owner->Poll() && FPlatformTime::Seconds() < Deadline)
		{
			FPlatformProcess::Sleep(0.1f);
		}
		if (!Owner->Poll())
		{
			UE_LOGF(LogASDTool, Error,
				"DDC exists timed out after %.0f s -- cancelling, treating unresolved keys as misses (%d key(s))",
				ExistsTimeoutSec, NumKeys);
			Owner->Cancel();
			Owner->Wait();
		}
	});
}

/** Compute keys for the later existence query, or mark every entry as a miss without DDC.
 *  The shared SODB entries remain immutable. */
static bool PlanCompileJob(
	const FASDCompileJobItem&   Job,
	const TArray<FSODBEntry>&   SODBEntries,
	bool                        bUseDDCCache,
	uint64                      AppProfileVersion,
	FCompilePlan&               OutPlan,
	TArray<UE::DerivedData::FCacheKey>& OutExistsKeys,
	double&                     OutKeySeconds)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(PlanCompileJob);
	if (SODBEntries.IsEmpty())
	{
		UE_LOGF(LogASDTool, Error, "  No SODB entries available for: %ls", *Job.SODBName);
		return false;
	}

	OutPlan.NumTotalPSOs = SODBEntries.Num();
	OutPlan.NumMisses    = SODBEntries.Num();

	// DDC caching is opt-in via Config.bUseDDCCache (compile-time knob, not part of the job list).
	if (bUseDDCCache)
	{
		// The host initializes the cache module before any asynchronous planning.
		OutPlan.bCacheEnabled = true;
	}

	FIoHash GlobalInputHash;
	if (OutPlan.bCacheEnabled)
	{
		GlobalInputHash = ComputeGlobalInputHash(Job, AppProfileVersion);
		if (GlobalInputHash.IsZero())
		{
			UE_LOGF(LogASDTool, Warning,
				"  DDC: global input hash unavailable, falling back to full compile (no cache)");
			OutPlan.bCacheEnabled = false;
		}
	}

	if (!OutPlan.bCacheEnabled)
	{
		// Everything is a miss.
		OutPlan.IndicesToCompile.Reserve(SODBEntries.Num());
		for (int32 i = 0; i < SODBEntries.Num(); ++i)
		{
			OutPlan.IndicesToCompile.Add(i);
		}
		return true;
	}

	const double CachePhase0Start = FPlatformTime::Seconds();
	ComputeCacheKeysParallel(SODBEntries, GlobalInputHash, OutExistsKeys);
	OutKeySeconds = FPlatformTime::Seconds() - CachePhase0Start;
	return true;
}

/** After exists callbacks: split hits/misses into CachedKeys / IndicesToCompile. */
static void FinishExistenceCheck(
	FJobState& S,
	double KeySeconds,
	double QuerySeconds)
{
	FCompilePlan& Plan = S.Plan;
	const TArray<FSODBEntry>& SODBEntries = *S.SODBEntries;

	if (S.bExistsCacheMissing)
	{
		Plan.bCacheEnabled = false;
		Plan.NumHits = 0;
		Plan.NumMisses = SODBEntries.Num();
		Plan.CachedKeys.Empty();
		Plan.IndicesToCompile.Reserve(SODBEntries.Num());
		for (int32 i = 0; i < SODBEntries.Num(); ++i)
		{
			Plan.IndicesToCompile.Add(i);
		}
		UE_LOGF(LogASDTool, Display,
			"  DDC: cache unavailable -- compiling all %d PSO(s)", SODBEntries.Num());
		return;
	}

	Plan.NumHits = 0;
	for (uint8 b : S.ExistsIsHit)
	{
		Plan.NumHits += b ? 1 : 0;
	}
	Plan.NumMisses = SODBEntries.Num() - Plan.NumHits;
	UE_LOGF(LogASDTool, Display,
		"  DDC: %d / %d cache hits (%.1f%%) -- keys %.2fs, query %.2fs",
		Plan.NumHits, SODBEntries.Num(),
		SODBEntries.Num() > 0 ? (100.0 * Plan.NumHits / SODBEntries.Num()) : 0.0,
		KeySeconds, QuerySeconds);

	TArray<UE::DerivedData::FCacheKey> AllKeys = MoveTemp(S.ExistsKeys);
	Plan.CachedKeys.Reset();
	Plan.CachedKeys.Reserve(Plan.NumHits);
	Plan.HitIndices.Reset();
	Plan.HitIndices.Reserve(Plan.NumHits);
	Plan.IndicesToCompile.Reserve(Plan.NumMisses);
	Plan.MissSodbKeyToCacheKey.Reserve(Plan.NumMisses);
	for (int32 i = 0; i < SODBEntries.Num(); ++i)
	{
		if (S.ExistsIsHit[i])
		{
			Plan.CachedKeys.Add(AllKeys[i]);
			Plan.HitIndices.Add(i);
		}
		else
		{
			Plan.MissSodbKeyToCacheKey.Add(SODBEntries[i].Key, AllKeys[i]);
			Plan.IndicesToCompile.Add(i);
		}
	}
	S.ExistsIsHit.Empty();
}

/** Build the FPSDBMetadata once from Common/Job. */
static FPSDBMetadata BuildJobMetadata(
	const FApplicationDesc& AppDesc,
	const FASDCompileJobItem&   Job)
{
	FPSDBMetadata Metadata;
	Metadata.AppName       = AppDesc.AppName;
	Metadata.ExeFilename   = AppDesc.ExeFilename;
	Metadata.EngineName    = AppDesc.EngineName;
	Metadata.AppVersion    = AppDesc.AppVersion;
	Metadata.EngineVersion = AppDesc.EngineVersion;
	Metadata.Abi           = Job.ABI;
	Metadata.Family        = Job.AdapterFamily;
	return Metadata;
}

// ================================================================================================
// Step 2a -- DDC fetch of the cache hits.
// ================================================================================================

/** Fetch and decode the plan's cache hits. A dedicated thread polls the request owner,
 *  requests cancellation after five minutes, and drains callbacks before completing the task.
 *  Hits that are not decoded for any reason are returned in RecoveryIndices. */
static UE::Tasks::TTask<FFetchResult> LaunchFetch(const FCompilePlan& Plan)
{
	using namespace UE::DerivedData;
	using namespace UE::Tasks;

	TRACE_CPUPROFILER_EVENT_SCOPE(DDC_FetchKick);
	if (Plan.CachedKeys.IsEmpty())
	{
		return MakeCompletedTask<FFetchResult>();
	}
	check(Plan.HitIndices.Num() == Plan.CachedKeys.Num());

	ICache* Cache = TryGetCache();
	if (!Cache)
	{
		UE_LOGF(LogASDTool, Warning, "  DDC: cache unavailable for fetch -- %d hit(s) will be compiled", Plan.CachedKeys.Num());
		FFetchResult Result;
		Result.RecoveryIndices = Plan.HitIndices;
		return MakeCompletedTask<FFetchResult>(MoveTemp(Result));
	}

	TArray<FCacheGetRequest> Requests;
	Requests.Reserve(Plan.CachedKeys.Num());
	for (int32 KeyIndex = 0; KeyIndex < Plan.CachedKeys.Num(); ++KeyIndex)
	{
		FCacheGetRequest R;
		R.Name     = TEXTVIEW("ASDPSDB.Get");
		R.Key      = Plan.CachedKeys[KeyIndex];
		// A hit back-fills earlier writable nodes that missed, which can include a remote node.
		R.Policy   = FCacheRecordPolicy(Plan.bFetchOnly
			? ECachePolicy::Default & ~ECachePolicy::StoreRemote
			: ECachePolicy::Default);
		R.UserData = uint64(KeyIndex);
		Requests.Add(MoveTemp(R));
	}

	// Shared between the response callbacks (DDC threads), the waiter thread and the finalizer task.
	struct FFetchState
	{
		FCriticalSection   Lock;
		TArray<FPSDBEntry> Decoded;
		TArray<bool>       bDecoded; // Indexed like CachedKeys; written under Lock.
		std::atomic<int32> NumCanceled{0};
		std::atomic<int32> NumFailed{0};
		std::atomic<int32> NumDecodeFailed{0};
		std::atomic<bool>  bTimedOut{false};
	};
	TSharedRef<FFetchState> State = MakeShared<FFetchState>();
	State->bDecoded.SetNumZeroed(Plan.CachedKeys.Num());

	TUniquePtr<FRequestOwner> Owner = MakeUnique<FRequestOwner>(EPriority::Normal);
	Cache->Get(Requests, *Owner, [State](FCacheGetResponse&& Response)
	{
		// Failures are counted rather than logged per entry. The merge logs one summary per job and
		// compiles every hit that was not decoded.
		if (Response.Status == EStatus::Canceled)
		{
			State->NumCanceled.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		if (Response.Status != EStatus::Ok)
		{
			State->NumFailed.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		FPSDBEntry Pso;
		if (!DecodeCacheRecord(Response.Record, Pso))
		{
			State->NumDecodeFailed.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		FScopeLock SL(&State->Lock);
		if (Response.UserData < uint64(State->bDecoded.Num()) && !State->bDecoded[int32(Response.UserData)])
		{
			State->bDecoded[int32(Response.UserData)] = true;
			State->Decoded.Add(MoveTemp(Pso));
		}
	});

	// Keep the request owner alive until callbacks finish, then signal the finalizer.
	// Cancellation drains outstanding requests; the deadline is not a hard time bound.
	FTaskEvent FetchDone{ UE_SOURCE_LOCATION };
	constexpr double FetchTimeoutSec = 5.0 * 60.0;
	Async(EAsyncExecution::Thread, [Owner = MoveTemp(Owner), State, FetchDone, FetchTimeoutSec]() mutable
	{
		ON_SCOPE_EXIT
		{
			FetchDone.Trigger();
		};
		TRACE_CPUPROFILER_EVENT_SCOPE(DDC_FetchWait);
		// Poll() returns true once all requests have completed and their callbacks have run,
		// so State->Decoded is fully populated when we return from here on the Poll() path.
		const double Deadline = FPlatformTime::Seconds() + FetchTimeoutSec;
		while (!Owner->Poll() && FPlatformTime::Seconds() < Deadline)
		{
			FPlatformProcess::Sleep(0.1f);
		}
		if (!Owner->Poll())
		{
			// Deadline elapsed before all requests completed -- cancel and drain so callbacks
			// don't fire into a freed State after this thread exits.
			UE_LOGF(LogASDTool, Warning, "DDC fetch timed out after %.0f s -- cancelling; hits not fetched yet will be compiled", FetchTimeoutSec);
			State->bTimedOut.store(true, std::memory_order_relaxed);
			Owner->Cancel();
			Owner->Wait();
		}
	});

	return Launch(UE_SOURCE_LOCATION, [State, HitIndices = Plan.HitIndices]() mutable
	{
		FFetchResult Result;
		Result.Entries = MoveTemp(State->Decoded);
		for (int32 KeyIndex = 0; KeyIndex < HitIndices.Num(); ++KeyIndex)
		{
			if (!State->bDecoded[KeyIndex])
			{
				Result.RecoveryIndices.Add(HitIndices[KeyIndex]);
			}
		}
		Result.NumCanceled = State->NumCanceled.load(std::memory_order_relaxed);
		Result.NumFailed = State->NumFailed.load(std::memory_order_relaxed);
		Result.NumDecodeFailed = State->NumDecodeFailed.load(std::memory_order_relaxed);
		Result.bTimedOut = State->bTimedOut.load(std::memory_order_relaxed);
		return Result;
	}, FetchDone);
}

// ================================================================================================
// Step 3 (DDC put half) -- Build DDC put requests from compiled entries (host-side).
//
// Each compiled FPSDBEntry's GroupKey carries the originating 8-byte SODB key as its prefix
// (an IHV-layout assumption that has held for every plugin seen to date). We map that back to
// the cache key captured in PlanCompileJob and build a put record. A spike in unmapped entries
// means the IHV plugin changed its groupkey layout -- surfaced loudly so caching can't silently
// stop working.
// ================================================================================================
static void BuildPutsFromCompiledEntries(
	const TArray<FPSDBEntry>&                               CompiledEntries,
	const TMap<TArray<uint8>, UE::DerivedData::FCacheKey>&  MissSodbKeyToCacheKey,
	TArray<UE::DerivedData::FCachePutRequest>&              OutPutRequests,
	FDDCPutStats&                                           PutStats)
{
	int32         NumMapped             = 0;
	int32         NumUnmapped           = 0;
	int32         FirstUnmappedNumBytes = 0;
	TArray<uint8> FirstUnmappedGroupKey;

	for (const FPSDBEntry& Pso : CompiledEntries)
	{
		bool bMapped = false;
		if (Pso.GroupKey.Num() >= 8)
		{
			// 8 == FSODBEntry key width (FShaderHash is 8-byte FXxHash64)
			TArray<uint8> SodbKey;
			SodbKey.SetNumUninitialized(8);
			FMemory::Memcpy(SodbKey.GetData(), Pso.GroupKey.GetData(), 8);

			if (const UE::DerivedData::FCacheKey* CacheKeyPtr = MissSodbKeyToCacheKey.Find(SodbKey))
			{
				// BuildCacheRecord requires ValueKeys/Types/Values to be the same length;
				// DecodeCacheRecord rejects any record where they aren't.
				if (Pso.ValueKeys.Num() != Pso.Types.Num() || Pso.Types.Num() != Pso.Values.Num())
				{
					// Mismatched arrays: entry skipped from DDC put and will be recompiled every run
					// until the IHV plugin produces consistent output. Surface as Error for visibility.
					UE_LOGF(LogASDTool, Error,
						"  DDC: skipping Put for a compiled entry with mismatched arrays "
						"(vk=%d types=%d values=%d) -- this entry will never be cached",
						Pso.ValueKeys.Num(), Pso.Types.Num(), Pso.Values.Num());
				}
				else
				{
					OutPutRequests.Add(UE::DerivedData::FCachePutRequest
					{
						/*Name    */ UE::FSharedString(TEXTVIEW("ASDPSDB.Put")),
						/*Record  */ BuildCacheRecord(*CacheKeyPtr, Pso),
						/*Policy  */ UE::DerivedData::FCacheRecordPolicy(UE::DerivedData::ECachePolicy::Default),
						/*UserData*/ 0
					});
					bMapped = true;
				}
			}
		}

		if (bMapped)
		{
			++NumMapped;
		}
		else
		{
			++NumUnmapped;
			PutStats.Skipped.fetch_add(1, std::memory_order_relaxed);
			if (NumUnmapped == 1)
			{
				FirstUnmappedNumBytes = Pso.GroupKey.Num();
				FirstUnmappedGroupKey = Pso.GroupKey;
			}
		}
	}

	if (NumUnmapped > 0)
	{
		FString HexPreview;
		const int32 PreviewBytes = FMath::Min(FirstUnmappedGroupKey.Num(), 16);
		for (int32 i = 0; i < PreviewBytes; ++i)
		{
			HexPreview += FString::Printf(TEXT("%02x"), FirstUnmappedGroupKey[i]);
		}

		UE_LOGF(LogASDTool, Error,
			"  DDC: %d / %d compiled PSO(s) could not be mapped back to a cache key and will NOT "
			"be cached -- the GroupKey -> SODB-key layout assumption may have changed. First "
			"unmapped GroupKey: %d bytes [%ls]",
			NumUnmapped, NumMapped + NumUnmapped, FirstUnmappedNumBytes, *HexPreview);
	}
}

/** Fire DDC.Put for every request without waiting. FRequestBarrier is required by FRequestOwner's
 *  contract for any request after the first. */
static void DispatchDDCPuts(
	UE::DerivedData::ICache&                    Cache,
	TArray<UE::DerivedData::FCachePutRequest>&  PutRequests,
	UE::DerivedData::FRequestOwner&             PutOwner,
	FCriticalSection&                           PutLock,
	FDDCPutStats&                               PutStats)
{
	if (PutRequests.IsEmpty())
	{
		return;
	}

	UE_LOGF(LogASDTool, Display, "  DDC: dispatching Put for %d compiled PSO(s)", PutRequests.Num());
	FScopeLock Lock(&PutLock);
	UE::DerivedData::FRequestBarrier Barrier(PutOwner);
	// Count before Put: callbacks may run inline. Job state stays alive through PutOwner.Wait().
	PutStats.Requested.fetch_add(PutRequests.Num(), std::memory_order_relaxed);
	Cache.Put(PutRequests, PutOwner, [&PutStats](UE::DerivedData::FCachePutResponse&& Response)
	{
		if (Response.Status == UE::DerivedData::EStatus::Ok)
		{
			PutStats.Succeeded.fetch_add(1, std::memory_order_relaxed);
		}
		else
		{
			PutStats.Failed.fetch_add(1, std::memory_order_relaxed);
		}
	});
}

// ================================================================================================
// Merge task body. Fetch and compile have completed; decode shards and serialize the PSDB.
// ================================================================================================
static bool ValidateShardMetadata(const FPSDBMetadata& Actual, const FPSDBMetadata& Expected, const FString& Source)
{
	if (Actual.AppProfileVersion != Expected.AppProfileVersion)
	{
		ReportProfileVersionMismatch(Actual.AppProfileVersion, Expected.AppProfileVersion, Source);
		return false;
	}
	if (Actual.AppName != Expected.AppName || Actual.ExeFilename != Expected.ExeFilename
		|| Actual.EngineName != Expected.EngineName || Actual.AppVersion != Expected.AppVersion
		|| Actual.EngineVersion != Expected.EngineVersion || Actual.Abi != Expected.Abi || Actual.Family != Expected.Family)
	{
		UE_LOGF(LogASDTool, Error, "PSDB shard identity does not match the compile job: %ls", *Source);
		return false;
	}
	return true;
}

static bool ValidateCompiledEntries(
	const FJobState& S,
	TConstArrayView<int32> RequestedIndices,
	const FCompileReport& Report,
	const TArray<FPSDBEntry>& Entries,
	FString& OutError)
{
	TArray<FString> RequestedKeys;
	TSet<FString> RemainingKeys;
	for (int32 Index : RequestedIndices)
	{
		const FString Key = GroupKeyToString((*S.SODBEntries)[Index].Key);
		if (RemainingKeys.Contains(Key))
		{
			OutError = TEXT("Duplicate requested GroupKey");
			return false;
		}
		RemainingKeys.Add(Key);
		RequestedKeys.Add(Key);
	}
	if (S.bValidateCompileReport && !RequestedKeys.IsEmpty())
	{
		// Dispatchers validate transport IDs; the host validates the aggregate key accounting.
		if (Report.bFatal || !ValidateCompileReport(Report, Report.RequestId, Report.BatchId, RequestedKeys, OutError))
		{
			if (OutError.IsEmpty())
			{
				OutError = Report.FatalStage + TEXT(": ") + Report.Error;
			}
			return false;
		}
		for (const FCompileOutcomeRecord& Outcome : Report.Outcomes)
		{
			if (RemainingKeys.Remove(Outcome.GroupKey) != 1)
			{
				OutError = TEXT("Duplicate or unrequested outcome GroupKey");
				return false;
			}
		}
		if (Entries.Num() != Report.NumSucceeded)
		{
			OutError = TEXT("Compiled entry count disagrees with report successes");
			return false;
		}
	}
	for (const FPSDBEntry& Entry : Entries)
	{
		if (RemainingKeys.Remove(GroupKeyToString(Entry.GroupKey)) != 1)
		{
			OutError = TEXT("Duplicate, failed, or unrequested compiled GroupKey");
			return false;
		}
	}
	if (!RemainingKeys.IsEmpty())
	{
		OutError = TEXT("Requested GroupKeys are missing from compiled entries and outcomes");
		return false;
	}
	return true;
}

/** Read a dispatch result's entries from whichever representation it uses. Shard read or identity
 *  failures mark the result's report fatal. */
static void CollectCompiledEntries(
	const FJobState&        S,
	FCompileDispatchResult& CompileResult,
	TArray<FPSDBEntry>&     OutEntries)
{
	const int32 NumRepresentations = int32(!CompileResult.Entries.IsEmpty())
		+ int32(!CompileResult.ShardPSDBBytes.IsEmpty()) + int32(!CompileResult.ShardPSDBPaths.IsEmpty());
	checkf(NumRepresentations <= 1, TEXT("Compile dispatch must return only one result representation"));

	TArray<FPSDBEntry>& CompiledEntries = OutEntries;
	CompiledEntries = MoveTemp(CompileResult.Entries);
	if (!CompileResult.ShardPSDBBytes.IsEmpty())
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(MergeReadMemoryShards);
		for (TArray<uint8>& ShardBytes : CompileResult.ShardPSDBBytes)
		{
			TArray<FPSDBEntry> ShardEntries;
			FPSDBMetadata ShardMeta;
			const bool bReadOk = ReadPSDBEntriesFromMemory(ShardBytes, ShardMeta, ShardEntries);
			if (!bReadOk)
			{
				UE_LOGF(LogASDTool, Error, "  [Merge] Failed to read in-memory PSDB shard (%d bytes)", ShardBytes.Num());
			}
			ShardBytes.Empty();
			if (!bReadOk)
			{
				MarkCompileReportFatal(CompileResult.Report, TEXT("merge"), TEXT("Shard decoding, metadata, or result validation failed"));
				continue;
			}
			if (!ValidateShardMetadata(ShardMeta, S.Metadata, TEXT("in-memory shard")))
			{
				MarkCompileReportFatal(CompileResult.Report, TEXT("merge"), TEXT("Shard decoding, metadata, or result validation failed"));
				continue;
			}
			CompiledEntries.Append(MoveTemp(ShardEntries));
		}
	}
	else if (!CompileResult.ShardPSDBPaths.IsEmpty())
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(MergeReadShards);
		for (const FString& ShardPath : CompileResult.ShardPSDBPaths)
		{
			TArray<FPSDBEntry> ShardEntries;
			FPSDBMetadata ShardMeta;
			if (!ReadPSDBEntries(ShardPath, EPSDBBackend::Sql, ShardMeta, ShardEntries))
			{
				UE_LOGF(LogASDTool, Warning, "  [Merge] Failed to read PSDB shard %ls", *ShardPath);
				MarkCompileReportFatal(CompileResult.Report, TEXT("merge"), TEXT("Shard decoding, metadata, or result validation failed"));
				continue;
			}
			if (!ValidateShardMetadata(ShardMeta, S.Metadata, ShardPath))
			{
				MarkCompileReportFatal(CompileResult.Report, TEXT("merge"), TEXT("Shard decoding, metadata, or result validation failed"));
				continue;
			}
			CompiledEntries.Append(MoveTemp(ShardEntries));
		}
	}
}

/** Fold the recovery compile's report into the primary report. A fatal recovery makes the job fatal. */
static void AppendRecoveryReport(FCompileReport& Report, const FCompileReport& RecoveryReport)
{
	Report.NumRequested += RecoveryReport.NumRequested;
	Report.NumSucceeded += RecoveryReport.NumSucceeded;
	Report.NumFailed += RecoveryReport.NumFailed;
	Report.NumSkippedUnsupported += RecoveryReport.NumSkippedUnsupported;
	Report.Outcomes.Append(RecoveryReport.Outcomes);
	if (RecoveryReport.bFatal)
	{
		MarkCompileReportFatal(Report, TEXT("recovery_") + RecoveryReport.FatalStage, RecoveryReport.Error);
	}
}

static void MergeAndSerializeJob(
	FJobState&                       S,
	EPSDBValueLayout                 ValueLayout,
	UE::DerivedData::FRequestOwner&  PutOwner,
	FCriticalSection&                PutLock)
{
	using namespace UE::DerivedData;

	TRACE_CPUPROFILER_EVENT_SCOPE(MergeAndSerializeJob);
	const double MergeStart = FPlatformTime::Seconds();
	const FASDCompileJobItem& Job = *S.Job;

	FFetchResult FetchResult = MoveTemp(S.FetchTask.GetResult());
	TArray<FPSDBEntry> CachedEntries = MoveTemp(FetchResult.Entries);
	FCompileDispatchResult CompileResult = MoveTemp(S.CompileTask.GetResult());
	S.UbaTempDir = MoveTemp(CompileResult.UbaTempDir);

	TArray<FPSDBEntry> CompiledEntries;
	CollectCompiledEntries(S, CompileResult, CompiledEntries);

	FString ValidationError;
	if (!CompileResult.Report.bFatal && !ValidateCompiledEntries(S, S.Plan.IndicesToCompile, CompileResult.Report, CompiledEntries, ValidationError))
	{
		UE_LOGF(LogASDTool, Error, "  [Merge] Compiled result validation failed for %ls: %ls", *Job.OutputPath, *ValidationError);
		MarkCompileReportFatal(CompileResult.Report, TEXT("merge"), TEXT("Shard decoding, metadata, or result validation failed"));
	}

	if (S.RecoveryCompileTask.IsValid())
	{
		FCompileDispatchResult RecoveryResult = MoveTemp(S.RecoveryCompileTask.GetResult());
		S.RecoveryUbaTempDir = MoveTemp(RecoveryResult.UbaTempDir);

		TArray<FPSDBEntry> RecoveredEntries;
		CollectCompiledEntries(S, RecoveryResult, RecoveredEntries);
		if (!RecoveryResult.Report.bFatal && !ValidateCompiledEntries(S, S.RecoveryIndices, RecoveryResult.Report, RecoveredEntries, ValidationError))
		{
			UE_LOGF(LogASDTool, Error, "  [Merge] Recovery compile validation failed for %ls: %ls", *Job.OutputPath, *ValidationError);
			MarkCompileReportFatal(RecoveryResult.Report, TEXT("merge"), TEXT("Shard decoding, metadata, or result validation failed"));
		}
		AppendRecoveryReport(CompileResult.Report, RecoveryResult.Report);

		if (!RecoveryResult.Report.bFatal)
		{
			S.NumRecovered = S.RecoveryIndices.Num();
			CompiledEntries.Append(MoveTemp(RecoveredEntries));

			// Recovered entries are put back under their hit cache keys so the next run fetches them.
			TSet<int32> RecoverySet;
			RecoverySet.Append(S.RecoveryIndices);
			for (int32 KeyIndex = 0; KeyIndex < S.Plan.HitIndices.Num(); ++KeyIndex)
			{
				const int32 SodbIndex = S.Plan.HitIndices[KeyIndex];
				if (RecoverySet.Contains(SodbIndex))
				{
					S.Plan.MissSodbKeyToCacheKey.Add((*S.SODBEntries)[SodbIndex].Key, S.Plan.CachedKeys[KeyIndex]);
				}
			}
		}
	}

	S.Report = MoveTemp(CompileResult.Report);
	// Dispatchers persist separate pass reports; only merge owns the authoritative job report.
	if (!WriteCompileReport(Job.OutputPath + TEXT(".report.json"), S.Report))
	{
		MarkCompileReportFatal(S.Report, TEXT("report"), TEXT("Failed to write required merged compile report"));
		UE_LOGF(LogASDTool, Error, "Failed to persist merged compile report: %ls", *Job.OutputPath);
	}
	if (S.Report.bFatal)
	{
		// Never cache or serialize untrusted results, even if some shards decoded successfully.
		CompiledEntries.Empty();
	}

	FPSDBJobCounts Counts;
	CountFailureOutcomes(S.Report.Outcomes, Counts);
	S.NumTransientFailed = Counts.NumTransientFailed;
	S.NumDeterministicOmitted = Counts.NumDeterministicOmitted;
	S.NumDecoded  = CachedEntries.Num();
	S.NumCompiled = CompiledEntries.Num();

	const int32 NumNotDecoded = S.Plan.NumHits - S.NumDecoded;
	if (NumNotDecoded > 0)
	{
		const FString FetchDetail = FString::Printf(TEXT("canceled=%d, failed=%d, decode-failed=%d%s"),
			FetchResult.NumCanceled, FetchResult.NumFailed, FetchResult.NumDecodeFailed,
			FetchResult.bTimedOut ? TEXT(", timed out") : TEXT(""));
		if (S.NumRecovered >= NumNotDecoded)
		{
			UE_LOGF(LogASDTool, Warning,
				"  DDC: %d / %d hit record(s) were not fetched or decoded (%ls); compiled them instead",
				NumNotDecoded, S.Plan.NumHits, *FetchDetail);
		}
		else
		{
			UE_LOGF(LogASDTool, Warning,
				"  DDC: %d / %d hit record(s) were not fetched or decoded (%ls); %d compiled, the rest are absent from this PSDB",
				NumNotDecoded, S.Plan.NumHits, *FetchDetail, S.NumRecovered);
		}
	}

	// Step 3 (DDC put half): cache the newly-compiled entries (host-only; workers never touch DDC).
	if (S.Plan.bCacheEnabled && !S.Plan.bFetchOnly && !S.Report.bFatal && !CompiledEntries.IsEmpty())
	{
		if (ICache* Cache = TryGetCache())
		{
			TArray<FCachePutRequest> PutRequests;
			BuildPutsFromCompiledEntries(CompiledEntries, S.Plan.MissSodbKeyToCacheKey, PutRequests, S.PutStats);
			DispatchDDCPuts(*Cache, PutRequests, PutOwner, PutLock, S.PutStats);
		}
	}

	// Serialize cached and compiled entries together, including all-cached jobs.
	TArray<FPSDBEntry> AllEntries = MoveTemp(CachedEntries);
	AllEntries.Append(MoveTemp(CompiledEntries));

	Counts.NumTotalPSOs = S.Plan.NumTotalPSOs;
	Counts.NumSkippedUnsupported = S.Report.NumSkippedUnsupported;
	Counts.NumCacheHits = S.Plan.NumHits;
	Counts.NumCacheDecoded = S.NumDecoded;
	Counts.NumCacheRecovered = S.NumRecovered;
	Counts.bFatal = S.Report.bFatal;
	const int32 NumExpectedWritten = Counts.GetExpectedWritten();
	const int32 NumDdcShortfall = Counts.GetCacheShortfall();
	const bool bDeterministicEmpty = IsDeterministicEmptyResult(Counts, AllEntries.Num());

	if (S.Report.bFatal)
	{
		UE_LOGF(LogASDTool, Error, "  Refusing to serialize a PSDB after fatal dispatch failure: %ls", *Job.OutputPath);
	}
	else if (AllEntries.IsEmpty() && !bDeterministicEmpty)
	{
		S.bPartial = IsPartialResult(Counts, 0);
		UE_LOGF(LogASDTool, Error, "  No complete PSDB entries to write for: %ls", *Job.OutputPath);
		if (S.bPartial)
		{
			UE_LOGF(LogASDTool, Warning,
				"  PSDB is PARTIAL: wrote 0 / %d expected PSO(s), %d unsupported, %d deterministic omitted, %d transient failed, %d DDC hit(s) not decoded.",
				NumExpectedWritten, S.Report.NumSkippedUnsupported, S.NumDeterministicOmitted,
				S.NumTransientFailed, NumDdcShortfall);
		}
	}
	else
	{
		if (!WritePSDBEntriesToMemory(S.Metadata, AllEntries, S.SerializeTempDir, S.SerializedPSDB, ValueLayout))
		{
			UE_LOGF(LogASDTool, Error, "  Failed to serialize PSDB in memory: %ls", *Job.OutputPath);
		}
		else
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(HashBuffer);

			S.PSDBId = FIoHash::HashBuffer(S.SerializedPSDB.GetData(), S.SerializedPSDB.Num());
			S.PSDBSize = S.SerializedPSDB.Num();
			S.bIdentityOk = !S.PSDBId.IsZero();
			S.bSerializeOk = S.bIdentityOk;
			S.NumWritten = AllEntries.Num();
			if (!S.bIdentityOk)
			{
				UE_LOGF(LogASDTool, Error, "  Failed to hash serialized PSDB: %ls", *Job.OutputPath);
			}
			if (IsPartialResult(Counts, S.NumWritten))
			{
				S.bPartial = true;
				const int32 NumUnaccounted = FMath::Max(0, NumExpectedWritten - S.NumWritten);
				UE_LOGF(LogASDTool, Warning,
						"  PSDB is PARTIAL: wrote %d / %d expected PSO(s), %d unsupported, %d deterministic omitted, %d transient failed, %d DDC hit(s) not decoded, %d unaccounted.",
						S.NumWritten, NumExpectedWritten, S.Report.NumSkippedUnsupported, S.NumDeterministicOmitted,
						S.NumTransientFailed, NumDdcShortfall, NumUnaccounted);
			}
			else if (S.Report.NumSkippedUnsupported + S.NumDeterministicOmitted > 0)
			{
				UE_LOGF(LogASDTool, Display,
						"  PSDB omitted %d unsupported and %d deterministic-failure PSO(s).",
						S.Report.NumSkippedUnsupported, S.NumDeterministicOmitted);
			}
			if (bDeterministicEmpty)
			{
				UE_LOGF(LogASDTool, Display, "  All PSOs were unsupported or deterministically omitted; writing an empty PSDB: %ls", *Job.OutputPath);
			}
			UE_LOGF(LogASDTool, Display, "  PSDB serialized: %d PSO(s) -> %ls",
					AllEntries.Num(), *Job.OutputPath);
		}
	}

	// The export task splits the same entries into shader group blobs, next to compression. A partial job is never published.
	if (S.OnDemandLibrary && S.bSerializeOk && !S.bPartial)
	{
		S.OnDemandEntries = MoveTemp(AllEntries);
	}

	// Release job-local scratch. The shared input cache still retains the SODB for the run.
	S.SODBEntries.Reset();
	S.Plan.CachedKeys.Empty();
	S.Plan.HitIndices.Empty();
	S.Plan.IndicesToCompile.Empty();
	S.Plan.MissSodbKeyToCacheKey.Empty();
	S.RecoveryIndices.Empty();

	S.MergeSeconds = FPlatformTime::Seconds() - MergeStart;
}

// ================================================================================================
// UBA returns an asynchronous completion task directly. Local compilation runs in a launched
// task and may wait for its local child processes. Merge consumes only completed results.
// In UBA mode, sets smaller than one UBA batch compile locally.
// ================================================================================================

static UE::Tasks::TTask<FCompileDispatchResult> DispatchCompileJob(
	const FCompilePSDBPipelineConfig& Config,
	TSharedRef<const TArray<FSODBEntry>> SODBEntries,
	TArray<int32> IndicesToCompile,
	const ASDCore::FASDCompileJobItem& Job,
	const ASDCore::FApplicationDesc& AppDesc,
	uint64 ExpectedProfileVersion,
	int32 JobIndex,
	const FSharedSODBSplit* SharedSplit,
	const FString& PassName = FString())
{
	TRACE_CPUPROFILER_EVENT_SCOPE(DispatchCompileJob);
	using namespace UE::Tasks;

	// Prefer local compilation for small sets to avoid remote dispatch and agent startup overhead.
	// The batch-size threshold is a heuristic; sparse selections can span multiple shared SODB batches.
	FCompileOptions Options;
	Options.TempRoot = Config.TempRoot;
	Options.JobIndex = JobIndex;
	Options.PassName = PassName;
	Options.ExpectedProfileVersion = ExpectedProfileVersion;
	Options.Backend = Config.CompileBackend;
	Options.bShardsInMemory = Config.bUBAShardsInMemory;

	const bool bUseUba = Config.DispatchMode == EDispatchMode::UBA && IndicesToCompile.Num() >= Config.UbaBatchSize;
	if (bUseUba)
	{
		check(Config.UbaController && SharedSplit);
		// CompileUBA owns its asynchronous dispatch state; no task worker waits for UBA.
		return CompileUBA(*Config.UbaController, *SODBEntries, IndicesToCompile, Job, AppDesc, Options, *SharedSplit);
	}

	const bool bSmallSetFallback = Config.DispatchMode == EDispatchMode::UBA;
	if (bSmallSetFallback)
	{
		UE_LOGF(LogASDTool, Display, "  Dispatch: job %d has %d PSO(s), below the UBA batch size %d -- compiling locally",
			JobIndex, IndicesToCompile.Num(), Config.UbaBatchSize);
	}

	auto CompileBody = [SODBEntries, IndicesToCompile = MoveTemp(IndicesToCompile), Job, AppDesc, Options]() mutable
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(CompileLocal);
		return CompileLocal(*SODBEntries, IndicesToCompile, Job, AppDesc, Options);
	};

	if (bSmallSetFallback)
	{
		// Small sets from several jobs often arrive together. Run them one at a time so each can use
		// every core without spawning jobs x cores worker processes.
		static FPipe SmallLocalCompilePipe{ TEXT("ASDSmallLocalCompile") };
		return SmallLocalCompilePipe.Launch(UE_SOURCE_LOCATION, MoveTemp(CompileBody));
	}
	return Launch(UE_SOURCE_LOCATION, MoveTemp(CompileBody));
}

// ================================================================================================
// Phase A -- profile + DDC exists + miss compile. No LaunchFetch: blob downloads share Cloud DDC's
// 8 HTTP connections with exists, so fetching during later exists is what made query time grow.
// Miss compiles do not use that pool; dispatch them here so they overlap remaining exists.
// Returns false if planning failed (no compile launched; reported in the summary).
// ================================================================================================
static bool PlanAndDispatchJob(
	FJobState&                       S,
	const FApplicationDesc&          AppDesc,
	const FCompilePSDBPipelineConfig& Config)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(PlanAndDispatchJob);
	using namespace UE::Tasks;

	const FASDCompileJobItem& Job = *S.Job;

	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Job.OutputPath), true);

	S.Report.RequestId = Job.OutputPath;
	S.Report.BatchId = Job.OutputPath;
	S.Report.NumRequested = S.SODBEntries.IsValid() ? S.SODBEntries->Num() : 0;
	auto FailPlan = [&S, &Job](const FString& Error)
	{
		MarkCompileReportFatal(S.Report, TEXT("planning"), Error);
		if (!WriteCompileReport(Job.OutputPath + TEXT(".report.json"), S.Report))
		{
			UE_LOGF(LogASDTool, Error, "Failed to write fatal planning report: %ls", *Job.OutputPath);
		}
		return false;
	};

	// Profile identity is verified for every job before compile dispatch.
	check(S.bProfileOk);
	const uint64 ResolvedProfileVersion = S.Metadata.AppProfileVersion;
	const uint64 ResolvedCompilerVersion = S.Metadata.CompilerVersion;

	// Step 1: keys + kick exists (no Wait). Compile dispatch is a continuation of ExistsDone.
	if (!S.SODBEntries.IsValid() || !PlanCompileJob(Job, *S.SODBEntries, Config.bUseDDCCache, ResolvedProfileVersion, S.Plan, S.ExistsKeys, S.ExistsKeySeconds))
	{
		S.SODBEntries.Reset();
		return FailPlan(TEXT("SODB read or compile planning failed"));
	}
	S.Plan.bFetchOnly = Config.bDDCFetchOnly;
	S.bValidateCompileReport = Config.CompileBackend == ECompileBackend::InProcess;
	S.bPlanOk    = true;
	S.Metadata   = BuildJobMetadata(AppDesc, Job);
	S.Metadata.AppProfileVersion = ResolvedProfileVersion;
	S.Metadata.CompilerVersion = ResolvedCompilerVersion;

	FTaskEvent ExistsDone{ UE_SOURCE_LOCATION };
	if (!S.Plan.bCacheEnabled)
	{
		ExistsDone.Trigger();
	}
	else
	{
		S.ExistsQueryStart = FPlatformTime::Seconds();
		KickExistenceCheck(S, ExistsDone);
	}

	S.ExistsTask = Launch(UE_SOURCE_LOCATION,
		[&S, &Config, AppDesc, ExistsDone]
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FinishExistsAndDispatch);
		const double QuerySeconds = S.Plan.bCacheEnabled
			? (FPlatformTime::Seconds() - S.ExistsQueryStart)
			: 0.0;
		if (S.Plan.bCacheEnabled)
		{
			FinishExistenceCheck(S, S.ExistsKeySeconds, QuerySeconds);
		}

		S.SubmitTime = FPlatformTime::Seconds();
		if (S.Plan.IndicesToCompile.IsEmpty())
		{
			FCompileDispatchResult Result;
			Result.Report.RequestId = S.Job->OutputPath;
			Result.Report.BatchId = S.Job->OutputPath;
			if (!WriteCompileReport(MakeCompileReportPath(S.Job->OutputPath), Result.Report))
			{
				MarkCompileReportFatal(Result.Report, TEXT("report"), TEXT("Failed to write all-cached compile report"));
				UE_LOGF(LogASDTool, Error, "Failed to write all-cached compile report: %ls", *S.Job->OutputPath);
			}
			S.CompileTask = MakeCompletedTask<FCompileDispatchResult>(MoveTemp(Result));
		}
		else
		{
			S.CompileTask = DispatchCompileJob(Config, S.SODBEntries.ToSharedRef(), S.Plan.IndicesToCompile, *S.Job, AppDesc, S.Metadata.AppProfileVersion, S.JobIndex, S.SharedSplit);
		}

		S.CompileTimed = Launch(UE_SOURCE_LOCATION,
			[&S]
			{
				S.CompileSeconds = FPlatformTime::Seconds() - S.SubmitTime;
			},
			Prerequisites(S.CompileTask));
	}, Prerequisites(ExistsDone));

	return true;
}

/** Folder next to a job's output that receives its on-demand container until publication stages it. */
static FString GetOnDemandJobDir(const ASDCore::FASDCompileJobItem& Job)
{
	return FPaths::GetPath(Job.OutputPath) / TEXT("OnDemand");
}

/** First step of a job's on-demand export: its merged entries as one blob payload per shader group. */
static void BuildOnDemandBlobs(FJobState& S)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(BuildOnDemandBlobs);
	const TArray<FPSDBEntry> Entries = MoveTemp(S.OnDemandEntries);
	if (!S.bSerializeOk || S.bPartial)
	{
		return;
	}
	S.OnDemandExportStart = FPlatformTime::Seconds();
	S.bOnDemandBlobsOk = OnDemandExport::BuildContainerBlobs(*S.OnDemandLibrary, Entries, S.OnDemandContainer);
}

/** Second step, on the dictionary pipe: trains the dictionary of the job's container. */
static void TrainOnDemandDictionary(FJobState& S)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(TrainOnDemandDictionary);
	if (!S.bOnDemandBlobsOk || S.OnDemandContainer.Blobs.IsEmpty())
	{
		return;
	}
	S.OnDemandCompressor = OnDemandExport::MakeZstdBlobCompressor();
	S.bOnDemandTrainOk = OnDemandExport::TrainContainerDictionary(*S.OnDemandCompressor, S.OnDemandContainer);
}

/** Last step: compresses the blobs and writes them as the on-demand container of the job's library. */
static void ExportOnDemandJob(FJobState& S, const FString& SourceBuild)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ExportOnDemand);
	ON_SCOPE_EXIT
	{
		// The PSDB compress and write stages do nothing for this job, and the merge stage finished before the export started
		const OnDemandExport::FLibraryExportStats& Stats = S.OnDemandContainer.Stats;
		S.MergeSeconds += Stats.BlobsSeconds;
		S.CompressSeconds = Stats.DictionarySeconds + Stats.CompressSeconds;
		S.WriteSeconds = Stats.WriteSeconds;
		S.OnDemandContainer = OnDemandExport::FContainerExport();
		S.OnDemandCompressor.Reset();
	};
	if (!S.bOnDemandBlobsOk)
	{
		return;
	}
	if (S.OnDemandContainer.Blobs.IsEmpty())
	{
		S.bExportOk = true;
		UE_LOGF(LogASDTool, Display, "  On-demand export: no entries; the job publishes no artifact: %ls", *S.Job->OutputPath);
		return;
	}
	if (!S.bOnDemandTrainOk)
	{
		UE_LOGF(LogASDTool, Error, "  On-demand export: the dictionary does not train: %ls", *S.Job->OutputPath);
		return;
	}

	OnDemandExport::FContainerConfig ContainerConfig;
	ContainerConfig.OutputDir = GetOnDemandJobDir(*S.Job);
	ContainerConfig.TocFileName = OnDemandExport::GetOnDemandTocFileName(FPaths::GetCleanFilename(S.Job->OutputPath));
	ContainerConfig.ContainerName = OnDemandExport::GetOnDemandContainerName(S.OnDemandLibrary->CodeContainer, S.Job->AdapterFamily, S.Job->ABI);
	ContainerConfig.BuildVersion = SourceBuild;
	ContainerConfig.TargetPlatform = TEXT("Windows");

	// Partitions are content-addressed, so a rerun must not leave those of an earlier result next to the new TOC
	if (!IFileManager::Get().DeleteDirectory(*ContainerConfig.OutputDir, /*RequireExists=*/false, /*Tree=*/true))
	{
		UE_LOGF(LogASDTool, Error, "  On-demand export: cannot clear '%ls'", *ContainerConfig.OutputDir);
		return;
	}

	OnDemandExport::FContainerResult Result;
	if (!OnDemandExport::WriteContainerExport(*S.OnDemandLibrary, S.OnDemandContainer, S.Job->AdapterFamily, S.Job->ABI, *S.OnDemandCompressor, ContainerConfig, Result))
	{
		UE_LOGF(LogASDTool, Error, "  On-demand export failed: %ls", *ContainerConfig.OutputDir);
		return;
	}
	S.bExportOk = true;
	S.OnDemandTocPath = Result.TocPath;
	S.ArtifactId = Result.TocId;
	S.ArtifactSize = Result.TocSize;

	// Unmapped entries are graphics PSOs and keys of shaders that are not in the library's groups. The time not in a
	// step is spent queued, mostly for the dictionary pipe.
	const OnDemandExport::FLibraryExportStats& Stats = S.OnDemandContainer.Stats;
	const double TotalSeconds = FPlatformTime::Seconds() - S.OnDemandExportStart;
	const double StepSeconds = Stats.BlobsSeconds + Stats.DictionarySeconds + Stats.CompressSeconds + Stats.WriteSeconds;
	UE_LOGF(LogASDTool, Display, "  On-demand export: %d entries (%d compute, %d partial, %d unmapped) -> %d blobs of %d groups, %lld -> %lld bytes (%.1f%%) + %d byte dictionary, %d partitions, TOC %lld bytes, in %.1fs (blobs %.1fs, queued %.1fs, dictionary %.1fs, compress %.1fs, write %.1fs): %ls",
		Stats.NumEntries, Stats.NumComputeEntries, Stats.NumPartialEntries, Stats.NumUnmappedEntries, Stats.NumBlobs, Stats.NumGroups,
		Stats.PayloadBytes, Stats.BlobBytes, 100.0 * Stats.BlobBytes / FMath::Max<int64>(Stats.PayloadBytes, 1), Stats.DictionaryBytes,
		Result.NumPartitions, Result.TocSize, TotalSeconds,
		Stats.BlobsSeconds, FMath::Max(TotalSeconds - StepSeconds, 0.0), Stats.DictionarySeconds, Stats.CompressSeconds, Stats.WriteSeconds, *Result.TocPath);
}

// ================================================================================================
// Phase B -- fetch -> merge -> compress -> write, plus the on-demand export of install-on-demand
// libraries after merge. Call after all existence queries finish
// (or after this job's query in sequential mode). Merge also waits for compilation.
// Miss-only jobs receive an empty completed FetchTask. Hits that were not fetched or decoded
// are compiled in a recovery pass that merge also waits for.
// ================================================================================================
static void ScheduleJobFinalization(
	FJobState&                       S,
	const FApplicationDesc&          AppDesc,
	const FCompilePSDBPipelineConfig& Config,
	UE::Tasks::FPipe&                MergePipe,
	UE::Tasks::FPipe&                CompressPipe,
	UE::Tasks::FPipe&                WritePipe,
	UE::DerivedData::FRequestOwner&  PutOwner,
	FCriticalSection&                PutLock)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ScheduleJobFinalization);
	using namespace UE::Tasks;

	check(S.CompileTask.IsValid() && S.CompileTimed.IsValid());

	// Per library, the SODB name is the library name
	S.OnDemandLibrary = Config.bPerLibrary ? Config.OnDemandLibraries.Find(S.Job->SODBName) : nullptr;

	S.FetchTask = LaunchFetch(S.Plan);

	const double FetchStart = FPlatformTime::Seconds();
	FTask FetchTimed = Launch(UE_SOURCE_LOCATION,
		[&S, FetchStart]
		{
			S.FetchSeconds = FPlatformTime::Seconds() - FetchStart;
		},
		Prerequisites(S.FetchTask));

	// The recovery compile task only exists once the fetch result is known, so merge waits on an event
	// that completes after it (or immediately when there is nothing to recover).
	FTaskEvent RecoveryDone{ UE_SOURCE_LOCATION };
	Launch(UE_SOURCE_LOCATION,
		[&S, &AppDesc, &Config, RecoveryDone]() mutable
		{
			S.RecoveryIndices = S.FetchTask.GetResult().RecoveryIndices;
			if (!S.RecoveryIndices.IsEmpty())
			{
				const double RecoveryStart = FPlatformTime::Seconds();
				S.RecoveryCompileTask = DispatchCompileJob(Config, S.SODBEntries.ToSharedRef(), S.RecoveryIndices, *S.Job, AppDesc,
					S.Metadata.AppProfileVersion, S.JobIndex, S.SharedSplit, TEXT("recovery"));
				FTask RecoveryTimed = Launch(UE_SOURCE_LOCATION,
					[&S, RecoveryStart]
					{
						S.RecoverySeconds = FPlatformTime::Seconds() - RecoveryStart;
					},
					Prerequisites(S.RecoveryCompileTask));
				RecoveryDone.AddPrerequisites(RecoveryTimed);
			}
			RecoveryDone.Trigger();
		},
		Prerequisites(FetchTimed));

	const EPSDBValueLayout ValueLayout = Config.bGroupPSDBValues ? EPSDBValueLayout::Grouped : EPSDBValueLayout::InsertionOrder;
	if (Config.bSerialMergeAndCompression)
	{
		S.MergeTask = MergePipe.Launch(UE_SOURCE_LOCATION,
			[&S, ValueLayout, &PutOwner, &PutLock]
			{
				MergeAndSerializeJob(S, ValueLayout, PutOwner, PutLock);
			},
			Prerequisites(FetchTimed, S.CompileTimed, RecoveryDone));
	}
	else
	{
		S.MergeTask = Launch(UE_SOURCE_LOCATION,
			[&S, ValueLayout, &PutOwner, &PutLock]
			{
				MergeAndSerializeJob(S, ValueLayout, PutOwner, PutLock);
			},
			Prerequisites(FetchTimed, S.CompileTimed, RecoveryDone));
	}

	// Compression and disk writing use separate stages so disk contention can be limited
	// independently of CPU work.
	auto CompressBody = [&S, &Config]
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(CompressPSDB);
		if (!S.bSerializeOk)
		{
			return;
		}
		// An on-demand library publishes its container, not the PSDB file; the serialized PSDB only gave its identity
		if (S.OnDemandLibrary)
		{
			S.SerializedPSDB.Empty();
			S.bCompressOk = true;
			return;
		}
		if (!Config.bCompress)
		{
			S.bCompressOk = true;
			return;
		}

		const double CompressStart = FPlatformTime::Seconds();
		const int64 ChunkSize = (Config.CompressChunkSizeMB > 0)
			? (int64)Config.CompressChunkSizeMB * 1024 * 1024
			: (int64)ASDCore::DefaultCompressChunkSizeMB * 1024 * 1024;
		if (!ASDCore::CompressBuffer(S.SerializedPSDB, ASDCore::PSDBCompressedMagic, ChunkSize, Config.CompressRecipe, S.CompressedPSDB))
		{
			UE_LOGF(LogASDTool, Error, "  Compression failed for %ls", *S.Job->OutputPath);
			S.bCompressOk = false;
			S.SerializedPSDB.Empty();
			return;
		}
		S.bCompressOk = true;
		S.CompressSeconds = FPlatformTime::Seconds() - CompressStart;
		S.SerializedPSDB.Empty();
	};
	if (Config.bSerialMergeAndCompression)
	{
		S.CompressTask = CompressPipe.Launch(UE_SOURCE_LOCATION, MoveTemp(CompressBody), Prerequisites(S.MergeTask));
	}
	else
	{
		S.CompressTask = Launch(UE_SOURCE_LOCATION, MoveTemp(CompressBody), Prerequisites(S.MergeTask));
	}

	auto WriteBody = [&S, &Config]
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(PublishPSDB);
		if (!S.bSerializeOk || !S.bCompressOk)
		{
			S.SerializedPSDB.Empty();
			S.CompressedPSDB.Empty();
			return;
		}
		// The export task writes the container and sets the artifact identity
		if (S.OnDemandLibrary)
		{
			S.bWriteOk = true;
			return;
		}

		TConstArrayView64<uint8> OutputBytes = Config.bCompress
			? TConstArrayView64<uint8>(S.CompressedPSDB.GetData(), S.CompressedPSDB.Num())
			: TConstArrayView64<uint8>(S.SerializedPSDB.GetData(), S.SerializedPSDB.Num());

		const double WriteStart = FPlatformTime::Seconds();
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(WritePSDBFile);
			S.bWriteOk = ASDCore::WriteBufferToFileAtomically(OutputBytes, S.Job->OutputPath);
		}
		if (!S.bWriteOk)
		{
			UE_LOGF(LogASDTool, Error, "  Failed to write PSDB artifact: %ls", *S.Job->OutputPath);
			S.SerializedPSDB.Empty();
			S.CompressedPSDB.Empty();
			S.WriteSeconds = FPlatformTime::Seconds() - WriteStart;
			return;
		}

		{
			TRACE_CPUPROFILER_EVENT_SCOPE(HashPSDBFile);
			S.bWriteOk = ASDCore::HashFileContents(S.Job->OutputPath, S.ArtifactId, S.ArtifactSize);
		}
		S.WriteSeconds = FPlatformTime::Seconds() - WriteStart;
		if (!S.bWriteOk)
		{
			UE_LOGF(LogASDTool, Error, "  Failed to hash published PSDB: %ls", *S.Job->OutputPath);
		}
		S.SerializedPSDB.Empty();
		S.CompressedPSDB.Empty();
	};
	if (Config.bParallelDiskWrite)
	{
		S.WriteTask = Launch(UE_SOURCE_LOCATION, MoveTemp(WriteBody), Prerequisites(S.CompressTask));
	}
	else
	{
		S.WriteTask = WritePipe.Launch(UE_SOURCE_LOCATION, MoveTemp(WriteBody), Prerequisites(S.CompressTask));
	}

	if (S.OnDemandLibrary)
	{
		// zstd's dictionary trainer is single-threaded and not thread-safe, so trainings queue on one pipe rather than
		// each export holding a worker while another trains. Container writes follow the same disk-write setting as PSDB files.
		static UE::Tasks::FPipe DictionaryPipe{ TEXT("ASDOnDemandDictionary") };
		S.ExportBlobsTask = Launch(UE_SOURCE_LOCATION, [&S] { BuildOnDemandBlobs(S); }, Prerequisites(S.MergeTask));
		S.TrainTask = DictionaryPipe.Launch(UE_SOURCE_LOCATION, [&S] { TrainOnDemandDictionary(S); }, Prerequisites(S.ExportBlobsTask));
		auto ExportBody = [&S, &Config] { ExportOnDemandJob(S, Config.SourceBuild); };
		if (Config.bParallelDiskWrite)
		{
			S.ExportTask = Launch(UE_SOURCE_LOCATION, MoveTemp(ExportBody), Prerequisites(S.TrainTask));
		}
		else
		{
			S.ExportTask = WritePipe.Launch(UE_SOURCE_LOCATION, MoveTemp(ExportBody), Prerequisites(S.TrainTask));
		}
		S.Complete.AddPrerequisites(S.ExportTask);
	}

	S.Complete.AddPrerequisites(S.WriteTask);
	S.Complete.Trigger();
}

// ================================================================================================
// End-of-run diagnostics. Excluded jobs do not prevent publishing other complete groups.
// ================================================================================================
// Partial outputs remain on disk for diagnosis but are never published to the manifest.
static bool IsJobPublishable(const FJobState& S)
{
	return S.bPlanOk && !S.Report.bFatal && S.bSerializeOk && S.bCompressOk && S.bWriteOk && S.bIdentityOk && !S.bPartial
		&& (!S.OnDemandLibrary || S.bExportOk);
}

static void LogRunSummary(
	const TArray<TUniquePtr<FJobState>>& States,
	ASDCore::EPSDBDelivery               Delivery,
	int32                                NumBptPackageFailures,
	bool                                 bDDCEnabled,
	bool                                 bDDCFetchOnly,
	double                               PutWaitSeconds,
	double                               RunSeconds)
{
	int32 NumOk      = 0;
	int32 NumPartial = 0;
	int32 NumFailed  = 0;
	int64 TotalPutRequested = 0;
	int64 TotalPutSucceeded = 0;
	int64 TotalPutFailed = 0;
	int64 TotalPutSkipped = 0;
	struct FDdcSummaryRow
	{
		int32 JobIndex = INDEX_NONE;
		int32 Requested = 0;
		int32 Succeeded = 0;
		int32 Failed = 0;
		int32 Skipped = 0;
		bool bCacheEnabled = false;
	};
	TArray<FDdcSummaryRow> DdcRows;
	DdcRows.Reserve(States.Num());

	UE_LOGF(LogASDTool, Display, "");
	UE_LOGF(LogASDTool, Display, "=== CompilePSDBs Summary ===");
	UE_LOGF(LogASDTool, Display,
		"  %-4ls %-28ls %-17ls %-32ls %-8ls %7ls %7ls %7ls %9ls %9ls %8ls %6ls %8ls %8ls %8ls %7ls %8ls %7ls",
		TEXT("Job"), TEXT("Family"), TEXT("ABI"), TEXT("SODB"), TEXT("Type"),
		TEXT("PSOs"), TEXT("Hits"), TEXT("Recov"), TEXT("Compiled"), TEXT("Skipped"), TEXT("Written"),
		TEXT("OK"), TEXT("Fetch"), TEXT("Compile"), TEXT("Recovery"), TEXT("Merge"), TEXT("Compress"), TEXT("Write"));
	for (int32 i = 0; i < States.Num(); ++i)
	{
		const FJobState& S = *States[i];
		const bool bJobOk = IsJobPublishable(S);
		if (S.bPartial)
		{
			++NumPartial;
			++NumFailed;
		}
		else if (!bJobOk)
		{
			++NumFailed;
		}
		else
		{
			++NumOk;
		}
		const TCHAR* Status = S.bPartial ? TEXT("PART") : !bJobOk ? TEXT("FAIL") : TEXT("OK");
		UE_LOGF(LogASDTool, Display,
			"  %-4d %-28ls %-17llu %-32ls %-8ls %7d %7d %7d %9d %9d %8d %6ls %7.1fs %7.1fs %7.1fs %6.1fs %7.1fs %6.1fs",
			i, *S.Job->AdapterFamily, S.Job->ABI, *S.Job->SODBName,
			S.OnDemandLibrary ? TEXT("OnDemand") : ASDCore::GetPSDBDeliveryName(Delivery),
			S.Plan.NumTotalPSOs, S.Plan.NumHits, S.NumRecovered, S.NumCompiled, S.Report.NumSkippedUnsupported, S.NumWritten,
			Status,
			S.FetchSeconds, S.CompileSeconds, S.RecoverySeconds, S.MergeSeconds, S.CompressSeconds, S.WriteSeconds);

		FDdcSummaryRow& DdcRow = DdcRows.AddDefaulted_GetRef();
		DdcRow.JobIndex = i;
		DdcRow.Requested = S.PutStats.Requested.load(std::memory_order_relaxed);
		DdcRow.Succeeded = S.PutStats.Succeeded.load(std::memory_order_relaxed);
		DdcRow.Failed = S.PutStats.Failed.load(std::memory_order_relaxed);
		// PutOwner.Wait() has drained all callbacks before these relaxed atomic loads.
		DdcRow.Skipped = S.PutStats.Skipped.load(std::memory_order_relaxed);
		DdcRow.bCacheEnabled = S.Plan.bCacheEnabled;
		TotalPutRequested += DdcRow.Requested;
		TotalPutSucceeded += DdcRow.Succeeded;
		TotalPutFailed += DdcRow.Failed;
		TotalPutSkipped += DdcRow.Skipped;
	}

	if (!bDDCEnabled)
	{
		UE_LOGF(LogASDTool, Display, "  DDC.Put: disabled");
	}
	else if (bDDCFetchOnly)
	{
		UE_LOGF(LogASDTool, Display, "  DDC.Put: skipped (-DDCFetchOnly)");
	}
	else if (TotalPutRequested == 0 && TotalPutSucceeded == 0 && TotalPutFailed == 0 && TotalPutSkipped == 0)
	{
		UE_LOGF(LogASDTool, Display, "  DDC.Put: enabled, no puts or skips");
	}
	else
	{
		UE_LOGF(LogASDTool, Display, "=== DDC.Put Summary ===");
		for (const FDdcSummaryRow& DdcRow : DdcRows)
		{
			UE_LOGF(LogASDTool, Display,
				"  DDC.Put job %d: requested=%d, succeeded=%d, failed=%d (includes canceled), skipped=%d%ls",
				DdcRow.JobIndex, DdcRow.Requested, DdcRow.Succeeded, DdcRow.Failed, DdcRow.Skipped,
				DdcRow.bCacheEnabled ? TEXT("") : TEXT(" (disabled for this job)"));
		}
		UE_LOGF(LogASDTool, Display,
			"  DDC.Put total: requested=%lld, succeeded=%lld, failed=%lld (includes canceled), skipped=%lld",
			static_cast<long long>(TotalPutRequested), static_cast<long long>(TotalPutSucceeded),
			static_cast<long long>(TotalPutFailed), static_cast<long long>(TotalPutSkipped));
		if (TotalPutFailed > 0)
		{
			UE_LOGF(LogASDTool, Warning, "  DDC.Put: %lld request(s) failed; failures are nonfatal",
				static_cast<long long>(TotalPutFailed));
		}
	}
	if (NumBptPackageFailures > 0)
	{
		UE_LOGF(LogASDTool, Display,
			"  BPT: %d (AdapterFamily, ABI) group(s) withheld after a packaging failure", NumBptPackageFailures);
	}
	if (bDDCEnabled && (TotalPutRequested > 0 || TotalPutSucceeded > 0 || TotalPutFailed > 0 || TotalPutSkipped > 0) && PutWaitSeconds > 0.05)
	{
		UE_LOGF(LogASDTool, Display,
			"  DDC.Put: drained in %.2fs (overlapped with the pipeline)", PutWaitSeconds);
	}
	UE_LOGF(LogASDTool, Display,
		"=== CompilePSDBs complete: %d succeeded, %d failed (including %d partial) in %.1fs ===",
		NumOk, NumFailed, NumPartial, RunSeconds);

}

// ================================================================================================
// Job-list validation (before any job is submitted).
// ================================================================================================

/** Reject job lists whose outputs would clobber each other through a shared PSDB path. */
static bool ValidateCompileJobPaths(const FASDCompileJobList& JobList)
{
	// Lowercased because TMap key equality is case-sensitive but these paths are not.
	auto NormalizePath = [](const FString& Path)
	{
		FString Normalized = FPaths::ConvertRelativePathToFull(Path);
		FPaths::NormalizeFilename(Normalized);
		return Normalized.ToLower();
	};

	TMap<FString, FString> OutputPathOwners;
	for (const FASDCompileJobItem& Job : JobList.Jobs)
	{
		const FString NormalizedOutputPath = NormalizePath(Job.OutputPath);
		if (const FString* ExistingSODBPath = OutputPathOwners.Find(NormalizedOutputPath))
		{
			UE_LOGF(LogASDTool, Error,
				"Duplicate PSDB output path '%ls' for jobs '%ls' and '%ls'",
				*Job.OutputPath, **ExistingSODBPath, *Job.SODBPath);
			return false;
		}
		OutputPathOwners.Add(NormalizedOutputPath, Job.SODBPath);
	}

	return true;
}

// ================================================================================================
// Public API -- Host-side PSDB compilation pipeline.
// ================================================================================================

static void CleanupHostTemps(
	TMap<FString, FSharedSODBSplit>& SharedSplits,
	TArray<TUniquePtr<FJobState>>& States)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(CleanupHostTemps);
	for (TPair<FString, FSharedSODBSplit>& Pair : SharedSplits)
	{
		if (!Pair.Value.Dir.IsEmpty())
		{
			IFileManager::Get().DeleteDirectory(*Pair.Value.Dir, /*RequireExists=*/false, /*Tree=*/true);
			Pair.Value.Dir.Empty();
		}
	}
	for (TUniquePtr<FJobState>& S : States)
	{
		if (S.IsValid() && !S->UbaTempDir.IsEmpty())
		{
			IFileManager::Get().DeleteDirectory(*S->UbaTempDir, /*RequireExists=*/false, /*Tree=*/true);
			S->UbaTempDir.Empty();
		}
		if (S.IsValid() && !S->RecoveryUbaTempDir.IsEmpty())
		{
			IFileManager::Get().DeleteDirectory(*S->RecoveryUbaTempDir, /*RequireExists=*/false, /*Tree=*/true);
			S->RecoveryUbaTempDir.Empty();
		}
	}
}

static bool PrepareSharedSODBInputs(
	const FASDCompileJobList& JobList,
	const FCompilePSDBPipelineConfig& Config,
	TMap<FString, FSharedSODBSplit>& SharedSplits,
	TArray<TUniquePtr<FJobState>>& States)
{
	if (Config.bUseDDCCache)
	{
		UE::DerivedData::GetCache();
		if (Config.bDDCFetchOnly)
		{
			UE_LOGF(LogASDTool, Display, "DDC: fetch-only mode (-DDCFetchOnly): cached PSOs are fetched, nothing is put");
		}
	}
	FVerifiedCompileInputs Verified;
	if (!VerifyCompileJobInputs(JobList, Verified))
	{
		return false;
	}
	const TMap<FString, FIoHash>& SODBIds = Verified.SODBIds;
	const TMap<FString, TSharedPtr<const TArray<FSODBEntry>>>& SODBCache = Verified.SODBCache;

	const int32 NumJobs = JobList.Jobs.Num();
	States.Reserve(NumJobs);
	if (Config.DispatchMode == EDispatchMode::UBA && NumJobs > 0)
	{
		const FString SplitParent = Config.TempRoot / TEXT("SODB_Shards");
		for (const TPair<FString, TSharedPtr<const TArray<FSODBEntry>>>& Pair : SODBCache)
		{
			if (!Pair.Value.IsValid() || Pair.Value->IsEmpty())
			{
				continue;
			}
			FSharedSODBSplit Split;
			if (!WriteSharedSODBSplit(SplitParent, *Pair.Value, Config.UbaBatchSize, Split))
			{
				UE_LOGF(LogASDTool, Error, "CompilePSDBs: failed to write shared SODB split for %ls", *Pair.Key);
				return false;
			}
			SharedSplits.Add(Pair.Key, MoveTemp(Split));
		}
	}

	for (int32 i = 0; i < NumJobs; ++i)
	{
		States.Add(MakeUnique<FJobState>());
	}

	// Prepare stable job state before any asynchronous planning or dispatch.
	for (int32 JobIndex = 0; JobIndex < NumJobs; ++JobIndex)
	{
		const FASDCompileJobItem& Job = JobList.Jobs[JobIndex];
		FJobState& S = *States[JobIndex];
		S.Job = &Job;
		S.JobIndex = JobIndex;
		S.SerializeTempDir = MakeCompileJobTempDirectory(Config.TempRoot, Job.AdapterFamily, Job.ABI, JobIndex, TEXT("serialize"));
		S.Metadata = BuildJobMetadata(JobList.AppDesc, Job);
		S.Metadata.AppProfileVersion = Verified.AppProfileVersions[JobIndex];
		S.Metadata.CompilerVersion = Verified.CompilerVersions[JobIndex];
		S.bProfileOk = true;
		S.SODBEntries = SODBCache.FindRef(Job.SODBPath);
		S.SharedSplit = SharedSplits.Find(Job.SODBPath);
		const FIoHash* SODBId = SODBIds.Find(Job.SODBPath);
		if (SODBId == nullptr)
		{
			UE_LOGF(LogASDTool, Error,
				"CompilePSDBs: verified SODB id disappeared for job %d (%ls abi %llu) at '%ls'",
				JobIndex, *Job.AdapterFamily, Job.ABI, *Job.SODBPath);
			return false;
		}
		S.SODBId = *SODBId;
	}

	return true;
}

static UE::Tasks::FTaskEvent ScheduleCompileJobs(
	const FASDCompileJobList& JobList,
	const FCompilePSDBPipelineConfig& Config,
	TArray<TUniquePtr<FJobState>>& States,
	UE::Tasks::FPipe& MergePipe,
	UE::Tasks::FPipe& CompressPipe,
	UE::Tasks::FPipe& WritePipe,
	UE::DerivedData::FRequestOwner& PutOwner,
	FCriticalSection& PutLock)
{
	using namespace UE::Tasks;
	FTaskEvent JobsComplete{ UE_SOURCE_LOCATION };
	for (const TUniquePtr<FJobState>& S : States)
	{
		JobsComplete.AddPrerequisites(S->Complete);
	}

	auto Finalize = [&JobList, &Config, &MergePipe, &CompressPipe, &WritePipe, &PutOwner, &PutLock](FJobState& S)
	{
		ScheduleJobFinalization(S, JobList.AppDesc, Config, MergePipe, CompressPipe, WritePipe, PutOwner, PutLock);
	};

	if (Config.bSequential)
	{
		// Chain whole jobs, including failed plans, without blocking task workers.
		FTask Previous = MakeCompletedTask<void>();
		for (const TUniquePtr<FJobState>& State : States)
		{
			FJobState& S = *State;
			FTask PlanTask = Launch(UE_SOURCE_LOCATION, [&S, &JobList, &Config, Finalize]
			{
				if (!PlanAndDispatchJob(S, JobList.AppDesc, Config))
				{
					S.Complete.Trigger();
					return;
				}
				AddNested(Launch(UE_SOURCE_LOCATION, [&S, Finalize]
				{
					Finalize(S);
				}, S.ExistsTask));
			}, Previous);
			JobsComplete.AddPrerequisites(PlanTask);
			Previous = Launch(UE_SOURCE_LOCATION, []
			{
			}, Prerequisites(PlanTask, S.Complete));
		}
		JobsComplete.AddPrerequisites(Previous);
	}
	else
	{
		// Compile misses as each query completes, but do not download hits until all queries
		// finish: both phases share the bounded DDC HTTP connection pool.
		FTaskEvent AllExistsComplete{ UE_SOURCE_LOCATION };
		for (const TUniquePtr<FJobState>& State : States)
		{
			FJobState& S = *State;
			if (PlanAndDispatchJob(S, JobList.AppDesc, Config))
			{
				AllExistsComplete.AddPrerequisites(S.ExistsTask);
			}
			else
			{
				S.Complete.Trigger();
			}
		}
		AllExistsComplete.Trigger();
		FTask ScheduleTask = Launch(UE_SOURCE_LOCATION, [&States, Finalize]
		{
			UE_LOGF(LogASDTool, Display, "CompilePSDBs: all exists done; kicking DDC fetch/merge/compress");
			for (const TUniquePtr<FJobState>& S : States)
			{
				if (S->bPlanOk)
				{
					Finalize(*S);
				}
			}
		}, AllExistsComplete);
		JobsComplete.AddPrerequisites(ScheduleTask);
	}

	JobsComplete.Trigger();
	return JobsComplete;
}

// ================================================================================================
// Clean-run cleanup
// ================================================================================================

// Only strictly under OutputRoot, and never the publish root, its PSDBData/, or anything containing them.
static bool IsRemovableIntermediate(const FString& Directory, const FCompileCleanupRequest& Request)
{
	const FString PublishedData = Request.PublishRoot / PublishedDataDirectoryName;
	return FPaths::IsUnderDirectory(Directory, Request.OutputRoot) && !FPaths::IsSamePath(Directory, Request.OutputRoot)
		&& !FPaths::IsSamePath(Directory, Request.PublishRoot) && !FPaths::IsUnderDirectory(Request.PublishRoot, Directory)
		&& !FPaths::IsUnderDirectory(Directory, PublishedData);
}

// Removes Directory and its subdirectories bottom-up, each only once empty. Returns true when Directory is gone.
static bool RemoveEmptyDirectoryTree(const FString& Directory, bool bExpectLeftovers, FCompileCleanupResult& InOutResult)
{
	IFileManager& FileManager = IFileManager::Get();
	TArray<FString> Subdirectories;
	FileManager.FindFiles(Subdirectories, *(Directory / TEXT("*")), /*Files=*/false, /*Directories=*/true);
	bool bChildrenRemoved = true;
	for (const FString& Subdirectory : Subdirectories)
	{
		bChildrenRemoved &= RemoveEmptyDirectoryTree(Directory / Subdirectory, bExpectLeftovers, InOutResult);
	}

	FileManager.DeleteDirectory(*Directory, /*RequireExists=*/false, /*Tree=*/false);
	if (!FileManager.DirectoryExists(*Directory))
	{
		++InOutResult.NumRemovedDirectories;
		return true;
	}
	// A parent kept only because a child was kept is neither counted nor reported again.
	if (bChildrenRemoved)
	{
		++InOutResult.NumKeptDirectories;
		if (bExpectLeftovers)
		{
			UE_LOGF(LogASDTool, Verbose, "Cleanup: kept '%ls'", *Directory);
		}
		else
		{
			UE_LOGF(LogASDTool, Warning, "Cleanup: '%ls' is not empty; left in place", *Directory);
		}
	}
	return false;
}

FCompileCleanupResult RemoveCompileIntermediates(const FCompileCleanupRequest& Request)
{
	FCompileCleanupResult Result;
	IFileManager& FileManager = IFileManager::Get();

	TArray<FString> JobDirectories;
	TArray<FString> FamilyDirectories;
	for (const FString& OutputPath : Request.JobOutputPaths)
	{
		const FString JobDirectory = FPaths::GetPath(OutputPath);
		if (!IsRemovableIntermediate(JobDirectory, Request))
		{
			UE_LOGF(LogASDTool, Warning, "Cleanup: skipping '%ls' (outside the output root or inside published data)", *JobDirectory);
			continue;
		}
		JobDirectories.AddUnique(JobDirectory);
		const FString FamilyDirectory = FPaths::GetPath(JobDirectory);
		if (IsRemovableIntermediate(FamilyDirectory, Request))
		{
			FamilyDirectories.AddUnique(FamilyDirectory);
		}

		if (!Request.bKeepReports)
		{
			// <name>.report.json plus per-pass <name>.<pass>.report.json.
			TArray<FString> Reports;
			FileManager.FindFiles(Reports, *(JobDirectory / (FPaths::GetCleanFilename(OutputPath) + TEXT("*.report.json"))),
				/*Files=*/true, /*Directories=*/false);
			for (const FString& Report : Reports)
			{
				if (FileManager.Delete(*(JobDirectory / Report), /*RequireExists=*/false))
				{
					++Result.NumRemovedReports;
				}
				else
				{
					UE_LOGF(LogASDTool, Warning, "Cleanup: could not delete '%ls'", *(JobDirectory / Report));
				}
			}
		}
	}

	for (const FString& JobDirectory : JobDirectories)
	{
		RemoveEmptyDirectoryTree(JobDirectory, Request.bKeepReports, Result);
	}
	for (const FString& FamilyDirectory : FamilyDirectories)
	{
		// Non-tree: removed only when every ABI folder below it is gone.
		if (FileManager.DirectoryExists(*FamilyDirectory))
		{
			FileManager.DeleteDirectory(*FamilyDirectory, /*RequireExists=*/false, /*Tree=*/false);
			if (!FileManager.DirectoryExists(*FamilyDirectory))
			{
				++Result.NumRemovedDirectories;
				continue;
			}
			// Counted only when kept for its own files; a kept ABI folder below it was counted already, so a
			// family folder that keeps both its own files and an ABI folder counts once, through the latter.
			TArray<FString> RemainingSubdirectories;
			FileManager.FindFiles(RemainingSubdirectories, *(FamilyDirectory / TEXT("*")), /*Files=*/false, /*Directories=*/true);
			if (RemainingSubdirectories.IsEmpty())
			{
				++Result.NumKeptDirectories;
			}
		}
	}
	// A caller-supplied temp root outside the output root is not ours to remove.
	if (!Request.TempRoot.IsEmpty() && IsRemovableIntermediate(Request.TempRoot, Request) && FileManager.DirectoryExists(*Request.TempRoot))
	{
		RemoveEmptyDirectoryTree(Request.TempRoot, /*bExpectLeftovers=*/false, Result);
	}

	UE_LOGF(LogASDTool, Display, "Cleanup: removed %d folder(s) and %d report(s), kept %d folder(s) (reports kept: %ls)",
		Result.NumRemovedDirectories, Result.NumRemovedReports, Result.NumKeptDirectories,
		Request.bKeepReports ? TEXT("yes") : TEXT("no"));
	return Result;
}

bool ShouldRemoveCompileIntermediates(const FCompileRunOutcome& Outcome, FString& OutSkipReason)
{
	if (!Outcome.bHasManifestPath)
	{
		OutSkipReason = TEXT("no manifest path, so there is no publish root to protect");
	}
	else if (Outcome.NumManifestFailures > 0)
	{
		OutSkipReason = TEXT("publication failed");
	}
	else
	{
		OutSkipReason.Reset();
		return true;
	}
	return false;
}

// An explicit empty result distinguishes a no-op update from a compile that never ran.
static bool WriteEmptyManifest(const FString& ManifestPath, const FCompilePSDBPipelineConfig& Config, const ASDCore::FApplicationDesc& Identity)
{
	ASDCore::FASDPSDBManifest EmptyManifest;
	EmptyManifest.SourceBuild = Config.SourceBuild;
	EmptyManifest.Identity = Identity;
	FString Error;
	if (!ASDCore::WriteASDPSDBManifest(ManifestPath, EmptyManifest, Error))
	{
		UE_LOGF(LogASDTool, Error, "CompilePSDBs: failed to write empty PSDB manifest: %ls", *Error);
		return false;
	}
	UE_LOGF(LogASDTool, Display, "CompilePSDBs: no jobs; wrote empty PSDB manifest: %ls", *ManifestPath);
	return true;
}

/** One library of a per-library compile: its publish plan and the manifest it publishes, in its publish dir. */
struct FLibraryPublishTarget
{
	FASDPublishPlan Plan;
	FString ManifestPath;
};

/** Per library, setup writes publish_plan.json in every library's publish dir (FASDCompileJobLibrary::Dir).
 *  OutLibraries is keyed by library name, the SODB name of its jobs. */
static bool ReadLibraryPublishPlans(const FCompilePSDBPipelineConfig& Config, TConstArrayView<ASDCore::FASDCompileJobLibrary> Libraries,
	TMap<FString, FLibraryPublishTarget>& OutLibraries)
{
	for (const ASDCore::FASDCompileJobLibrary& Library : Libraries)
	{
		const FString PublishDir = ShaderIndex::GetPublishDirPath(Config.OutputDir, Library.Dir);
		FLibraryPublishTarget& Target = OutLibraries.Add(Library.Name);
		Target.ManifestPath = PublishDir / TEXT("manifest.json");
		FString Error;
		if (!ReadASDPublishPlan(PublishDir / ASDPublishPlanFileName, Target.Plan, Error))
		{
			UE_LOGF(LogASDTool, Error, "CompilePSDBs: library %ls: %ls; run setup with -PerLibrary and the same -OutputDir", *Library.Name, *Error);
			return false;
		}
	}
	return true;
}

/** uploadpsdbs reads a manifest beside every library's publish plan, so a library without jobs (NoOp) gets an
 *  empty one. Returns the number of manifests that could not be written. */
static int32 WriteEmptyLibraryManifests(const FCompilePSDBPipelineConfig& Config, const ASDCore::FApplicationDesc& Identity,
	const TMap<FString, FLibraryPublishTarget>& Libraries, const TSet<FString>& LibrariesWithJobs)
{
	int32 NumFailures = 0;
	for (const TPair<FString, FLibraryPublishTarget>& Library : Libraries)
	{
		if (!LibrariesWithJobs.Contains(Library.Key))
		{
			// Setup only leaves a planned library without jobs when nothing changed; anything else is a stale plan
			if (Library.Value.Plan.Action != EASDPublishAction::NoOp)
			{
				UE_LOGF(LogASDTool, Error, "CompilePSDBs: library %ls has a %ls publish plan but no jobs; rerun setup with the same -OutputDir",
					*Library.Key, PublishActionToString(Library.Value.Plan.Action));
				++NumFailures;
				continue;
			}
			NumFailures += WriteEmptyManifest(Library.Value.ManifestPath, Config, Identity) ? 0 : 1;
		}
	}
	return NumFailures;
}

/** Requires caller-prepared clean output directories; the manifest describes only this run.
 *  Baseline filtering and manifest merging are handled outside this pipeline. */
int32 RunCompilePSDBPipeline(const FASDCompileJobList& JobList, FCompilePSDBPipelineConfig Config)
{
	GProfileVersionMismatch.store(false, std::memory_order_relaxed);
	using namespace UE::DerivedData;
	using namespace UE::Tasks;

	TRACE_CPUPROFILER_EVENT_SCOPE(RunCompilePSDBPipeline);

	TMap<FString, FLibraryPublishTarget> Libraries;
	if (Config.bPerLibrary)
	{
		if (!ReadLibraryPublishPlans(Config, JobList.Libraries, Libraries))
		{
			return 1;
		}
		for (const FASDCompileJobItem& Job : JobList.Jobs)
		{
			if (!Libraries.Contains(Job.SODBName))
			{
				UE_LOGF(LogASDTool, Error, "CompilePSDBs: library %ls has jobs but is not in the job list's libraries", *Job.SODBName);
				return 1;
			}
		}
		if (JobList.Jobs.IsEmpty())
		{
			return WriteEmptyLibraryManifests(Config, JobList.AppDesc, Libraries, TSet<FString>()) == 0 ? 0 : 1;
		}
	}
	else if (JobList.Jobs.IsEmpty())
	{
		if (Config.ManifestPath.IsEmpty())
		{
			UE_LOGF(LogASDTool, Error, "CompilePSDBs: 0 jobs requires -ManifestPath or -OutputDir to record an empty result");
			return 1;
		}
		return WriteEmptyManifest(Config.ManifestPath, Config, JobList.AppDesc) ? 0 : 1;
	}
	else
	{
		// One manifest carries one SODB; a per-library job list would publish every library into it.
		for (const FASDCompileJobItem& Job : JobList.Jobs)
		{
			if (!FPaths::IsSamePath(Job.SODBPath, JobList.Jobs[0].SODBPath))
			{
				UE_LOGF(LogASDTool, Error, "CompilePSDBs: the job list has several SODBs ('%ls', '%ls'); run setupcompilejobs with -PerLibrary",
					*JobList.Jobs[0].SODBPath, *Job.SODBPath);
				return 1;
			}
		}
	}

	if (Config.TempRoot.IsEmpty())
	{
		const FString OutputRoot = Config.OutputDir.IsEmpty() ? FPaths::GetPath(Config.ManifestPath) : Config.OutputDir;
		if (OutputRoot.IsEmpty())
		{
			UE_LOGF(LogASDTool, Error, "CompilePSDBs: cannot derive a temporary root without an output or manifest path");
			return 1;
		}
		Config.TempRoot = FPaths::ConvertRelativePathToFull(OutputRoot / ASDTool::CompileTempDirectoryName);
	}
	UE_LOGF(LogASDTool, Display, "CompilePSDBs: preparing temporary root: %ls", *Config.TempRoot);
	if (!IFileManager::Get().DeleteDirectory(*Config.TempRoot, /*RequireExists=*/false, /*Tree=*/true)
		|| !IFileManager::Get().MakeDirectory(*Config.TempRoot, /*Tree=*/true))
	{
		UE_LOGF(LogASDTool, Error, "CompilePSDBs: failed to prepare temporary root: %ls", *Config.TempRoot);
		return 1;
	}

	if (Config.DispatchMode == EDispatchMode::UBA && Config.CompileBackend != ECompileBackend::InProcess)
	{
		UE_LOGF(LogASDTool, Error, "CompilePSDBs: UBA requires -CompileBackend=InProcess; Exe is local-only");
		return 1;
	}
	if (Config.DispatchMode == EDispatchMode::UBA && Config.UbaBatchSize <= 0)
	{
		UE_LOGF(LogASDTool, Error, "CompilePSDBs: -UBABatchSize must be positive");
		return 1;
	}

	// UBA dispatch acquires its distributed-build controller here (unless the caller already
	// supplied one). All UBA/Horde plumbing lives behind AcquireUbaController (CompileUBA.cpp);
	// the command layer only sets DispatchMode = UBA.
	if (Config.DispatchMode == EDispatchMode::UBA)
	{
		if (Config.UbaController == nullptr)
		{
			FString UbaError;
			Config.UbaController = AcquireUbaController(UbaError);
			if (!Config.UbaController)
			{
				UE_LOGF(LogASDTool, Error, "CompilePSDBs -UBA: %ls", *UbaError);
				return 1;
			}
		}
		else if (!Config.bUbaControllerAlreadyInitialized)
		{
			Config.UbaController->InitializeController();
		}
	}

	if (Config.DispatchMode == EDispatchMode::UBA && !Config.UbaController->SupportsVirtualFiles())
	{
		UE_LOGF(LogASDTool, Error, "CompilePSDBs: UBA controller must support virtual files for compile request and report transport");
		return 1;
	}

	const double RunStart    = FPlatformTime::Seconds();
	const int32  NumJobs     = JobList.Jobs.Num();
	if (!ValidateCompileJobPaths(JobList))
	{
		return 1;
	}

	UE_LOGF(LogASDTool, Display,
		"CompilePSDBs: %d job(s), dispatch=%ls, compress=%d, recipe=%ls, mode=%ls, chunk=%d MB, serial-merge-and-compression=%d, parallel-disk-write=%d%ls",
		NumJobs, DispatchModeToString(Config.DispatchMode), Config.bCompress ? 1 : 0,
		Config.CompressRecipe == ASDCore::ECompressRecipe::Optimal2Parallel ? TEXT("Optimal2") : TEXT("Normal"),
		Config.CompressRecipe == ASDCore::ECompressRecipe::Optimal2Parallel ? TEXT("parallel") : TEXT("plain"),
		Config.CompressRecipe == ASDCore::ECompressRecipe::Optimal2Parallel
			? (Config.CompressChunkSizeMB > 0 ? Config.CompressChunkSizeMB : ASDCore::DefaultCompressChunkSizeMB)
			: 0,
		Config.bSerialMergeAndCompression ? 1 : 0,
		Config.bParallelDiskWrite ? 1 : 0,
		Config.bSequential ? TEXT(" (sequential)") : TEXT(""));

	// PutOwner outlives all merge tasks and is drained after the pipeline.
	FRequestOwner PutOwner(EPriority::Normal);
	FCriticalSection PutLock;

	// SerialMergeAndCompression limits merge and compression concurrency separately, not queued buffers.
	// Writes are serial unless ParallelDiskWrite is enabled.
	FPipe MergePipe{ TEXT("ASDPSDBMerge") };
	FPipe CompressPipe{ TEXT("ASDPSDBCompress") };
	FPipe WritePipe{ TEXT("ASDPSDBWrite") };

	TMap<FString, FSharedSODBSplit> SharedSplits;
	TArray<TUniquePtr<FJobState>> States;
	bool bSetupComplete = false;
	ON_SCOPE_EXIT
	{
		if (!bSetupComplete)
		{
			CleanupHostTemps(SharedSplits, States);
		}
	};
	if (!PrepareSharedSODBInputs(JobList, Config, SharedSplits, States))
	{
		return 1;
	}
	bSetupComplete = true;

	FTaskEvent JobsComplete = ScheduleCompileJobs(JobList, Config, States, MergePipe, CompressPipe, WritePipe, PutOwner, PutLock);
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(WaitForCompileJobs);
		JobsComplete.Wait();
	}

	const double PutWaitStart = FPlatformTime::Seconds();
	PutOwner.Wait();
	const double PutWaitSeconds = FPlatformTime::Seconds() - PutWaitStart;
	int32 NumBptPackageFailures = 0;
	int32 NumManifestFailures = 0;
	TArray<FString> PublishedOutputPaths;
	if (HasProfileVersionMismatch())
	{
		UE_LOGF(LogASDTool, Error,
			"Application profile version mismatch detected during compilation; not publishing the PSDB manifest.");
		NumManifestFailures = 1;
	}
	else
	{
		// Keyed by library (SODB name); the single-manifest run uses one empty key.
		TMap<FString, TArray<FPSDBPublishJob>> PublishJobsByLibrary;
		for (const TUniquePtr<FJobState>& State : States)
		{
			const FJobState& S = *State;
			FPSDBPublishJob& PublishJob = PublishJobsByLibrary.FindOrAdd(Config.bPerLibrary ? S.Job->SODBName : FString()).AddDefaulted_GetRef();
			PublishJob.AdapterFamily = S.Job->AdapterFamily;
			PublishJob.ABI = S.Job->ABI;
			PublishJob.CompileInputsId = S.Job->CompileInputsId;
			PublishJob.CompilerVersion = S.Job->CompilerVersion;
			PublishJob.OutputPath = S.Job->OutputPath;
			PublishJob.OnDemandTocPath = S.OnDemandTocPath;
			PublishJob.bOnDemand = S.OnDemandLibrary != nullptr;
			PublishJob.SODBId = S.SODBId;
			PublishJob.PSDBId = S.PSDBId;
			PublishJob.PSDBSize = S.PSDBSize;
			PublishJob.ArtifactId = S.ArtifactId;
			PublishJob.ArtifactSize = S.ArtifactSize;
			PublishJob.bPublishable = IsJobPublishable(S);
		}

		PublishJobsByLibrary.KeySort(TLess<FString>());
		TSet<FString> LibrariesWithJobs;
		for (const TPair<FString, TArray<FPSDBPublishJob>>& Library : PublishJobsByLibrary)
		{
			FPSDBPublishConfig PublishConfig;
			PublishConfig.ManifestPath = Config.bPerLibrary ? Libraries.FindChecked(Library.Key).ManifestPath : Config.ManifestPath;
			// Job inputs live under <OutputRoot>/<family>/<abi>/, so scratch in the run's temp root never overlaps one.
			PublishConfig.ScratchRoot = Config.TempRoot / TEXT("bpt_scratch");
			if (Config.bPerLibrary)
			{
				PublishConfig.ScratchRoot /= Library.Key;
			}
			PublishConfig.SourceBuild = Config.SourceBuild;
			PublishConfig.Identity = JobList.AppDesc;
			PublishConfig.Delivery = Config.Delivery;

			// A library that fails to publish does not stop the others; the run still fails.
			const FPSDBPublishResult PublishResult = PublishCompletedJobs(Library.Value, PublishConfig);
			NumBptPackageFailures += PublishResult.NumBptPackageFailures;
			if (!PublishResult.bSucceeded)
			{
				++NumManifestFailures;
				if (Config.bPerLibrary)
				{
					UE_LOGF(LogASDTool, Error, "CompilePSDBs: library %ls was not published", *Library.Key);
				}
			}
			PublishedOutputPaths.Append(PublishResult.PublishedOutputPaths);
			LibrariesWithJobs.Add(Library.Key);
		}
		if (Config.bPerLibrary)
		{
			NumManifestFailures += WriteEmptyLibraryManifests(Config, JobList.AppDesc, Libraries, LibrariesWithJobs);
		}
	}

	CleanupHostTemps(SharedSplits, States);
	LogRunSummary(States, Config.Delivery, NumBptPackageFailures, Config.bUseDDCCache, Config.bDDCFetchOnly, PutWaitSeconds,
		FPlatformTime::Seconds() - RunStart);

	// Published groups lose their job folders; failed and withheld groups keep their reports for -FailFile
	// repros. Empty temp folders are pruned either way: repros use the reports, not Temp.
	FCompileRunOutcome Outcome;
	Outcome.NumManifestFailures = NumManifestFailures;
	Outcome.bHasManifestPath = Config.bPerLibrary || !Config.ManifestPath.IsEmpty();
	FString KeepReason;
	const bool bRemovePublished = ShouldRemoveCompileIntermediates(Outcome, KeepReason);
	if (!Outcome.bHasManifestPath)
	{
		UE_LOGF(LogASDTool, Display, "Cleanup: skipped (%ls); intermediates are kept", *KeepReason);
		return NumManifestFailures;
	}

	FCompileCleanupRequest Cleanup;
	// Per library, the publish roots are OutputDir (default group) and the library folders under it; cleanup only
	// removes job and family folders, so protecting the output root keeps every library's manifest and PSDBData/.
	Cleanup.PublishRoot = FPaths::ConvertRelativePathToFull(Config.bPerLibrary ? Config.OutputDir : FPaths::GetPath(Config.ManifestPath));
	Cleanup.OutputRoot = Config.OutputDir.IsEmpty() ? Cleanup.PublishRoot : FPaths::ConvertRelativePathToFull(Config.OutputDir);
	if (!Config.TempRoot.IsEmpty())
	{
		Cleanup.TempRoot = FPaths::ConvertRelativePathToFull(Config.TempRoot);
	}
	Cleanup.bKeepReports = Config.bKeepReports;
	if (bRemovePublished)
	{
		for (const FString& OutputPath : PublishedOutputPaths)
		{
			Cleanup.JobOutputPaths.Add(FPaths::ConvertRelativePathToFull(OutputPath));
		}
	}
	TArray<FString> KeptGroups;
	for (const TUniquePtr<FJobState>& State : States)
	{
		if (!Cleanup.JobOutputPaths.Contains(FPaths::ConvertRelativePathToFull(State->Job->OutputPath)))
		{
			KeptGroups.AddUnique(FString::Printf(TEXT("%s/%llu"), *State->Job->AdapterFamily,
				static_cast<unsigned long long>(State->Job->ABI)));
		}
	}
	if (!KeptGroups.IsEmpty())
	{
		UE_LOGF(LogASDTool, Display, "Cleanup: kept the folders of %d group(s) for diagnosis (%ls): %ls",
			KeptGroups.Num(), bRemovePublished ? TEXT("failed or withheld") : *KeepReason,
			*FString::Join(KeptGroups, TEXT(", ")));
	}
	RemoveCompileIntermediates(Cleanup);
	return NumManifestFailures;
}

} // namespace ASDTool
