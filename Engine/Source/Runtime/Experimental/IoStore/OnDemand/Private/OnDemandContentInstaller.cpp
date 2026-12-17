// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnDemandContentInstaller.h"

#include "Algo/Accumulate.h"
#include "Algo/AnyOf.h"
#include "Algo/Count.h"
#include "Algo/Find.h"
#include "Algo/Heapify.h"
#include "Algo/HeapPop.h"
#include "Algo/HeapPush.h"
#include "Async/SharedLock.h"
#include "Async/SharedMutex.h"
#include "Async/UniqueLock.h"
#include "Containers/Map.h"
#include "Containers/RingBuffer.h"
#include "Containers/MpscQueue.h"
#include "Experimental/IO/IoStatusError.h"
#include "Experimental/UnifiedError/CoreErrorTypes.h"
#include "HAL/Platform.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"
#include "HAL/Event.h"
#include "Hash/ShaderHash.h"
#include "IO/IoBuffer.h"
#include "IO/IoChunkId.h"
#include "IO/IoDispatcher.h"
#include "IO/IoStatus.h"
#include "IO/IoStoreOnDemand.h"
#include "IO/OnDemandError.h"
#include "IO/PackageId.h"
#include "Logging/StructuredLog.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h" // USE_MMAPPED_SHADERARCHIVE
#include "Misc/CoreDelegatesInternal.h"
#include "Misc/SingleThreadRunnable.h"
#include "Misc/Timespan.h"
#include "OnDemandContentInstallReplay.h"
#include "OnDemandInstallCache.h"
#include "OnDemandIoStore.h"
#include "OnDemandMisc.h"
#include "OnDemandPackageStoreBackend.h"
#include "PlatformWriteMonitorModule.h"
#include "ProfilingDebugging/CountersTrace.h"
#include "Serialization/PackageStoreInternal.h"
#include "Statistics.h"
#include "Templates/Dereference.h"
#include <atomic>

#if WITH_IOSTORE_ONDEMAND_TESTS
#include "Misc/ScopeExit.h"
#include "TestHarness.h"
#endif

#ifndef UE_ONDEMAND_CONTENT_TRACKING_ENABLED
#define UE_ONDEMAND_CONTENT_TRACKING_ENABLED !UE_BUILD_SHIPPING
#endif

#ifndef WITH_IOSTORE_ONDEMAND_GRAPHAUDIT
#define WITH_IOSTORE_ONDEMAND_GRAPHAUDIT WITH_IOSTORE_ONDEMAND_TESTS && !UE_BUILD_SHIPPING
#endif

#if WITH_IOSTORE_ONDEMAND_GRAPHAUDIT
DEFINE_LOG_CATEGORY_STATIC(LogIoStoreOnDemandGraphAudit, Log, All)
#else
DEFINE_LOG_CATEGORY_STATIC(LogIoStoreOnDemandGraphAudit, NoLogging, NoLogging)
#endif

TRACE_DECLARE_INT_COUNTER(OnDemandContentInstaller_HttpRequestsIssued, TEXT("OnDemandContentInstaller/HttpRequestsIssued"));
TRACE_DECLARE_INT_COUNTER(OnDemandContentInstaller_HttpRequestsTryCanceled, TEXT("OnDemandContentInstaller/HttpRequestsTryCanceled"));
TRACE_DECLARE_INT_COUNTER(OnDemandContentInstaller_HttpRequestsSuccess, TEXT("OnDemandContentInstaller/HttpRequestsSuccess"));
TRACE_DECLARE_INT_COUNTER(OnDemandContentInstaller_HttpRequestsFail, TEXT("OnDemandContentInstaller/HttpRequestsFail"));
TRACE_DECLARE_INT_COUNTER(OnDemandContentInstaller_HttpRequestsActuallyCanceled, TEXT("OnDemandContentInstaller/HttpRequestsActuallyCanceled"));
TRACE_DECLARE_INT_COUNTER(OnDemandContentInstaller_InstallPressure, TEXT("OnDemandContentInstaller/InstallPressure"));
TRACE_DECLARE_MEMORY_COUNTER(OnDemandContentInstaller_PendingDownloadBytes, TEXT("OnDemandContentInstaller/PendingDownloadBytes"));
TRACE_DECLARE_ATOMIC_INT_COUNTER(OnDemandContentHandleBytes, TEXT("Iax/Installer/ContentHandleBytes"));

namespace UE::IoStore
{
	namespace CVars
	{
#if !UE_BUILD_SHIPPING
		static FString IoStoreErrorOnRequest;
		static FAutoConsoleVariableRef CVar_IoStoreErrorOnRequest(
			TEXT("iostore.ErrorOnRequest"),
			IoStoreErrorOnRequest,
			TEXT("When the request with a debug name partially matching this cvar is found iostore will error with a debug 'InstallArgs' error.")
			);

		FString IoStoreDebugRequest;
		static FAutoConsoleVariableRef CVar_IoStoreDebugRequest(
				TEXT("iostore.DebugRequest"),
				IoStoreDebugRequest,
				TEXT("When the request with a debug name partially matching this cvar is found iostore will print a message to the log on which a breakpoint can be placed.")
			);

		float IoStoreChunkMissingErrorChance = 0.0f;
		static FAutoConsoleVariableRef CVar_IoStoreChunkMissingErrorChange(
			TEXT("iostore.ChunksMissingRandomErrorChance"),
			IoStoreChunkMissingErrorChance,
			TEXT("Simulate chunk missing error based on chance 0 - 100.")
			);
#endif // !UE_BUILD_SHIPPING

		static bool bAllowAllMissingDependencies = false;
		static FAutoConsoleVariableRef CVar_AllowAllMissingDependencies(
			TEXT("iostore.AllowAllMissingDependencies"),
			bAllowAllMissingDependencies,
			TEXT("Allow missing dependencies when attempting to download assets, can cause silent failures.")
			);

		// Packages an install may skip when they are missing, instead of failing with ChunkMissingError. It covers content
		// published against a build that never cooked a package it imports (FORT-1207414: UEFN materials hard-import engine
		// material functions the client doesn't ship). Loading such content gets a null import for the package, which is
		// what a regular load of a missing import gets. Parsed on the thread that sets the cvar, read on the installer thread.
		static UE::FSharedMutex AllowedMissingPackagesMutex;
		static TSet<FPackageId> AllowedMissingPackages;
		static FString AllowedMissingPackagesSource;

		static void ParseAllowedMissingPackages(const FString& Value)
		{
			{
				TSharedLock Lock(AllowedMissingPackagesMutex);
				if (Value == AllowedMissingPackagesSource)
				{
					return;
				}
			}

			static const TCHAR* Delimiters[] = { TEXT(","), TEXT(";"), TEXT(" "), TEXT("\t") };
			TArray<FString> Tokens;
			Value.ParseIntoArray(Tokens, Delimiters, UE_ARRAY_COUNT(Delimiters), /*bCullEmpty*/ true);

			TSet<FPackageId> Parsed;
			for (const FString& Token : Tokens)
			{
				if (Token.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase))
				{
					// Accept only a whole token of 1 to 16 hex digits, so a typo is never read as a different package id
					TCHAR* End = nullptr;
					const uint64 PackageIdValue = FCString::Strtoui64(*Token + 2, &End, 16);
					const int32 NumDigits = Token.Len() - 2;
					if (NumDigits > 0 && NumDigits <= 16 && End != nullptr && *End == TEXT('\0') && PackageIdValue != 0)
					{
						Parsed.Add(FPackageId::FromValue(PackageIdValue));
					}
					else
					{
						UE_LOGF(LogIoStoreOnDemand, Warning, "iostore.AllowedMissingPackages: ignoring '%ls', not a package id", *Token);
					}
				}
				else
				{
					Parsed.Add(FPackageId::FromName(FName(*Token)));
				}
			}

			UE_LOGF(LogIoStoreOnDemand, Log, "iostore.AllowedMissingPackages: %d package(s) may be missing from an install", Parsed.Num());
			TUniqueLock Lock(AllowedMissingPackagesMutex);
			AllowedMissingPackages = MoveTemp(Parsed);
			AllowedMissingPackagesSource = Value;
		}

		static void OnAllowedMissingPackagesChanged(IConsoleVariable* Var)
		{
			ParseAllowedMissingPackages(Var->GetString());
		}

		static TAutoConsoleVariable<FString> CVarAllowedMissingPackages(
			TEXT("iostore.AllowedMissingPackages"),
			TEXT(""),
			TEXT("Packages an on-demand install may skip, with a warning, when they are missing, instead of failing with ChunkMissingError. ")
			TEXT("A list of package names (/Engine/Functions/...) or FPackageIds in hex (0xA5E7DC193DB7A3DC), separated by commas, semicolons or spaces. ")
			TEXT("A requested root package is never skipped."),
			FConsoleVariableDelegate::CreateStatic(&OnAllowedMissingPackagesChanged),
			ECVF_Default);

		// The change callback is attached after registration, so it misses a value an ini set before the cvar registered.
		// Sinks run after ini values are applied; parsing skips a value it has already parsed.
		static void OnAllowedMissingPackagesSink()
		{
			ParseAllowedMissingPackages(CVarAllowedMissingPackages.GetValueOnGameThread());
		}
		static FAutoConsoleVariableSink CVarAllowedMissingPackagesSink(FConsoleCommandDelegate::CreateStatic(&OnAllowedMissingPackagesSink));

		static bool IsMissingPackageAllowed(FPackageId PackageId)
		{
			TSharedLock Lock(AllowedMissingPackagesMutex);
			return AllowedMissingPackages.Contains(PackageId);
		}

#if WITH_EDITORONLY_DATA
		// Read on the installer thread, so read it with GetValueOnAnyThread rather than through a plain bool reference
		static TAutoConsoleVariable<bool> CVarAllowMissingEditorOnlyDependencies(
			TEXT("iostore.AllowMissingEditorOnlyDependencies"),
			true,
			TEXT("Skip, with a warning, a missing package that only the editor-only imports of an optional segment (.o) package reference, instead of failing the install. The file package store tolerates these the same way.")
			);
#endif // WITH_EDITORONLY_DATA

		static bool bLogInstallRequests = false;
		static FAutoConsoleVariableRef CVar_LogInstallRequests(
			TEXT("iostore.LogInstallRequests"),
			bLogInstallRequests,
			TEXT("Log what each install request resolved and pinned: containers, packages, chunk counts per container, missing count, content and install sizes, and any chunk that was skipped rather than resolved.")
			);

		static bool bContentInstallerEnableHttpCancel = true;
		static FAutoConsoleVariableRef CVar_ContentInstallerEnableHttpCancel(
			TEXT("iostore.ContentInstallerEnableHttpCancel"),
			bContentInstallerEnableHttpCancel,
			TEXT("Enable canceling HTTP requests when an install request is canceled")
			);

		static bool bPinDownloadedChunksImmediately = true;
		static FAutoConsoleVariableRef CVar_PinDownloadedChunksImmediately(
			TEXT("iostore.PinDownloadedChunksImmediately"),
			bPinDownloadedChunksImmediately,
			TEXT("When enabled, chunks are pinned as soon as they are downloaded instead of waiting until the request is complete.")
			);

		static bool bContentTrackerEnabled = true;
		static FAutoConsoleVariableRef CVar_ContentTrackerEnabled(
			TEXT("iostore.ContentTrackerEnabled"),
			bContentTrackerEnabled,
			TEXT("When enabled, referenced bytes for each active content handle is tracked.")
			);

		static int32 InstallerThreadPriorityIndex = int32(TPri_BelowNormal);
		static FAutoConsoleVariableRef CVar_InstallerThreadPriority(
			TEXT("iostore.InstallerThreadPriority"),
			InstallerThreadPriorityIndex,
			TEXT("Thread priority of the IoStore installer thread, as an EThreadPriority int value. Switchable at runtime.")
			);

		static float InstallerThreadPreforkTimeSliceMs = 0.0f;
		static FAutoConsoleVariableRef CVar_InstallerThreadPreforkTimeSliceMs(
			TEXT("iostore.InstallerThreadPreforkTimeSliceMs"),
			InstallerThreadPreforkTimeSliceMs,
			TEXT("Maximum time in milliseconds spent processing installer work per tick while the installer thread is a fake thread before server fork. Set to zero for unlimited. Switchable at runtime.")
		);

		static int32 InstallerPressureElevatedThresholdSeconds = 120;
		static FAutoConsoleVariableRef CVar_InstallerPressureElevatedThresholdSeconds(
			TEXT("iostore.InstallerPressure.ElevatedThresholdSeconds"),
			InstallerPressureElevatedThresholdSeconds,
			TEXT("Estimated time it would take to write pending downloads to disk, at the platform's advised write rate, that triggers Elevated install pressure. Set to -1 to disable.")
			);

		static int32 InstallerPressureCriticalThresholdSeconds = 600;
		static FAutoConsoleVariableRef CVar_InstallerPressureCriticalThresholdSeconds(
			TEXT("iostore.InstallerPressure.CriticalThresholdSeconds"),
			InstallerPressureCriticalThresholdSeconds,
			TEXT("Estimated time it would take to write pending downloads to disk, at the platform's advised write rate, that triggers Critical install pressure. Set to -1 to disable.")
			);

		static bool bInstallerPressureEnableReject = false;
		static FAutoConsoleVariableRef CVar_InstallerPressureEnableReject(
			TEXT("iostore.InstallerPressure.EnableReject"),
			bInstallerPressureEnableReject,
			TEXT("When enabled, install requests below the minimum priority threshold are rejected under elevated or critical pressure.")
			);

		static int32 InstallerPressureElevatedMinPriority = -100;
		static FAutoConsoleVariableRef CVar_InstallerPressureElevatedMinPriority(
			TEXT("iostore.InstallerPressure.ElevatedMinPriority"),
			InstallerPressureElevatedMinPriority,
			TEXT("Install requests with Priority < this value are rejected when pressure is Elevated.")
			);

		static int32 InstallerPressureCriticalMinPriority = 0;
		static FAutoConsoleVariableRef CVar_InstallerPressureCriticalMinPriority(
			TEXT("iostore.InstallerPressure.CriticalMinPriority"),
			InstallerPressureCriticalMinPriority,
			TEXT("Install requests with Priority < this value are rejected when pressure is Critical.")
			);

		static float InstallerShutdownTimeoutSeconds = 8.0f;
		static FAutoConsoleVariableRef CVar_InstallerShutdownTimeoutSeconds(
			TEXT("iostore.InstallerShutdownTimeoutSeconds"),
			InstallerShutdownTimeoutSeconds,
			TEXT("Maximum time in seconds to wait for outstanding request(s) to complete when the content installer is shutting down.")
			);

		static TAutoConsoleVariable<bool> CVar_MMapShadersEnabled(
			TEXT("iostore.MMapShadersEnabled"),
			false,
			TEXT("Whether shader code and shader libraries should be stored in the memory mapped CAS backend."),
			ECVF_SaveForNextBoot
		);

		static bool MemoryMappedShadersEnabled()
		{
#if USE_MMAPPED_SHADERARCHIVE
			static bool bMmapShadersEnabled = CVar_MMapShadersEnabled.GetValueOnAnyThread();
			return bMmapShadersEnabled;
#else
			return false;
#endif
		}
	}

namespace Private
{

////////////////////////////////////////////////////////////////////////////////
int32 SecondsToMillicseconds(double Seconds)
{
	return Seconds > 0.0 ? int32(Seconds * 1000.0) : 0;
}

////////////////////////////////////////////////////////////////////////////////

/** Returns true if a package store backend reported the package as not found. */
static bool IsMissingPackageStoreEntryStatus(EPackageStoreEntryStatus EntryStatus)
{
	return EntryStatus == EPackageStoreEntryStatus::None || EntryStatus == EPackageStoreEntryStatus::Missing;
}

/**
 * Returns true if the dependency walk should treat the package as missing. Call it once per visited package: in
 * non-shipping builds it can also report a found package as missing, on a random roll (iostore.ChunksMissingRandomErrorChance).
 */
static bool IsPackageStoreEntryMissing(EPackageStoreEntryStatus EntryStatus)
{
#if !UE_BUILD_SHIPPING
	const float ErrorChance = UE::IoStore::CVars::IoStoreChunkMissingErrorChance;
	if (ErrorChance > 0.0f && (FMath::RandRange(0.0f, 100.0f) < ErrorChance))
	{
		return true;
	}
#endif
	return IsMissingPackageStoreEntryStatus(EntryStatus);
}

/** Inputs and outputs for GetPackageStoreEntry. */
struct FGetPackageStoreEntryParams
{
	/** The package store backends in the order the package store asks them. Only valid in the read scope they were collected in. */
	TConstArrayView<IPackageStoreBackend*> Backends;
	IOnDemandPackageStoreBackend* OnDemandPackageStore = nullptr;
	FPackageId PackageId;
	FPackageStoreEntry& OutPackageStoreEntry;
	bool& bOutOnDemand;
	/** Set when bOutOnDemand is */
	FOnDemandPackageEntryLocation& OutOnDemandLocation;
	bool bPreferOnDemand = false;
};

static EPackageStoreEntryStatus GetPackageStoreEntry(FGetPackageStoreEntryParams Params)
{
	EPackageStoreEntryStatus EntryStatus = EPackageStoreEntryStatus::Missing;
	Params.bOutOnDemand = false;

	// Ask the on-demand package store before backends that would otherwise answer first, such as the file backend
	// serving a resident copy of the same package.
	if (Params.bPreferOnDemand && Params.OnDemandPackageStore != nullptr)
	{
		EntryStatus = Params.OnDemandPackageStore->GetPackageStoreEntryInternal(Params.PackageId, Params.OutPackageStoreEntry, &Params.OutOnDemandLocation);
		if (EntryStatus == EPackageStoreEntryStatus::Ok)
		{
			Params.bOutOnDemand = true;
			return EntryStatus;
		}
	}

	// A loose package on disk, such as the editor's source copy of a module, gets a LinkerLoad entry with no
	// dependencies, because its imports are only read when the linker loads it. Keep looking for a cooked entry that
	// has them, and only fall back to the loose entry when there is none.
	TOptional<FPackageStoreEntry> LinkerLoadEntry;
	EPackageStoreEntryStatus LinkerLoadStatus = EPackageStoreEntryStatus::Missing;

	for (IPackageStoreBackend* Backend : Params.Backends)
	{
		const bool bOnDemandPackageStore = Params.OnDemandPackageStore == Backend;
		if (bOnDemandPackageStore)
		{
			// When running with -iax.devmode, the on-demand package store reports
			// unreferenced entries as 'Missing' so that lower-priority backends
			// (e.g., the file backend) can attempt to load the package.
			// Query the on-demand package store directly to bypass the development mode check.
			EntryStatus = Params.OnDemandPackageStore->GetPackageStoreEntryInternal(Params.PackageId, Params.OutPackageStoreEntry, &Params.OutOnDemandLocation);
		}
		else
		{
			EntryStatus = Backend->GetPackageStoreEntry(Params.PackageId, NAME_None, Params.OutPackageStoreEntry);
		}

		const bool bMissing = IsMissingPackageStoreEntryStatus(EntryStatus);
		if (!bMissing && Params.OutPackageStoreEntry.LoaderType == EPackageLoader::LinkerLoad)
		{
			LinkerLoadEntry = Params.OutPackageStoreEntry;
			LinkerLoadStatus = EntryStatus;
			Params.OutPackageStoreEntry = FPackageStoreEntry();
			EntryStatus = EPackageStoreEntryStatus::Missing;
			continue;
		}

		if (!bMissing)
		{
			Params.bOutOnDemand = bOnDemandPackageStore;
			break;
		}
	}

	if (LinkerLoadEntry.IsSet() && IsMissingPackageStoreEntryStatus(EntryStatus))
	{
		Params.OutPackageStoreEntry = LinkerLoadEntry.GetValue();
		EntryStatus = LinkerLoadStatus;
	}

	return EntryStatus;
}

namespace
{
enum class EPackageVisitReason : uint8
{
	Root,
	Import,
	SoftReference,
	/** Soft reference from a reference-only package */
	ReferenceOnly,
};

static const TCHAR* PackageVisitReasonToString(EPackageVisitReason Reason)
{
	switch (Reason)
	{
		case EPackageVisitReason::Root:				return TEXT("root");
		case EPackageVisitReason::Import:			return TEXT("import");
		case EPackageVisitReason::SoftReference:	return TEXT("softref");
		case EPackageVisitReason::ReferenceOnly:	return TEXT("refonly");
		default:									return TEXT("?");
	}
}

struct FQueuedPackage
{
	/** The package to visit, after its redirect, if any, is followed. */
	FPackageId			PackageId;
#if WITH_IOSTORE_ONDEMAND_GRAPHAUDIT
	FPackageId			ReachedFrom;
	/** The ID the package was referenced by, when that ID redirects to PackageId. */
	FPackageId			RedirectedFrom;
	EPackageVisitReason	Reason = EPackageVisitReason::Root;	
#endif // WITH_IOSTORE_ONDEMAND_GRAPHAUDIT
#if WITH_EDITORONLY_DATA
	/** Set when the package was queued only as an editor-only import of this optional segment package. */
	FPackageId			EditorOnlyReferencer;
#endif // WITH_EDITORONLY_DATA
};

/** Emits one line per visited package. */
void LogVisitedPackage(
	const IOnDemandPackageStoreBackend* OnDemandPackageStore,
	const FQueuedPackage& Package,
	FPackageId PackageId,
	EPackageStoreEntryStatus EntryStatus,
	const FPackageStoreEntry& PackageStoreEntry,
	bool bOnDemand)
{
#if WITH_IOSTORE_ONDEMAND_GRAPHAUDIT
	TStringBuilder<512> Sb;
	Sb << TEXT("visit '") << GetPackageIdDebugString(PackageId) << TEXT("'");
	if (Package.RedirectedFrom.IsValid())
	{
		Sb << TEXT(" redirectedFrom='") << GetPackageIdDebugString(Package.RedirectedFrom) << TEXT("'");
	}
	Sb << TEXT(" via=") << PackageVisitReasonToString(Package.Reason);
	if (Package.Reason != EPackageVisitReason::Root)
	{
		Sb << TEXT("('") << GetPackageIdDebugString(Package.ReachedFrom) << TEXT("')");
	}
	Sb << TEXT(" status=") << ::LexToString(EntryStatus);
	Sb << TEXT(" ondemand=") << (bOnDemand ? TEXT("1") : TEXT("0"));

	if (EntryStatus != EPackageStoreEntryStatus::Missing)
	{
		const bool bRefsOnly = EnumHasAnyFlags(PackageStoreEntry.Flags, UE::Serialization::EPackageStoreEntryRuntimeFlags::ReferenceOnly);
		Sb << TEXT(" refsOnly=") << (bRefsOnly ? TEXT("1") : TEXT("0"));
#if !UE_BUILD_SHIPPING
		if (OnDemandPackageStore)
		{
			if (const FString ContainerName = OnDemandPackageStore->GetContainerNameForPackage(PackageId);
				ContainerName.IsEmpty() == false)
			{
				Sb << TEXT(" container='") << ContainerName << TEXT("'");
			}
		}
#endif
	}

	UE_LOGF(LogIoStoreOnDemandGraphAudit, Log, "%ls", Sb.ToString());
#endif // WITH_IOSTORE_ONDEMAND_GRAPHAUDIT
}

}

////////////////////////////////////////////////////////////////////////////////
FString GetPackageIdDebugString(FPackageId PackageId)
{
#if WITH_PACKAGEID_NAME_MAP
	if (const FName Name = PackageId.GetName(); Name.IsNone() == false)
	{
		return Name.ToString();
	}
#endif
	TUtf8StringBuilder<128> Filename;
	TStringBuilder<128> PackageName;
	if (const FStringView View = TryConvertChunkIdToPackageName(CreatePackageDataChunkId(PackageId), Filename, PackageName); View.IsEmpty() == false)
	{
		return FString(View);
	}
	return LexToString(PackageId);
}

////////////////////////////////////////////////////////////////////////////////
void VisitPackageDependencies(
	const TSharedPtr<IOnDemandPackageStoreBackend>& OnDemandPackageStore,
	const TSet<FPackageId>& PackageIds, 
	bool bIncludeSoftReferences, 
	FPackageDependencyVisitor Visitor,
	TOptional<FFPackageDependencySoftRefFilter> SoftRefFilter,
	FPackageStoreReadScope* InReadScope,
	bool bPreferOnDemandPackageStore)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandContentInstaller::TVisitPackageDependencies);

	TRingBuffer<FQueuedPackage> Queue;
	TSet<FPackageId>            Visited;
	/** Packages a redirect resolved to. Any other visited package was looked up and is not a redirect. */
	TSet<FPackageId>            RedirectTargets;
	/** Soft references already queued or filtered out, and whether they were queued. Many packages share a soft reference. */
	TMap<FPackageId, bool>      SoftRefsQueued;
#if WITH_EDITORONLY_DATA
	TSet<FPackageId>            EditorOnlyMissing;
	// Read once so the whole walk sees one value
	const bool bAllowMissingEditorOnlyDependencies = UE::IoStore::CVars::CVarAllowMissingEditorOnlyDependencies.GetValueOnAnyThread();
#endif // WITH_EDITORONLY_DATA

	const bool bLogVisits = UE_LOG_ACTIVE(LogIoStoreOnDemandGraphAudit, Log);

	FPackageStore& PackageStore = FPackageStore::Get();
	TOptional<FPackageStoreReadScope> ReadScope;
	if (InReadScope == nullptr)
	{
		ReadScope.Emplace(PackageStore);
	}

	// The backends the read scope began a read on. Backends are never unmounted, so the pointers stay valid for the walk.
	// Redirects and soft references are still looked up through the package store, so a backend mounted during the walk
	// is asked for those but not for package entries.
	TArray<IPackageStoreBackend*, TInlineAllocator<8>> Backends;
	FPackageStoreInternal::IterateBackends(PackageStore, [&Backends](IPackageStoreBackend& Backend)
		{
			Backends.Add(&Backend);
			return true;
		});

	// Packages are queued by their redirect target, so Visited and EditorOnlyMissing never hold a redirect source.
	// Redirects are a single level: a redirect target is always a cooked package, never another redirect.
	auto ResolveRedirect = [&PackageStore, &RedirectTargets](FQueuedPackage& Queued) -> bool
	{
		FName		SourcePackageName;
		FPackageId	RedirectedToPackageId;
		if (!PackageStore.GetPackageRedirectInfo(Queued.PackageId, SourcePackageName, RedirectedToPackageId))
		{
			return false;
		}

		UE_LOGF(LogIoStoreOnDemand, VeryVerbose, "Dependency walk redirected '%ls' to '%ls'",
			*GetPackageIdDebugString(Queued.PackageId), *GetPackageIdDebugString(RedirectedToPackageId));
#if WITH_IOSTORE_ONDEMAND_GRAPHAUDIT
		Queued.RedirectedFrom = Queued.PackageId;
#endif // WITH_IOSTORE_ONDEMAND_GRAPHAUDIT
		Queued.PackageId = RedirectedToPackageId;
		RedirectTargets.Add(RedirectedToPackageId);
		return true;
	};

	auto Enqueue = [&Queue, &Visited, &RedirectTargets, &ResolveRedirect
#if WITH_EDITORONLY_DATA
		, &EditorOnlyMissing
#endif // WITH_EDITORONLY_DATA
		](FQueuedPackage&& Queued, bool bRedirectResolved = false)
	{
		if (!bRedirectResolved)
		{
			// Skips the redirect lookup for a package that was already looked up
			if (Visited.Contains(Queued.PackageId) && !RedirectTargets.Contains(Queued.PackageId))
			{
				return;
			}

			ResolveRedirect(Queued);
		}

#if WITH_EDITORONLY_DATA
		// A package queued by editor-only data is only marked visited when it is popped, and a runtime import still queues it
		// until then. If it is missing the pop removes the mark again, so that a runtime import can still queue it and fail
		// the install.
		if (Queued.EditorOnlyReferencer.IsValid())
		{
			if (!Visited.Contains(Queued.PackageId) && !EditorOnlyMissing.Contains(Queued.PackageId))
			{
				Queue.Add(MoveTemp(Queued));
			}
			return;
		}
#endif // WITH_EDITORONLY_DATA

		bool bIsAlreadyInSet = false;
		Visited.Add(Queued.PackageId, &bIsAlreadyInSet);
		if (!bIsAlreadyInSet)
		{
			Queue.Add(MoveTemp(Queued));
		}
	};

	Visited.Reserve(PackageIds.Num());
	Queue.Reserve(PackageIds.Num());
	for (const FPackageId& PackageId : PackageIds)
	{
		Enqueue(FQueuedPackage{ .PackageId = PackageId });
	}

	while (!Queue.IsEmpty())
	{
		const FQueuedPackage Queued = Queue.PopFrontValue();
		const FPackageId PackageId = Queued.PackageId;

#if WITH_EDITORONLY_DATA
		// Runtime entries were marked when queued, so each one is queued once. Only this pop removes a mark again, and only
		// one it added, so the visitor is called once per package. A package missing for editor-only data is still looked
		// up again if a runtime import queues it later.
		if (Queued.EditorOnlyReferencer.IsValid())
		{
			if (EditorOnlyMissing.Contains(PackageId))
			{
				continue;
			}

			bool bIsAlreadyInSet = false;
			Visited.Add(PackageId, &bIsAlreadyInSet);
			if (bIsAlreadyInSet)
			{
				continue;
			}
		}
#endif // WITH_EDITORONLY_DATA

		FPackageStoreEntry PackageStoreEntry;
		bool bOnDemand = false;
		FOnDemandPackageEntryLocation OnDemandLocation;
		EPackageStoreEntryStatus EntryStatus = GetPackageStoreEntry({
			Backends,
			OnDemandPackageStore.Get(),
			PackageId,
			PackageStoreEntry,
			bOnDemand,
			OnDemandLocation,
			bPreferOnDemandPackageStore });

		// Decided once per package so the walk, the visitor and the logs agree, including on an injected failure. A
		// reference-only entry is never missing: the visitor counts it before checking the status, so an injected
		// failure there would only stop the walk from following its soft references.
		const bool bIsMissing = !EnumHasAnyFlags(PackageStoreEntry.Flags, UE::Serialization::EPackageStoreEntryRuntimeFlags::ReferenceOnly)
			&& IsPackageStoreEntryMissing(EntryStatus);
		if (bIsMissing)
		{
			EntryStatus = EPackageStoreEntryStatus::Missing;
		}

		UE_LOGF(LogIoStoreOnDemand, VeryVerbose, "Dependency walk visited '%ls', Status=%ls, OnDemand=%d, Imports=%d",
			*GetPackageIdDebugString(PackageId), LexToString(EntryStatus), bOnDemand ? 1 : 0, PackageStoreEntry.ImportedPackageIds.Num());

		if (bLogVisits)
		{
			LogVisitedPackage(OnDemandPackageStore.Get(), Queued, PackageId, EntryStatus, PackageStoreEntry, bOnDemand);
		}

#if WITH_EDITORONLY_DATA
		if (bIsMissing && Queued.EditorOnlyReferencer.IsValid())
		{
			// The file package store only fails on such an import if the editor reads that editor-only data, so do not fail
			// the install for it. Leave the package unvisited so that a runtime import later in the walk still requires it.
			Visited.Remove(PackageId);
			EditorOnlyMissing.Add(PackageId);
			UE_LOGF(LogIoStoreOnDemand, Warning, "Skipping missing package '%ls', imported only by editor-only data of optional segment package '%ls'",
				*GetPackageIdDebugString(PackageId), *GetPackageIdDebugString(Queued.EditorOnlyReferencer));
			continue;
		}
#endif // WITH_EDITORONLY_DATA

		const bool bContinue = Visitor(PackageId, EntryStatus, PackageStoreEntry, bOnDemand);
		if (bContinue == false)
		{
			break;
		}

		if (!bIsMissing)
		{
#if WITH_EDITORONLY_DATA
			FPackageStoreEntry BasePackageStoreEntry;
			const bool bHasEditorOnlyImports = bAllowMissingEditorOnlyDependencies
				&& bOnDemand
				&& OnDemandPackageStore.IsValid()
				&& OnDemandPackageStore->GetBasePackageStoreEntry(PackageId, BasePackageStoreEntry);
			TSet<FPackageId> BaseImportedPackageIds;
			if (bHasEditorOnlyImports)
			{
				BaseImportedPackageIds.Append(BasePackageStoreEntry.ImportedPackageIds);
			}
#endif // WITH_EDITORONLY_DATA

			for (const FPackageId& ImportedPackageId : PackageStoreEntry.ImportedPackageIds)
			{
				FQueuedPackage Import
				{
					.PackageId   = ImportedPackageId,
#if WITH_IOSTORE_ONDEMAND_GRAPHAUDIT
					.ReachedFrom = PackageId,
					.Reason      = EPackageVisitReason::Import
#endif // WITH_IOSTORE_ONDEMAND_GRAPHAUDIT
				};
#if WITH_EDITORONLY_DATA
				if (bHasEditorOnlyImports && !BaseImportedPackageIds.Contains(ImportedPackageId))
				{
					Import.EditorOnlyReferencer = PackageId;
				}
#endif // WITH_EDITORONLY_DATA
				Enqueue(MoveTemp(Import));
			}

#if WITH_EDITOR
			// A manual optional segment holds only editor-only data, so its imports get the same tolerance as the
			// editor-only imports of a .o entry. The package itself can be local while its optional imports are on-demand.
			for (const FPackageId& ImportedPackageId : PackageStoreEntry.OptionalSegmentImportedPackageIds)
			{
				FQueuedPackage Import
				{
					.PackageId = ImportedPackageId,
#if WITH_IOSTORE_ONDEMAND_GRAPHAUDIT
					.ReachedFrom = PackageId,
					.Reason = EPackageVisitReason::Import
#endif // WITH_IOSTORE_ONDEMAND_GRAPHAUDIT
				};
				if (bAllowMissingEditorOnlyDependencies)
				{
					Import.EditorOnlyReferencer = PackageId;
				}
				Enqueue(MoveTemp(Import));
			}
#endif // WITH_EDITOR

			if (bIncludeSoftReferences)
			{
				// Soft references get no editor-only handling: IoStore writes no soft reference graph into optional segment (.o)
				// container headers, and the store entry only records the runtime package's soft references, so these always
				// come from a base container even when the package's imports come from a .o entry. Soft references made only
				// by editor-only data are never recorded. Whether the cook should record them is an open question; if it
				// starts to, they need the same editor-only tolerance as imports.
				TConstArrayView<FPackageId> SoftReferences;
				TConstArrayView<uint32> Indices = bOnDemand && OnDemandPackageStore.IsValid()
					? OnDemandPackageStore->GetSoftReferencesAt(PackageId, OnDemandLocation, SoftReferences)
					: PackageStore.GetSoftReferences(PackageId, SoftReferences);
				for (uint32 Idx : Indices)
				{
					const FPackageId& SoftRef = SoftReferences[Idx];
					if (Visited.Contains(SoftRef))
					{
						continue;
					}

					if (const bool* WasQueued = SoftRefsQueued.Find(SoftRef))
					{
						UE_CLOGF(*WasQueued == false, LogIoStoreOnDemandGraphAudit, Log, "skip '%ls' via=softref('%ls') reason=filtered",
							*GetPackageIdDebugString(SoftRef), *GetPackageIdDebugString(PackageId));
						continue;
					}

					FQueuedPackage SoftRefPackage
					{
						.PackageId   = SoftRef,
#if WITH_IOSTORE_ONDEMAND_GRAPHAUDIT
						.ReachedFrom = PackageId,
						.Reason      = EnumHasAnyFlags(PackageStoreEntry.Flags,
										UE::Serialization::EPackageStoreEntryRuntimeFlags::ReferenceOnly)
										? EPackageVisitReason::ReferenceOnly
										: EPackageVisitReason::SoftReference
#endif // WITH_IOSTORE_ONDEMAND_GRAPHAUDIT
					};

					bool bRedirectResolved = false;
					if (SoftRefFilter)
					{
						// Filter the redirect target as well, filters match the packages that are actually installed
						const bool bIsRedirected = ResolveRedirect(SoftRefPackage);
						bRedirectResolved = true;
						if (!(*SoftRefFilter)(SoftRef, PackageId) || (bIsRedirected && !(*SoftRefFilter)(SoftRefPackage.PackageId, PackageId)))
						{
							UE_LOGF(LogIoStoreOnDemandGraphAudit, Log, "skip '%ls' via=softref('%ls') reason=filtered",
								*GetPackageIdDebugString(SoftRef), *GetPackageIdDebugString(PackageId));
							SoftRefsQueued.Add(SoftRef, false);
							continue;
						}
					}

					SoftRefsQueued.Add(SoftRef, true);
					Enqueue(MoveTemp(SoftRefPackage), bRedirectResolved);
				}
			}
		}
	}
}
////////////////////////////////////////////////////////////////////////////////
/** Soft reference filter for an install request, combining its ExcludedPackageIds and content filters. */
struct FInstallSoftRefFilter
{
	FInstallSoftRefFilter(const TArray<FPackageId>& InExcludedPackageIds, const FOnDemandContentFilterSet& InContentFilters)
		: ExcludedPackageIds(InExcludedPackageIds)
		, ContentFilters(InContentFilters)
	{
	}

	bool IsEmpty() const
	{
		return ExcludedPackageIds.IsEmpty() && ContentFilters.IsEmpty();
	}

	bool operator()(FPackageId SoftRef, FPackageId Referencer)
	{
		// This might need to be a set but right now the expectation is that its a small list
		if (ExcludedPackageIds.Contains(SoftRef))
		{
			UE_LOGF(LogIoStoreOnDemand, VeryVerbose, "Excluded soft reference '%ls' -> '%ls'",
				*GetPackageIdDebugString(Referencer), *GetPackageIdDebugString(SoftRef));
			return false;
		}

		if (const FName FilterName = ContentFilters.FindFilter(SoftRef); FilterName.IsNone() == false)
		{
			++FilteredCount;
			UE_LOGF(LogIoStoreOnDemand, VeryVerbose, "Content filter '%ls' skipped soft reference '%ls' -> '%ls'",
				*FilterName.ToString(), *GetPackageIdDebugString(Referencer), *GetPackageIdDebugString(SoftRef));
			return false;
		}

		return true;
	}

	const TArray<FPackageId>&			ExcludedPackageIds;
	const FOnDemandContentFilterSet&	ContentFilters;
	int32								FilteredCount = 0;
};

////////////////////////////////////////////////////////////////////////////////
namespace
{

/**
 * One shader map a resolved package needs, with the chunk ids of every mounted shader library's copy of it. A copy is
 * one chunk per shader group the shader map uses, and each library's copy is in that library's container.
 */
struct FShaderMapCopies
{
	FPackageId PackageId;
	TArray<FIoChunkId, TInlineAllocator<4>> ChunkIds;
};

FOnDemandChunkInfoList* FindResolvedChunkEntry(FOnDemandResolvedChunkEntries& ResolvedContainerChunks, const FIoChunkId& ChunkId, int32& OutIndex)
{
	for (FOnDemandChunkInfoList& ContainerChunks : ResolvedContainerChunks)
	{
		if (OutIndex = ContainerChunks.SharedContainer->FindChunkEntryIndex(ChunkId); OutIndex != INDEX_NONE)
		{
			return &ContainerChunks;
		}
	}
	return nullptr;
}

void LogResolvedChunk(const FIoChunkId& ChunkId, const FOnDemandChunkInfoList& ContainerChunks, const FPackageId* PackageId)
{
	UE_LOGF(LogIoStoreOnDemandGraphAudit, Log, "chunk '%ls' type=%ls container='%ls' mount='%ls' package='%ls'",
		*LexToString(ChunkId), *LexToString(ChunkId.GetChunkType()), *ContainerChunks.SharedContainer->UniqueName(),
		*ContainerChunks.SharedContainer->MountId, PackageId ? *GetPackageIdDebugString(*PackageId) : TEXT("<shader map>"));
}

/**
 * Collects the entries resolved for each chunk list and adds them with one sort per list, since a sorted insert per entry
 * moves the tail of the list each time. The lists are not read until Commit.
 */
class FResolvedChunkAdds
{
public:
	~FResolvedChunkAdds()
	{
		// Entries left here were never added to their lists
		check(EntriesByList.IsEmpty());
	}

	void Add(FOnDemandChunkInfoList& Chunks, int32 EntryIndex)
	{
		check(EntryIndex >= 0);
		// Skips the map lookup for a run of entries to the same list
		if (&Chunks != LastChunks)
		{
			LastChunks = &Chunks;
			LastEntries = &EntriesByList.FindOrAdd(&Chunks);
		}

		LastEntries->Add(EntryIndex);
	}

	void Commit()
	{
		for (TPair<FOnDemandChunkInfoList*, TArray<int32>>& ListEntries : EntriesByList)
		{
			ListEntries.Key->AddUnsorted(MoveTemp(ListEntries.Value));
		}

		EntriesByList.Empty();
		LastChunks = nullptr;
		LastEntries = nullptr;
	}

private:
	TMap<FOnDemandChunkInfoList*, TArray<int32>> EntriesByList;
	FOnDemandChunkInfoList* LastChunks = nullptr;
	TArray<int32>* LastEntries = nullptr;
};

/**
 * Modules that cooked the same materials each hold their own copy of a shader map under a different chunk id, and every
 * mounted copy resolves. An install pins all of them, because a shader map loads from whichever library holding it has
 * the highest priority, but measuring what the resolved content downloads takes one copy per shader map: none when a
 * copy is resident, since nothing is downloaded for it (e.g. it is in the base game); otherwise the copy in the
 * referencing package's own container, then one in another container whose packages are being resolved. Only when the
 * resolved content has no copy at all are the mounted copies used, rather than whichever library happened to be mounted.
 */
void ResolveOneShaderMapCopy(
	TConstArrayView<FShaderMapCopies> ShaderMapCopies,
	const TMap<FPackageId, FOnDemandChunkInfoList*>& PackageContainers,
	FOnDemandResolvedChunkEntries& ResolvedContainerChunks,
	FResolvedChunkAdds& ResolvedChunkAdds,
	TSet<FIoChunkId>& OutMissing)
{
	TSet<FOnDemandChunkInfoList*> PackageContainerChunks;
	for (const TPair<FPackageId, FOnDemandChunkInfoList*>& PackageContainer : PackageContainers)
	{
		PackageContainerChunks.Add(PackageContainer.Value);
	}

	TSet<FIoChunkId> ResolvedShaderMapChunkIds;
	auto AddShaderMapChunk = [&ResolvedShaderMapChunkIds, &ResolvedChunkAdds](const FIoChunkId& ChunkId, FOnDemandChunkInfoList& ContainerChunks, int32 EntryIndex)
	{
		check(EntryIndex != INDEX_NONE);
		bool bAlreadyResolved = false;
		ResolvedShaderMapChunkIds.Add(ChunkId, &bAlreadyResolved);
		if (!bAlreadyResolved)
		{
			ResolvedChunkAdds.Add(ContainerChunks, EntryIndex);
			LogResolvedChunk(ChunkId, ContainerChunks, nullptr);
		}
	};

	// Adds every shader group chunk of the copy in this container, since a shader map can span several groups.
	auto AddCopyInContainer = [&AddShaderMapChunk](const FShaderMapCopies& Copies, FOnDemandChunkInfoList& ContainerChunks) -> bool
	{
		bool bAdded = false;
		for (const FIoChunkId& ChunkId : Copies.ChunkIds)
		{
			if (const int32 EntryIndex = ContainerChunks.SharedContainer->FindChunkEntryIndex(ChunkId); EntryIndex != INDEX_NONE)
			{
				AddShaderMapChunk(ChunkId, ContainerChunks, EntryIndex);
				bAdded = true;
			}
		}
		return bAdded;
	};

	for (const FShaderMapCopies& Copies : ShaderMapCopies)
	{
		const bool bResident = Algo::AnyOf(Copies.ChunkIds, [&ResolvedContainerChunks](const FIoChunkId& ChunkId)
		{
			int32 EntryIndex = INDEX_NONE;
			return FindResolvedChunkEntry(ResolvedContainerChunks, ChunkId, EntryIndex) == nullptr && FIoDispatcher::Get().DoesChunkExist(ChunkId);
		});
		if (bResident)
		{
			continue;
		}

		if (FOnDemandChunkInfoList* const* OwnerChunks = PackageContainers.Find(Copies.PackageId);
			OwnerChunks != nullptr && AddCopyInContainer(Copies, **OwnerChunks))
		{
			continue;
		}

		bool bResolvedFromContent = false;
		for (FOnDemandChunkInfoList* ContainerChunks : PackageContainerChunks)
		{
			if (AddCopyInContainer(Copies, *ContainerChunks))
			{
				bResolvedFromContent = true;
				break;
			}
		}
		if (bResolvedFromContent)
		{
			continue;
		}

		for (const FIoChunkId& ChunkId : Copies.ChunkIds)
		{
			int32 EntryIndex = INDEX_NONE;
			if (FOnDemandChunkInfoList* ResolvedChunks = FindResolvedChunkEntry(ResolvedContainerChunks, ChunkId, EntryIndex))
			{
				AddShaderMapChunk(ChunkId, *ResolvedChunks, EntryIndex);
			}
			else
			{
				OutMissing.Add(ChunkId);
			}
		}
	}
}

}

////////////////////////////////////////////////////////////////////////////////
void ResolveChunksToInstall(
	const TSharedPtr<IOnDemandPackageStoreBackend>& OnDemandPackageStore,
	const TSet<FSharedOnDemandContainer>& Containers,
	const FStringView MountId,
	const TSet<FPackageId>& PackageIds,
	const TArray<FPackageId>& ExcludedPackageIds,
	const FOnDemandContentFilterSet& ContentFilters,
	EResolveChunksToInstallOptions Options,
	FOnDemandResolvedChunkEntries& OutResolvedContainerChunks,
	TSet<FIoChunkId>& OutMissing)
{
	using namespace UE::Serialization;
	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandContentInstaller::ResolveChunksToInstall);

	const bool bIncludeSoftReferences		= EnumHasAnyFlags(Options, EResolveChunksToInstallOptions::IncludeSoftReferences);
	const bool bResolveOneShaderMapCopy		= EnumHasAnyFlags(Options, EResolveChunksToInstallOptions::ResolveOneShaderMapCopy);
	const bool bPreferOnDemandPackageStore	= EnumHasAnyFlags(Options, EResolveChunksToInstallOptions::PreferOnDemandPackageStore);

	// ShaderCodeLibrary chunks are never installed. They are attached to the TOC and readable as soon as it is mounted,
	// so the shader chunks of the packages below resolve in this request.
	for (const FSharedOnDemandContainer& Container : Containers)
	{
		OutResolvedContainerChunks.AddContainer(Container);
	}

	FInstallSoftRefFilter InstallSoftRefFilter(ExcludedPackageIds, ContentFilters);
	TOptional<FFPackageDependencySoftRefFilter> SoftRefFilter;
	if (InstallSoftRefFilter.IsEmpty() == false)
	{
		SoftRefFilter.Emplace(InstallSoftRefFilter);
	}

	struct FAuditCounts
	{
		int32 Visited = 0;
		int32 RefsOnly = 0;
		int32 MissingEntries = 0;
		int32 ChunksUnresolved = 0;
		int32 ResolvedChunks = 0;
	} AuditCounts;

	TSet<FPackageId> ResolvedPackageIds;
	TSet<FIoChunkId> ShaderMapChunkIds;
	TSet<FShaderHash> ShaderMapHashes;
	TArray<FShaderMapCopies> ShaderMapCopies;
	int32 LocalPackageCount = 0;
	VisitPackageDependencies(
		OnDemandPackageStore,
		PackageIds,
		bIncludeSoftReferences,
		[&ResolvedPackageIds, &ShaderMapHashes, &ShaderMapCopies, &OutMissing, &AuditCounts, &LocalPackageCount, bResolveOneShaderMapCopy](
			FPackageId PackageId,
			EPackageStoreEntryStatus EntryStatus,
			const FPackageStoreEntry& PackageStoreEntry,
			bool bOnDemand)
			{
				++AuditCounts.Visited;
				if (EnumHasAnyFlags(PackageStoreEntry.Flags, EPackageStoreEntryRuntimeFlags::ReferenceOnly))
				{
					++AuditCounts.RefsOnly;
				}
				else if (EntryStatus == EPackageStoreEntryStatus::Missing)
				{
					++AuditCounts.MissingEntries;
					OutMissing.Add(CreatePackageDataChunkId(PackageId));
				}
				else if (bOnDemand)
				{
					ResolvedPackageIds.Add(PackageId);
					if (PackageStoreEntry.ShaderMapHashes.IsEmpty() == false)
					{
						if (bResolveOneShaderMapCopy)
						{
							// Resolved one at a time so each shader map's copies stay together; every library holding one reports it.
							for (const FShaderHash& ShaderMapHash : PackageStoreEntry.ShaderMapHashes)
							{
								FShaderMapCopies& Copies = ShaderMapCopies.Emplace_GetRef();
								Copies.PackageId = PackageId;
								FCoreDelegates::ResolvePackageShaderMaps.ExecuteIfBound(
									MakeArrayView(&ShaderMapHash, 1),
									[&Copies](const FIoChunkId& ChunkId)
									{
										Copies.ChunkIds.AddUnique(ChunkId);
									});
							}
						}
						else
						{
							// Many packages share a shader map, so each one is resolved once after the walk.
							// Add grows the set geometrically, Append would resize it to fit for each package.
							for (const FShaderHash& ShaderMapHash : PackageStoreEntry.ShaderMapHashes)
							{
								ShaderMapHashes.Add(ShaderMapHash);
							}
						}
					}
				}
				else
				{
					++LocalPackageCount;
				}

				return true;
			},
			SoftRefFilter,
			/*InReadScope=*/nullptr,
			bPreferOnDemandPackageStore
		);

	if (ShaderMapHashes.IsEmpty() == false && FCoreDelegates::ResolvePackageShaderMaps.IsBound())
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandContentInstaller::ResolvePackageShaderMaps);
		FCoreDelegates::ResolvePackageShaderMaps.Execute(
			ShaderMapHashes.Array(),
			[&ShaderMapChunkIds](const FIoChunkId& ChunkId)
			{
				ShaderMapChunkIds.Add(ChunkId);
			});
	}

	UE_LOGF(LogIoStoreOnDemand, Verbose,
		"Dependency walk resolved MountId='%ls', Roots=%d, SoftReferences=%d, OnDemand=%d, Local=%d, Missing=%d, ContentFilters='%ls', FilteredReferences=%d",
		*FString(MountId), PackageIds.Num(), bIncludeSoftReferences ? 1 : 0, ResolvedPackageIds.Num(), LocalPackageCount, OutMissing.Num(),
		*ContentFilters.GetActiveFilterNames(), InstallSoftRefFilter.FilteredCount);

	auto FindChunkEntry = [&OutResolvedContainerChunks](const FIoChunkId& ChunkId, int32& OutIndex) -> FOnDemandChunkInfoList*
	{
		return FindResolvedChunkEntry(OutResolvedContainerChunks, ChunkId, OutIndex);
	};

	FResolvedChunkAdds ResolvedChunkAdds;

	// Resolve shader map chunks
	for (const FIoChunkId& ChunkId : ShaderMapChunkIds)
	{
		int32 EntryIndex = INDEX_NONE;
		if (FOnDemandChunkInfoList* ResolvedChunks = FindChunkEntry(ChunkId, EntryIndex))
		{
			check(EntryIndex != INDEX_NONE);
			ResolvedChunkAdds.Add(*ResolvedChunks, EntryIndex);
			LogResolvedChunk(ChunkId, *ResolvedChunks, nullptr);
		}
		else
		{
			OutMissing.Add(ChunkId);
		}
	}

	// Resolve all chunk entries from the resolved package ID's. The packages are sorted in chunk ID order so that each
	// container's chunk IDs are read in one pass.
	const FPackageIdsInChunkIdOrder PackageIdsInChunkIdOrder(ResolvedPackageIds.Array());
	const TConstArrayView<FPackageId> SortedPackageIds = PackageIdsInChunkIdOrder.GetPackageIds();

	// The package chunk of each package, from the first container that has it
	TArray<FOnDemandChunkInfoList*> PackageChunkLists;
	TArray<int32> PackageEntryIndices;
	PackageChunkLists.SetNumZeroed(SortedPackageIds.Num());
	PackageEntryIndices.Init(INDEX_NONE, SortedPackageIds.Num());
	for (FOnDemandChunkInfoList& ContainerChunks : OutResolvedContainerChunks)
	{
		ContainerChunks.SharedContainer->ForEachPackageChunk(PackageIdsInChunkIdOrder,
			[&ContainerChunks, &SortedPackageIds, &PackageChunkLists, &PackageEntryIndices](int32 PackageIndex, const FIoChunkId& ChunkId, int32 ChunkEntryIndex)
			{
				if (PackageChunkLists[PackageIndex] == nullptr
					&& ChunkId.GetChunkType() == EIoChunkType::ExportBundleData
					&& ChunkId == CreatePackageDataChunkId(SortedPackageIds[PackageIndex]))
				{
					PackageChunkLists[PackageIndex] = &ContainerChunks;
					PackageEntryIndices[PackageIndex] = ChunkEntryIndex;
				}
			});
	}

	TMap<FPackageId, FOnDemandChunkInfoList*> PackageContainers;
	for (int32 PackageIndex = 0; PackageIndex < SortedPackageIds.Num(); ++PackageIndex)
	{
		const FPackageId& PackageId = SortedPackageIds[PackageIndex];
		FOnDemandChunkInfoList* ResolvedChunks = PackageChunkLists[PackageIndex];
		if (ResolvedChunks == nullptr)
		{
			++AuditCounts.ChunksUnresolved;
			UE_LOGF(LogIoStoreOnDemand, Warning, "Failed to resolve I/O store chunk for package ID '%ls'", *LexToString(PackageId));
			continue;
		}

		ResolvedChunkAdds.Add(*ResolvedChunks, PackageEntryIndices[PackageIndex]);
		LogResolvedChunk(CreatePackageDataChunkId(PackageId), *ResolvedChunks, &PackageId);
		if (bResolveOneShaderMapCopy)
		{
			PackageContainers.Add(PackageId, ResolvedChunks);
		}
	}

	if (bResolveOneShaderMapCopy)
	{
		// ResolveOneShaderMapCopy prefers the containers of the packages the walk reached first
		TMap<FPackageId, FOnDemandChunkInfoList*> PackageContainersInWalkOrder;
		PackageContainersInWalkOrder.Reserve(PackageContainers.Num());
		for (const FPackageId& PackageId : ResolvedPackageIds)
		{
			if (FOnDemandChunkInfoList* const* ResolvedChunks = PackageContainers.Find(PackageId))
			{
				PackageContainersInWalkOrder.Add(PackageId, *ResolvedChunks);
			}
		}
		PackageContainers = MoveTemp(PackageContainersInWalkOrder);
	}

	// The bulk data of every container, for the packages whose package chunk resolved
	for (FOnDemandChunkInfoList& ContainerChunks : OutResolvedContainerChunks)
	{
		ContainerChunks.SharedContainer->ForEachPackageChunk(PackageIdsInChunkIdOrder,
			[&ContainerChunks, &SortedPackageIds, &PackageChunkLists, &ResolvedChunkAdds](int32 PackageIndex, const FIoChunkId& ChunkId, int32 ChunkEntryIndex)
			{
				const EIoChunkType ChunkType = ChunkId.GetChunkType();
				bool bInstallChunk = ChunkType == EIoChunkType::BulkData || ChunkType == EIoChunkType::MemoryMappedBulkData;
#if WITH_EDITOR
				// The package's manual optional segment, stored in a .o container under its own chunk index
				bInstallChunk = bInstallChunk || (ChunkType == EIoChunkType::ExportBundleData && ChunkId != CreatePackageDataChunkId(SortedPackageIds[PackageIndex]));
#endif // WITH_EDITOR
				if (PackageChunkLists[PackageIndex] != nullptr && bInstallChunk)
				{
					ResolvedChunkAdds.Add(ContainerChunks, ChunkEntryIndex);
					LogResolvedChunk(ChunkId, ContainerChunks, &SortedPackageIds[PackageIndex]);
				}
			});
	}

	if (bResolveOneShaderMapCopy)
	{
		ResolveOneShaderMapCopy(ShaderMapCopies, PackageContainers, OutResolvedContainerChunks, ResolvedChunkAdds, OutMissing);
	}

	ResolvedChunkAdds.Commit();

	for (const FOnDemandChunkInfoList& ContainerChunks : OutResolvedContainerChunks)
	{
		AuditCounts.ResolvedChunks += ContainerChunks.Num();
	}
	UE_LOGF(LogIoStoreOnDemandGraphAudit, Log,
		"Resolved install set: seeds=%d visited=%d (reference-only=%d) containers=%d chunks=%d missing-entries=%d "
		"unresolved-chunks=%d missing-chunks=%d softrefs=%ls",
		PackageIds.Num(), AuditCounts.Visited, AuditCounts.RefsOnly, OutResolvedContainerChunks.Entries.Num(), AuditCounts.ResolvedChunks,
		AuditCounts.MissingEntries, AuditCounts.ChunksUnresolved, OutMissing.Num(), bIncludeSoftReferences ? TEXT("1") : TEXT("0"));
}

/** Logs the result of resolving the chunks for an install request. */
static void LogInstallRequestResolved(
	const FOnDemandInstallArgs& Args,
	const FOnDemandResolvedChunkEntries& ResolvedChunks,
	int32 NumContainers,
	int32 NumPackages,
	int32 NumMissing,
	bool bIncludeSoftReferences)
{
	/** Per-container resolved counts: a container present but resolving 0 chunks is the interesting case. */
	TStringBuilder<512> ResolvedPerContainer;
	for (const FOnDemandChunkInfoList& ContainerChunks : ResolvedChunks)
	{
		ResolvedPerContainer << TEXT(" [") << ContainerChunks.SharedContainer->UniqueName() << TEXT(":") << ContainerChunks.Num() << TEXT("]");
	}

	UE_LOGF(LogIoStoreOnDemand, Log, "Install request resolved. Handle='%ls', MountId='%ls', TagSets=%d, Containers=%d, Packages=%d, Chunks=%d, Missing=%d, SoftReferences=%d, Resolved:%ls",
		*LexToString(Args.ContentHandle),
		*Args.MountId,
		Args.TagSets.Num(),
		NumContainers,
		NumPackages,
		ResolvedChunks.ChunkCount(),
		NumMissing,
		bIncludeSoftReferences ? 1 : 0,
		*ResolvedPerContainer);
}

/**
 * Returns the requested packages as the dependency walk sees them, for the iostore.AllowedMissingPackages root check:
 * the walk queues a redirected package by its target, so a root's redirect target is a root too.
 */
static TSet<FPackageId> GetRootPackageIdsWithRedirects(const TSet<FPackageId>& PackageIds)
{
	TSet<FPackageId> RootPackageIds = PackageIds;
	FPackageStore& PackageStore = FPackageStore::Get();
	FPackageStoreReadScope ReadScope(PackageStore);
	for (const FPackageId& PackageId : PackageIds)
	{
		FName SourcePackageName;
		FPackageId RedirectedToPackageId;
		if (PackageStore.GetPackageRedirectInfo(PackageId, SourcePackageName, RedirectedToPackageId))
		{
			RootPackageIds.Add(RedirectedToPackageId);
		}
	}
	return RootPackageIds;
}

/**
 * Checks the other I/O backends for chunks that could not be resolved for an install and logs every chunk that none
 * of them has. Returns the chunks that are missing from every backend..
 */
static TArray<FIoChunkId> FindAndLogMissingChunks(const TSet<FIoChunkId>& Missing, const FOnDemandContentHandle& ContentHandle)
{
	FIoDispatcher& IoDispatcher = FIoDispatcher::Get();
	TArray<FIoChunkId> MissingChunkIds;
	TUtf8StringBuilder<128> Filename;
	TStringBuilder<128> Sb;

	// A transient package is never cooked (FCookLoadScope::GetCookerStartupPackages skips it), so a
	// request for one can only come from a caller handing a runtime object to an asset load.
	static const FPackageId TransientPackageId = FPackageId::FromName(FName("/Engine/Transient"));

	for (const FIoChunkId& ChunkId : Missing)
	{
		if (IoDispatcher.DoesChunkExist(ChunkId))
		{
			// We don't expect any missing package chunks to be found by the IoDispatcher because we search all package store backends
			// Other chunk types, such as shaders, may be flagged missing if they are not found any ondemand container. This is expected behavior.
			UE_CLOGF(ChunkId.GetChunkType() == EIoChunkType::ExportBundleData, LogIoStoreOnDemand, Error,
				"ChunkId='%ls' (%ls) Not found in package store but found by IoDispatcher. Content handle %ls",
				*LexToString(ChunkId), *LexToString(ChunkId.GetChunkType()), *LexToString(ContentHandle));
			continue;
		}

		UE_CLOGF(MissingChunkIds.Num() == 0, LogIoStoreOnDemand, Warning, "Failed to resolve the following chunk(s) for content handle '%ls':",
			*LexToString(ContentHandle));

		Sb.Reset();
		Filename.Reset();

		TryConvertChunkIdToPackageName(ChunkId, Filename, Sb); // Will reset Sb when adding the package name
		Sb.Prepend(TEXT("PackageName='"));

		Sb << TEXT("' Filename='") << Filename << TEXT("'");
		Sb << TEXT(" ChunkId='") << ChunkId << TEXT("' (") << LexToString(ChunkId.GetChunkType()) << TEXT(")");

		// A name is only recoverable for chunks that are present, so a missing chunk always logs an
		// empty one. Emit the FPackageId instead: it is the only value that can be matched against a
		// streamable request, and the chunk id above prints it byte-reversed.
		FPackageId PackageId;
		FMemory::Memcpy(&PackageId, &ChunkId, sizeof(FPackageId));
		Sb.Appendf(TEXT(" PackageId=0x%016llX"), PackageId.Value());

		if (PackageId == TransientPackageId)
		{
			Sb << TEXT(" ('/Engine/Transient' - a runtime object was passed to an asset load, this is a requester bug rather than absent content)");
		}

		UE_LOGFMT(LogIoStoreOnDemand, Warning, "\t{Msg}", Sb);
		MissingChunkIds.Add(ChunkId);
	}

	return MissingChunkIds;
}

} // namespace Private

////////////////////////////////////////////////////////////////////////////////
#if UE_ONDEMAND_CONTENT_TRACKING_ENABLED
class FOnDemandContentTracker
{
public:
	bool IsEnabled() const;
	void Track(const FOnDemandInternalContentHandle& Handle);
	void Untrack(const FOnDemandInternalContentHandle& Handle);
	void GetCacheUsageByHandle(TArray<FOnDemandInstallHandleCacheUsage>& OutUsages);

	static FOnDemandContentTracker& Get()
	{
		static FOnDemandContentTracker Inst;
		return Inst;
	}

private:
	struct FEntry
	{
		FSharedString	HandleName;
		uint64			ReferencedBytes = 0;
	};

	TMap<UPTRINT, FEntry>	TrackedHandles;
	FSharedMutex			Mutex;
};

////////////////////////////////////////////////////////////////////////////////
bool FOnDemandContentTracker::IsEnabled() const
{
	return CVars::bContentTrackerEnabled;
}

void FOnDemandContentTracker::Track(const FOnDemandInternalContentHandle& Handle)
{
	if (IsEnabled() == false)
	{
		return;
	}

	uint64 ReferencedBytes = 0;

	FSharedOnDemandResolvedChunkEntries ResolvedChunks = Handle.ResolvedChunkEntries;
	if (ResolvedChunks.IsValid())
	{
		for (const FOnDemandChunkInfoList& Indices : *ResolvedChunks)
		{
			ReferencedBytes += Indices.TotalDiskSize();
		}
	}

	{
		TUniqueLock Lock(Mutex);

		FEntry& Entry			= TrackedHandles.FindOrAdd(Handle.HandleId());
		Entry.HandleName		= Handle.DebugName;
		Entry.ReferencedBytes	= ReferencedBytes;
	}
}

void FOnDemandContentTracker::Untrack(const FOnDemandInternalContentHandle& Handle)
{
	if (IsEnabled() == false)
	{
		return;
	}

	TUniqueLock Lock(Mutex);
	TrackedHandles.Remove(Handle.HandleId());
}

void FOnDemandContentTracker::GetCacheUsageByHandle(TArray<FOnDemandInstallHandleCacheUsage>& OutUsages)
{
	if (IsEnabled() == false)
	{
		return;
	}

	TSharedLock Lock(Mutex);
	for (const TPair<UPTRINT, FEntry>& Kv : TrackedHandles)
	{
		OutUsages.Add(FOnDemandInstallHandleCacheUsage
		{
			.HandleId			= Kv.Key,
			.DebugName			= Kv.Value.HandleName,
			.ReferencedBytes	= Kv.Value.ReferencedBytes
		});
	}
}

////////////////////////////////////////////////////////////////////////////////
#define UE_ONDEMAND_TRACK_CONTENT(ContentHandle) \
	FOnDemandContentTracker::Get().Track(ContentHandle)
#define UE_ONDEMAND_UNTRACK_CONTENT(ContentHandle) \
	FOnDemandContentTracker::Get().Untrack(ContentHandle)
#else

////////////////////////////////////////////////////////////////////////////////
#define UE_ONDEMAND_TRACK_CONTENT(...)
#define UE_ONDEMAND_UNTRACK_CONTENT(...)
#endif // UE_ONDEMAND_CONTENT_TRACKING_ENABLED

////////////////////////////////////////////////////////////////////////////////
class FInstallerThread : public FRunnable, public FSingleThreadRunnable
{
public:
	FInstallerThread()
	{
		FCoreDelegates::OnParentPreFork.AddRaw(this, &FInstallerThread::OnParentPreFork);

		CurrentThreadPriority = EThreadPriority(CVars::InstallerThreadPriorityIndex);
		Thread.Reset(FForkProcessHelper::CreateForkableThread(this, TEXT("IoService.Installer"), 64 * 1024, CurrentThreadPriority));
		ensureMsgf(Thread, TEXT("Failed to create IoService.Installer thread!"));
	}

	~FInstallerThread()
	{
		Thread.Reset();

		FCoreDelegates::OnParentPreFork.RemoveAll(this);
	}

	void SubmitWork(const TCHAR* DebugName, TFunction<void()> Work)
	{
		WorkQueue.Enqueue(FWork{DebugName, MoveTemp(Work)});
		WakeEvent->Trigger();
	}

	void WaitUntilIdle(FTimespan WaitTimeout)
	{
		TSharedPtr<FEventRef> Done = MakeShared<FEventRef>(); // this is shared in case the Wait times out - the event needs to outlive this function

		SubmitWork(
			TEXT("WaitBarrier"),
			[Done] { (*Done)->Trigger(); });

		(*Done)->Wait(uint32(WaitTimeout.GetTotalMilliseconds()));
	}

private:
	struct FWork
	{
		const TCHAR*      DebugName;
		TFunction<void()> Work;
	};

	virtual uint32 Run() override
	{
		while (!bStop.load(std::memory_order_relaxed))
		{
			UpdateThreadPriorityIfNeeded();
			
			TickInternal();
			WakeEvent->Wait();
		}

		TickInternal();

		return 0;
	}

	// Single threaded operation, server prefork
	virtual void Tick() override
	{
		TickInternal(double(CVars::InstallerThreadPreforkTimeSliceMs) / 1000.0);
	}

	void TickInternal(double TimeSliceSeconds = 0.0)
	{
		const bool bUseTimeSlice = TimeSliceSeconds > 0.0;
		const double EndTime = bUseTimeSlice ? FPlatformTime::Seconds() + TimeSliceSeconds : 0.0;

		FWork Item;
		while (WorkQueue.Dequeue(Item))
		{
			Item.Work();

			// Checked after the work is done so that a tick always makes progress, however small the time slice
			if (bUseTimeSlice && FPlatformTime::Seconds() >= EndTime)
			{
				break;
			}
		}
	}

	virtual void Stop() override
	{
		bStop.store(true, std::memory_order_relaxed);
		WakeEvent->Trigger();
	}

	virtual FSingleThreadRunnable* GetSingleThreadInterface() override
	{
		return this;
	}

	void OnParentPreFork()
	{
		// Ensure all requests are flushed before forking. We don't want an install request to straddle the fork and end up mutating the parent CAS
		ensureMsgf(WorkQueue.IsEmpty(), TEXT("IoService.Installer thread should not have any work when forking!"));

		TickInternal();
	}

	void UpdateThreadPriorityIfNeeded()
	{
		const EThreadPriority DesiredPriority = EThreadPriority(CVars::InstallerThreadPriorityIndex);
		if (DesiredPriority != CurrentThreadPriority)
		{
			FPlatformProcess::SetThreadPriority(DesiredPriority);
			CurrentThreadPriority = DesiredPriority;
		}
	}

	TUniquePtr<FRunnableThread> Thread;
	FEventRef                   WakeEvent;
	TMpscQueue<FWork>           WorkQueue;
	std::atomic_bool            bStop{false};
	EThreadPriority             CurrentThreadPriority;
};

////////////////////////////////////////////////////////////////////////////////
std::atomic<uint32> FOnDemandContentInstaller::FRequest::NextSeqNo{0};

TOptional<UE::UnifiedError::FError> FOnDemandContentInstaller::FRequest::ConsumeError()
{
	if (Result.HasError())
	{
		return TOptional<UE::UnifiedError::FError>(Result.StealError());
	}
	else if (IsCancelled())
	{
		return TOptional<UE::UnifiedError::FError>(UE::Core::CancellationError());
	}

	return TOptional<UE::UnifiedError::FError>();
}

////////////////////////////////////////////////////////////////////////////////
FOnDemandContentInstaller::FRequest::FInstall::FDownload::FDownload(
	UPTRINT InstallerRequest,
	FOnDemandInstallCompleted&& InOnCompleted,
	FOnDemandInstallProgressed&& InOnProgress)
	: OnCompleted(MoveTemp(InOnCompleted))
	, Request(MakeShared<FOnDemandInternalInstallRequest, ESPMode::ThreadSafe>(InstallerRequest))
{
	Request->OnProgress = MoveTemp(InOnProgress);
}

FOnDemandContentInstaller::FRequest::FInstall::FInstall(
	UPTRINT InstallerRequest,
	FOnDemandInstallArgs&& InArgs,
	FOnDemandInstallCompleted&& InOnCompleted,
	FOnDemandInstallProgressed&& InOnProgress)
	: Args(MoveTemp(InArgs))
	, Mode(TInPlaceType<FDownload>(), InstallerRequest, MoveTemp(InOnCompleted), MoveTemp(InOnProgress))
{
}

FOnDemandContentInstaller::FRequest::FInstall::FInstall(
	FOnDemandInstallArgs&& InArgs,
	FOnDemandDryRunCompleted&& InOnCompleted)
	: Args(MoveTemp(InArgs))
	, Mode(TInPlaceType<FDryRun>(), MoveTemp(InOnCompleted))
{
}

FOnDemandContentInstaller::FRequest::FInstall::~FInstall() = default;

FOnDemandContentInstaller::FOnDemandContentInstaller(FOnDemandIoStore& InIoStore)
	: IoStore(InIoStore)
	, InstallerThread(MakeUnique<FInstallerThread>())
{
	FCoreDelegates::OnParentPreFork.AddRaw(this, &FOnDemandContentInstaller::OnParentPreFork);

	// Without the install cache installs take no refs, so there is nothing to pin
	if (IoStore.IsInstallCacheEnabled())
	{
		FCoreInternalDelegates::RegisterIoChunkPinProvider(
			[this](TConstArrayView<FIoChunkId> ChunkIds, FIoChunkPinsHandle& OutPins)
			{
				return TryAcquireChunkPins(ChunkIds, OutPins);
			});
	}
}

FOnDemandContentInstaller::~FOnDemandContentInstaller()
{
	// Unconditional: a forked child can disable the install cache after construction
	FCoreInternalDelegates::UnregisterIoChunkPinProvider();

	Shutdown();

	FCoreDelegates::OnParentPreFork.RemoveAll(this);
}

void FOnDemandContentInstaller::OnParentPreFork()
{
	TUniqueLock Lock(Mutex);

	ensureMsgf(RequestQueue.IsEmpty(), TEXT("Content installer should not have any queued requests when forking! Num=%d"), RequestQueue.Num());
	ensureMsgf(RunningRequests.IsEmpty(), TEXT("Content installer should not have any running requests when forking! Num=%d"), RunningRequests.Num());
	ensureMsgf(
		PendingChunkDownloads.IsEmpty(),
		TEXT("Content installer should not have any pending chunk downloads when forking! Num=%d Bytes=%llu"),
		PendingChunkDownloads.Num(),
		PendingDownloadBytes);
}

FSharedInternalInstallRequest FOnDemandContentInstaller::EnqueueInstallRequest(
	FOnDemandInstallArgs&& Args,
	FOnDemandInstallCompleted&& OnCompleted,
	FOnDemandInstallProgressed&& OnProgress)
{
	FRequest* Request = nullptr;
	{
		TUniqueLock Lock(Mutex);
		Request = AllocRequest();
	}

	if (bShuttingDown.load(std::memory_order_seq_cst))
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, "Install request enqueued while the content installer is shutting down");
		{
			TUniqueLock Lock(Mutex);
			FreeRequest(Request);
		}

		// NOTE: Completion callback is not called during shutdown
		FSharedInternalInstallRequest InternalRequest = MakeShared<FOnDemandInternalInstallRequest, ESPMode::ThreadSafe>(UPTRINT(0));
		InternalRequest->Status.store(FOnDemandInstallRequest::EStatus::Cancelled);
		return InternalRequest;
	}

	new(Request) FRequest(MoveTemp(Args), MoveTemp(OnCompleted), MoveTemp(OnProgress));
	FRequest::FInstall& InstallData = Request->AsInstall();
	FSharedInternalInstallRequest SharedData = InstallData.AsDownload().Request;
	SharedData->IoStore = IoStore.AsWeak();

	if (IoStore.IsInstallCacheEnabled() == false)
	{
		FOnDemandContentInstallerStats::OnRequestEnqueued();

		InstallerThread->SubmitWork(
			TEXT("CompleteIoStoreOnDemandInstallRequestWithoutCache"),
			[this, Request] { CompleteInstallRequestWithoutCache(*Request); });

		return SharedData;
	}

	InstallData.CacheHandle = IoStore.GetInstallCacheForWrite()->BeginInstall();

	FOnDemandContentInstallerStats::OnRequestEnqueued();

	InstallerThread->SubmitWork(
		TEXT("ProcessIoStoreOnDemandInstallRequest"),
		[this, Request] { ProcessInstallRequest(*Request); });

	return SharedData;
}

void FOnDemandContentInstaller::EnqueueDryRunRequest(FOnDemandInstallArgs&& Args, FOnDemandDryRunCompleted&& OnCompleted)
{
	check(IoStore.IsInstallCacheEnabled());

	FRequest* Request = nullptr;
	{
		TUniqueLock Lock(Mutex);
		Request = AllocRequest();
	}

	if (bShuttingDown.load(std::memory_order_seq_cst))
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, "Dry run request enqueued while the content installer is shutting down");

		// NOTE: Completion callback is not called during shutdown
		TUniqueLock Lock(Mutex);
		FreeRequest(Request);
		return;
	}

	// ExecuteDryRunRequest counts identical chunks once regardless, the options just say what a dry run does
	Args.Options |= EOnDemandInstallOptions::DoNotDownload | EOnDemandInstallOptions::CountIdenticalChunksOnce;

	// RequestSortPredicate orders installs by priority but installs against other requests (purges, resizes, prunes) by
	// sequence number, which isn't transitive, so a dry run that outranks a queued install can surface ahead of a purge
	// queued before it. At the lowest priority the dry run sorts after every install and after every earlier request, so it
	// always runs after the requests submitted before it. Installs queued with it are dequeued in the same pass.
	Args.Priority = MIN_int32;
	new(Request) FRequest(MoveTemp(Args), MoveTemp(OnCompleted));
	FRequest::FInstall& InstallData	= Request->AsInstall();
	InstallData.CacheHandle			= IoStore.GetInstallCacheForWrite()->BeginInstall();

	InstallerThread->SubmitWork(
		TEXT("ProcessIoStoreOnDemandDryRunRequest"),
		[this, Request] { ProcessInstallRequest(*Request); });
}

template<typename ResultType, typename CompletedType, typename... ArgTypes>
void FOnDemandContentInstaller::EnqueueRequest(const TCHAR* RequestType, CompletedType&& OnCompleted, ArgTypes&&... Args)
{
	// NOTE: The request and the completion callback is ignored during shutdown
	bool bEnqueued = false;
	{
		TUniqueLock Lock(Mutex);
		if (bEnqueued = !bShuttingDown.load(std::memory_order_relaxed); bEnqueued)
		{
			RequestQueue.Add(new(AllocRequest()) FRequest(Forward<ArgTypes>(Args)..., MoveTemp(OnCompleted)));
			Algo::HeapPushBy(RequestQueue, UE::Dereference, RequestSortPredicate);
		}
	}

	if (bEnqueued)
	{
		TryExecuteNextRequest();
	}
	else
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, "Ignoring %ls request while the content installer is shutting down", RequestType);
	}
}

void FOnDemandContentInstaller::EnqueuePurgeRequest(FOnDemandPurgeArgs&& Args, FOnDemandPurgeCompleted&& OnCompleted)
{
	EnqueueRequest<FOnDemandPurgeResult>(TEXT("Purge"), MoveTemp(OnCompleted), MoveTemp(Args));
}

void FOnDemandContentInstaller::EnqueueDefragRequest(FOnDemandDefragArgs&& Args, FOnDemandDefragCompleted&& OnCompleted)
{
	EnqueueRequest<FOnDemandDefragResult>(TEXT("Defrag"), MoveTemp(OnCompleted), MoveTemp(Args));
}

void FOnDemandContentInstaller::EnqueueVerifyRequest(FOnDemandVerifyCacheCompleted&& OnCompleted)
{
	EnqueueRequest<FOnDemandVerifyCacheResult>(TEXT("Verify"), MoveTemp(OnCompleted));
}

void FOnDemandContentInstaller::EnqueueResizeRequest(FOnDemandResizeArgs&& Args, FOnDemandResizeCompleted&& OnCompleted)
{
	EnqueueRequest<FOnDemandResizeResult>(TEXT("Resize"), MoveTemp(OnCompleted), MoveTemp(Args));
}

void FOnDemandContentInstaller::EnqueuePruneRequest(FOnDemandPruneArgs&& Args, FOnDemandPruneCompleted&& OnCompleted)
{
	EnqueueRequest<FOnDemandPruneResult>(TEXT("Prune"), MoveTemp(OnCompleted), MoveTemp(Args));
}

void FOnDemandContentInstaller::ReleaseContent(FOnDemandInternalContentHandle& ContentHandle)
{
	UE_ONDEMAND_UNTRACK_CONTENT(ContentHandle);

	if (ContentHandle.ResolvedChunkEntries.IsValid() == false)
	{
		return;
	}

	InstallerThread->SubmitWork(
		TEXT("OnDemandIoStore::CompleteReleaseContentRequest"),
		[this, ResolvedChunks = MoveTemp(ContentHandle.ResolvedChunkEntries)]() mutable
		{
			for (FOnDemandChunkInfoList& Entries : *ResolvedChunks)
			{
				Entries.ReleaseRefs();
			}
			TRACE_COUNTER_SUBTRACT(OnDemandContentHandleBytes, ResolvedChunks->GetAllocatedSize());
		});
}

bool FOnDemandContentInstaller::TryAcquireChunkPins(TConstArrayView<FIoChunkId> ChunkIds, TSharedPtr<void>& OutPins)
{
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore/ContentHandles"));

	FOnDemandResolvedChunkEntries ResolvedChunks;
	if (IoStore.TryAddInstalledChunkRefs(ChunkIds, ResolvedChunks) == false)
	{
		return false;
	}

	if (ResolvedChunks.ChunkCount() == 0)
	{
		// Nothing to pin, succeed without a handle
		return true;
	}

	TRACE_COUNTER_ADD(OnDemandContentHandleBytes, ResolvedChunks.GetAllocatedSize());

	static const FSharedString PinDebugName(TEXTVIEW("TryAcquireChunkPins"));
	FOnDemandContentHandle ContentHandle = FOnDemandContentHandle::Create(PinDebugName);
	ContentHandle.Handle->ResolvedChunkEntries = MakeShared<FOnDemandResolvedChunkEntries>(MoveTemp(ResolvedChunks));
	ContentHandle.Handle->IoStore = IoStore.AsWeak();

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get())
	{
		const FSharedString& DebugName = ContentHandle.Handle->DebugName;
		Recorder->RecordContentHandle(ContentHandle.Handle->HandleId(), FString::ConstructFromPtrSize(*DebugName, DebugName.Len()));
	}
#endif // UE_ONDEMAND_INSTALL_REPLAY_ENABLED

	OutPins = MoveTemp(ContentHandle.Handle);
	return true;
}

void FOnDemandContentInstaller::CancelInstallRequest(FSharedInternalInstallRequest InstallRequest)
{
	InstallerThread->SubmitWork(
		TEXT("CancelIoStoreOnDemandInstallRequest"),
		[this, InstallRequest]
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandContentInstaller::CancelIoStoreOnDemandInstallRequest);

			FRequest* ToComplete = nullptr;
			{
				if (InstallRequest->InstallerRequest == 0)
				{
					return;
				}

				FRequest* Request = reinterpret_cast<FRequest*>(InstallRequest->InstallerRequest);
				FRequest::FInstall& Install = Request->AsInstall();

				if (Install.AsDownload().bHttpRequestsIssued)
				{
					if (Request->TryCancel() == false)
					{
						return;
					}

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
					if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get())
					{
						Recorder->RecordCancel(InstallRequest->InstallerRequest);
					}
#endif // UE_ONDEMAND_INSTALL_REPLAY_ENABLED

					UE_LOGF(LogIoStoreOnDemand, Verbose, "Cancelling install request, ContentHandle=(%ls)",
						*LexToString(Install.Args.ContentHandle));

					int32 NumCancelled = 0;
					TryCancelHttpRequestsForInstallRequest(Install, NumCancelled);
					UE_LOGF(LogIoStoreOnDemand, Verbose, "Cancelled %d HTTP request(s) due to install request cancellation", NumCancelled);
				}
				else
				{
					if (Request->TryCancel() == false)
					{
						return;
					}

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
					if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get())
					{
						Recorder->RecordCancel(InstallRequest->InstallerRequest);
					}
#endif // UE_ONDEMAND_INSTALL_REPLAY_ENABLED

					UE_LOGF(LogIoStoreOnDemand, Verbose, "Cancelling install request, ContentHandle=(%ls)",
						*LexToString(Install.Args.ContentHandle));

					TUniqueLock Lock(Mutex);

					if (RequestQueue.Remove(Request) > 0)
					{
						ToComplete = Request;
						Algo::HeapifyBy(RequestQueue, UE::Dereference, RequestSortPredicate);
					}
				}
			}

			if (ToComplete != nullptr)
			{
				CompleteInstallRequest(*ToComplete);
			}
		});
}

void FOnDemandContentInstaller::UpdateInstallRequestPriority(FSharedInternalInstallRequest InstallRequest, const int32 NewPriority)
{
	InstallerThread->SubmitWork(
		TEXT("UpdateIoStoreOnDemandInstallRequestPriority"),
		[this, InstallRequest, NewPriority]
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandContentInstaller::UpdateInstallRequestPriority);

			if (InstallRequest->InstallerRequest == 0)
			{
				return;
			}

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
			if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get())
			{
				Recorder->RecordUpdatePriority(InstallRequest->InstallerRequest, NewPriority);
			}
#endif // UE_ONDEMAND_INSTALL_REPLAY_ENABLED

			FRequest&			Request	= *reinterpret_cast<FRequest*>(InstallRequest->InstallerRequest);
			FRequest::FInstall& Install	= Request.AsInstall();

			UE_LOGF(LogIoStoreOnDemand, VeryVerbose, "Updating install request priority, SeqNo=%u, Priority=%d, NewPriority=%d, ContentHandle=(%ls)",
				Request.SeqNo, Request.Priority, NewPriority, *LexToString(Install.Args.ContentHandle));

			if (Install.AsDownload().bHttpRequestsIssued)
			{
				// The request has definitely left the RequestQueue 

				Request.Priority = NewPriority;

				for (FChunkHttpRequestHandle& PendingHttpRequest : Install.AsDownload().HttpRequestHandles)
				{
					const FOnDemandChunkInfoList& Container = Install.ResolvedChunks[PendingHttpRequest.ContainerIndex];
					const FOnDemandChunkHash& ChunkHash = Container.Hash(PendingHttpRequest.EntryIndex);

					for (auto It = PendingChunkDownloads.CreateKeyIterator(ChunkHash); It; ++It)
					{
						FChunkDownloadRequest& ChunkDownload = It.Value();
						if (ChunkDownload.bChunkCanceled)
						{
							continue;
						}

						// Use the maximum priority of all requests waiting on this chunk
						int32 MaxPriority = std::numeric_limits<int32>::min();
						for (FChunkHttpRequestHandle& Handle : ChunkDownload.ChunkRequestHttpHandles)
						{
							const int32 RequestPriority = Handle.OwnerRequest->Priority;
							if (RequestPriority > MaxPriority)
							{
								MaxPriority = RequestPriority;
							}
						}

						ChunkDownload.HttpHandle.UpdatePriorty(MaxPriority);
						break;
					}
				}
			}
			else
			{
				// The request may or may not still be in the RequestQueue
				TUniqueLock Lock(Mutex);
				Request.Priority = NewPriority;
				Algo::HeapifyBy(RequestQueue, UE::Dereference, RequestSortPredicate);
			}
		});
}

void FOnDemandContentInstaller::ReportAnalytics(TArray<FAnalyticsEventAttribute>& OutAnalyticsArray) const
{
	FOnDemandContentInstallerStats::ReportAnalytics(OutAnalyticsArray);
}

void FOnDemandContentInstaller::GetCacheUsageByHandle(TArray<FOnDemandInstallHandleCacheUsage>& OutUsages)
{
#if UE_ONDEMAND_CONTENT_TRACKING_ENABLED
	FOnDemandContentTracker::Get().GetCacheUsageByHandle(OutUsages);
#endif
}

bool FOnDemandContentInstaller::CanExecuteRequest(FRequest& Request) const
{
	// Allow multiple install requests XOR any other request
	bool bExecute = RunningRequests.IsEmpty() ||
		(
			Request.IsInstall() &&
			(RunningRequests.Num() > 1 || RunningRequests[0]->IsInstall())
		);

	return bExecute;
}

void FOnDemandContentInstaller::TryExecuteNextRequest()
{
	if (bShuttingDown.load(std::memory_order_relaxed))
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandContentInstaller::TryExecuteNextRequest);

	bool bRequestQueueIsEmpty = false;
	while (bRequestQueueIsEmpty == false)
	{
		FRequest* NextRequest = nullptr;
		bool bIsInstall = false;
		bool bDequeued  = false;
		{
			TUniqueLock Lock(Mutex);
			bRequestQueueIsEmpty = RequestQueue.IsEmpty();
			if (bRequestQueueIsEmpty == false)
			{
				if (CanExecuteRequest(*RequestQueue[0]))
				{
					Algo::HeapPopBy(RequestQueue, UE::Dereference, RequestSortPredicate);
					NextRequest = RequestQueue.Pop(EAllowShrinking::No);
					RunningRequests.Add(NextRequest);
					// NextRequest may be freed once submitted
					bIsInstall = NextRequest->IsInstall();
					bDequeued  = true;
				}
			}
		}

		if (!bDequeued)
		{
			break;
		}

		InstallerThread->SubmitWork(
			TEXT("OnDemandContentInstaller::ExecuteRequest"),
			[this, NextRequest] { ExecuteRequest(*NextRequest); });

		// If we aren't doing an install request, we only allow one running request so 
		// stop trying to dequeue requests.
		if (!bIsInstall)
		{
			break;
		}
	}
}

void FOnDemandContentInstaller::ExecuteRequest(FRequest& Request)
{
	struct FVisitor
	{
		void operator()(FEmptyVariantState& Empty)
		{
			ensure(false);
		}

		void operator()(FRequest::FInstall&)
		{
			Installer.ExecuteInstallRequest(Request);
		}

		void operator()(FRequest::FPurge&)
		{
			Installer.ExecutePurgeRequest(Request);
		}

		void operator()(FRequest::FDefrag&)
		{
			Installer.ExecuteDefragRequest(Request);
		}

		void operator()(FRequest::FVerify&)
		{
			Installer.ExecuteVerifyRequest(Request);
		}

		void operator()(FRequest::FResize&)
		{
			Installer.ExecuteResizeRequest(Request);
		}

		void operator()(FRequest::FPrune&)
		{
			Installer.ExecutePruneRequest(Request);
		}

		FOnDemandContentInstaller&	Installer;
		FRequest&					Request;
	};

	FVisitor Visitor { .Installer = *this, .Request = Request };
	Visit(Visitor, Request.Variant);
}

FResult FOnDemandContentInstaller::PinCachedChunks(
	FOnDemandContentInstaller::FRequest::FInstall& InstallRequest,
	TFunctionRef<void(int32, int32, bool)> OnChunkFound) const
{
	const TSharedPtr<FOnDemandInternalContentHandle>& ContentHandle = InstallRequest.Args.ContentHandle.Handle;

	const FSharedInstallCache& InstallCacheForWrite = IoStore.GetInstallCacheForWrite();

	InstallCacheForWrite->BeginPinCachedChunks(*InstallRequest.CacheHandle);

	for (int32 ContainerIndex = 0; FOnDemandChunkInfoList& ResolvedChunks : InstallRequest.ResolvedChunks)
	{
		InstallCacheForWrite->PinCachedChunks(
			*InstallRequest.CacheHandle, ResolvedChunks,
			[OnChunkFound, ContainerIndex](int32 EntryIndex, bool bCached)
			{
				OnChunkFound(ContainerIndex, EntryIndex, bCached);
			}
		);

		ContainerIndex++;
	}

	return InstallCacheForWrite->PinPendingChunks(*InstallRequest.CacheHandle);
}

void FOnDemandContentInstaller::CompleteInstallRequestWithoutCache(FRequest& Request)
{
	using namespace UE::IoStore::Private;
	using namespace UE::Serialization;

	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandContentInstaller::CompleteInstallRequestWithoutCache);

	FRequest::FInstall& InstallRequest	= Request.AsInstall();
	const FOnDemandInstallArgs& Args	= InstallRequest.Args;
	Request.Priority					= Args.Priority;

	if (InstallRequest.Args.ContentHandle.IsValid() == false)
	{
		Request.Result = MakeError(UE::Core::ArgumentError(TEXT("ContentHandle"), TEXT("Invalid content handle")));
		return CompleteInstallRequest(Request);
	}

	// Without an install cache nothing can be downloaded, so this path only answers whether the request's content
	// (according to on-demand container headers) is already local (according to non-ondemand stores), replicating what
	// the install path does to expand the package IDs and containers of such a request.
	TSet<FSharedOnDemandContainer> ContainersForInstallation;
	TSet<FPackageId> RequestedPackageIds;
	FOnDemandContentFilterSet ContentFilterSet;
	const FIoStatus ExpandStatus = IoStore.GetContainersAndPackagesForInstall(
		Args.MountId, Args.TagSets, Args.PackageIds, Args.ExcludedPackageIds,
		Args.EnabledContentFilters, Args.DisabledContentFilters,
		ContainersForInstallation, RequestedPackageIds, ContentFilterSet);

	bool bContentAvailableLocally = ExpandStatus.IsOk();
	if (bContentAvailableLocally)
	{
		const bool bIncludeSoftReferences = EnumHasAnyFlags(Args.Options, EOnDemandInstallOptions::InstallSoftReferences);
		const bool bAllowMissingDependencies = EnumHasAnyFlags(Args.Options, EOnDemandInstallOptions::AllowMissingDependencies);

		FInstallSoftRefFilter InstallSoftRefFilter(Args.ExcludedPackageIds, ContentFilterSet);
		TOptional<FFPackageDependencySoftRefFilter> SoftRefFilter;
		if (InstallSoftRefFilter.IsEmpty() == false)
		{
			SoftRefFilter.Emplace(InstallSoftRefFilter);
		}

		FPackageStoreReadScope ReadScope(FPackageStore::Get());
		// Built on the first allowed missing package, so the root check and the allow-list check see the same cvar value
		TOptional<TSet<FPackageId>> RootPackageIds;

		// Omitting OnDemand backend altogether would skip the ref-only graph, so we just create the ref-traversing
		// layer without the chunk-downloading layer.
		const TSharedPtr<IOnDemandPackageStoreBackend> ReferenceOnlyPackageStore =
			MakeOnDemandReferenceOnlyPackageStore(
				IoStore.GetMountedContainers(IsPackageStreamingEnabled()
					? EOnDemandContainerFlags::StreamOnDemand | EOnDemandContainerFlags::InstallOnDemand
					: EOnDemandContainerFlags::InstallOnDemand));

		VisitPackageDependencies(
			ReferenceOnlyPackageStore,
			RequestedPackageIds,
			bIncludeSoftReferences,
			[&bContentAvailableLocally, bAllowMissingDependencies, &RequestedPackageIds, &RootPackageIds](
				FPackageId PackageId,
				EPackageStoreEntryStatus EntryStatus,
				const FPackageStoreEntry& PackageStoreEntry,
				bool bIsOnDemand)
			{
				// Only local backends answer for content on this path, see above, so on-demand only packages are missing
				// here. The only on-demand store is the reference-only one, whose entries have no content to be missing.
				if (EntryStatus == EPackageStoreEntryStatus::Ok
					&& ensure(!bIsOnDemand || EnumHasAnyFlags(PackageStoreEntry.Flags, EPackageStoreEntryRuntimeFlags::ReferenceOnly)))
				{
					return true;
				}

				// Check if missing dependencies are okay and see if the package is a dependency.
				const bool bIsMissing = EntryStatus == EPackageStoreEntryStatus::Missing;
				if (bIsMissing && bAllowMissingDependencies && !RequestedPackageIds.Contains(PackageId))
				{
					return true;
				}

				if (Private::IsMissingPackageStoreEntryStatus(EntryStatus)
					&& UE::IoStore::CVars::IsMissingPackageAllowed(PackageId))
				{
					if (!RootPackageIds.IsSet())
					{
						RootPackageIds.Emplace(Private::GetRootPackageIdsWithRedirects(RequestedPackageIds));
					}
					if (!RootPackageIds->Contains(PackageId))
					{
						UE_LOGF(LogIoStoreOnDemand, Verbose, "Skipping missing package 0x%016llX, allowed by iostore.AllowedMissingPackages", PackageId.Value());
						return true;
					}
				}

				bContentAvailableLocally = false;
				return false;
			},
			SoftRefFilter,
			&ReadScope,
			// The reference-only store is not mounted with the global one, so it must be asked first to be asked at all
			/*bPreferOnDemandPackageStore=*/ true);
	}

	if (bContentAvailableLocally == false)
	{
		// DoNotDownload checks if the content is already cached. Return the default
		// value in case
		Request.Result = MakeError(EnumHasAnyFlags(Args.Options, EOnDemandInstallOptions::DoNotDownload)
			? UE::IoStore::OnDemand::DownloadRequired()
			: UE::IoStore::Disabled());
	}

	return CompleteInstallRequest(Request);
}

void FOnDemandContentInstaller::ProcessInstallRequest(FRequest& Request)
{
	using namespace UE::IoStore::Private;

	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandContentInstaller::ProcessInstallRequest);

	FRequest::FInstall& InstallRequest	= Request.AsInstall();
	Request.Priority					= InstallRequest.Args.Priority;

	UE_LOGF(LogIoStoreOnDemand, Verbose, "Processing install request%ls, SeqNo=%u, Priority=%d, ContentHandle=(%ls)",
		InstallRequest.IsDryRun() ? TEXT(" (dry run)") : TEXT(""), Request.SeqNo, Request.Priority, *LexToString(InstallRequest.Args.ContentHandle));

	if (bShuttingDown.load(std::memory_order_relaxed))
	{
		Request.TryCancel();
		return CompleteInstallRequest(Request);
	}

	// A dry run downloads nothing, so install pressure doesn't apply to it
	if (InstallRequest.IsDryRun() == false && ShouldReject(Request))
	{
		Request.Result = MakeError(UE::IoStore::OnDemand::InstallPressureRejectedError());
		return CompleteInstallRequest(Request);
	}

	if (InstallRequest.Args.ContentHandle.IsValid() == false)
	{
		Request.Result = MakeError(UE::Core::ArgumentError(TEXT("ContentHandle"), TEXT("Invalid content handle")));
		return CompleteInstallRequest(Request);
	}

	const TSharedPtr<FOnDemandInternalContentHandle>& ContentHandle = InstallRequest.Args.ContentHandle.Handle;
	if (ContentHandle->IoStore.IsValid() == false)
	{
		// First time this content handle is used
		// Is this threadsafe? This is read in the ContentHandle destructor which is invoked by the shard ptr
		// ref controller which uses release/aquire semantics. So I believe it is safe as long as its only read 
		// in the destructor.
		ContentHandle->IoStore = IoStore.AsWeak();

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
		if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get())
		{
			const FSharedString& DebugName = ContentHandle->DebugName;
			Recorder->RecordContentHandle(ContentHandle->HandleId(), FString::ConstructFromPtrSize(*DebugName, DebugName.Len()));
		}
#endif // UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	}

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get(); Recorder && InstallRequest.IsDryRun() == false)
	{
		const FOnDemandInstallArgs& Args = InstallRequest.Args;
		Recorder->RecordInstall(
			InstallRequest.AsDownload().Request->InstallerRequest,
			ContentHandle->HandleId(),
			Args.MountId,
			Args.TagSets,
			Args.PackageIds,
			Args.Priority,
			Args.Options);
	}
#endif // UE_ONDEMAND_INSTALL_REPLAY_ENABLED

	TSet<FSharedOnDemandContainer> ContainersForInstallation;
	TSet<FPackageId> PackageIdsToInstall;
	FOnDemandContentFilterSet ContentFilterSet;
	if (FIoStatus Status = IoStore.GetContainersAndPackagesForInstall(
		InstallRequest.Args.MountId,
		InstallRequest.Args.TagSets,
		InstallRequest.Args.PackageIds,
		InstallRequest.Args.ExcludedPackageIds,
		InstallRequest.Args.EnabledContentFilters,
		InstallRequest.Args.DisabledContentFilters,
		ContainersForInstallation,
		PackageIdsToInstall,
		ContentFilterSet); !Status.IsOk())
	{
		Request.Result = MakeError(UE::Core::ArgumentError(TEXT("InstallArgs"), Status.ToString()));
		return CompleteInstallRequest(Request);
	}

#if !UE_BUILD_SHIPPING
	if (!UE::IoStore::CVars::IoStoreErrorOnRequest.IsEmpty())
	{
		if (FCString::Stristr(*ContentHandle->DebugName, *UE::IoStore::CVars::IoStoreErrorOnRequest) != nullptr || 
			FCString::Stristr(*InstallRequest.Args.DebugName, *UE::IoStore::CVars::IoStoreErrorOnRequest) != nullptr)
		{
			Request.Result = MakeError(
				UE::Core::ArgumentError(
					TEXT("InstallArgs"),
					FString::Printf(TEXT("Debug error requested on debug name %s"), *UE::IoStore::CVars::IoStoreErrorOnRequest)));
			return CompleteInstallRequest(Request);
		}
	}

	if (!UE::IoStore::CVars::IoStoreDebugRequest.IsEmpty())
	{
		if (FCString::Strstr(*ContentHandle->DebugName, *UE::IoStore::CVars::IoStoreDebugRequest) != nullptr ||
			FCString::Strstr(*InstallRequest.Args.DebugName, *UE::IoStore::CVars::IoStoreDebugRequest) != nullptr)
		{
			UE_LOGF(LogIoStoreOnDemand, Log, "Place breakpoint here to debug FOnDemandContentInstaller::ProcessInstallRequest for asset %ls", *ContentHandle->DebugName);
		}
	}
#endif

	if (Request.IsCancelled())
	{
		return CompleteInstallRequest(Request);
	}

	TSet<FIoChunkId> Missing;
	const bool bIncludeSoftReferences	= EnumHasAnyFlags(InstallRequest.Args.Options, EOnDemandInstallOptions::InstallSoftReferences);
	Private::EResolveChunksToInstallOptions ResolveOptions = Private::EResolveChunksToInstallOptions::None;
	if (bIncludeSoftReferences)
	{
		ResolveOptions |= Private::EResolveChunksToInstallOptions::IncludeSoftReferences;
	}
	Private::ResolveChunksToInstall(
		IoStore.PackageStoreBackend,
		ContainersForInstallation,
		InstallRequest.Args.MountId,
		PackageIdsToInstall,
		InstallRequest.Args.ExcludedPackageIds,
		ContentFilterSet,
		ResolveOptions,
		InstallRequest.ResolvedChunks,
		Missing);

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get(); Recorder && InstallRequest.IsDryRun() == false)
	{
		Recorder->RecordInstallProcessed(InstallRequest.AsDownload().Request->InstallerRequest);
	}
#endif // UE_ONDEMAND_INSTALL_REPLAY_ENABLED

	if (UE::IoStore::CVars::bLogInstallRequests)
	{
		Private::LogInstallRequestResolved(
			InstallRequest.Args,
			InstallRequest.ResolvedChunks,
			ContainersForInstallation.Num(),
			PackageIdsToInstall.Num(),
			Missing.Num(),
			bIncludeSoftReferences);
	}

	// Check the other I/O backends for missing package chunks
	if (Missing.IsEmpty() == false)
	{
		TArray<FIoChunkId> MissingChunkIds = Private::FindAndLogMissingChunks(Missing, InstallRequest.Args.ContentHandle);
		// Built on the first allowed missing package, so the root check and the allow-list check see the same cvar value
		TOptional<TSet<FPackageId>> RootPackageIds;
		MissingChunkIds.RemoveAll([&InstallRequest, &PackageIdsToInstall, &RootPackageIds](const FIoChunkId& ChunkId)
		{
			if (ChunkId.GetChunkType() != EIoChunkType::ExportBundleData)
			{
				return false;
			}
			FPackageId PackageId;
			FMemory::Memcpy(&PackageId, &ChunkId, sizeof(FPackageId));
			if (!UE::IoStore::CVars::IsMissingPackageAllowed(PackageId))
			{
				return false;
			}
			if (!RootPackageIds.IsSet())
			{
				RootPackageIds.Emplace(Private::GetRootPackageIdsWithRedirects(PackageIdsToInstall));
			}
			if (RootPackageIds->Contains(PackageId))
			{
				return false;
			}
			UE_LOGF(LogIoStoreOnDemand, Warning, "Skipping missing package 0x%016llX for content handle '%ls', allowed by iostore.AllowedMissingPackages",
				PackageId.Value(), *LexToString(InstallRequest.Args.ContentHandle));
			return true;
		});
		if (MissingChunkIds.IsEmpty() == false && !EnumHasAnyFlags(InstallRequest.Args.Options, EOnDemandInstallOptions::AllowMissingDependencies) && !IoStore::CVars::bAllowAllMissingDependencies)
		{
			Request.Result = MakeError(UE::IoStore::OnDemand::ChunkMissingError(
				UE::IoStore::OnDemand::FChunkMissingError
				{
					.MissingChunkIds		= MoveTemp(MissingChunkIds),
					.DiscoveredChunksCount	= InstallRequest.ResolvedChunks.ChunkCount()
				}));
			return CompleteInstallRequest(Request);
		}
	}

	if (Request.IsCancelled())
	{
		return CompleteInstallRequest(Request);
	}

	bool bShouldComplete = false;
	bool bExecuteRequest = false;
	{
		TUniqueLock Lock(Mutex);
		// An install may run alongside the installs already running even while a purge, resize or prune waits in the queue. A dry
		// run must see the result of every request submitted before it, so it queues behind them instead.
		const bool bMustQueue = InstallRequest.IsDryRun() && RequestQueue.IsEmpty() == false;
		if (bMustQueue == false && CanExecuteRequest(Request))
		{
			if (bShouldComplete = bShuttingDown.load(std::memory_order_relaxed); !bShouldComplete)
			{
				RunningRequests.Add(&Request);
				bExecuteRequest = true;
			}
		}
	}

	if (bShouldComplete)
	{
		Request.TryCancel();
		CompleteInstallRequest(Request);
		return;
	}

	if (bExecuteRequest)
	{
		// Execute immediately, let ExecuteInstallRequest handle chunk pinning
		ExecuteInstallRequest(Request);
		return;
	}

	uint64 TotalContentSize	= 0;
	uint64 TotalInstallSize	= 0;
	const bool bCountIdenticalChunksOnce = EnumHasAnyFlags(InstallRequest.Args.Options, EOnDemandInstallOptions::CountIdenticalChunksOnce);
	TSet<FOnDemandChunkHash> CountedChunks;
	if (bCountIdenticalChunksOnce)
	{
		CountedChunks.Reserve(InstallRequest.ResolvedChunks.ChunkCount());
	}

	// Pin any already cached chunks while waiting for execution. A dry run pins too, so that a purge queued ahead of it
	// treats its cached content the way it would for the install it predicts.
	FResult PinResult = PinCachedChunks(
		InstallRequest,
		[&InstallRequest, &TotalContentSize, &TotalInstallSize, &CountedChunks, bCountIdenticalChunksOnce](const int32 ContainerIndex, const int32 EntryIndex, const bool bCached)
		{
			// Chunks with identical content are only downloaded once, so optionally only count the first entry for each chunk hash
			const FOnDemandChunkInfoList& ContainerChunks = InstallRequest.ResolvedChunks[ContainerIndex];
			bool bAlreadyCounted = false;
			if (bCountIdenticalChunksOnce)
			{
				CountedChunks.Add(ContainerChunks.Hash(EntryIndex), &bAlreadyCounted);
			}
			if (bAlreadyCounted)
			{
				return;
			}

			const uint32 DiskSize = ContainerChunks.DiskSize(EntryIndex);
			TotalContentSize += DiskSize;

			if (bCached)
			{
				return;
			}

			TotalInstallSize += DiskSize;
		}
	);

	InstallRequest.Progress.TotalContentSize	= TotalContentSize;
	InstallRequest.Progress.TotalInstallSize	= TotalInstallSize;
	InstallRequest.Progress.CurrentInstallSize	= 0;

	if (PinResult.HasError())
	{
		Request.Result = MoveTemp(PinResult);
		return CompleteInstallRequest(Request);
	}

	if (UE::IoStore::CVars::bLogInstallRequests)
	{
		UE_LOGF(LogIoStoreOnDemand, Log, "Queued pinned. Handle='%ls' Chunks=%d ContentSize=%llu InstallSize=%llu",
			*LexToString(InstallRequest.Args.ContentHandle),
			InstallRequest.ResolvedChunks.ChunkCount(),
			TotalContentSize,
			TotalInstallSize);
	}

	// A dry run completes with its estimate once it executes, even when nothing needs downloading
	if (TotalInstallSize == 0 && InstallRequest.IsDryRun() == false)
	{
		if (!IoStore.GetInstallCacheForWrite()->IsEagerDefragRequired(*InstallRequest.CacheHandle))
		{
			return CompleteInstallRequest(Request);
		}
	}

	if (Request.IsCancelled())
	{
		return CompleteInstallRequest(Request);
	}

	bShouldComplete = false;
	{
		TUniqueLock Lock(Mutex);
		if (bShouldComplete = bShuttingDown.load(std::memory_order_relaxed); !bShouldComplete)
		{
			RequestQueue.Add(&Request);
			Algo::HeapPushBy(RequestQueue, UE::Dereference, RequestSortPredicate);
		}
	}

	if (bShouldComplete)
	{
		Request.TryCancel();
		CompleteInstallRequest(Request);
	}
}

void FOnDemandContentInstaller::ExecuteInstallRequest(FRequest& Request)
{
	check(Request.IsInstall());
	check(RunningRequests.Contains(&Request));

	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandContentInstaller::ExecuteInstallRequest);

	FRequest::FInstall& InstallRequest = Request.AsInstall();
	UE_LOGF(LogIoStoreOnDemand, Verbose, "Executing install request%ls, SeqNo=%u, Priority=%d, ContentHandle=(%ls)",
		InstallRequest.IsDryRun() ? TEXT(" (dry run)") : TEXT(""), Request.SeqNo, Request.Priority, *LexToString(InstallRequest.Args.ContentHandle));

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get(); Recorder && InstallRequest.IsDryRun() == false)
	{
		Recorder->RecordInstallExecuted(InstallRequest.AsDownload().Request->InstallerRequest);
	}
#endif // UE_ONDEMAND_INSTALL_REPLAY_ENABLED

	if (Request.IsCancelled())
	{
		return CompleteInstallRequest(Request);
	}

	if (InstallRequest.IsDryRun())
	{
		return ExecuteDryRunRequest(Request);
	}

	check(InstallRequest.AsDownload().HttpRequestHandles.IsEmpty());

	uint64 TotalContentSize = 0;
	uint64 TotalInstallSize	= 0;
	const bool bCountIdenticalChunksOnce = EnumHasAnyFlags(InstallRequest.Args.Options, EOnDemandInstallOptions::CountIdenticalChunksOnce);
	TSet<FOnDemandChunkHash> CountedChunks;
	if (bCountIdenticalChunksOnce)
	{
		CountedChunks.Reserve(InstallRequest.ResolvedChunks.ChunkCount());
	}

	FResult PinResult = PinCachedChunks(
		InstallRequest, [&Request, &TotalContentSize, &TotalInstallSize, &CountedChunks, bCountIdenticalChunksOnce](const int32 ContainerIndex, const int32 EntryIndex, const bool bCached)
		{
			FRequest::FInstall& InstallRequest = Request.AsInstall();
			const FOnDemandChunkInfoList& ContainerChunks = InstallRequest.ResolvedChunks[ContainerIndex];

			// Every entry needs its own handle; however, chunks with the same content are resolved more than once but only downloaded once.
			// So with CountIdenticalChunksOnce only count the first entry with any chunk hash. ProcessDownloadedChunk credits the progress once per request to match.
			bool bAlreadyCounted = false;
			if (bCountIdenticalChunksOnce)
			{
				CountedChunks.Add(ContainerChunks.Hash(EntryIndex), &bAlreadyCounted);
			}
			const uint32 DiskSize = bAlreadyCounted ? 0 : ContainerChunks.DiskSize(EntryIndex);

			TotalContentSize += DiskSize;

			if (bCached)
			{
				return;
			}

			InstallRequest.AsDownload().HttpRequestHandles.Add(FChunkHttpRequestHandle
			{
				.OwnerRequest	= &Request,
				.ContainerIndex = ContainerIndex,
				.EntryIndex		= EntryIndex
			});
			TotalInstallSize += DiskSize;
		}
	);

	// TotalInstallSize may be different now
	InstallRequest.Progress.TotalContentSize = TotalContentSize;
	InstallRequest.Progress.TotalInstallSize = TotalInstallSize;
	InstallRequest.Progress.CurrentInstallSize = 0;

	if (PinResult.HasError())
	{
		Request.Result = MoveTemp(PinResult);
		return CompleteInstallRequest(Request);
	}

	if (UE::IoStore::CVars::bLogInstallRequests)
	{
		UE_LOGF(LogIoStoreOnDemand, Log, "Execute pinned. Handle='%ls' Chunks=%d ContentSize=%llu InstallSize=%llu ToDownload=%d",
			*LexToString(InstallRequest.Args.ContentHandle),
			InstallRequest.ResolvedChunks.ChunkCount(),
			TotalContentSize,
			TotalInstallSize,
			InstallRequest.AsDownload().HttpRequestHandles.Num());
	}

	if (InstallRequest.AsDownload().HttpRequestHandles.IsEmpty())
	{
		IoStore.GetInstallCacheForWrite()->EagerDefrag(*InstallRequest.CacheHandle);
		return CompleteInstallRequest(Request);
	}

	if (EnumHasAnyFlags(InstallRequest.Args.Options, EOnDemandInstallOptions::DoNotDownload))
	{
		Request.Result = MakeError(UE::IoStore::OnDemand::DownloadRequired());
		return CompleteInstallRequest(Request);
	}

	if (Request.IsCancelled())
	{
		return CompleteInstallRequest(Request);
	}

	NotifyInstallProgress(Request);

	FIoHttpBatch Batch = FHttpIoDispatcher::NewBatch();

	const bool bAllowBackgroundDownload = EnumHasAnyFlags(InstallRequest.Args.Options, EOnDemandInstallOptions::AllowBackgroundDownload);
	constexpr const int32 HttpRetryCount = 2;
	for (FChunkHttpRequestHandle& HttpRequest : InstallRequest.AsDownload().HttpRequestHandles)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandContentInstaller::IssueRequest);
		FOnDemandChunkInfoList& ChunkInfo		= InstallRequest.ResolvedChunks[HttpRequest.ContainerIndex];
		const FIoChunkId& ChunkId				= ChunkInfo.Id(HttpRequest.EntryIndex);
		const FOnDemandChunkHash& ChunkHash		= ChunkInfo.Hash(HttpRequest.EntryIndex);
		const uint8 HttpCategory				= 1; // see FOnDemandHttpThread

		FChunkDownloadRequest* PendingChunkRequest = nullptr;
		for (auto It = PendingChunkDownloads.CreateKeyIterator(ChunkHash); It; ++It)
		{
			FChunkDownloadRequest& ChunkDownload = It.Value();
			if (ChunkDownload.bChunkCanceled == false)
			{
				PendingChunkRequest = &ChunkDownload;
				break; // Should be a max of one active request for any chunk
			}
		}

		if (PendingChunkRequest)
		{
			// The chunk was queued by other requests, so raise it to this request's priority if that is higher (as UpdateInstallRequestPriority does)
			int32 MaxPriority = std::numeric_limits<int32>::min();
			for (FChunkHttpRequestHandle& Handle : PendingChunkRequest->ChunkRequestHttpHandles)
			{
				MaxPriority = FMath::Max(MaxPriority, Handle.OwnerRequest->Priority);
			}
			if (Request.Priority > MaxPriority)
			{
				PendingChunkRequest->HttpHandle.UpdatePriorty(Request.Priority);
			}

			if (bAllowBackgroundDownload && !PendingChunkRequest->bAllowBackgroundDownload)
			{
				PendingChunkRequest->bAllowBackgroundDownload = true;
				PendingChunkRequest->HttpHandle.AllowBackgroundDownload();
			}

			PendingChunkRequest->ChunkRequestHttpHandles.AddHead(&HttpRequest);
		}
		else
		{
			const uint32 EntryDiskSize = ChunkInfo.DiskSize(HttpRequest.EntryIndex);

			PendingChunkRequest = &PendingChunkDownloads.Add(ChunkHash);
			PendingChunkRequest->RequestId = Request.SeqNo;
			PendingChunkRequest->bAllowBackgroundDownload = bAllowBackgroundDownload;
			PendingChunkRequest->ChunkRequestHttpHandles.AddHead(&HttpRequest);
			PendingDownloadBytes += EntryDiskSize;

			// No ReadCache flag, so the HTTP cache isn't used
			const EIoHttpFlags HttpFlags = bAllowBackgroundDownload ? EIoHttpFlags::AllowBackgroundDownload : EIoHttpFlags::None;
			FIoHttpOptions HttpOptions = FIoHttpOptions(Request.Priority, HttpRetryCount, HttpFlags);
			HttpOptions.SetCategory(HttpCategory);
			HttpOptions.SetRange(FIoHttpRange(
				ChunkInfo.PartitionOffset(HttpRequest.EntryIndex),
				ChunkInfo.PartitionOffset(HttpRequest.EntryIndex) + EntryDiskSize));
			HttpOptions.SetMetadata(FIoHttpMetadata(ChunkId));

			UE_LOGF(LogIoStoreOnDemand, VeryVerbose, "Created request for chunk: ChunkHash=%ls, RequestId=%u",
				*LexToString(ChunkHash), PendingChunkRequest->RequestId);

			TRACE_COUNTER_INCREMENT(OnDemandContentInstaller_HttpRequestsIssued);
			PendingChunkRequest->HttpHandle = Batch.Get(
				ChunkInfo.HostGroupName(),
				ChunkInfo.RelativeUrl(),
				FIoHttpHeaders(),
				HttpOptions,
				ChunkInfo.PartitionHash(HttpRequest.EntryIndex),
				[this, ChunkHash, RequestId = PendingChunkRequest->RequestId](FIoHttpResponse&& HttpResponse)
				{
					InstallerThread->SubmitWork(
						TEXT("ProcessIoStoreOnDemandDownloadedChunk"),
						[this, ChunkHash, RequestId, HttpResponse = MoveTemp(HttpResponse)]() mutable
						{
							FIoBuffer Chunk = HttpResponse.GetBody();
							ProcessDownloadedChunk(ChunkHash, RequestId, HttpResponse.GetErrorCode(), HttpResponse.GetStatusCode(), MoveTemp(Chunk));
						});
				});
		}

	}

	Batch.Issue();

	UpdateInstallerPressure();

	InstallRequest.AsDownload().bHttpRequestsIssued = true;

	IoStore.GetInstallCacheForWrite()->EagerDefrag(*InstallRequest.CacheHandle);
}

void FOnDemandContentInstaller::ExecutePurgeRequest(FRequest& Request)
{
	check(Request.IsPurge());
	check(bShuttingDown || (RunningRequests.Num() == 1 && RunningRequests.Contains(&Request)));

	FRequest::FPurge& PurgeRequest			= Request.AsPurge();
	const bool bDefrag						= EnumHasAnyFlags(PurgeRequest.Args.Options, EOnDemandPurgeOptions::Defrag);
	const uint64* BytesToPurge				= PurgeRequest.Args.BytesToPurge.GetPtrOrNull();
	const EOnDemandInstallCasType CasType	= PurgeRequest.Args.CasType;

	UE_LOGF(LogIoStoreOnDemand, Log, "Executing purge request, CasType=%ls, BytesToPurge=%llu, Defrag='%ls'",
		LexToString(CasType), BytesToPurge != nullptr ? *BytesToPurge : -1, bDefrag ? TEXT("True") : TEXT("False"));

	if (Request.IsCancelled() == false)
	{
		Request.Result = IoStore.GetInstallCacheForWrite()->PurgeAllUnreferenced(CasType, bDefrag, BytesToPurge);
	}

	CompletePurgeRequest(Request);
}

void FOnDemandContentInstaller::ExecuteDefragRequest(FRequest& Request)
{
	check(Request.IsDefrag());
	check(bShuttingDown || (RunningRequests.Num() == 1 && RunningRequests.Contains(&Request)));

	FRequest::FDefrag& DefragRequest		= Request.AsDefrag();
	const uint64* BytesToFree				= DefragRequest.Args.BytesToFree.GetPtrOrNull();
	const EOnDemandInstallCasType CasType	= DefragRequest.Args.CasType;

	UE_LOGF(LogIoStoreOnDemand, Log, "Executing defrag request, CasType=%ls, BytesToFree=%llu",
		LexToString(CasType), BytesToFree != nullptr ? *BytesToFree : -1);

	if (Request.IsCancelled() == false)
	{
		Request.Result = IoStore.GetInstallCacheForWrite()->DefragAll(CasType, BytesToFree);
	}

	CompleteDefragRequest(Request);
}

void FOnDemandContentInstaller::ExecuteVerifyRequest(FRequest& Request)
{
	check(Request.IsVerify());
	check(bShuttingDown || (RunningRequests.Num() == 1 && RunningRequests.Contains(&Request)));

	UE_LOGF(LogIoStoreOnDemand, Log, "Executing verify cache request");

	if (Request.IsCancelled() == false)
	{
		Request.Result = IoStore.GetInstallCacheForWrite()->Verify();
	}

	CompleteVerifyRequest(Request); 
}

void FOnDemandContentInstaller::ExecuteResizeRequest(FRequest& Request)
{
	check(Request.IsResize());
	check(bShuttingDown || (RunningRequests.Num() == 1 && RunningRequests.Contains(&Request)));

	FRequest::FResize& ResizeRequest		= Request.AsResize();
	const EOnDemandInstallCasType CasType	= ResizeRequest.Args.CasType;

	UE_LOGF(LogIoStoreOnDemand, Log, "Executing resize request, CasType=%ls, DiskQuota=%lld",
		LexToString(CasType), ResizeRequest.Args.DiskQuota.IsSet() ? int64(ResizeRequest.Args.DiskQuota.GetValue()) : -1);

	// Report the current quota if the request is cancelled before it changes anything. SetDiskQuota fails for a CAS
	// that isn't configured.
	const uint64 DiskQuota		= IoStore.GetInstallCacheForWrite()->GetDiskQuota(CasType).Get(0);
	ResizeRequest.OldDiskQuota	= DiskQuota;
	ResizeRequest.NewDiskQuota	= DiskQuota;

	if (Request.IsCancelled() == false)
	{
		Request.Result = IoStore.GetInstallCacheForWrite()->SetDiskQuota(
			CasType, ResizeRequest.Args.DiskQuota, ResizeRequest.OldDiskQuota, ResizeRequest.NewDiskQuota);
	}

	CompleteResizeRequest(Request);
}

void FOnDemandContentInstaller::ExecutePruneRequest(FRequest& Request)
{
	check(Request.IsPrune());
	check(bShuttingDown || (RunningRequests.Num() == 1 && RunningRequests.Contains(&Request)));

	FRequest::FPrune& PruneRequest			= Request.AsPrune();
	const EOnDemandInstallCasType CasType	= PruneRequest.Args.CasType;

	UE_LOGF(LogIoStoreOnDemand, Log, "Executing prune request, CasType=%ls, MountIds='%ls'", LexToString(CasType), *FString::Join(PruneRequest.Args.MountIds, TEXT("', '")));

	if (Request.IsCancelled() == false)
	{
		Request.Result = IoStore.GetInstallCacheForWrite()->Prune(CasType, PruneRequest.Args.MountIds, PruneRequest.PrunedSize, PruneRequest.RewrittenSize);
	}

	CompletePruneRequest(Request);
}

EOnDemandInstallCasType FOnDemandContentInstaller::GetCasType(const FOnDemandChunkInfoList& ContainerChunks, int32 EntryIndex) const
{
	return GetCasType(ContainerChunks.Id(EntryIndex).GetChunkType(), *ContainerChunks.SharedContainer);
}

EOnDemandInstallCasType FOnDemandContentInstaller::GetCasType(EIoChunkType ChunkType, const FOnDemandContainer& Container) const
{
	if (Container.HasAnyFlags(EOnDemandContainerFlags::Encrypted))
	{
		return Container.InstallCasType;
	}

	// Note: EIoChunkType::ShaderCodeLibrary is intentionally kept out of the MMap CAS, as it is accessed via regular Read requests.
	if (ChunkType == EIoChunkType::MemoryMappedBulkData ||
		(CVars::MemoryMappedShadersEnabled() && ChunkType == EIoChunkType::ShaderCode))
	{
		if (IoStore.IsCasConfigured(EOnDemandInstallCasType::MMap))
		{
			return EOnDemandInstallCasType::MMap;
		}
	}

	// Only set to a configured CAS at mount time
	return Container.InstallCasType;
}

static uint8 GetCasTypeTieBreakRank(EOnDemandInstallCasType CasType)
{
	// GfpSharedCache ranks ahead of GfpCache so a chunk resolved from containers in both is written to GfpSharedCache.
	// Lookups search every CAS, so whichever CAS receives the chunk keeps it pinned there.
	switch (CasType)
	{
	case EOnDemandInstallCasType::General:			return 0;
	case EOnDemandInstallCasType::MMap:				return 1;
	case EOnDemandInstallCasType::GfpSharedCache:	return 2;
	case EOnDemandInstallCasType::GfpCache:			return 3;
	}

	return MAX_uint8;
	static_assert(EOnDemandInstallCasType::Count == 4); // Does not include 'None'
}

void FOnDemandContentInstaller::ExecuteDryRunRequest(FRequest& Request)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandContentInstaller::ExecuteDryRunRequest);

	FRequest::FInstall& InstallRequest = Request.AsInstall();
	check(InstallRequest.IsDryRun());

	struct FUncachedChunk
	{
		uint64					DiskSize = 0;
		EOnDemandInstallCasType	CasType = EOnDemandInstallCasType::None;
	};

	// An install downloads each chunk once and writes it to the best ranked CAS of the containers it was resolved from,
	// see ProcessDownloadedChunk
	TMap<FOnDemandChunkHash, FUncachedChunk> UncachedChunks;
	TSet<FOnDemandChunkHash> CountedChunks;
	uint64 TotalContentSize = 0;

	PinCachedChunks(
		InstallRequest,
		[this, &InstallRequest, &TotalContentSize, &UncachedChunks, &CountedChunks](const int32 ContainerIndex, const int32 EntryIndex, const bool bCached)
		{
			const FOnDemandChunkInfoList& ContainerChunks = InstallRequest.ResolvedChunks[ContainerIndex];
			const uint32 DiskSize = ContainerChunks.DiskSize(EntryIndex);

			bool bAlreadyCounted = false;
			CountedChunks.Add(ContainerChunks.Hash(EntryIndex), &bAlreadyCounted);
			if (bAlreadyCounted == false)
			{
				TotalContentSize += DiskSize;
			}

			if (bCached)
			{
				return;
			}

			const EOnDemandInstallCasType CasType = GetCasType(ContainerChunks, EntryIndex);
			FUncachedChunk& Chunk = UncachedChunks.FindOrAdd(ContainerChunks.Hash(EntryIndex));
			if (GetCasTypeTieBreakRank(CasType) < GetCasTypeTieBreakRank(Chunk.CasType))
			{
				Chunk.DiskSize	= DiskSize;
				Chunk.CasType	= CasType;
			}
		}
	);

	uint64 TotalInstallSize = 0;
	TStaticArray<uint64, EOnDemandInstallCasType::Count> DownloadSizeByCasType(InPlace, 0);
	for (const TPair<FOnDemandChunkHash, FUncachedChunk>& Kv : UncachedChunks)
	{
		// GetCasType never returns None, this matches the fallback ProcessDownloadedChunk uses when writing
		const EOnDemandInstallCasType CasType = ensure(Kv.Value.CasType != EOnDemandInstallCasType::None) ? Kv.Value.CasType : EOnDemandInstallCasType::General;
		TotalInstallSize += Kv.Value.DiskSize;
		DownloadSizeByCasType[CasType] += Kv.Value.DiskSize;
	}

	// Chunks other requests are downloading will be written as well. The ones this request needs are counted above,
	// in this request's best ranked CAS. The real write picks the best ranked CAS of every request waiting on the
	// download, which only differs if the other request resolved the chunk from a different container, e.g. one that
	// was mounted or unmounted in between. Not worth handling given the timing that needs.
	TStaticArray<uint64, EOnDemandInstallCasType::Count> InFlightSizeByCasType(InPlace, 0);
	for (const TPair<FOnDemandChunkHash, FChunkDownloadRequest>& Kv : PendingChunkDownloads)
	{
		if (Kv.Value.bChunkCanceled || UncachedChunks.Contains(Kv.Key))
		{
			continue;
		}

		uint64 DiskSize = 0;
		EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;
		for (const FChunkHttpRequestHandle& ChunkRequestHandle : Kv.Value.ChunkRequestHttpHandles)
		{
			const FOnDemandChunkInfoList& ContainerChunks	= ChunkRequestHandle.OwnerRequest->AsInstall().ResolvedChunks[ChunkRequestHandle.ContainerIndex];
			const EOnDemandInstallCasType WaiterCasType		= GetCasType(ContainerChunks, ChunkRequestHandle.EntryIndex);
			if (GetCasTypeTieBreakRank(WaiterCasType) < GetCasTypeTieBreakRank(CasType))
			{
				CasType		= WaiterCasType;
				DiskSize	= ContainerChunks.DiskSize(ChunkRequestHandle.EntryIndex);
			}
		}

		if (CasType != EOnDemandInstallCasType::None)
		{
			InFlightSizeByCasType[CasType] += DiskSize;
		}
	}

	InstallRequest.Progress.TotalContentSize = TotalContentSize;
	InstallRequest.Progress.TotalInstallSize = TotalInstallSize;

	// The cached part of the content stays pinned until the request completes, so the estimate keeps it
	InstallRequest.AsDryRun().CacheEstimates = IoStore.GetInstallCacheForWrite()->EstimateInstall(DownloadSizeByCasType, InFlightSizeByCasType);

	CompleteInstallRequest(Request);
}

void FOnDemandContentInstaller::ProcessDownloadedChunk(
	const FOnDemandChunkHash& ChunkHash, uint32 RequestId, EIoErrorCode InErrorCode, uint32 HttpStatusCode, FIoBuffer&& Chunk)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandContentInstaller::ProcessDownloadedChunk);

	// Find the pending download for this chunk
	bool bFoundRequest = false;
	auto It = PendingChunkDownloads.CreateKeyIterator(ChunkHash);
	for (; It; ++It)
	{
		FChunkDownloadRequest& ChunkRequest = It.Value();
		if (ChunkRequest.RequestId == RequestId)
		{
			bFoundRequest = true;
			break;
		}
	}
	check(bFoundRequest);
	FChunkDownloadRequest& ChunkRequest = It.Value();

	// Cache before we start cleaning up. The requests waiting on this download can have resolved the chunk from containers
	// mapped to different CAS types, and the order they joined in depends on timing, so pick the best ranked CAS type of
	// any waiter to keep the choice consistent.
	uint64 RemovedDiskSize = 0;
	EIoChunkType ChunkType = EIoChunkType::Invalid;
	EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;
	for (const FChunkHttpRequestHandle& ChunkRequestHandle : ChunkRequest.ChunkRequestHttpHandles)
	{
		const FOnDemandChunkInfoList& Container = ChunkRequestHandle.OwnerRequest->AsInstall().ResolvedChunks[ChunkRequestHandle.ContainerIndex];
		const EIoChunkType WaiterChunkType = Container.Id(ChunkRequestHandle.EntryIndex).GetChunkType();
		const EOnDemandInstallCasType WaiterCasType = GetCasType(WaiterChunkType, *Container.SharedContainer);
		if (GetCasTypeTieBreakRank(WaiterCasType) < GetCasTypeTieBreakRank(CasType))
		{
			CasType = WaiterCasType;
			ChunkType = WaiterChunkType;
			RemovedDiskSize = Container.DiskSize(ChunkRequestHandle.EntryIndex);
		}
	}
	if (!ensure(CasType != EOnDemandInstallCasType::None))
	{
		CasType = EOnDemandInstallCasType::General;
	}

	FResult Result = MakeValue();

	const bool bHttpCancelled = (InErrorCode == EIoErrorCode::Cancelled);
	check(ChunkRequest.bChunkCanceled || !bHttpCancelled);

	const bool bHttpOk = HttpStatusCode > 199 && HttpStatusCode < 300 && Chunk.GetSize() > 0;
	if (bHttpOk == false)
	{
#if COUNTERSTRACE_ENABLED
		if (InErrorCode == EIoErrorCode::Cancelled)
		{
			TRACE_COUNTER_INCREMENT(OnDemandContentInstaller_HttpRequestsActuallyCanceled);
		}
		else
		{
			TRACE_COUNTER_INCREMENT(OnDemandContentInstaller_HttpRequestsFail);
		}
#endif

		Result = MakeError(IoStore::OnDemand::HttpError(HttpStatusCode));
	}
	else if (ChunkRequest.bChunkCanceled)
	{
		Result = MakeError(Core::CancellationError());
	}
	else
	{
		const FOnDemandChunkHash VerifyChunkHash = FOnDemandChunkHash::HashBuffer(Chunk.GetView());
		if (ChunkHash == VerifyChunkHash)
		{
			TRACE_COUNTER_INCREMENT(OnDemandContentInstaller_HttpRequestsSuccess);

			const FSharedInstallCache& InstallCache = IoStore.GetInstallCacheForWrite();

			using namespace UE::IoStore::OnDemand;

			FResult PutResult = InstallCache->PutChunk(CasType, MoveTemp(Chunk), ChunkHash);
			if (PutResult.HasError() && PutResult.GetError() != InstallerCacheFullError)
			{
				Result = MoveTemp(PutResult);
			}
			else if (PutResult.HasError() && PutResult.GetError() == InstallerCacheFullError)
			{
				FInstallCachePurgeHandle PurgeHandle = InstallCache->BeginPurge(CasType);
				for (const TPair<FOnDemandChunkHash, FChunkDownloadRequest>& Kv : PendingChunkDownloads)
				{
					const FChunkDownloadRequest& PendingChunkRequest = Kv.Value;
					if (PendingChunkRequest.bChunkCanceled)
					{
						continue;
					}

					if (&ChunkRequest == &PendingChunkRequest)
					{
						// Make sure CasType is always consistent for the chunk being processed.
						InstallCache->AddToPurge(PurgeHandle, CasType, RemovedDiskSize);
						continue;
					}

					// Only need to check the first request waiting on the chunk.
					// The size can come from any container with the chunk.
					// It's possible this selects the wrong CAS type if the waiters on that pending chunk resolved it from containers mapped to different CAS types.
					// Examples - A concurrent mount request, the same content under different chunk IDs, or an earlier container that was pending an encryption key.
					// In any case, the worst that happens is that we may purge slightly less.
					const FChunkHttpRequestHandle* ChunkHttpRequestHandle = PendingChunkRequest.ChunkRequestHttpHandles.PeekHead();
					if (!ensure(ChunkHttpRequestHandle))
					{
						continue;
					}

					const FRequest& Request = *ChunkHttpRequestHandle->OwnerRequest;
					const FRequest::FInstall& InstallRequest = Request.AsInstall();
					const FOnDemandChunkInfoList& Container = InstallRequest.ResolvedChunks[ChunkHttpRequestHandle->ContainerIndex];
					const FIoChunkId& ChunkId = Container.Id(ChunkHttpRequestHandle->EntryIndex);
					const EOnDemandInstallCasType PendingCasType = GetCasType(ChunkId.GetChunkType(), *Container.SharedContainer);
					InstallCache->AddToPurge(PurgeHandle, PendingCasType, Container.DiskSize(ChunkHttpRequestHandle->EntryIndex));
				}

				Result = InstallCache->Purge(PurgeHandle);
				if (Result.HasValue())
				{
					PutResult = InstallCache->PutChunk(CasType, MoveTemp(Chunk), ChunkHash);
					if (PutResult.HasError())
					{
						if (PutResult.GetError() == InstallerCacheFullError)
						{
							UE_LOGF(LogIoStoreOnDemand, Error, "Insufficient cache space after purge, this should never happen. ChunkType: %ls", *LexToString(ChunkType));
							ensure(false);
						}

						Result = MoveTemp(PutResult);
					}
				}
			}
		}
		else
		{
			TRACE_COUNTER_INCREMENT(OnDemandContentInstaller_HttpRequestsFail);

			Result = MakeError(IoStore::OnDemand::ChunkHashError(
				IoStore::OnDemand::FChunkHashError
				{
					.ChunkId = FIoChunkId::InvalidChunkId,
					.ExpectedHash = LexToString(ChunkHash),
					.ActualHash = LexToString(VerifyChunkHash)
				}));
		}
	}

	static constexpr const ANSICHAR LogFmt[] = "ProcessDownloadedChunk: ChunkHash=%ls, RequestId=%u, DownloadResult=%ls";
	if (ChunkRequest.bChunkCanceled)
	{
		UE_LOGF(LogIoStoreOnDemand, Verbose, LogFmt, *LexToString(ChunkHash), ChunkRequest.RequestId, TEXT("Cancelled"));
	}
	else if (Result.HasError())
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, LogFmt, *LexToString(ChunkHash), ChunkRequest.RequestId, *Result.GetError().GetErrorMessage(true).ToString());
	}
	else
	{
		UE_LOGF(LogIoStoreOnDemand, VeryVerbose, LogFmt, *LexToString(ChunkHash), ChunkRequest.RequestId, TEXT("OK"));
	}

	// A request can wait on the same download through several entries. With CountIdenticalChunksOnce its progress counts the chunk once.
	TArray<const FRequest*, TInlineAllocator<4>> CreditedRequests;
	while (FChunkHttpRequestHandle* ChunkHttpRequestHandle = ChunkRequest.ChunkRequestHttpHandles.PopHead())
	{
		EDownloadedChunkFlags Flags = ChunkRequest.bChunkCanceled ? EDownloadedChunkFlags::Cancelled : EDownloadedChunkFlags::None;
		const FRequest* OwnerRequest = ChunkHttpRequestHandle->OwnerRequest;
		if (EnumHasAnyFlags(OwnerRequest->AsInstall().Args.Options, EOnDemandInstallOptions::CountIdenticalChunksOnce) == false)
		{
			Flags |= EDownloadedChunkFlags::CountProgress;
		}
		else if (CreditedRequests.Contains(OwnerRequest) == false)
		{
			CreditedRequests.Add(OwnerRequest);
			Flags |= EDownloadedChunkFlags::CountProgress;
		}
		OnProcessDownloadedChunkNotifyRequest(*ChunkHttpRequestHandle, CasType, Result, Flags);
	}

	// Delete from pending downloads
	PendingDownloadBytes -= RemovedDiskSize;
	It.RemoveCurrent();

	UpdateInstallerPressure();
}

void FOnDemandContentInstaller::OnProcessDownloadedChunkNotifyRequest(
	const FChunkHttpRequestHandle& HttpRequest, EOnDemandInstallCasType CasType, const FResult& ChunkDownloadResult, EDownloadedChunkFlags Flags)
{
	const bool bChunkCancelled = EnumHasAnyFlags(Flags, EDownloadedChunkFlags::Cancelled);

	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandContentInstaller::OnProcessDownloadedChunkNotifyRequest);

	FRequest& Request = *HttpRequest.OwnerRequest;
	FRequest::FInstall& InstallRequest = Request.AsInstall();
	FOnDemandChunkInfoList& Container = InstallRequest.ResolvedChunks[HttpRequest.ContainerIndex];
	const FOnDemandChunkEntry& ChunkEntry = Container.ChunkEntry(HttpRequest.EntryIndex);
	const FIoChunkId& ChunkId = Container.Id(HttpRequest.EntryIndex);

	bool bSetErrorOnRequest = false;
	if (Request.IsOk())
	{
		if (!ensureMsgf(!bChunkCancelled, TEXT("Received cancelled http callback for active Request %s ! This should never happen."), *InstallRequest.Args.DebugName))
		{
			bSetErrorOnRequest = true;
			Request.Result = ChunkDownloadResult;
		}
		else if (const UnifiedError::FError* Error = ChunkDownloadResult.TryGetError())
		{
			bSetErrorOnRequest = true;

			// Set the chunk Id from this container if needed
			const IoStore::OnDemand::FChunkHashError* ErrorContext =
				Error->GetErrorContext<IoStore::OnDemand::ChunkHashError>();
			if (ErrorContext)
			{
				// FError does not deep copy by design.
				// We need a different error per-request so we need to re-instance it.
				Request.Result = MakeError(IoStore::OnDemand::ChunkHashError(
					IoStore::OnDemand::FChunkHashError
					{
						.ChunkId = ChunkId,
						.ExpectedHash = ErrorContext->ExpectedHash,
						.ActualHash = ErrorContext->ActualHash
					}));
			}
			else
			{
				Request.Result = ChunkDownloadResult;
			}
		}
		else if (CVars::bPinDownloadedChunksImmediately)
		{
			if (CasType == EOnDemandInstallCasType::MMap)
			{
				IoStore.GetInstallCacheForWrite()->PinWhenFlushed(*InstallRequest.CacheHandle, Container, HttpRequest.EntryIndex);
			}
			else
			{
				Container.AddRef(HttpRequest.EntryIndex);
			}
		}
	}

	static constexpr const ANSICHAR LogFmt[] = "Install progress %.2lf/%.2lf MiB, SeqNo=%u, Priority=%d, ContentHandle=(%ls), ChunkId='%ls', ChunkSize=%.2lf KiB, DownloadResult=%ls";
	if (bChunkCancelled)
	{
		UE_LOGF(LogIoStoreOnDemand, VeryVerbose, LogFmt,
			double(InstallRequest.Progress.CurrentInstallSize) / 1024.0 / 1024.0, double(InstallRequest.Progress.TotalInstallSize) / 1024.0 / 1024.0,
			Request.SeqNo, Request.Priority, *LexToString(InstallRequest.Args.ContentHandle), *LexToString(ChunkId), double(ChunkEntry.GetDiskSize()) / 1024.0,
			TEXT("Cancelled"));
	}
	else if (ChunkDownloadResult.HasError())
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, LogFmt,
			double(InstallRequest.Progress.CurrentInstallSize) / 1024.0 / 1024.0, double(InstallRequest.Progress.TotalInstallSize) / 1024.0 / 1024.0,
			Request.SeqNo, Request.Priority, *LexToString(InstallRequest.Args.ContentHandle), *LexToString(ChunkId), double(ChunkEntry.GetDiskSize()) / 1024.0,
			*ChunkDownloadResult.GetError().GetErrorMessage(true).ToString());
	}
	else
	{
		if (EnumHasAnyFlags(Flags, EDownloadedChunkFlags::CountProgress))
		{
			InstallRequest.Progress.CurrentInstallSize += ChunkEntry.GetDiskSize();
		}

		++InstallRequest.AsDownload().SucceededChunkCount;

		UE_LOGF(LogIoStoreOnDemand, Verbose, LogFmt,
			double(InstallRequest.Progress.CurrentInstallSize) / 1024.0 / 1024.0, double(InstallRequest.Progress.TotalInstallSize) / 1024.0 / 1024.0,
			Request.SeqNo, Request.Priority, *LexToString(InstallRequest.Args.ContentHandle), *LexToString(ChunkId), double(ChunkEntry.GetDiskSize()) / 1024.0,
			TEXT("OK"));
	}

	IoStore.GetInstallCacheForWrite()->PostPutChunk(*InstallRequest.CacheHandle, CasType);
	const bool bCompleted = ++InstallRequest.AsDownload().DownloadedChunkCount >= InstallRequest.AsDownload().HttpRequestHandles.Num();
	if (bCompleted)
	{
		CompleteInstallRequest(Request);
	}
	else
	{
		NotifyInstallProgress(Request);

		// Only try to cancel requests the first time an error is set
		if (bSetErrorOnRequest) 
		{
			int32 NumCancelled = 0;
			TryCancelHttpRequestsForInstallRequest(InstallRequest, NumCancelled);
			UE_CLOGF(NumCancelled == 0, LogIoStoreOnDemand, Warning, "Cancelled %d HTTP request(s) due to install error", NumCancelled);
		}
	}
}

void FOnDemandContentInstaller::TryCancelHttpRequestsForInstallRequest(FRequest::FInstall& InstallRequest, int32& OutNumCancelled)
{
	int32 NumCancelled = 0;

	if (CVars::bContentInstallerEnableHttpCancel == false)
	{
		OutNumCancelled = NumCancelled;
		return;
	}

	for (FChunkHttpRequestHandle& PendingHttpRequest : InstallRequest.AsDownload().HttpRequestHandles)
	{
		const FOnDemandChunkInfoList& PendingContainer = InstallRequest.ResolvedChunks[PendingHttpRequest.ContainerIndex];
		const FOnDemandChunkHash& PendingChunkHash = PendingContainer.Hash(PendingHttpRequest.EntryIndex);

		FChunkDownloadRequest* ChunkDownload = nullptr;
		for (auto It = PendingChunkDownloads.CreateKeyIterator(PendingChunkHash); It; ++It)
		{
			FChunkDownloadRequest& FoundChunkDownload = It.Value();
			if (FoundChunkDownload.bChunkCanceled == false)
			{
				ChunkDownload = &FoundChunkDownload;
				break; // Should be a max of one active request for any chunk
			}
		}

		if (ChunkDownload)
		{
			bool bCancelHttpRequest = true;
			for (FChunkHttpRequestHandle& Handle : ChunkDownload->ChunkRequestHttpHandles)
			{
				if (Handle.OwnerRequest->IsOk())
				{
					bCancelHttpRequest = false;
					break;
				}
			}

			if (bCancelHttpRequest)
			{
				ChunkDownload->HttpHandle.Cancel();
				ChunkDownload->bChunkCanceled = true;
				++NumCancelled;
				UE_LOGF(LogIoStoreOnDemand, Verbose, "Cancelled chunk download: hash - %ls, Id - %u", *LexToString(PendingChunkHash), ChunkDownload->RequestId);

				// ProcessDownloadedChunk will remove the chunk request
			}
		}
	}

	TRACE_COUNTER_ADD(OnDemandContentInstaller_HttpRequestsTryCanceled, NumCancelled);

	OutNumCancelled = NumCancelled;
}

void FOnDemandContentInstaller::NotifyInstallProgress(FRequest& Request)
{
	ensure(Request.IsInstall());

	FRequest::FInstall& InstallRequest = Request.AsInstall();
	FRequest::FInstall::FDownload& Download = InstallRequest.AsDownload();
	FOnDemandInternalInstallRequest& SharedRequestState = *Download.Request;

	// Do not notify progress when shutting down
	if (!SharedRequestState.OnProgress || bShuttingDown.load(std::memory_order_relaxed))
	{
		return;
	}

	const uint64 Cycles = FPlatformTime::Cycles64();
	const double SecondsSinceLastProgress = FPlatformTime::ToSeconds64(Cycles - Download.LastProgressCycles);
	if (SharedRequestState.bNotifyingProgressOnGameThread.load(std::memory_order_seq_cst) || SecondsSinceLastProgress < .25)
	{
		return;
	}
	Download.LastProgressCycles = Cycles;

	//TODO: Remove support for notifying progress on the game thread
	FOnDemandInstallProgress Progress = InstallRequest.Progress;
	if (EnumHasAnyFlags(InstallRequest.Args.Options, EOnDemandInstallOptions::CallbackOnGameThread))
	{
		SharedRequestState.bNotifyingProgressOnGameThread = true;
		ExecuteOnGameThread(
			UE_SOURCE_LOCATION,
			[SharedState = Download.Request, Progress]()
			{
				if (SharedState->Status.load(std::memory_order_seq_cst) == FOnDemandInstallRequest::EStatus::Pending)
				{
					SharedState->OnProgress(Progress);
				}
				SharedState->bNotifyingProgressOnGameThread = false;
			});
	}
	else
	{
		SharedRequestState.OnProgress(Progress);
	}
}

FOnDemandContentInstaller::FRequest* FOnDemandContentInstaller::AllocRequest()
{
	++AllocatedRequestCount;
	return RequestAllocator.Alloc();
}

void FOnDemandContentInstaller::FreeRequest(FRequest* Request)
{
	RequestAllocator.Free(Request);
	--AllocatedRequestCount;
}

void FOnDemandContentInstaller::DestroyRequest(FRequest& Request)
{
	// Call destructor outside the lock to avoid double locking
	Request.~FRequest();

	TUniqueLock Lock(Mutex);
	FreeRequest(&Request);
}

void FOnDemandContentInstaller::CompleteInstallRequest(FRequest& Request)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandContentInstaller::CompleteInstallRequest);

	FRequest::FInstall& InstallRequest = Request.AsInstall();

	// This must be called in CompleteInstallRequest so it gets called 
	// even if a reqeust doesn't queue up any downloads because some chunks may still be
	// in the pending buffer.
	if (Request.IsOk() && InstallRequest.CacheHandle.IsValid() && InstallRequest.IsDryRun() == false)
	{
		Request.Result = IoStore.GetInstallCacheForWrite()->ConditionallyFlushInstall(*InstallRequest.CacheHandle);
	}

	// The resolved chunk lists are released or moved below. A successful flush has already added any deferred references.
	if (InstallRequest.CacheHandle.IsValid())
	{
		IoStore.GetInstallCacheForWrite()->ReleaseDeferredPins(*InstallRequest.CacheHandle);
	}

	const uint64 ResolvedChunkCount = InstallRequest.ResolvedChunks.ChunkCount();

#if !UE_BUILD_SHIPPING
	const bool bLogResolvedChunks = UE_LOG_ACTIVE(LogIoStoreOnDemand, Verbose);
	TStringBuilder<512> DebugInfo;
#endif

	// NOTE: When an install request is completed we either merge all downloaded and pinned
	// chunk entries to the content handle or we release them. We can save a few cycles
	// when updating the ref counts but for simplicity:
	// 1) Mark all downloaded chunks as referenced which increments the chunk entry ref count.
	// 2) Append the resolved chunk entries from the install request to the content handles
	// list of resolved chunks.
	// A dry run downloaded nothing, so only the chunks it found cached (and pinned) go to the content handle.
	// Referencing the rest would make them count as installed before they are.
	if (Request.IsOk())
	{
		for (FOnDemandChunkInfoList& Indices : InstallRequest.ResolvedChunks)
		{
			if (InstallRequest.IsDryRun())
			{
				Indices.RemoveUnreferenced();
			}
			else
			{
				Indices.AddRefs();
			}
#if !UE_BUILD_SHIPPING
			if (bLogResolvedChunks)
			{
				Indices.ForEachChunkEntry([&DebugInfo](const FIoChunkId& ChunkId, const FOnDemandChunkEntry& Entry)
				{
					if (DebugInfo.Len() > 0)
					{
						DebugInfo << TEXT(", ");
					}
					DebugInfo << TEXT("ChunkId='") << LexToString(ChunkId) << TEXT("', Size=") << Entry.GetDiskSize();
				});
			}
#endif
		}

		{
			LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore/ContentHandles"));
			FSharedOnDemandResolvedChunkEntries& HandleResolvedChunks = InstallRequest.Args.ContentHandle.Handle->ResolvedChunkEntries;
			if (HandleResolvedChunks.IsValid() == false)
			{
				HandleResolvedChunks = MakeShared<FOnDemandResolvedChunkEntries>();
			}

			const SIZE_T PrevHandleSize = HandleResolvedChunks->GetAllocatedSize();
			HandleResolvedChunks->AddRefsFrom(MoveTemp(InstallRequest.ResolvedChunks));
			TRACE_COUNTER_ADD(OnDemandContentHandleBytes, HandleResolvedChunks->GetAllocatedSize() - PrevHandleSize);
			UE_ONDEMAND_TRACK_CONTENT(*InstallRequest.Args.ContentHandle.Handle);
		}
	}
	else
	{
		// When the install request fails we release any refs the install acquired and discard the resolved list
		InstallRequest.ResolvedChunks.ReleaseRefsAndEmpty();
	}

	const bool bCancelled			= Request.IsCancelled();
	const uint64 DurationCycles		= FPlatformTime::Cycles64() - Request.StartTimeCycles;
	const double DurationInSeconds	= FPlatformTime::ToSeconds64(DurationCycles);
	const double CacheHitRatio		= InstallRequest.Progress.TotalContentSize > 0
		? double(InstallRequest.Progress.TotalContentSize - InstallRequest.Progress.TotalInstallSize) / double(InstallRequest.Progress.TotalContentSize)
		: 1.0;

#if !UE_BUILD_SHIPPING
	UE_CLOGF(bLogResolvedChunks, LogIoStoreOnDemand, Verbose, "ContentHandle=(%ls), ResolvedChunks(%ls)", *LexToString(InstallRequest.Args.ContentHandle), DebugInfo.ToString());
#endif
	UE_LOGF(LogIoStoreOnDemand, Verbose, "Install request completed%ls, Result='%ls', SeqNo=%u, Priority=%d, ContentHandle=(%ls), ContentSize=%.2lf MiB, InstallSize=%.2lf MiB, CacheHitRatio=%d%%, Duration=%dms",
		InstallRequest.IsDryRun() ? TEXT(" (dry run)") : TEXT(""), *Request.GetErrorString(), Request.SeqNo, Request.Priority, *LexToString(InstallRequest.Args.ContentHandle), double(InstallRequest.Progress.TotalContentSize) / 1024.0 / 1024.0,
		double(InstallRequest.Progress.TotalInstallSize) / 1024.0 / 1024.0, int32(CacheHitRatio * 100), Private::SecondsToMillicseconds(DurationInSeconds));

	if (InstallRequest.IsDryRun() == false)
	{
		FOnDemandContentInstallerStats::OnRequestCompleted(
			Request.Result,
			ResolvedChunkCount,
			InstallRequest.Progress.TotalContentSize,
			static_cast<uint64>(InstallRequest.AsDownload().HttpRequestHandles.Num()),
			InstallRequest.Progress.CurrentInstallSize,
			CacheHitRatio,
			DurationCycles);
	}

	FOnDemandInstallResult InstallResult;
	InstallResult.Progress			= InstallRequest.Progress;
	InstallResult.DurationInSeconds	= DurationInSeconds;
	InstallResult.Error				= Request.ConsumeError();

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get(); Recorder && InstallRequest.IsDryRun() == false)
	{
		const FRequest::FInstall::FDownload& Download = InstallRequest.AsDownload();

		Recorder->RecordInstallCompleted(
			Download.Request->InstallerRequest,
			InstallResult,
			bCancelled,
			ResolvedChunkCount,
			static_cast<uint64>(Download.HttpRequestHandles.Num()),
			Download.SucceededChunkCount);

		Recorder->RecordInstallDestroyed(Download.Request->InstallerRequest);
	}
#endif // UE_ONDEMAND_INSTALL_REPLAY_ENABLED

	{
		TUniqueLock Lock(Mutex);

		if (InstallRequest.IsDryRun() == false)
		{
			InstallRequest.AsDownload().Request->InstallerRequest = 0;
		}
		RunningRequests.RemoveSingleSwap(&Request);
	}

	TryExecuteNextRequest();

	const FOnDemandInstallRequest::EStatus FinalRequestStatus = bCancelled
		? FOnDemandInstallRequest::EStatus::Cancelled
		: InstallResult.Error.IsSet()
			? FOnDemandInstallRequest::EStatus::Error
			: FOnDemandInstallRequest::EStatus::Ok;

	// Move state out of the request so it can be destroyed before the callback runs, even if it's deferred to the game thread
	const bool bCallbackOnGameThread = EnumHasAnyFlags(InstallRequest.Args.Options, EOnDemandInstallOptions::CallbackOnGameThread);

	// A dry run has no request handle or progress callback to settle, it only calls back with its estimate
	if (InstallRequest.IsDryRun())
	{
		FRequest::FInstall::FDryRun& DryRun = InstallRequest.AsDryRun();

		FOnDemandDryRunResult DryRunResult;
		DryRunResult.DurationInSeconds				= InstallResult.DurationInSeconds;
		DryRunResult.Progress						= InstallResult.Progress;
		DryRunResult.InstallCaches					= DryRun.CacheEstimates;
		DryRunResult.Error							= MoveTemp(InstallResult.Error);
		FOnDemandDryRunCompleted OnDryRunCompleted	= MoveTemp(DryRun.OnCompleted);

		DestroyRequest(Request);

		if (bCallbackOnGameThread)
		{
			ExecuteOnGameThread(
				UE_SOURCE_LOCATION,
				[OnDryRunCompleted = MoveTemp(OnDryRunCompleted), DryRunResult = MoveTemp(DryRunResult)]() mutable
				{
					OnDryRunCompleted(MoveTemp(DryRunResult));
				});
		}
		else
		{
			OnDryRunCompleted(MoveTemp(DryRunResult));
		}
		return;
	}

	FRequest::FInstall::FDownload& Download				= InstallRequest.AsDownload();
	FOnDemandInstallCompleted OnCompleted				= MoveTemp(Download.OnCompleted);
	FSharedInternalInstallRequest SharedRequestState	= MoveTemp(Download.Request);

	if (!OnCompleted)
	{
		SharedRequestState->Status.store(FinalRequestStatus);
		if (SharedRequestState->OnProgress != nullptr)
		{
			if (bCallbackOnGameThread)
			{
				ExecuteOnGameThread(UE_SOURCE_LOCATION, [SharedRequestState]() { SharedRequestState->OnProgress = nullptr; });
			}
			else
			{
				SharedRequestState->OnProgress = nullptr;
			}
		}
		DestroyRequest(Request);
		return;
	}

	// Do this before the callback in case the callback triggers any further API calls
	SharedRequestState->Status.store(FOnDemandInstallRequest::EStatus::PendingCallbacks);

	if (bCallbackOnGameThread)
	{
		ExecuteOnGameThread(
			UE_SOURCE_LOCATION,
			[SharedRequestState, OnCompleted = MoveTemp(OnCompleted), InstallResult = MoveTemp(InstallResult), FinalRequestStatus]() mutable
			{
				ensure(SharedRequestState->bNotifyingProgressOnGameThread == false);
				OnCompleted(MoveTemp(InstallResult));
				SharedRequestState->Status.store(FinalRequestStatus);
				SharedRequestState->OnProgress = nullptr;
			});
	}
	else
	{
		OnCompleted(MoveTemp(InstallResult));
		SharedRequestState->Status.store(FinalRequestStatus);
		SharedRequestState->OnProgress = nullptr;
	}

	DestroyRequest(Request);
}

void FOnDemandContentInstaller::CompletePurgeRequest(FRequest& Request)
{
	check(bShuttingDown || (RunningRequests.Num() == 1 && RunningRequests.Contains(&Request)));

	const double DurationInSeconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - Request.StartTimeCycles);
	
	UE_LOGF(LogIoStoreOnDemand, Log, "Purge request completed, Result='%ls', Duration=%d ms",
		*Request.GetErrorString(), Private::SecondsToMillicseconds(DurationInSeconds));
	
	FOnDemandPurgeResult PurgeResult;
	PurgeResult.DurationInSeconds	= DurationInSeconds;
	PurgeResult.Error				= Request.ConsumeError();
	
	const bool bCallbackOnGameThread	= EnumHasAnyFlags(Request.AsPurge().Args.Options, EOnDemandPurgeOptions::CallbackOnGameThread);
	FOnDemandPurgeCompleted OnCompleted = MoveTemp(Request.AsPurge().OnCompleted);
	{
		TUniqueLock Lock(Mutex);
		RunningRequests.RemoveSingleSwap(&Request);
	}
	DestroyRequest(Request);

	TryExecuteNextRequest();

	if (!OnCompleted)
	{
		return;
	}

	if (bCallbackOnGameThread)
	{
		ExecuteOnGameThread(
			UE_SOURCE_LOCATION,
			[OnCompleted = MoveTemp(OnCompleted), PurgeResult = MoveTemp(PurgeResult)]() mutable
			{
				OnCompleted(MoveTemp(PurgeResult));
			});
	}
	else
	{
		OnCompleted(MoveTemp(PurgeResult));
	}
}

void FOnDemandContentInstaller::CompleteDefragRequest(FRequest& Request)
{
	check(bShuttingDown || (RunningRequests.Num() == 1 && RunningRequests.Contains(&Request)));

	const double DurationInSeconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - Request.StartTimeCycles);

	UE_LOGF(LogIoStoreOnDemand, Log, "Defrag request completed, Result='%ls', Duration=%d ms",
		*Request.GetErrorString(), Private::SecondsToMillicseconds(DurationInSeconds));

	FOnDemandDefragResult DefragResult;
	DefragResult.DurationInSeconds	= DurationInSeconds;
	DefragResult.Error				= Request.ConsumeError();

	const bool bCallbackOnGameThread		= EnumHasAnyFlags(Request.AsDefrag().Args.Options, EOnDemandDefragOptions::CallbackOnGameThread);
	FOnDemandDefragCompleted OnCompleted	= MoveTemp(Request.AsDefrag().OnCompleted);
	{
		TUniqueLock Lock(Mutex);
		RunningRequests.RemoveSingleSwap(&Request);
	}
	DestroyRequest(Request);

	TryExecuteNextRequest();

	if (!OnCompleted)
	{
		return;
	}

	if (bCallbackOnGameThread)
	{
		ExecuteOnGameThread(
			UE_SOURCE_LOCATION,
			[OnCompleted = MoveTemp(OnCompleted), DefragResult = MoveTemp(DefragResult)]() mutable
			{
				OnCompleted(MoveTemp(DefragResult));
			});
	}
	else
	{
		OnCompleted(MoveTemp(DefragResult));
	}
}

void FOnDemandContentInstaller::CompleteResizeRequest(FRequest& Request)
{
	check(bShuttingDown || (RunningRequests.Num() == 1 && RunningRequests.Contains(&Request)));

	const double DurationInSeconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - Request.StartTimeCycles);

	UE_LOGF(LogIoStoreOnDemand, Log, "Resize request completed, Result='%ls', Duration=%d ms",
		*Request.GetErrorString(), Private::SecondsToMillicseconds(DurationInSeconds));

	FRequest::FResize& ResizeRequest = Request.AsResize();

	FOnDemandResizeResult ResizeResult;
	ResizeResult.DurationInSeconds	= DurationInSeconds;
	ResizeResult.OldDiskQuota		= ResizeRequest.OldDiskQuota;
	ResizeResult.NewDiskQuota		= ResizeRequest.NewDiskQuota;
	ResizeResult.Error				= Request.ConsumeError();

	const bool bCallbackOnGameThread		= EnumHasAnyFlags(ResizeRequest.Args.Options, EOnDemandResizeOptions::CallbackOnGameThread);
	FOnDemandResizeCompleted OnCompleted	= MoveTemp(ResizeRequest.OnCompleted);
	{
		TUniqueLock Lock(Mutex);
		RunningRequests.RemoveSingleSwap(&Request);
	}
	DestroyRequest(Request);

	TryExecuteNextRequest();

	if (!OnCompleted)
	{
		return;
	}

	if (bCallbackOnGameThread)
	{
		ExecuteOnGameThread(
			UE_SOURCE_LOCATION,
			[OnCompleted = MoveTemp(OnCompleted), ResizeResult = MoveTemp(ResizeResult)]() mutable
			{
				OnCompleted(MoveTemp(ResizeResult));
			});
	}
	else
	{
		OnCompleted(MoveTemp(ResizeResult));
	}
}

void FOnDemandContentInstaller::CompletePruneRequest(FRequest& Request)
{
	check(bShuttingDown || (RunningRequests.Num() == 1 && RunningRequests.Contains(&Request)));

	const double DurationInSeconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - Request.StartTimeCycles);

	UE_LOGF(LogIoStoreOnDemand, Log, "Prune request completed, Result='%ls', Duration=%d ms",
		*Request.GetErrorString(), Private::SecondsToMillicseconds(DurationInSeconds));

	FRequest::FPrune& PruneRequest = Request.AsPrune();

	FOnDemandPruneResult PruneResult;
	PruneResult.DurationInSeconds	= DurationInSeconds;
	PruneResult.PrunedSize			= PruneRequest.PrunedSize;
	PruneResult.RewrittenSize		= PruneRequest.RewrittenSize;
	PruneResult.Error				= Request.ConsumeError();

	const bool bCallbackOnGameThread		= EnumHasAnyFlags(PruneRequest.Args.Options, EOnDemandPruneOptions::CallbackOnGameThread);
	FOnDemandPruneCompleted OnCompleted		= MoveTemp(PruneRequest.OnCompleted);
	{
		TUniqueLock Lock(Mutex);
		RunningRequests.RemoveSingleSwap(&Request);
	}
	DestroyRequest(Request);

	TryExecuteNextRequest();

	if (!OnCompleted)
	{
		return;
	}

	if (bCallbackOnGameThread)
	{
		ExecuteOnGameThread(
			UE_SOURCE_LOCATION,
			[OnCompleted = MoveTemp(OnCompleted), PruneResult = MoveTemp(PruneResult)]() mutable
			{
				OnCompleted(MoveTemp(PruneResult));
			});
	}
	else
	{
		OnCompleted(MoveTemp(PruneResult));
	}
}

void FOnDemandContentInstaller::CompleteVerifyRequest(FRequest& Request)
{
	const double DurationInSeconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - Request.StartTimeCycles);

	UE_LOGF(LogIoStoreOnDemand, Log, "Verify request completed, Result='%ls', Duration=%d ms",
		*Request.GetErrorString(), Private::SecondsToMillicseconds(DurationInSeconds));

	FOnDemandVerifyCacheResult VerifyResult;
	VerifyResult.DurationInSeconds	= DurationInSeconds;
	VerifyResult.Error				= Request.ConsumeError();

	FOnDemandVerifyCacheCompleted OnCompleted = MoveTemp(Request.AsVerify().OnCompleted);
	{
		TUniqueLock Lock(Mutex);
		RunningRequests.RemoveSingleSwap(&Request);
	}
	DestroyRequest(Request);

	TryExecuteNextRequest();

	if (!OnCompleted)
	{
		return;
	}

	OnCompleted(MoveTemp(VerifyResult));
}

EOnDemandInstallPressure FOnDemandContentInstaller::GetInstallPressure() const
{
	return InstallPressure.load(std::memory_order_relaxed);
}

FOnDemandInstallPressureChanged& FOnDemandContentInstaller::GetOnInstallPressureChangedDelegate()
{
	return OnInstallPressureChangedDelegate;
}

void FOnDemandContentInstaller::UpdateInstallerPressure()
{
	EOnDemandInstallPressure NewPressure = EOnDemandInstallPressure::Normal;

#if COUNTERSTRACE_ENABLED
	TRACE_COUNTER_SET(OnDemandContentInstaller_PendingDownloadBytes, PendingDownloadBytes);
#endif

	FOnDemandContentInstallerStats::OnPendingDownloadBytesChanged(PendingDownloadBytes);

	// apply platform write limits, if any
	if (IPlatformWriteMonitorModule::IsAvailable() && IPlatformWriteMonitorModule::Get().GetProvider() != nullptr)
	{
		// calculate the new pressure. This is a measure of how long it will take to *write* the pending downloads to disk : it does not consider the download time
		if (PendingDownloadBytes > 0)
		{
			const uint64 AdvisedBytesPerSec = IPlatformWriteMonitorModule::Get().GetLatestWriteInfo().AdvisedBytesPerSec;
			const double SecondsToWrite = (AdvisedBytesPerSec == 0) ? std::numeric_limits<double>::max() : double(PendingDownloadBytes) / double(AdvisedBytesPerSec); // when the advised rate is 0, we have no write bandwidth available at present

			if (CVars::InstallerPressureCriticalThresholdSeconds >= 0 && SecondsToWrite >= double(CVars::InstallerPressureCriticalThresholdSeconds))
			{
				NewPressure = EOnDemandInstallPressure::Critical;
			}
			else if (CVars::InstallerPressureElevatedThresholdSeconds >= 0 && SecondsToWrite >= double(CVars::InstallerPressureElevatedThresholdSeconds))
			{
				NewPressure = EOnDemandInstallPressure::Elevated;
			}

#if !UE_BUILD_SHIPPING
			static uint64 PeakPendingMB = 0;
			static double PeakSecondsToWrite = 0.0;

			const uint64 PendingMB = PendingDownloadBytes / (1024*1024);
			if (PendingMB > PeakPendingMB || SecondsToWrite > PeakSecondsToWrite)
			{
				PeakPendingMB = FMath::Max(PendingMB, PeakPendingMB);
				PeakSecondsToWrite = FMath::Max(SecondsToWrite, PeakSecondsToWrite);
				UE_LOGF(LogIoStoreOnDemand, VeryVerbose, "Pending install high-water mark: %lluMB, %.1fs projected write duration", PeakPendingMB, PeakSecondsToWrite);
			}
#endif //UE_BUILD_SHIPPING
		}
	}

	// handle pressure changes
	const EOnDemandInstallPressure OldPressure = InstallPressure.exchange(NewPressure, std::memory_order_relaxed);
	if (OldPressure != NewPressure)
	{
#if COUNTERSTRACE_ENABLED
		TRACE_COUNTER_SET(OnDemandContentInstaller_InstallPressure, int32(NewPressure));
#endif
		FOnDemandContentInstallerStats::OnInstallPressureChanged(NewPressure);
		ExecuteOnGameThread(UE_SOURCE_LOCATION, [this, NewPressure]()
		{
			OnInstallPressureChangedDelegate.Broadcast(NewPressure);
		});
	}
}

bool FOnDemandContentInstaller::ShouldReject(FRequest& Request)
{
	if (CVars::bInstallerPressureEnableReject == false)
	{
		return false;
	}

	const EOnDemandInstallPressure Pressure = InstallPressure.load(std::memory_order_relaxed);

	int32 MinPriority = INT32_MIN;
	if (Pressure == EOnDemandInstallPressure::Critical)
	{
		MinPriority = CVars::InstallerPressureCriticalMinPriority;
	}
	else if (Pressure == EOnDemandInstallPressure::Elevated)
	{
		MinPriority = CVars::InstallerPressureElevatedMinPriority;
	}

	if (Request.Priority < MinPriority)
	{
		return true;
	}
	return false;
}

void FOnDemandContentInstaller::Shutdown()
{
	bShuttingDown					= true;
	const double WaitTimeoutSeconds	= FMath::Clamp(double(CVars::InstallerShutdownTimeoutSeconds), 1.0, 30.0);
	const uint64 StartTimeCycles	= FPlatformTime::Cycles64();

	// Cancel current requests
	{
		TUniqueLock Lock(Mutex);
		for (FRequest* Request : RunningRequests)
		{
			Request->TryCancel();
		}
	}

	// Need special handling to cancel install requests
	InstallerThread->SubmitWork(TEXT("OnDemandContentInstallerShutdown"),
		[this]
		{
			TUniqueLock Lock(Mutex);
			for (FRequest* Request : RunningRequests)
			{
				if (Request->IsInstall() == false || Request->AsInstall().IsDryRun())
				{
					continue;
				}

				FRequest::FInstall& Install = Request->AsInstall();

				if (Install.AsDownload().bHttpRequestsIssued)
				{
					int32 NumCancelled = 0;
					TryCancelHttpRequestsForInstallRequest(Install, NumCancelled);
					UE_LOGF(LogIoStoreOnDemand, Verbose, "Cancelled %d HTTP request(s) due to install request cancellation", NumCancelled);
				}
			}
		}
	);

	// Wait for the current request(s) to finish
	for (;;)
	{
		double WaitTimeSeconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartTimeCycles);
		if (WaitTimeSeconds > WaitTimeoutSeconds)
		{
			UE_LOGF(LogIoStoreOnDemand, Warning, "Content installer shutdown cancelled after %.2lf", WaitTimeSeconds);
			break;
		}

		InstallerThread->WaitUntilIdle(FTimespan::FromSeconds(1.0));
		{
			TUniqueLock Lock(Mutex);
			if (AllocatedRequestCount - RequestQueue.Num() == 0)
			{
				UE_LOGF(LogIoStoreOnDemand, Display, "Content installer shutdown flushed requests after %.2lf", WaitTimeSeconds);
				break;
			}
		}
	}

	{
		TUniqueLock Lock(Mutex);
		UE_CLOGF(AllocatedRequestCount - RequestQueue.Num() > 0, LogIoStoreOnDemand, Error, "Content installer has still inflight request(s) while shutting down");
		RunningRequests.Reset();
	}

	// Cancel all remaining request(s)
	for (;;)
	{
		FRequest* NextRequest = nullptr;
		{
			TUniqueLock Lock(Mutex);
			if (RequestQueue.IsEmpty() == false)
			{
				Algo::HeapPopBy(RequestQueue, UE::Dereference, RequestSortPredicate);
				NextRequest = RequestQueue.Pop(EAllowShrinking::No);
				RunningRequests.Add(NextRequest);
			}
		}

		if (NextRequest == nullptr)
		{
			break;
		}

		NextRequest->TryCancel();
		ExecuteRequest(*NextRequest);
	}

	if (FApp::IsUnattended())
	{
		FOnDemandContentInstallerStats::LogAnalytics();
	}
}

#if WITH_IOSTORE_ONDEMAND_TESTS

TEST_CASE("IoStore::OnDemand::ContentInstaller::WalkFollowsAReferenceOnlyStore", "[IoStoreOnDemand]")
{
	using namespace UE::IoStore::Private;
	using namespace UE::Serialization;

	const FPackageId RefOnlyRoot	= FPackageId::FromValue(2);
	const FPackageId RefOnlyChild	= FPackageId::FromValue(3);
	const FPackageId AssetA			= FPackageId::FromValue(4);
	const FPackageId AssetB			= FPackageId::FromValue(5);
	const FPackageId FilteredAsset	= FPackageId::FromValue(6);

	// RefOnlyRoot -> { AssetA, RefOnlyChild, FilteredAsset } and RefOnlyChild -> { AssetB, RefOnlyRoot }: two self-relative
	// {uint32 Num, uint32 Offset} views followed by their indices into the soft package IDs
	const uint32 SoftReferenceLists[] = { 3, 16, 2, 20, 0, 1, 2, 3, 4 };

	FIoContainerHeader Header;
	Header.SoftPackageReferences.bContainsSoftPackageReferences = true;
	Header.RefOnlyPackages.PackageIds = { RefOnlyRoot, RefOnlyChild };
	Header.RefOnlyPackages.SoftPackageReferences.PackageIds = { AssetA, RefOnlyChild, FilteredAsset, AssetB, RefOnlyRoot };
	Header.RefOnlyPackages.SoftPackageReferences.PackageIndices =
		TArray<uint8>(reinterpret_cast<const uint8*>(SoftReferenceLists), sizeof(SoftReferenceLists));

	FSharedOnDemandContainer Container = MakeShared<FOnDemandContainer>();
	Container->ContainerHeader = Header.AsView();
	const TSharedPtr<IOnDemandPackageStoreBackend> Store = MakeOnDemandReferenceOnlyPackageStore({ Container });

	// The walk's audit log names packages through the I/O dispatcher, which this test program does not create
	const ELogVerbosity::Type AuditVerbosity = LogIoStoreOnDemandGraphAudit.GetVerbosity();
	LogIoStoreOnDemandGraphAudit.SetVerbosity(ELogVerbosity::NoLogging);
	ON_SCOPE_EXIT { LogIoStoreOnDemandGraphAudit.SetVerbosity(AuditVerbosity); };

	// Every package the walk visits, and whether it was visited as reference-only. Nothing else answers for the assets,
	// so they are visited as missing.
	auto Walk = [&Store, RefOnlyRoot](bool bIncludeSoftReferences, TOptional<FFPackageDependencySoftRefFilter> SoftRefFilter)
	{
		TMap<FPackageId, bool> Visited;
		VisitPackageDependencies(
			Store,
			TSet<FPackageId>{ RefOnlyRoot },
			bIncludeSoftReferences,
			[&Visited](FPackageId PackageId, EPackageStoreEntryStatus, const FPackageStoreEntry& Entry, bool)
			{
				Visited.Add(PackageId, EnumHasAnyFlags(Entry.Flags, EPackageStoreEntryRuntimeFlags::ReferenceOnly));
				return true;
			},
			SoftRefFilter,
			/*InReadScope=*/nullptr,
			/*bPreferOnDemandPackageStore=*/true);
		return Visited;
	};

	SECTION("SoftReferencesAreFollowedThroughReferenceOnlyPackages")
	{
		auto Filter = [FilteredAsset](FPackageId SoftRef, FPackageId /*Referencer*/) { return SoftRef != FilteredAsset; };
		const TMap<FPackageId, bool> Visited = Walk(true, FFPackageDependencySoftRefFilter(Filter));
		CHECK(Visited.Num() == 4);
		CHECK(Visited.FindRef(RefOnlyRoot) == true);
		CHECK(Visited.FindRef(RefOnlyChild) == true);
		CHECK((Visited.Contains(AssetA) && Visited[AssetA] == false));
		CHECK((Visited.Contains(AssetB) && Visited[AssetB] == false));
	}

	SECTION("WithoutSoftReferencesOnlyTheRootIsVisited")
	{
		const TMap<FPackageId, bool> Visited = Walk(false, {});
		CHECK(Visited.Num() == 1);
		CHECK(Visited.FindRef(RefOnlyRoot) == true);
	}
}

namespace
{

/** Answers for a fixed set of packages and their imports. Every other package is missing. */
class FTestWalkPackageStore final
	: public IOnDemandPackageStoreBackend
{
public:
	struct FTestPackage
	{
		TArray<FPackageId> ImportedPackageIds;
#if WITH_EDITORONLY_DATA
		/** Set for an optional segment entry. Imports that are not base imports come from editor-only data. */
		TOptional<TArray<FPackageId>> BaseImportedPackageIds;
#endif // WITH_EDITORONLY_DATA
	};

	TMap<FPackageId, FTestPackage> Packages;

	virtual EPackageStoreEntryStatus GetPackageStoreEntryInternal(FPackageId PackageId, FPackageStoreEntry& Out, FOnDemandPackageEntryLocation* OutLocation) override
	{
		const FTestPackage* Package = Packages.Find(PackageId);
		if (Package == nullptr)
		{
			return EPackageStoreEntryStatus::Missing;
		}

		Out = FPackageStoreEntry();
		Out.ImportedPackageIds = Package->ImportedPackageIds;
		return EPackageStoreEntryStatus::Ok;
	}

	virtual TConstArrayView<uint32> GetSoftReferencesAt(FPackageId PackageId, const FOnDemandPackageEntryLocation& Location, TConstArrayView<FPackageId>& OutPackageIds) override
	{
		OutPackageIds = TConstArrayView<FPackageId>();
		return TConstArrayView<uint32>();
	}

#if WITH_EDITORONLY_DATA
	virtual bool GetBasePackageStoreEntry(FPackageId PackageId, FPackageStoreEntry& OutBaseEntry) const override
	{
		const FTestPackage* Package = Packages.Find(PackageId);
		if (Package == nullptr || !Package->BaseImportedPackageIds.IsSet())
		{
			return false;
		}

		OutBaseEntry = FPackageStoreEntry();
		OutBaseEntry.ImportedPackageIds = Package->BaseImportedPackageIds.GetValue();
		return true;
	}
#endif // WITH_EDITORONLY_DATA

	virtual TOptional<bool> IsPackageInContainer(const FOnDemandContainer& Container, FPackageId PackageId) const override
	{
		return {};
	}

	virtual void NeedsUpdate() override
	{
	}

#if !UE_BUILD_SHIPPING
	virtual FString GetContainerNameForPackage(FPackageId PackageId) const override
	{
		return FString();
	}
#endif // !UE_BUILD_SHIPPING

	virtual void OnMounted(TSharedRef<const FPackageStoreBackendContext> Context) override
	{
	}

	virtual void BeginRead() override
	{
	}

	virtual void EndRead() override
	{
	}

	virtual EPackageStoreEntryStatus GetPackageStoreEntry(FPackageId PackageId, FName PackageName, FPackageStoreEntry& OutPackageStoreEntry) override
	{
		return GetPackageStoreEntryInternal(PackageId, OutPackageStoreEntry, nullptr);
	}

	virtual bool GetPackageRedirectInfo(FPackageId PackageId, FName& OutSourcePackageName, FPackageId& OutRedirectedToPackageId) override
	{
		return false;
	}
};

} // namespace

TEST_CASE("IoStore::OnDemand::ContentInstaller::WalkVisitsEachPackageOnce", "[IoStoreOnDemand]")
{
	using namespace UE::IoStore::Private;
	using FTestPackage = FTestWalkPackageStore::FTestPackage;

	const FPackageId Root		= FPackageId::FromValue(10);
	const FPackageId ImportA	= FPackageId::FromValue(11);
	const FPackageId ImportB	= FPackageId::FromValue(12);
	const FPackageId Shared		= FPackageId::FromValue(13);
	const FPackageId Missing	= FPackageId::FromValue(14);

	TSharedPtr<FTestWalkPackageStore> Store = MakeShared<FTestWalkPackageStore>();

	// The walk's audit log names packages through the I/O dispatcher, which this test program does not create
	const ELogVerbosity::Type AuditVerbosity = LogIoStoreOnDemandGraphAudit.GetVerbosity();
	LogIoStoreOnDemandGraphAudit.SetVerbosity(ELogVerbosity::NoLogging);
	ON_SCOPE_EXIT { LogIoStoreOnDemandGraphAudit.SetVerbosity(AuditVerbosity); };

	/** Every visit in walk order, with the status the visitor was given. */
	auto Walk = [&Store, Root]()
	{
		TArray<TPair<FPackageId, EPackageStoreEntryStatus>> Visits;
		VisitPackageDependencies(
			Store,
			TSet<FPackageId>{ Root },
			/*bIncludeSoftReferences=*/false,
			[&Visits](FPackageId PackageId, EPackageStoreEntryStatus EntryStatus, const FPackageStoreEntry&, bool)
			{
				Visits.Emplace(PackageId, EntryStatus);
				return true;
			},
			/*SoftRefFilter=*/{},
			/*InReadScope=*/nullptr,
			/*bPreferOnDemandPackageStore=*/true);
		return Visits;
	};

	auto CountVisits = [](const TArray<TPair<FPackageId, EPackageStoreEntryStatus>>& Visits, FPackageId PackageId)
	{
		return Algo::CountIf(Visits, [PackageId](const TPair<FPackageId, EPackageStoreEntryStatus>& Visit)
			{
				return Visit.Key == PackageId;
			});
	};

	auto FindStatus = [](const TArray<TPair<FPackageId, EPackageStoreEntryStatus>>& Visits, FPackageId PackageId)
	{
		const TPair<FPackageId, EPackageStoreEntryStatus>* Visit = Visits.FindByPredicate(
			[PackageId](const TPair<FPackageId, EPackageStoreEntryStatus>& Candidate)
			{
				return Candidate.Key == PackageId;
			});
		return Visit != nullptr ? Visit->Value : EPackageStoreEntryStatus::None;
	};

	SECTION("APackageImportedTwiceIsVisitedOnceInFirstQueuedOrder")
	{
		Store->Packages.Add(Root, FTestPackage{ .ImportedPackageIds = { ImportA, ImportB, Shared } });
		Store->Packages.Add(ImportA, FTestPackage{ .ImportedPackageIds = { Shared } });
		Store->Packages.Add(ImportB, FTestPackage{ .ImportedPackageIds = { Shared, ImportA } });
		Store->Packages.Add(Shared, FTestPackage{});

		const TArray<TPair<FPackageId, EPackageStoreEntryStatus>> Visits = Walk();
		REQUIRE(Visits.Num() == 4);
		CHECK(Visits[0].Key == Root);
		CHECK(Visits[1].Key == ImportA);
		CHECK(Visits[2].Key == ImportB);
		CHECK(Visits[3].Key == Shared);
	}

	SECTION("AMissingRuntimeImportIsVisitedOnceAsMissing")
	{
		Store->Packages.Add(Root, FTestPackage{ .ImportedPackageIds = { ImportA, Missing } });
		Store->Packages.Add(ImportA, FTestPackage{ .ImportedPackageIds = { Missing } });

		const TArray<TPair<FPackageId, EPackageStoreEntryStatus>> Visits = Walk();
		CHECK(Visits.Num() == 3);
		CHECK(CountVisits(Visits, Missing) == 1);
		CHECK(FindStatus(Visits, Missing) == EPackageStoreEntryStatus::Missing);
	}

#if WITH_EDITORONLY_DATA
	SECTION("AMissingEditorOnlyImportIsSkipped")
	{
		Store->Packages.Add(Root, FTestPackage{ .ImportedPackageIds = { ImportA, Missing }, .BaseImportedPackageIds = TArray<FPackageId>{} });
		Store->Packages.Add(ImportA, FTestPackage{ .ImportedPackageIds = { Missing }, .BaseImportedPackageIds = TArray<FPackageId>{} });

		const TArray<TPair<FPackageId, EPackageStoreEntryStatus>> Visits = Walk();
		CHECK(Visits.Num() == 2);
		CHECK(CountVisits(Visits, Missing) == 0);
	}

	SECTION("AMissingImportQueuedByEditorOnlyDataAndThenARuntimeImportFails")
	{
		// ImportB queues Missing as a runtime import before the editor-only entry ImportA queued is popped
		Store->Packages.Add(Root, FTestPackage{ .ImportedPackageIds = { ImportA, ImportB } });
		Store->Packages.Add(ImportA, FTestPackage{ .ImportedPackageIds = { Missing }, .BaseImportedPackageIds = TArray<FPackageId>{} });
		Store->Packages.Add(ImportB, FTestPackage{ .ImportedPackageIds = { Missing } });

		const TArray<TPair<FPackageId, EPackageStoreEntryStatus>> Visits = Walk();
		CHECK(CountVisits(Visits, Missing) == 1);
		CHECK(FindStatus(Visits, Missing) == EPackageStoreEntryStatus::Missing);
	}

	SECTION("AMissingImportSkippedForEditorOnlyDataFailsWhenARuntimeImportQueuesItLater")
	{
		// Missing is popped as an editor-only import before ImportB queues it as a runtime import
		Store->Packages.Add(Root, FTestPackage{ .ImportedPackageIds = { Missing, ImportA }, .BaseImportedPackageIds = TArray<FPackageId>{ ImportA } });
		Store->Packages.Add(ImportA, FTestPackage{ .ImportedPackageIds = { ImportB } });
		Store->Packages.Add(ImportB, FTestPackage{ .ImportedPackageIds = { Missing } });

		const TArray<TPair<FPackageId, EPackageStoreEntryStatus>> Visits = Walk();
		CHECK(CountVisits(Visits, Missing) == 1);
		CHECK(FindStatus(Visits, Missing) == EPackageStoreEntryStatus::Missing);
	}

	SECTION("APresentPackageImportedByEditorOnlyDataAndARuntimeImportIsVisitedOnce")
	{
		Store->Packages.Add(Root, FTestPackage{ .ImportedPackageIds = { Shared, ImportA }, .BaseImportedPackageIds = TArray<FPackageId>{ ImportA } });
		Store->Packages.Add(ImportA, FTestPackage{ .ImportedPackageIds = { Shared } });
		Store->Packages.Add(Shared, FTestPackage{});

		const TArray<TPair<FPackageId, EPackageStoreEntryStatus>> Visits = Walk();
		CHECK(Visits.Num() == 3);
		CHECK(CountVisits(Visits, Shared) == 1);
		CHECK(FindStatus(Visits, Shared) == EPackageStoreEntryStatus::Ok);
	}
#endif // WITH_EDITORONLY_DATA
}

#endif // WITH_IOSTORE_ONDEMAND_TESTS

} // namespace UE::IoStore
