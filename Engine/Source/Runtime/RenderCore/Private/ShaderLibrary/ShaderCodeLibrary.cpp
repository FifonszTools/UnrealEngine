// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
ShaderCodeLibrary.cpp: Bound shader state cache implementation.
=============================================================================*/

#include "ShaderCodeLibrary.h"

#include "Algo/Replace.h"
#include "Algo/ParallelSort.h"
#include "Async/EventCount.h"
#include "Async/ParallelFor.h"
#include "Containers/HashTable.h"
#include "Containers/Set.h"
#include "Containers/StringView.h"
#include "Containers/Ticker.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "FileCache/FileCache.h"
#include "HAL/FileManager.h"
#include "HAL/LowLevelMemTracker.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformSplash.h"
#include "HAL/PlatformTime.h"
#include "Hash/xxhash.h"
#include "Interfaces/IPluginManager.h"
#include "Math/UnitConversion.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Misc/ScopeRWLock.h"
#include "Misc/SecureHash.h"
#include "Misc/StringBuilder.h"
#include "PipelineFileCache.h"
#include "ProfilingDebugging/AssetMetadataTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "ProfilingDebugging/LoadTimeTracker.h"
#include "RenderingThread.h"
#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
#include "RenderUtils.h"
#endif
#include "Shader.h"
#include "ShaderCodeArchive.h"
#include "ShaderCompilerCore.h"
#include "ShaderPipelineCache.h"
#include "ShaderLibrary/IShaderLibraryCookHost.h"
#include "ShaderLibrary/ShaderCodeLibraryInternal.h"
#include "ShaderLibrary/ShaderCodeArchiveInternal.h"
#include "ShaderLibrary/ShaderCodeLibraryUtilities.h"
#include "ShaderLibrary/ShaderLibraryInstance.h"
#include "ShaderLibrary/ZenShaderCodeArchive.h"
#include "String/ParseTokens.h"
#include "IO/IoChunkId.h"
#include "IO/IoDispatcher.h"
#include "IO/IoDispatcherInternal.h"
#include "PipelineStateCache.h"

#include <atomic>

#if WITH_EDITOR
#include "UObject/Class.h"
#include "UObject/Object.h"
#include "Serialization/CompactBinarySerialization.h"
#include "Serialization/CompactBinaryWriter.h"
#include "RHIStrings.h"
#endif

// allow introspection (e.g. dumping the contents) for easier debugging
#define UE_SHADERLIB_WITH_INTROSPECTION			!UE_BUILD_SHIPPING

// Enabled by default for all configurations, runtime check should prevent chuck discovery in non dev builds
#define UE_SHADERLIB_SUPPORT_CHUNK_DISCOVERY	(1)

DEFINE_LOG_CATEGORY(LogShaderLibrary);

static bool GShaderLibraryReleaseUnreferencedShaders = true;
static FAutoConsoleVariableRef CVarShaderLibraryReleaseUnreferencedShaders(
	TEXT("r.ShaderLibrary.ReleaseUnreferencedShaders"),
	GShaderLibraryReleaseUnreferencedShaders,
	TEXT("Release cached shaders whose shader maps released them while other users, such as pipeline states, still referenced them, once those users are gone."),
	ECVF_Default);

static bool GShaderWorkGateEnabled = true;
static FAutoConsoleVariableRef CVarShaderWorkGate(
	TEXT("r.ShaderLibrary.ShaderWorkGate"),
	GShaderWorkGateEnabled,
	TEXT("When off, shader library closes move shader map resources without waiting for admitted shader work (async jobs that read the library binding)."),
	ECVF_Default);

static bool GShaderLibrarySearchAllLibrariesForShaderMap = true;
static FAutoConsoleVariableRef CVarShaderLibrarySearchAllLibrariesForShaderMap(
	TEXT("r.ShaderLibrary.SearchAllLibrariesForShaderMap"),
	GShaderLibrarySearchAllLibrariesForShaderMap,
	TEXT("Search later named shader libraries for a shadermap when the copies in the first library holding it are all on demand and may not be installed."),
	ECVF_Default);

using namespace UE::ShaderLibrary::Private;

namespace UE::ShaderLibrary::Private
{
	using ESaveToDiskTarget = ShaderCodeArchive::ESaveToDiskTarget;
	using ESaveToDiskSortOrder = ShaderCodeArchive::ESaveToDiskSortOrder;

	// Suffixed pak chunks (e.g. pakchunk100iad) get a chunk id of <base id> + <suffix bucket> * kChunkIdSuffixOffsetRange with the bucket in [1, kChunkIdSuffixBuckets], so base ids must stay below the range
	constexpr int32 kChunkIdSuffixOffsetRange = 100000;
	constexpr uint64 kChunkIdSuffixBuckets = 21467;
	static_assert(kChunkIdSuffixBuckets * kChunkIdSuffixOffsetRange + (kChunkIdSuffixOffsetRange - 1) <= MAX_int32, "Mangled chunk id must fit int32 for base chunk ids below kChunkIdSuffixOffsetRange");

	static FDelegateHandle OnPakFileMountedDelegateHandle;
	static FDelegateHandle OnPakFileUnmountingDelegateHandle;
	static FDelegateHandle OnPluginMountedDelegateHandle;
	static FDelegateHandle OnPluginUnmountedDelegateHandle;

	/** Callers holding FNamedShaderLibrary references across I/O after reading FShaderLibrariesCollection::Impl; shutdown waits for them before deleting the collection. */
	static std::atomic<int32> GShaderLibraryOperationsInFlight{ 0 };

	static TSet<FString> PluginsToIgnoreOnMount;

#if WITH_EDITOR
	static std::atomic<bool> bForceInlineShaderCode = false;
#endif // WITH_EDITOR

	using FShaderLibraryInstancePriorityPair = TPair<int32, TUniquePtr<FShaderLibraryInstance>>;

	// [RCL] TODO 2020-11-20: Separate runtime and editor-only code (tracked as UE-103486)
	/** Descriptor used to pass the pak file information to the library as we cannot store IPakFile ref */
	struct FMountedPakFileInfo
	{
		/** Pak filename (external OS filename) */
		FString PakFilename;
		/** In-game path for the pak content */
		FString MountPoint;
		/** Chunk ID */
		int32 ChunkId;

		/** PakFilename of placeholder entries (AddKnownChunkIDs, loose chunk discovery). They describe an expected chunk, not a mounted pak. */
		static constexpr const TCHAR* PlaceholderPakFilename = TEXT("Fake");

		// this constructor is used for chunks that we have not yet possibly seen
		FMountedPakFileInfo(int32 InChunkId)
			: PakFilename(PlaceholderPakFilename),
			ChunkId(InChunkId)
		{
		}

#if UE_SHADERLIB_SUPPORT_CHUNK_DISCOVERY
		FMountedPakFileInfo(const FString& InMountPoint, int32 InChunkId)
			: PakFilename(PlaceholderPakFilename),
			MountPoint(InMountPoint),
			ChunkId(InChunkId)
		{
		}
#endif // UE_SHADERLIB_SUPPORT_CHUNK_DISCOVERY

		FMountedPakFileInfo(const IPakFile& PakFile)
			: PakFilename(PakFile.PakGetPakFilename()),
			MountPoint(PakFile.PakGetMountPoint()),
			ChunkId(PakFile.PakGetPakchunkIndex())
		{
		}

		/** True for entries that do not stand for a mounted pak, so they never keep a chunk library alive on unmount */
		bool IsPlaceholder() const
		{
			return PakFilename == PlaceholderPakFilename;
		}

		FString ToString() const
		{
			return FString::Printf(TEXT("ChunkID:%d Root:%s File:%s"), ChunkId, *MountPoint, *PakFilename);
		}

		/** True for the stand-in made for a known chunk id (AddKnownChunkIDs, chunk discovery) rather than a mounted pak */
		bool IsChunkPlaceholder() const
		{
			return PakFilename == TEXT("Fake");
		}

		friend uint32 GetTypeHash(const FMountedPakFileInfo& InData)
		{
			return HashCombine(HashCombine(GetTypeHash(InData.PakFilename), GetTypeHash(InData.MountPoint)), ::GetTypeHash(InData.ChunkId));
		}

		friend bool operator==(const FMountedPakFileInfo& A, const FMountedPakFileInfo& B)
		{
			return A.PakFilename == B.PakFilename && A.MountPoint == B.MountPoint && A.ChunkId == B.ChunkId;
		}

		/** Holds a set of all known paks that can be added very early. Each library on Open will traverse that list. */
		static TSet<FMountedPakFileInfo> KnownPakFiles;

		/** Guards access to the list of known pak files*/
		static FCriticalSection KnownPakFilesAccessLock;
	};

	// At runtime, a descriptor of a named library
	struct FNamedShaderLibrary
	{
		/** A name that is passed to Open/CloseLibrary, like "Global", "ShooterGame", "MyPlugin" */
		FString	LogicalName;

		/** Shader platform */
		EShaderPlatform ShaderPlatform;

		/** Base directory for chunk 0 */
		FString BaseDirectory;

		/** Guards access to components*/
		FRWLock ComponentsMutex;

		/** Even putting aside chunking, each named library can be potentially comprised of multiple files */
		TArray<FShaderLibraryInstancePriorityPair> Components;

		/** Chunk library name -> the pak whose mount opened that component. Several paks can report the same chunk id,
		  * and only the opening one closes it. Guarded by ComponentsMutex.
		  */
		TMap<FString, FString> ComponentOpeningPakFiles;

		FNamedShaderLibrary(const FString& InLogicalName, const EShaderPlatform InShaderPlatform, const FString& InBaseDirectory)
			: LogicalName(InLogicalName)
			, ShaderPlatform(InShaderPlatform)
			, BaseDirectory(InBaseDirectory)
		{
		}

		int32 GetNumComponents() const
		{
			return Components.Num();
		}

		/** 
		 * Returns which chunk Ids are present in this library. Monolithic libraries will return empty set
		 */
		TSet<int32> GetPresentChunks()
		{
			FRWScopeLock ReadLock(ComponentsMutex, SLT_ReadOnly);
			TSet<int32> PresentChunks;

			for (const FShaderLibraryInstancePriorityPair& Component : Components)
			{
				int32 ChunkId = Component.Value->GetChunkId();
				if (LIKELY(ChunkId != INDEX_NONE))
				{
					PresentChunks.Add(ChunkId);
				}
			}

			return MoveTemp(PresentChunks);
		}

		/** Helper struct to carry the chunk library name, ID, and priority assigned to the library instance internals. */
		struct FShaderLibraryChunkInfo
		{
			FString ChunkLibraryName;
			int32 ChunkId = INDEX_NONE;
			int32 Priority = 0;
		};

		/** Keyed on the library name since suffix-mangled chunk ids can collide. */
		bool HasComponent(const FString& ChunkLibraryName)
		{
			FRWScopeLock ReadLock(ComponentsMutex, SLT_ReadOnly);
			for (const FShaderLibraryInstancePriorityPair& Component : Components)
			{
				const FShaderLibraryInstance* LibraryInstance = Component.Value.Get();
				if (LibraryInstance && LibraryInstance->Library->GetName() == ChunkLibraryName)
				{
					return true;
				}
			}
			return false;
		}

		// Transforms the chunk Id of the pak file for a named shader library component,
		// e.g. pakchunk100 and pakchunk100iad must not point to the same ID 100, so the latter one will be transformed to a higher number.
		FShaderLibraryChunkInfo GetLibraryChunkInfo(const FMountedPakFileInfo& MountInfo) const
		{
			FShaderLibraryChunkInfo ChunkInfo;
			ChunkInfo.ChunkLibraryName = GetShaderLibraryNameForChunk(LogicalName, MountInfo.ChunkId);
			ChunkInfo.ChunkId = MountInfo.ChunkId;

			// A suffixed pakchunk name (e.g. "iad") means the IoStore shader library processor staged the container's library with that same suffix.
			// Libraries loaded from files (pak or loose) are named by chunk id alone, so the suffix never applies there
			// (e.g. a size-based pak partition pakchunk2_s1 still holds the plain Chunk2 library).
			// ChunkId is seeded with the pak chunk index so named pakchunks parse too.
			FString ChunkIdSuffix;
			if (IsRunningWithIoStore()
				&& FShaderLibraryNameInfo::ParsePakChunkId(FPaths::GetBaseFilename(MountInfo.PakFilename), ChunkInfo.ChunkId, ChunkIdSuffix)
				&& !ChunkIdSuffix.IsEmpty())
			{
				ChunkInfo.ChunkLibraryName.Append(ChunkIdSuffix);

				// Mangle the chunk ID so suffixed and base chunks don't collide (e.g. pakchunk100 and pakchunk100iad). Never serialized.
				// A base id at or above the range would overflow; leave it unmangled (reported once per mount in FShaderLibraryPakFileMountedCallback) and let OpenShaderCode flag the collision.
				if (ChunkInfo.ChunkId < kChunkIdSuffixOffsetRange)
				{
					// Bucket is 1-based so a suffixed chunk never keeps the base chunk's id
					const uint64 ChunkIdSuffixHash = FXxHash64::HashBuffer(*ChunkIdSuffix, ChunkIdSuffix.Len() * sizeof(TCHAR)).Hash;
					ChunkInfo.ChunkId += (static_cast<int32>(ChunkIdSuffixHash % kChunkIdSuffixBuckets) + 1) * kChunkIdSuffixOffsetRange;
				}

				// Lower priority of such secondary chunks
				ChunkInfo.Priority = -1;
			}

			return MoveTemp(ChunkInfo);
		}

		void OnPakFileMounted(const FMountedPakFileInfo& MountInfo, const FString& Directory)
		{
			// A pak without a chunk id maps to the bare library name, i.e. the monolithic component that OpenLibrary already opened if it exists
			if (MountInfo.ChunkId == INDEX_NONE)
			{
				return;
			}

			FShaderLibraryChunkInfo ChunkInfo = GetLibraryChunkInfo(MountInfo);
			if (!HasComponent(ChunkInfo.ChunkLibraryName))
			{
				// Parts of shader library might be in the UFS (e.g. .metallibs), hence we need to look for them in the appropriate directory.
				// Without base paks a placeholder opens loose base content; record it so a runtime pak reporting the same chunk id cannot close it.
				if (OpenShaderCode(Directory, ChunkInfo.ChunkLibraryName, ChunkInfo.ChunkId, ChunkInfo.Priority) && (!MountInfo.IsChunkPlaceholder() || !IsRunningWithPakFile()))
				{
					FRWScopeLock WriteLock(ComponentsMutex, SLT_Write);
					ComponentOpeningPakFiles.Add(ChunkInfo.ChunkLibraryName, MountInfo.PakFilename);
				}
			}
		}

		/** True if a mounted pak other than MountInfo maps to the same chunk library, e.g. another size-based partition of the same pakchunk. Placeholder entries do not count. */
		bool IsChunkLibraryMappedByAnotherPak(const FMountedPakFileInfo& MountInfo, const FString& ChunkLibraryName) const
		{
			TSet<FMountedPakFileInfo> KnownPakFilesCopy;
			{
				FScopeLock KnownPakFilesLocker(&FMountedPakFileInfo::KnownPakFilesAccessLock);
				KnownPakFilesCopy = FMountedPakFileInfo::KnownPakFiles;
			}
			for (const FMountedPakFileInfo& KnownPakFile : KnownPakFilesCopy)
			{
				if (!KnownPakFile.IsPlaceholder() && KnownPakFile.ChunkId != INDEX_NONE && !(KnownPakFile == MountInfo) && GetLibraryChunkInfo(KnownPakFile).ChunkLibraryName == ChunkLibraryName)
				{
					return true;
				}
			}
			return false;
		}

		/** Archive a loose-file component is opened from; mirrors FShaderLibraryInstance::Create. */
		FString GetLooseCodeArchiveFilename(const FString& ShaderCodeDir, const FString& Library) const
		{
			const FString ShaderFormatAndPlatform = LegacyShaderPlatformToShaderFormat(ShaderPlatform).ToString() + TEXT("-") + FDataDrivenShaderPlatformInfo::GetName(ShaderPlatform).ToString();
			return GetCodeArchiveFilename(ShaderCodeDir, Library, FName(ShaderFormatAndPlatform), ShaderCodeArchive::ESaveToDiskTarget::Staging);
		}

		void OnPakFileUnmounting(const FMountedPakFileInfo& MountInfo, const FString& Directory, const IPakFile* PakFile = nullptr)
		{
			// Same as above; closing by the bare name here would release the monolithic component (e.g. Global)
			if (MountInfo.ChunkId == INDEX_NONE)
			{
				return;
			}

			FShaderLibraryChunkInfo ChunkInfo = GetLibraryChunkInfo(MountInfo);
			if (!HasComponent(ChunkInfo.ChunkLibraryName))
			{
				return;
			}

			// Size-based partitions of one pakchunk (pakchunk2, pakchunk2_s1, ...) share a single chunk library. The unmounting pak is already
			// out of KnownPakFiles, so keep the component while any other mounted pak still maps to it and close it with the last one.
			if (IsChunkLibraryMappedByAnotherPak(MountInfo, ChunkInfo.ChunkLibraryName))
			{
				UE_LOGF(LogShaderLibrary, Verbose, "Keeping shader library '%ls' open on unmount of '%ls': another mounted pak maps to it", *ChunkInfo.ChunkLibraryName, *MountInfo.PakFilename);
				return;
			}

			/** A pak that reports the chunk id of a component it didn't open (e.g. a plugin pak whose trailer records chunk 0 beside the game's
			  * pakchunk0) must not close it: its shaders are still in use. A component without a recorded opener keeps the old behavior.
			  */
			{
				FRWScopeLock WriteLock(ComponentsMutex, SLT_Write);
				if (const FString* OpeningPakFile = ComponentOpeningPakFiles.Find(ChunkInfo.ChunkLibraryName))
				{
					// A placeholder-opened component was still read from this pak if the directory scan found the archive inside it.
					const bool bOpenedFromThisPak = *OpeningPakFile == MountInfo.PakFilename
						|| (*OpeningPakFile == FMountedPakFileInfo::PlaceholderPakFilename && PakFile && PakFile->PakContains(GetLooseCodeArchiveFilename(Directory, ChunkInfo.ChunkLibraryName)));
					if (!bOpenedFromThisPak)
					{
						UE_LOGF(LogShaderLibrary, Display, "Keeping shader library component '%ls' open on unmount of '%ls': it was opened by '%ls'", *ChunkInfo.ChunkLibraryName, *MountInfo.PakFilename, **OpeningPakFile);
						return;
					}
					ComponentOpeningPakFiles.Remove(ChunkInfo.ChunkLibraryName);
				}
			}

			CloseShaderCode(Directory, ChunkInfo.ChunkLibraryName, ChunkInfo.ChunkId);
		}

		/** Routes any remaining components through the deferred deleter, since the last reference can be dropped on any thread. */
		~FNamedShaderLibrary();

		bool OpenShaderCode(const FString& ShaderCodeDir, FString const& Library, int32 ChunkId, int32 Priority = 0);
		void CloseShaderCode(const FString& ShaderCodeDir, FString const& Library, int32 ChunkId);
		void ForEachShaderLibraryWithShaderMap(const FShaderHash& Hash, TFunctionRef<void(FShaderLibraryInstance* InLibraryInstance, int32 InShaderMapIndex)> InPerShaderMapCallback);

		/** A component's copy of a shadermap; the use guard keeps the component alive once ComponentsMutex is released. */
		struct FShaderMapCopy
		{
			FShaderLibraryInstance::FUseGuard Instance;
			int32 ShaderMapIndex = INDEX_NONE;
		};
		using FShaderMapCopies = TArray<FShaderMapCopy, TInlineAllocator<4>>;

		/** 
		* Appends the components' copies of a shadermap in priority order. Returns true, with OutCopies holding only that copy, if a component already owns a resource for it.
		* With bForMove the caller is moving a resource off SkipLibraryInstance, which can't attach to a copy that already owns one, so such a copy is just another candidate.
		*/
		bool GatherShaderMapCopies(const FShaderHash& Hash, const FShaderLibraryInstance* SkipLibraryInstance, bool bForMove, FShaderMapCopies& OutCopies);
		FShaderLibraryInstance::FUseGuard FindShaderLibraryForShader(const FShaderHash& Hash, int32& OutShaderIndex);
		uint32 GetShaderCount();
#if UE_SHADERLIB_WITH_INTROSPECTION
		void DumpLibraryContents(const FString& Prefix);
#endif
	};

	/** Shared so readers holding a reference across the unlocked window survive a concurrent CloseLibrary; ThreadSafe because refs are taken and dropped on worker threads. */
	using FNamedShaderLibraryPtr = TSharedPtr<FNamedShaderLibrary, ESPMode::ThreadSafe>;

	/** Destroys idle instances waiting in the deferred deleter, leaks ones still in use. With bLeakFurtherReleases, anything enqueued afterwards is leaked instead of queued. Game thread only. */
	void FlushShaderLibraryInstanceReleases(bool bLeakFurtherReleases = false);
} // UE::ShaderLibrary::Private

TSet<UE::ShaderLibrary::Private::FMountedPakFileInfo> UE::ShaderLibrary::Private::FMountedPakFileInfo::KnownPakFiles;
FCriticalSection UE::ShaderLibrary::Private::FMountedPakFileInfo::KnownPakFilesAccessLock;

FSharedShaderMapResourceExplicitRelease OnSharedShaderMapResourceExplicitRelease;

namespace UE::ShaderLibrary
{
	RENDERCORE_API TUniqueFunction<void(TFunctionRef<void()>)> GUnloadShaderLibraryWithRenderStateRecreate;

	namespace Private
	{
		// Bit 31 Moving, bit 30 RefuseOptional (set from BeginShaderWorkMove to EndShaderWorkMove), low bits the admitted scopes plus unfinished legacy preload tasks (refused attempts add, then undo).
		// Every RMW is seq_cst: a release publishes the scope's binding reads to ReleaseOrMoveShaderMapResources, an admit acquires its writes.
		static std::atomic<uint32> GShaderWorkGate = 0;
		constexpr uint32 ShaderWorkGateMoving = 1u << 31;
		constexpr uint32 ShaderWorkGateRefuseOptional = 1u << 30;
		constexpr uint32 ShaderWorkGateFlagMask = ShaderWorkGateMoving | ShaderWorkGateRefuseOptional;
		constexpr uint32 ShaderWorkGateCountMask = ShaderWorkGateRefuseOptional - 1;

		// Take the event token before reading GShaderWorkGate; otherwise the last Notify can fall between the read and PrepareWait and the wait never wakes.
		static UE::FEventCount GShaderWorkDrainedEvent;
		static UE::FEventCount GShaderWorkMoveEndedEvent;
		static thread_local uint32 GShaderWorkAdmissionDepth = 0;

		static void ReleaseShaderWorkAdmission()
		{
			const uint32 Previous = GShaderWorkGate.fetch_sub(1, std::memory_order_seq_cst);
			checkSlow(Previous & ShaderWorkGateCountMask);
			// The last scope or preload task to leave while RefuseOptional is set (count 1 -> 0) wakes the game thread parked in
			// WaitShaderWorkDrained. Moving is ignored: that function has returned once Moving is set, so such a wake finds no waiter.
			if ((Previous & (ShaderWorkGateRefuseOptional | ShaderWorkGateCountMask)) == (ShaderWorkGateRefuseOptional | 1))
			{
				GShaderWorkDrainedEvent.Notify();
			}
		}

		// Don't test the scope depth or r.ShaderLibrary.ShaderWorkGate: PreloadPackageShaderMap starts preloads without a scope, and a
		// task started while the CVar is 0 must still be counted if it is turned on before WaitShaderWorkDrained.
		void AddShaderWorkPreloadTask()
		{
			GShaderWorkGate.fetch_add(1, std::memory_order_seq_cst);
		}

		void ReleaseShaderWorkPreloadTask()
		{
			ReleaseShaderWorkAdmission();
		}

		void BeginShaderWorkMove()
		{
			check(IsInGameThread());
			const uint32 Previous = GShaderWorkGate.fetch_or(ShaderWorkGateRefuseOptional, std::memory_order_seq_cst);
			check(!(Previous & ShaderWorkGateFlagMask));
		}

		void WaitShaderWorkDrained()
		{
			check(IsInGameThread());
			check(GShaderWorkAdmissionDepth == 0);
			// A wait this long usually means an admitted job or a preload task waits on the game thread, which deadlocks: FEventCount::WaitUntil doesn't pump.
			FMonotonicTimePoint WarnTime = FMonotonicTimePoint::Now() + FMonotonicTimeSpan::FromSeconds(5.0);
			for (;;)
			{
				const UE::FEventCountToken Token = GShaderWorkDrainedEvent.PrepareWait();
				uint32 Current = GShaderWorkGate.load(std::memory_order_seq_cst);
				check((Current & ShaderWorkGateFlagMask) == ShaderWorkGateRefuseOptional);
				if (!(Current & ShaderWorkGateCountMask))
				{
					// Success means Moving is set with the count at 0: no scope is admitted and new ones are refused, so ReleaseOrMoveShaderMapResources may move.
					// Failure means a scope was admitted (or briefly refused) since the load; continue, don't park, as the count may be 0 again.
					if (GShaderWorkGate.compare_exchange_strong(Current, Current | ShaderWorkGateMoving, std::memory_order_seq_cst))
					{
						return;
					}
					continue;
				}
				if (!WarnTime.IsInfinity() && FMonotonicTimePoint::Now() >= WarnTime)
				{
					UE_LOGF(LogShaderLibrary, Warning, "Shader library close has waited 5 s for %u admitted shader job(s) and preload task(s) to finish.", Current & ShaderWorkGateCountMask);
					WarnTime = FMonotonicTimePoint::Infinity();
				}
#if CSV_PROFILER_STATS
				const FMonotonicTimePoint ParkTime = FMonotonicTimePoint::Now();
#endif
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(WaitShaderWorkDrained);
					GShaderWorkDrainedEvent.WaitUntil(Token, WarnTime);
				}
#if CSV_PROFILER_STATS
				CSV_CUSTOM_STAT(Shaders, ShaderLibraryCloseDrainWaitTime, static_cast<float>((FMonotonicTimePoint::Now() - ParkTime).ToMilliseconds()), ECsvCustomStatOp::Accumulate);
#endif
			}
		}

		void EndShaderWorkMove()
		{
			check(IsInGameThread());
			const uint32 Previous = GShaderWorkGate.fetch_and(~ShaderWorkGateFlagMask, std::memory_order_seq_cst);
			check((Previous & ShaderWorkGateFlagMask) == ShaderWorkGateFlagMask);
			GShaderWorkMoveEndedEvent.Notify();
		}

		// Don't gate ReleaseOrMoveShaderMapResources while this thread holds a scope: WaitShaderWorkDrained would wait for itself.
		// Only ~FShaderLibraryInstance via FDeferredShaderLibraryInstanceDeleter can still get here with a scope held, e.g. Drain(false) at shutdown.
		bool ShouldGateShaderWorkClose()
		{
			return GShaderWorkGateEnabled && GShaderWorkAdmissionDepth == 0;
		}

		bool IsShaderWorkMoving()
		{
			return (GShaderWorkGate.load(std::memory_order_relaxed) & ShaderWorkGateMoving) != 0;
		}
	}

	FShaderWorkAdmissionScope::FShaderWorkAdmissionScope(EShaderWorkAdmission Mode)
	{
		using namespace Private;
		if (GShaderWorkAdmissionDepth != 0)
		{
			++GShaderWorkAdmissionDepth;
			bAdmitted = true;
			return;
		}

		const uint32 RefusedMask = Mode == EShaderWorkAdmission::Optional ? ShaderWorkGateRefuseOptional : ShaderWorkGateMoving;
		for (;;)
		{
			const uint32 Previous = GShaderWorkGate.fetch_add(1, std::memory_order_seq_cst);
			if (!(Previous & RefusedMask))
			{
				GShaderWorkAdmissionDepth = 1;
				bAdmitted = true;
				return;
			}
			ReleaseShaderWorkAdmission();
			if (Mode == EShaderWorkAdmission::Optional)
			{
				return;
			}
			// Only the game thread clears Moving, so it must never park here. Keep game-thread waits in ReleaseOrMoveShaderMapResources
			// before EndShaderWorkMove from running game-thread tasks, which could reach this point.
			checkf(!IsInGameThread(), TEXT("Required shader work on the game thread while it moves shader map resources would deadlock"));
			// Don't call PrepareWait before fetch_add: it writes a shared word, which an admitted scope must not pay for.
			const UE::FEventCountToken Token = GShaderWorkMoveEndedEvent.PrepareWait();
			if (GShaderWorkGate.load(std::memory_order_seq_cst) & ShaderWorkGateMoving)
			{
				GShaderWorkMoveEndedEvent.Wait(Token);
			}
		}
	}

	FShaderWorkAdmissionScope::~FShaderWorkAdmissionScope()
	{
		using namespace Private;
		if (bAdmitted && --GShaderWorkAdmissionDepth == 0)
		{
			ReleaseShaderWorkAdmission();
		}
	}
}

static void AppendFNameAsUTF8(FAnsiStringBuilderBase& Out, const FName& InName)
{
	if (!InName.TryAppendAnsiString(Out))
	{
		TStringBuilder<128> WideName;
		InName.AppendString(WideName);
		Out << TCHAR_TO_UTF8(WideName.ToString());
	}
}

static void AppendSanitizedFNameAsUTF8(FAnsiStringBuilderBase& Out, const FName& InName, ANSICHAR Delim)
{
	const int32 Offset = Out.Len();
	AppendFNameAsUTF8(Out, InName);
	Algo::Replace(MakeArrayView(Out).Slice(Offset, Out.Len() - Offset), Delim, ' ');
}

static void AppendSanitizedFName(FStringBuilderBase& Out, const FName& InName, TCHAR Delim)
{
	const int32 Offset = Out.Len();
	InName.AppendString(Out);
	Algo::Replace(MakeArrayView(Out).Slice(Offset, Out.Len() - Offset), Delim, TEXT(' '));
}

FString FCompactFullName::ToString() const
{
	TStringBuilder<256> RetString;
	AppendString(RetString);
	return FString(FStringView(RetString));
}

FString FCompactFullName::ToStringPathOnly() const
{
	const int32 ObjectClassAndPathCount = ObjectClassAndPath.Num();
	if (!ObjectClassAndPathCount)
	{
		return FString();
	}

	TStringBuilder<256> RetString;
	// skip the first element which is class name, and the last, which is the object name itself
	for (int32 NameIdx = 1; NameIdx < ObjectClassAndPathCount - 1; NameIdx++)
	{
		RetString << ObjectClassAndPath[NameIdx];
		if (NameIdx < ObjectClassAndPathCount - 2)
		{
			RetString << TEXT('/');
		}
	}
	return FString(FStringView(RetString));
}

void FCompactFullName::AppendString(FStringBuilderBase& Out) const
{
	const int32 ObjectClassAndPathCount = ObjectClassAndPath.Num();
	if (!ObjectClassAndPathCount)
	{
		Out << TEXT("empty");
	}
	else
	{
		for (int32 NameIdx = 0; NameIdx < ObjectClassAndPathCount; NameIdx++)
		{
			Out << ObjectClassAndPath[NameIdx];
			if (NameIdx == 0)
			{
				Out << TEXT(' ');
			}
			else if (NameIdx < ObjectClassAndPathCount - 1)
			{
				if (NameIdx == ObjectClassAndPathCount - 2)
				{
					Out << TEXT('.');
				}
				else
				{
					Out << TEXT('/');
				}
			}
		}
	}
}

void FCompactFullName::AppendString(FAnsiStringBuilderBase& Out) const
{
	const int32 ObjectClassAndPathCount = ObjectClassAndPath.Num();
	if (!ObjectClassAndPathCount)
	{
		Out << "empty";
	}
	else
	{
		for (int32 NameIdx = 0; NameIdx < ObjectClassAndPathCount; NameIdx++)
		{
			AppendFNameAsUTF8(Out, ObjectClassAndPath[NameIdx]);
			if (NameIdx == 0)
			{
				Out << ' ';
			}
			else if (NameIdx < ObjectClassAndPathCount - 1)
			{
				if (NameIdx == ObjectClassAndPathCount - 2)
				{
					Out << '.';
				}
				else
				{
					Out << '/';
				}
			}
		}
	}
}

void FCompactFullName::ParseFromString(const FStringView& InSrc)
{
	TArray<FStringView, TInlineAllocator<64>> Fields;
	// do not split by '/' as this splits the original FName into per-path components
	UE::String::ParseTokensMultiple(InSrc.TrimStartAndEnd(), {TEXT(' '), TEXT('.'), /*TEXT('/'),*/ TEXT('\t')},
		[&Fields](FStringView Field) { if (!Field.IsEmpty()) { Fields.Add(Field); } });
	if (Fields.Num() == 1 && Fields[0] == TEXTVIEW("empty"))
	{
		ObjectClassAndPath.Empty();
	}
	// fix up old format that removed the leading '/'
	else if (Fields.Num() == 3 && Fields[1][0] != TEXT('/'))
	{
		ObjectClassAndPath.Empty(3);
		ObjectClassAndPath.Emplace(Fields[0]);
		FString Fixup("/");
		Fixup += Fields[1];
		ObjectClassAndPath.Emplace(Fixup);
		ObjectClassAndPath.Emplace(Fields[2]);
	}
	else
	{
		ObjectClassAndPath.Empty(Fields.Num());
		for (const FStringView& Item : Fields)
		{
			ObjectClassAndPath.Emplace(Item);
		}
	}
}

#if WITH_EDITOR
void FCompactFullName::SetCompactFullNameFromObject(UObject* InDepObject)
{
	ObjectClassAndPath.Empty();

	UObject* DepObject = InDepObject;
	if (DepObject)
	{
		ObjectClassAndPath.Add(DepObject->GetClass()->GetFName());
		while (DepObject)
		{
			ObjectClassAndPath.Insert(DepObject->GetFName(), 1);
			DepObject = DepObject->GetOuter();
		}
	}
	else
	{
		ObjectClassAndPath.Add(FName("null"));
	}
}

FString FCompactFullName::GetPackageNameOnly() const
{
	return ObjectClassAndPath.Num() >= 2 ? ObjectClassAndPath[1].ToString() : ToStringPathOnly();
}
#endif

uint32 GetTypeHash(const FCompactFullName& A)
{
	uint32 Hash = 0;
	for (const FName& Name : A.ObjectClassAndPath)
	{
		Hash = HashCombine(Hash, GetTypeHash(Name));
	}
	return Hash;
}

void FixupUnsanitizedNames(const FString& Src, TArray<FString>& OutFields) 
{
	FString NewSrc(Src);

	int32 ParenOpen = -1;
	int32 ParenClose = -1;

	if (NewSrc.FindChar(TCHAR('('), ParenOpen) && NewSrc.FindChar(TCHAR(')'), ParenClose) && ParenOpen < ParenClose && ParenOpen >= 0 && ParenClose >= 0)
	{
		for (int32 Index = ParenOpen + 1; Index < ParenClose; Index++)
		{
			if (NewSrc[Index] == TCHAR(','))
			{
				NewSrc[Index] = ' ';
			}
		}
		OutFields.Empty();
		NewSrc.TrimStartAndEnd().ParseIntoArray(OutFields, TEXT(","), false);
		// allow formats both with and without pipeline hash
		check(OutFields.Num() == 11 || OutFields.Num() == 12);
	}
}

void FStableShaderKeyAndValue::ComputeKeyHash()
{
	KeyHash = GetTypeHash(ClassNameAndObjectPath);

	KeyHash = HashCombine(KeyHash, GetTypeHash(ShaderType));
	KeyHash = HashCombine(KeyHash, GetTypeHash(ShaderClass));
	KeyHash = HashCombine(KeyHash, GetTypeHash(MaterialDomain));
	KeyHash = HashCombine(KeyHash, GetTypeHash(FeatureLevel));

	KeyHash = HashCombine(KeyHash, GetTypeHash(QualityLevel));
	KeyHash = HashCombine(KeyHash, GetTypeHash(TargetFrequency));
	KeyHash = HashCombine(KeyHash, GetTypeHash(TargetPlatform));

	KeyHash = HashCombine(KeyHash, GetTypeHash(VFType));
	KeyHash = HashCombine(KeyHash, GetTypeHash(PermutationId));
	KeyHash = HashCombine(KeyHash, GetTypeHash(PipelineHash));
}

void FStableShaderKeyAndValue::ParseFromString(const FStringView& Src)
{
	TArray<FStringView, TInlineAllocator<12>> Fields;
	UE::String::ParseTokens(Src.TrimStartAndEnd(), TEXT(','), [&Fields](FStringView Field) { Fields.Add(Field); });

	/* disabled, should not be happening since 1H 2018
	if (Fields.Num() > 12)
	{
		// hack fix for unsanitized names, should not occur anymore.
		FixupUnsanitizedNames(Src, Fields);
	}
	*/

	// for a while, accept old .scl.csv without pipelinehash
	check(Fields.Num() == 11 || Fields.Num() == 12);

	int32 Index = 0;
	ClassNameAndObjectPath.ParseFromString(Fields[Index++]);

	ShaderType = FName(Fields[Index++]);
	ShaderClass = FName(Fields[Index++]);
	MaterialDomain = FName(Fields[Index++]);
	FeatureLevel = FName(Fields[Index++]);

	QualityLevel = FName(Fields[Index++]);
	TargetFrequency = FName(Fields[Index++]);
	TargetPlatform = FName(Fields[Index++]);

	VFType = FName(Fields[Index++]);
	PermutationId = FName(Fields[Index++]);

	OutputHash.FromString(Fields[Index++]);

	check(Index == 11);

	if (Fields.Num() == 12)
	{
		PipelineHash.FromString(Fields[Index++]);
	}
	else
	{
		PipelineHash = FShaderHash();
	}

	ComputeKeyHash();
}

FString FStableShaderKeyAndValue::ToString() const
{
	FString Result;
	ToString(Result);
	return Result;
}

void FStableShaderKeyAndValue::ToString(FString& OutResult) const
{
	TStringBuilder<384> Out;
	const TCHAR Delim = TEXT(',');

	const int32 ClassNameAndObjectPathOffset = Out.Len();
	ClassNameAndObjectPath.AppendString(Out);
	Algo::Replace(MakeArrayView(Out).Slice(ClassNameAndObjectPathOffset, Out.Len() - ClassNameAndObjectPathOffset), Delim, TEXT(' '));
	Out << Delim;

	AppendSanitizedFName(Out, ShaderType, Delim);
	Out << Delim;
	AppendSanitizedFName(Out, ShaderClass, Delim);
	Out << Delim;

	Out << MaterialDomain << Delim;
	Out << FeatureLevel << Delim;
	Out << QualityLevel << Delim;
	Out << TargetFrequency << Delim;
	Out << TargetPlatform << Delim;
	Out << VFType << Delim;
	Out << PermutationId << Delim;

	Out << OutputHash << Delim;
	Out << PipelineHash;

	OutResult = FStringView(Out);
}

void FStableShaderKeyAndValue::AppendString(FAnsiStringBuilderBase& Out) const
{
	const ANSICHAR Delim = ',';

	const int32 ClassNameAndObjectPathOffset = Out.Len();
	ClassNameAndObjectPath.AppendString(Out);
	Algo::Replace(MakeArrayView(Out).Slice(ClassNameAndObjectPathOffset, Out.Len() - ClassNameAndObjectPathOffset), Delim, ' ');
	Out << Delim;

	AppendSanitizedFNameAsUTF8(Out, ShaderType, Delim);
	Out << Delim;
	AppendSanitizedFNameAsUTF8(Out, ShaderClass, Delim);
	Out << Delim;

	AppendFNameAsUTF8(Out, MaterialDomain);
	Out << Delim;
	AppendFNameAsUTF8(Out, FeatureLevel);
	Out << Delim;
	AppendFNameAsUTF8(Out, QualityLevel);
	Out << Delim;
	AppendFNameAsUTF8(Out, TargetFrequency);
	Out << Delim;
	AppendFNameAsUTF8(Out, TargetPlatform);
	Out << Delim;
	AppendFNameAsUTF8(Out, VFType);
	Out << Delim;
	AppendFNameAsUTF8(Out, PermutationId);
	Out << Delim;

	Out << OutputHash;
	Out << Delim;
	Out << PipelineHash;
}

FString FStableShaderKeyAndValue::HeaderLine()
{
	FString Result;

	const FString Delim(",");

	Result += TEXT("ClassNameAndObjectPath");
	Result += Delim;

	Result += TEXT("ShaderType");
	Result += Delim;
	Result += TEXT("ShaderClass");
	Result += Delim;
	Result += TEXT("MaterialDomain");
	Result += Delim;
	Result += TEXT("FeatureLevel");
	Result += Delim;

	Result += TEXT("QualityLevel");
	Result += Delim;
	Result += TEXT("TargetFrequency");
	Result += Delim;
	Result += TEXT("TargetPlatform");
	Result += Delim;

	Result += TEXT("VFType");
	Result += Delim;
	Result += TEXT("Permutation");
	Result += Delim;

	Result += TEXT("OutputHash");
	Result += Delim;

	Result += TEXT("PipelineHash");

	return Result;
}

void FStableShaderKeyAndValue::SetPipelineHash(const FShaderPipeline* Pipeline)
{
	if (LIKELY(Pipeline))
	{
		// cache this?
		FShaderCodeLibraryPipeline LibraryPipeline;
		LibraryPipeline.Initialize(Pipeline);
		LibraryPipeline.GetPipelineHash(PipelineHash); 
	}
	else
	{
		PipelineHash = FShaderHash();
	}
}

#if WITH_EDITOR
void WriteToCompactBinary(FCbWriter& Writer, const FStableShaderKeyAndValue& Key,
	const TMap<FShaderHash, int32>& HashToIndex)
{
	Writer.BeginArray();
	{
		TStringBuilder<128> ClassNameAndObjectPathStr;
		Key.ClassNameAndObjectPath.AppendString(ClassNameAndObjectPathStr);
		Writer << ClassNameAndObjectPathStr;
	}
	Writer << Key.ShaderType;
	Writer << Key.ShaderClass;
	Writer << Key.MaterialDomain;
	Writer << Key.FeatureLevel;
	Writer << Key.QualityLevel;
	Writer << Key.TargetFrequency;
	Writer << Key.TargetPlatform;
	Writer << Key.VFType;
	Writer << Key.PermutationId;
	Writer << HashToIndex[Key.OutputHash];
	Writer << HashToIndex[Key.PipelineHash];
	Writer.EndArray();
}

bool LoadFromCompactBinary(FCbFieldView Field, FStableShaderKeyAndValue& Key,
	const TArray<FShaderHash>& IndexToHash)
{
	int32 NumFields = Field.AsArrayView().Num();
	if (NumFields != 12)
	{
		Key = FStableShaderKeyAndValue();
		return false;
	}
	FCbFieldViewIterator It = Field.CreateViewIterator();
	bool bOk = true;

	{
		TStringBuilder<128> ClassNameAndObjectPathStr;
		bOk = LoadFromCompactBinary(*It++, ClassNameAndObjectPathStr) && bOk;
		Key.ClassNameAndObjectPath.ParseFromString(ClassNameAndObjectPathStr.ToView());
	}

	auto LoadIndexedHashFromCompactBinary = [&IndexToHash](FCbFieldView HashField, FShaderHash& OutHash)
	{
		int32 Index;
		if (!LoadFromCompactBinary(HashField, Index))
		{
			OutHash = FShaderHash();
			return false;
		}
		if (!IndexToHash.IsValidIndex(Index))
		{
			OutHash = FShaderHash();
			return false;
		}
		OutHash = IndexToHash.GetData()[Index];
		return true;
	};

	bOk = LoadFromCompactBinary(*It++, Key.ShaderType) && bOk;
	bOk = LoadFromCompactBinary(*It++, Key.ShaderClass) && bOk;
	bOk = LoadFromCompactBinary(*It++, Key.MaterialDomain) && bOk;
	bOk = LoadFromCompactBinary(*It++, Key.FeatureLevel) && bOk;
	bOk = LoadFromCompactBinary(*It++, Key.QualityLevel) && bOk;
	bOk = LoadFromCompactBinary(*It++, Key.TargetFrequency) && bOk;
	bOk = LoadFromCompactBinary(*It++, Key.TargetPlatform) && bOk;
	bOk = LoadFromCompactBinary(*It++, Key.VFType) && bOk;
	bOk = LoadFromCompactBinary(*It++, Key.PermutationId) && bOk;
	bOk = LoadIndexedHashFromCompactBinary(*It++, Key.OutputHash) && bOk;
	bOk = LoadIndexedHashFromCompactBinary(*It++, Key.PipelineHash) && bOk;

	Key.ComputeKeyHash();
	return bOk;
}
#endif


void FShaderCodeLibraryPipeline::Initialize(const FShaderPipeline* Pipeline)
{
	check(Pipeline != nullptr);
	for (uint32 Frequency = 0u; Frequency < SF_NumGraphicsFrequencies; ++Frequency)
	{
		if (Pipeline->Shaders[Frequency].IsValid())
		{
			Shaders[Frequency] = Pipeline->Shaders[Frequency]->GetOutputHash();
		}
	}
}

void FShaderCodeLibraryPipeline::GetPipelineHash(FShaderHash& Output)
{
	uint64 Combined = 0;
	for (int32 Frequency = 0; Frequency < SF_NumGraphicsFrequencies; Frequency++)
	{
		Combined += Shaders[Frequency].Hash;
	}
	Output.Hash = Combined;
}



class FShaderLibrariesCollection
{
	/** At runtime, this is set to the valid shader platform in use. At cook time, this value is SP_NumPlatforms. */
	EShaderPlatform ShaderPlatform;

	/** At runtime, shader code collection for current shader platform */
	TMap<FString, UE::ShaderLibrary::Private::FNamedShaderLibraryPtr> NamedLibrariesStack;

	/** Mutex that guards the access to the above stack. */
	FRWLock NamedLibrariesMutex;

	FDelegateHandle OnEndFrameHandle;
	uint64 NumDeletedPipelineStatesAtLastSweep = 0;
	int32 NumRemainingSweepFrames = 0;

#if UE_SHADERLIB_WITH_INTROSPECTION
	IConsoleObject* DumpLibraryContentsCmd;
#endif

	TMap<FShaderHash, TArray<TRefCountPtr<FShaderMapResource_SharedCode>, TInlineAllocator<1>>> ActivePreloads;
	FCriticalSection ActivePreloadsCS;

	/** This function only exists because I'm not able yet to untangle editor and non-editor usage (or rather cooking and not cooking). */
	inline bool IsLibraryInitializedForRuntime() const
	{
#if WITH_EDITOR
		return ShaderPlatform != SP_NumPlatforms;
#else
		// to make it a faster check, for games assume this function is no-op
		checkf(ShaderPlatform != SP_NumPlatforms, TEXT("Shader library has not been properly initialized for a cooked game"));
		return true;
#endif
	}

private:
	// Prints a comma-separated list of all IoChunkIds that the specified shadermap will be resolved to.
	FString PrintResolvedShaderMapIoChunks(const FShaderHash& ShaderMapHash)
	{
		TSet<FIoChunkId> ShaderMapIoChunks;

		ForEachShaderLibraryWithShaderMap(ShaderMapHash, [&ShaderMapIoChunks](FShaderLibraryInstance* LibraryInstance, int32 ShaderMapIndex) {
			LibraryInstance->ResolvePackageShaderMap(ShaderMapIndex, [&ShaderMapIoChunks](const FIoChunkId& IoChunk) {
				ShaderMapIoChunks.Add(IoChunk);
			});
		});

		// Log all IoChunks to verbose log
		TStringBuilder<1024> IoChunksString;
		if (ShaderMapIoChunks.IsEmpty())
		{
			IoChunksString.Append(TEXT("None"));
		}
		else
		{
			for (const FIoChunkId& IoChunk : ShaderMapIoChunks)
			{
				if (IoChunksString.Len() > 0)
				{
					IoChunksString.Append(TEXT(", "));
				}
				IoChunksString.Append(LexToString(IoChunk));
			}
		}

		return FString(IoChunksString);
	}

public:
	/** Atomic holder for Impl: FPin loads it and DestroyImpl() exchanges it from different threads. The pointer operators keep the game-thread call sites as they were. */
	struct FImplPtr
	{
		FShaderLibrariesCollection* operator->() const { return Ptr.load(); }
		operator FShaderLibrariesCollection*() const { return Ptr.load(); }
		FImplPtr& operator=(FShaderLibrariesCollection* InPtr) { Ptr.store(InPtr); return *this; }
		FShaderLibrariesCollection* Exchange(FShaderLibrariesCollection* InPtr) { return Ptr.exchange(InPtr); }

		std::atomic<FShaderLibrariesCollection*> Ptr{ nullptr };
	};
	static FImplPtr Impl;

	/** Counts its holder as in flight and carries the live collection, or null once Shutdown() has detached it. The count is incremented before Impl is loaded, the mirror of Shutdown(), which nulls Impl before it reads the count. */
	class FPin
	{
	public:
		UE_NONCOPYABLE(FPin);

		FPin()
		{
			UE::ShaderLibrary::Private::GShaderLibraryOperationsInFlight.fetch_add(1);
			Collection = Impl;
		}

		~FPin()
		{
			UE::ShaderLibrary::Private::GShaderLibraryOperationsInFlight.fetch_sub(1);
		}

		FShaderLibrariesCollection* operator->() const { return Collection; }
		explicit operator bool() const { return Collection != nullptr; }

	private:
		FShaderLibrariesCollection* Collection;
	};

	static FPin Pin()
	{
		return FPin();
	}

	/** Detaches Impl so no new caller can pin it, waits for pinned callers, then deletes it. A caller still pinned after the wait keeps the collection: it is leaked rather than deleted underneath that caller. */
	static void DestroyImpl()
	{
		// Sequentially consistent, so the null store is ordered before the reads of the in-flight count below.
		FShaderLibrariesCollection* Collection = Impl.Exchange(nullptr);
		if (!Collection)
		{
			return;
		}

		// Bounded so a stalled mount cannot hang exit.
		constexpr double MaxWaitSeconds = 10.0;
		const double WaitStart = FPlatformTime::Seconds();
		int32 NumInFlight = UE::ShaderLibrary::Private::GShaderLibraryOperationsInFlight.load();
		while (NumInFlight > 0 && FPlatformTime::Seconds() - WaitStart < MaxWaitSeconds)
		{
			FPlatformProcess::Sleep(0.1f);
			NumInFlight = UE::ShaderLibrary::Private::GShaderLibraryOperationsInFlight.load();
		}

		if (NumInFlight > 0)
		{
			// Drain the deferred deleter now, while the RHI and IoDispatcher are still alive, and leak anything the pinned caller releases afterwards. The leaked collection keeps its remaining libraries, so nothing is destroyed at static teardown.
			UE_LOGF(LogShaderLibrary, Warning, "Shutting down with %d shader library operations still in flight after %.0fs; leaking the shader library collection", NumInFlight, MaxWaitSeconds);
			UE::ShaderLibrary::Private::FlushShaderLibraryInstanceReleases(/*bLeakFurtherReleases*/ true);
			return;
		}

		delete Collection;
	}

	explicit FShaderLibrariesCollection(EShaderPlatform InShaderPlatform)
		: ShaderPlatform(InShaderPlatform)
#if UE_SHADERLIB_WITH_INTROSPECTION
		, DumpLibraryContentsCmd(nullptr)
#endif
	{
#if UE_SHADERLIB_WITH_INTROSPECTION
		DumpLibraryContentsCmd = IConsoleManager::Get().RegisterConsoleCommand(
			TEXT("r.ShaderLibrary.Dump"),
			TEXT("Dumps shader library map."),
			FConsoleCommandDelegate::CreateStatic(DumpLibraryContentsStatic),
			ECVF_Default
			);
#endif

		FCoreDelegates::ResolvePackageShaderMaps.BindRaw(this, &FShaderLibrariesCollection::ResolvePackageShaderMapsDelegate);
		FCoreDelegates::PreloadPackageShaderMaps.BindRaw(this, &FShaderLibrariesCollection::PreloadPackageShaderMapsDelegate);
		FCoreDelegates::ReleasePreloadedPackageShaderMaps.BindRaw(this, &FShaderLibrariesCollection::ReleasePreloadedPackageShaderMapsDelegate);
		FCoreDelegates::RaisePackageShaderMapsPreloadPriority.BindRaw(this, &FShaderLibrariesCollection::RaisePackageShaderMapsPreloadPriorityDelegate);
		OnEndFrameHandle = FCoreDelegates::OnEndFrame.AddRaw(this, &FShaderLibrariesCollection::ReleaseUnreferencedShaders);
	}

	~FShaderLibrariesCollection()
	{
		FCoreDelegates::OnEndFrame.Remove(OnEndFrameHandle);
		FCoreDelegates::ResolvePackageShaderMaps.Unbind();
		FCoreDelegates::PreloadPackageShaderMaps.Unbind();
		FCoreDelegates::ReleasePreloadedPackageShaderMaps.Unbind();
		FCoreDelegates::RaisePackageShaderMapsPreloadPriority.Unbind();

#if UE_SHADERLIB_WITH_INTROSPECTION
		if (DumpLibraryContentsCmd)
		{
			IConsoleManager::Get().UnregisterConsoleObject(DumpLibraryContentsCmd);
		}
#endif

		TArray<FString> LibraryNames;
		{
			FRWScopeLock ReadLock(NamedLibrariesMutex, SLT_ReadOnly);
			TSet<FString> UniqueNames;
			UniqueNames.Reserve(NamedLibrariesStack.Num());
			for (TTuple<FString, UE::ShaderLibrary::Private::FNamedShaderLibraryPtr>& NamedLibraryPair : NamedLibrariesStack)
			{
#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
				// Secondary entries live under suffixed keys ("<Name>__FLSwitch_<Format>"), but they're always closed
				// through their primary name. Some secondary entries won't have a primary key associated if only the secondary
				// library was opened, so we strip their suffix and add to the names to be cleaned up.
				const int32 SuffixIdx = NamedLibraryPair.Key.Find(TEXT("__FLSwitch_"), ESearchCase::CaseSensitive);
				UniqueNames.Add(SuffixIdx != INDEX_NONE ? NamedLibraryPair.Key.Left(SuffixIdx) : NamedLibraryPair.Key);
#else
				UniqueNames.Add(NamedLibraryPair.Key);
#endif
			}
			LibraryNames = UniqueNames.Array();
		}

		for (const FString& LibraryName : LibraryNames)
		{
			CloseLibrary(LibraryName);
		}

		// We are shutting down, so the core ticker will not tick again; drain the deferred deleter now while the RHI and IoDispatcher are still alive.
		UE::ShaderLibrary::Private::FlushShaderLibraryInstanceReleases();
	}

	void ReleaseUnreferencedShaders()
	{
		using namespace UE::ShaderLibrary::Private;

		if (!GShaderLibraryReleaseUnreferencedShaders)
		{
			return;
		}

		// Deleted pipeline states are the expected remaining users of a candidate, so check every bucket once after some are deleted, one bucket per frame.
		// A candidate whose last other user is something else, such as an RHI state cache, waits for the next deletion.
		const uint64 NumDeletedPipelineStates = PipelineStateCache::GetNumDeletedPipelineStates();
		if (NumDeletedPipelineStates != NumDeletedPipelineStatesAtLastSweep)
		{
			NumDeletedPipelineStatesAtLastSweep = NumDeletedPipelineStates;
			NumRemainingSweepFrames = FShaderLibraryInstance::GetNumShaderBuckets();
		}
		if (NumRemainingSweepFrames == 0 || !FShaderLibraryInstance::HasAnyShaderReleaseCandidates())
		{
			return;
		}
		--NumRemainingSweepFrames;

		TRACE_CPUPROFILER_EVENT_SCOPE(FShaderLibrariesCollection::ReleaseUnreferencedShaders);

		int32 NumReleased = 0;
		FRWScopeLock ReadLock(NamedLibrariesMutex, SLT_ReadOnly);
		for (const TTuple<FString, FNamedShaderLibraryPtr>& NamedLibraryPair : NamedLibrariesStack)
		{
			FNamedShaderLibrary* Library = NamedLibraryPair.Value.Get();
			FRWScopeLock ComponentsReadLock(Library->ComponentsMutex, SLT_ReadOnly);
			for (const FShaderLibraryInstancePriorityPair& LibraryInstance : Library->Components)
			{
				NumReleased += LibraryInstance.Value->ReleaseUnreferencedShaders();
			}
		}
		UE_CLOGF(NumReleased > 0, LogShaderLibrary, Verbose, "Released %d cached shader(s) that no other user references.", NumReleased);
	}

	void GatherShaderMapResourceReferences(const FShaderMapResource_SharedCode* InResource, TArray<FString>& OutLibrariesWithRefToResource)
	{
		using namespace UE::ShaderLibrary::Private;

		FRWScopeLock ReadLock(NamedLibrariesMutex, SLT_ReadOnly);

		for (const TTuple<FString, UE::ShaderLibrary::Private::FNamedShaderLibraryPtr>& NamedLibraryPair : NamedLibrariesStack)
		{
			const FNamedShaderLibrary* Library = NamedLibraryPair.Value.Get();
			for (const FShaderLibraryInstancePriorityPair& LibraryInstance : Library->Components)
			{
				for (int32 LibraryResourceIndex = 0; LibraryResourceIndex < LibraryInstance.Value->GetNumResources(); ++LibraryResourceIndex)
				{
					if (LibraryInstance.Value->GetResource(LibraryResourceIndex).GetReference() == InResource)
					{
						OutLibrariesWithRefToResource.Add(NamedLibraryPair.Value->LogicalName);
					}
				}
			}
		}
	}

	bool OpenLibrary(FString const& Name, FString const& Directory, const bool bMonolithicOnly = false)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(OpenShaderLibrary);

		using namespace UE::ShaderLibrary::Private;

		bool bResult = false;

		TSet<int32> NewComponentIDs;
		if (IsLibraryInitializedForRuntime())
		{
			LLM_SCOPE(ELLMTag::Shaders);
			bool bAddNewNamedLibrary = false;
			FNamedShaderLibraryPtr Library;
			{
				// scope of this lock should be as limited as possible - particularly, OpenShaderCode will start async work which is not a good idea to do while holding a lock
				FRWScopeLock ReadLock(NamedLibrariesMutex, SLT_ReadOnly);

				// create a named library if one didn't exist
				FNamedShaderLibraryPtr* LibraryPtr = NamedLibrariesStack.Find(Name);
				if (LIKELY(LibraryPtr))
				{
					Library = *LibraryPtr;
				}
				else
				{
					bAddNewNamedLibrary = true;
					Library = MakeShared<FNamedShaderLibrary>(Name, ShaderPlatform, Directory);
				}
			}
			check(Library);
			// note, that since we're out of NamedLibrariesMutex locks now, other threads may arrive at the same point and acquire the same Library pointer
			// (or create yet another new named library). In the latter case, the duplicate library will be released later, since we will re-check (under a lock)
			// the presence of the same name in NamedLibrariesStack.  In the former case (two threads sharing the same Library pointer), we rely on FNamedShaderLibrary::OpenShaderCode
			// implementation being thread-safe (which it is). Holding a shared reference also keeps the library alive if CloseLibrary runs concurrently.

			// more info for better logging
			bool bOpenedAsMonolithic = false;

			// if we're able to open the library by name, it's not chunked
			if (Library->OpenShaderCode(Directory, Name, INDEX_NONE))
			{
				bResult = true;
				bOpenedAsMonolithic = true;
			}
			else if (!bMonolithicOnly) // attempt to open a chunked library
			{
				TSet<int32> PrevComponentSet = Library->GetPresentChunks();

				// Copy the known pak files under the lock, then release it before iterating.
				// OnPakFileMounted calls OpenShaderCode which performs disk I/O, so holding
				// KnownPakFilesAccessLock for the entire iteration blocks pak mount callbacks
				// (FShaderLibraryPakFileMountedCallback) that need the same lock.
				TSet<FMountedPakFileInfo> KnownPakFilesCopy;
				{
					FScopeLock KnownPakFilesLocker(&FMountedPakFileInfo::KnownPakFilesAccessLock);
					KnownPakFilesCopy = FMountedPakFileInfo::KnownPakFiles;
				}
				for (TSet<FMountedPakFileInfo>::TConstIterator Iter(KnownPakFilesCopy); Iter; ++Iter)
				{
					Library->OnPakFileMounted(*Iter, Directory);
				}

				NewComponentIDs = Library->GetPresentChunks().Difference(PrevComponentSet);
				bResult = !NewComponentIDs.IsEmpty();

#if UE_SHADERLIB_SUPPORT_CHUNK_DISCOVERY
				// Without base paks, runtime paks may have opened some chunks; the loose scan must still find the rest.
				if (!bResult || !IsRunningWithPakFile())
				{
					// Some deployment flows (e.g. Launch on) avoid pak files despite project packaging settings. 
					// In case we run under such circumstances, we need to discover the components ourselves
					if (!IsSelectedDirectZenShaderLibraryInput() && !IsRunningWithPakFile() && ShouldLookForLooseCookedChunks())
					{
						UE_LOGF(LogShaderLibrary, Display, "Running without a pakfile/IoStore and did not find a monolithic library '%ls' - attempting disk search for its chunks", *Name);

						TArray<FString> UshaderbytecodeFiles;
						FString SearchMask = Directory / FString::Printf(TEXT("ShaderArchive-*%s*.ushaderbytecode"), *Name);
						ShaderFindFiles(UshaderbytecodeFiles, *SearchMask, true, false);
#if PLATFORM_APPLE
						// In case we are using bSharedMaterialNativeLibraries=True, attempt to load fat metallibs instead.
						if (UshaderbytecodeFiles.Num() == 0)
						{
							SearchMask = Directory / FString::Printf(TEXT("%s*.metallib"), *Name);
							ShaderFindFiles(UshaderbytecodeFiles, *SearchMask, true, false);
						}
#endif

						if (UshaderbytecodeFiles.Num() > 0)
						{
							UE_LOGF(LogShaderLibrary, Display, "   ....  found %d files", UshaderbytecodeFiles.Num());
							for (const FString& Filename : UshaderbytecodeFiles)
							{
								const TCHAR* ChunkSubstring = TEXT("_Chunk");
								const int kChunkSubstringSize = 6; // strlen(ChunkSubstring)
								int32 ChunkSuffix = Filename.Find(ChunkSubstring, ESearchCase::IgnoreCase, ESearchDir::FromEnd);
								if (ChunkSuffix != INDEX_NONE && ChunkSuffix + kChunkSubstringSize < Filename.Len())
								{
									const TCHAR* ChunkIDString = &Filename[ChunkSuffix + kChunkSubstringSize];
									int32 ChunkID = FCString::Atoi(ChunkIDString);
									if (ChunkID >= 0)
									{
										// create a fake FPakFileMountedInfo
										FMountedPakFileInfo PakFileInfo(Directory, ChunkID);
										Library->OnPakFileMounted(PakFileInfo, Directory);
									}
								}
							}

							NewComponentIDs = Library->GetPresentChunks().Difference(PrevComponentSet);
							bResult = !NewComponentIDs.IsEmpty();
						}
						else
						{
							UE_LOGF(LogShaderLibrary, Display, "   ....  not found");
						}
					}
				}
#endif // UE_SHADERLIB_SUPPORT_CHUNK_DISCOVERY
			}

			if (bResult)
			{
				if (bAddNewNamedLibrary)
				{
					bool bLostCreationRace = false;
					{
						// re-check that the library indeed was added right now - we can have multiple threads race to create it as described above
						FRWScopeLock WriteLock(NamedLibrariesMutex, SLT_Write);
						FNamedShaderLibraryPtr* LibraryPtr = NamedLibrariesStack.Find(Name);
						if (LibraryPtr == nullptr)
						{
							if (bOpenedAsMonolithic)
							{
								UE_LOGF(LogShaderLibrary, Display, "Logical shader library '%ls' has been created as a monolithic library, components %d", *Name, Library->GetNumComponents());
							}
							else
							{
								UE_LOGF(LogShaderLibrary, Display, "Logical shader library '%ls' has been created, components %d", *Name, Library->GetNumComponents());
							}
							NamedLibrariesStack.Emplace(Name, Library);
						}
						else
						{
							bLostCreationRace = true;
						}
					}
					if (bLostCreationRace)
					{
						// this is where concurrent work from thread(s) that lost the race to create the same library gets wasted.
						// Release outside the write lock: dropping the last reference runs ~FNamedShaderLibrary, which must not run under NamedLibrariesMutex.
						Library = nullptr;
					}
				}
				else
				{
					UE_LOGF(LogShaderLibrary, Display, "Discovered new %d components for logical shader library '%ls' (total number of components is now %d)", NewComponentIDs.Num(), *Name, Library->GetNumComponents());
				}

				// Inform the pipeline cache that the state of loaded libraries has changed (unless we had to release the duplicate)
				if (Library.IsValid())
				{
					FShaderPipelineCache::ShaderLibraryStateChanged(FShaderPipelineCache::Opened, ShaderPlatform, Name, INDEX_NONE);
					for (int32 ComponentID : NewComponentIDs)
					{
						FShaderPipelineCache::ShaderLibraryStateChanged(FShaderPipelineCache::OpenedComponent, ShaderPlatform, Name, ComponentID);
					}
				}
			}
			else
			{
				if (bAddNewNamedLibrary)
				{
					UE_LOGF(LogShaderLibrary, Verbose, "Tried to open shader library '%ls', but could not find it%ls", *Name,
						bMonolithicOnly ? TEXT(" (only tried to open it as a monolithic library).") : TEXT(" neither as a monolithic library nor as a chunked one."));

					check(Library->GetNumComponents() == 0);
					Library = nullptr;
				}
				else
				{
					UE_LOGF(LogShaderLibrary, Display, "Tried to open again shader library '%ls', but could not find new components for it (existing components: %d).", *Name, Library->GetNumComponents());
				}
			}
		}

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
		// To support runtime feature level switching, we must keep the secondary library resident.
		// Note that while the secondary library is tracked under the primary, it does not require
		// the primary to have successfully been created. This is the case, for example, for on-demand containers
		// that explicitly contain a single feature level (which might be the primary or secondary).
		// OpenLibrary runs for every pak chunk mount to keep the secondary library consistent.
		const EShaderPlatform SecondarySP = GShaderPlatformForFeatureLevel[ERHIFeatureLevel::ES3_1];
		if (AllowRuntimeFeatureLevelSwitch() && CanRuntimeFeatureLevelSwitchBetween(GMaxRHIShaderPlatform, SecondarySP))
		{
			// We can't just use bResult here to know if a primary is resident because bResult will only be true
			// when something new is opened (and not if it was already open).
			bool bPrimaryResident = bResult;
			if (!bPrimaryResident)
			{
				FRWScopeLock ReadLock(NamedLibrariesMutex, SLT_ReadOnly);
				bPrimaryResident = NamedLibrariesStack.Contains(Name);
			}
			OpenLibraryForPlatform(Name, Directory, SecondarySP, bMonolithicOnly, /*bPrimaryResident*/ bPrimaryResident);
		}
#endif

		return bResult;
	}

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
	// Opens a named library's archives for a platform other than the collection's runtime platform. This
	// secondary entry lives under a suffixed key, while its LogicalName stays the same as the primary's because
	// that's used for archive file matching. The name is not used for shader lookups, which use hashes.
	bool OpenLibraryForPlatform(FString const& Name, FString const& Directory, EShaderPlatform InShaderPlatform, bool bMonolithicOnly = false, bool bPrimaryResident = true)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(OpenShaderLibraryForPlatform);

		using namespace UE::ShaderLibrary::Private;

		if (!IsLibraryInitializedForRuntime() || InShaderPlatform == ShaderPlatform)
		{
			return false;
		}

		LLM_SCOPE(ELLMTag::Shaders);

		const FString StackKey = GetSecondaryStackKey(Name, InShaderPlatform);

		bool bAddNewNamedLibrary = false;
		FNamedShaderLibraryPtr Library;
		{
			FRWScopeLock ReadLock(NamedLibrariesMutex, SLT_ReadOnly);
			FNamedShaderLibraryPtr* LibraryPtr = NamedLibrariesStack.Find(StackKey);
			if (LibraryPtr)
			{
				Library = *LibraryPtr;
			}
			else
			{
				bAddNewNamedLibrary = true;
				Library = MakeShared<FNamedShaderLibrary>(Name, InShaderPlatform, Directory);
			}
		}

		bool bResult = false;
		TSet<int32> NewComponentIDs;

		// Try monolithic first, otherwise go through already-mounted pak files to look for chunked components.
		// Later pak mounts arrive via OnPakFileMounted.
		if (Library->OpenShaderCode(Directory, Name, INDEX_NONE))
		{
			bResult = true;
		}
		else if (!bMonolithicOnly)
		{
			TSet<int32> PrevComponentSet = Library->GetPresentChunks();

			TSet<FMountedPakFileInfo> KnownPakFilesCopy;
			{
				FScopeLock KnownPakFilesLocker(&FMountedPakFileInfo::KnownPakFilesAccessLock);
				KnownPakFilesCopy = FMountedPakFileInfo::KnownPakFiles;
			}
			for (TSet<FMountedPakFileInfo>::TConstIterator Iter(KnownPakFilesCopy); Iter; ++Iter)
			{
				Library->OnPakFileMounted(*Iter, Directory);
			}

			NewComponentIDs = Library->GetPresentChunks().Difference(PrevComponentSet);
			bResult = !NewComponentIDs.IsEmpty();

#if UE_SHADERLIB_SUPPORT_CHUNK_DISCOVERY
			// Similar logic as in OpenLibrary to deal with loose files.
			if (!IsSelectedDirectZenShaderLibraryInput() && !IsRunningWithPakFile() && ShouldLookForLooseCookedChunks())
			{
				TArray<FString> UshaderbytecodeFiles;
				FString SearchMask = Directory / FString::Printf(TEXT("ShaderArchive-*%s*.ushaderbytecode"), *Name);
				ShaderFindFiles(UshaderbytecodeFiles, *SearchMask, true, false);
				for (const FString& Filename : UshaderbytecodeFiles)
				{
					const TCHAR* ChunkSubstring = TEXT("_Chunk");
					const int kChunkSubstringSize = 6; // strlen(ChunkSubstring)
					int32 ChunkSuffix = Filename.Find(ChunkSubstring, ESearchCase::IgnoreCase, ESearchDir::FromEnd);
					if (ChunkSuffix != INDEX_NONE && ChunkSuffix + kChunkSubstringSize < Filename.Len())
					{
						const TCHAR* ChunkIDString = &Filename[ChunkSuffix + kChunkSubstringSize];
						int32 ChunkID = FCString::Atoi(ChunkIDString);
						if (ChunkID >= 0)
						{
							FMountedPakFileInfo PakFileInfo(Directory, ChunkID);
							Library->OnPakFileMounted(PakFileInfo, Directory);
						}
					}
				}

				NewComponentIDs = Library->GetPresentChunks().Difference(PrevComponentSet);
				bResult = !NewComponentIDs.IsEmpty();
			}
#endif // UE_SHADERLIB_SUPPORT_CHUNK_DISCOVERY
		}

		// Unlike OpenLibrary, the return value means "resident", not "opened something new".
		if (!bResult && !bAddNewNamedLibrary && Library->GetNumComponents() > 0)
		{
			return true;
		}

		if (bResult)
		{
			if (bAddNewNamedLibrary)
			{
				bool bLostCreationRace = false;
				{
					FRWScopeLock WriteLock(NamedLibrariesMutex, SLT_Write);
					FNamedShaderLibraryPtr* LibraryPtr = NamedLibrariesStack.Find(StackKey);
					if (LibraryPtr == nullptr)
					{
						UE_LOGF(LogShaderLibrary, Display, "FLSwitch: opened secondary shader library '%ls' for platform %ls, components %d",
							*Name, *LexToString(InShaderPlatform), Library->GetNumComponents());
						NamedLibrariesStack.Emplace(StackKey, Library);
					}
					else
					{
						bLostCreationRace = true;
					}
				}
				if (bLostCreationRace)
				{
					// Release outside the write lock: dropping the last reference runs ~FNamedShaderLibrary, which must not run under NamedLibrariesMutex.
					Library = nullptr;
				}
			}

			if (Library != nullptr)
			{
				FShaderPipelineCache::ShaderLibraryStateChanged(FShaderPipelineCache::Opened, InShaderPlatform, Name, INDEX_NONE);
				for (int32 ComponentID : NewComponentIDs)
				{
					FShaderPipelineCache::ShaderLibraryStateChanged(FShaderPipelineCache::OpenedComponent, InShaderPlatform, Name, ComponentID);
				}
			}
		}
		else if (bAddNewNamedLibrary)
		{
			// We didn't find any content, so release the library we created speculatively.
			if (bPrimaryResident)
			{
				UE_LOGF(LogShaderLibrary, Warning, "FLSwitch: could not open secondary shader library '%ls' for platform %ls (no monolithic file or chunked components found in '%ls')",
					*Name, *LexToString(InShaderPlatform), *Directory);
			}
			else
			{
				UE_LOGF(LogShaderLibrary, Verbose, "FLSwitch: no secondary shader library '%ls' for platform %ls in '%ls'",
					*Name, *LexToString(InShaderPlatform), *Directory);
			}
			Library = nullptr;
		}
		else
		{
			UE_LOGF(LogShaderLibrary, Display, "FLSwitch: still no components for secondary shader library '%ls' after probing '%ls'",
				*Name, *Directory);
		}

		return bResult;
	}

	bool IsLibraryOpenForPlatform(FString const& Name, EShaderPlatform InShaderPlatform)
	{
		const FString StackKey = GetSecondaryStackKey(Name, InShaderPlatform);
		UE::ShaderLibrary::Private::FNamedShaderLibraryPtr Library;
		{
			FRWScopeLock ReadLock(NamedLibrariesMutex, SLT_ReadOnly);
			if (const UE::ShaderLibrary::Private::FNamedShaderLibraryPtr* LibraryPtr = NamedLibrariesStack.Find(StackKey))
			{
				Library = *LibraryPtr;
			}
		}
		if (!Library)
		{
			return false;
		}
		// A pak mount or unmount changes the components under their own lock.
		FRWScopeLock ComponentsReadLock(Library->ComponentsMutex, SLT_ReadOnly);
		return Library->GetNumComponents() > 0;
	}

	static FString GetSecondaryStackKey(FString const& Name, EShaderPlatform InShaderPlatform)
	{
		return FString::Printf(TEXT("%s__FLSwitch_%s"), *Name, *LegacyShaderPlatformToShaderFormat(InShaderPlatform).ToString());
	}
#endif // WITH_RUNTIME_FEATURE_LEVEL_SWITCH

	void CloseLibrary(FString const& Name)
	{
		if (IsLibraryInitializedForRuntime())
		{
			UE::ShaderLibrary::Private::FNamedShaderLibraryPtr RemovedLibrary;

			{
				FRWScopeLock WriteLock(NamedLibrariesMutex, SLT_Write);
				NamedLibrariesStack.RemoveAndCopyValue(Name, RemovedLibrary);
			}

			if (RemovedLibrary)
			{
				UE_LOGF(LogShaderLibrary, Display, "Closing logical shader library '%ls' with %d components", *Name, RemovedLibrary->GetNumComponents());
				RemovedLibrary = nullptr;
			}

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
			// Close any secondary entries that live under a suffixed name of the primary's.
			// Entries can be created before DisableRuntimeFeatureLevelSwitch() was called.
			{
				const FString SecondaryKeyPrefix = FString::Printf(TEXT("%s__FLSwitch_"), *Name);
				TArray<TTuple<FString, UE::ShaderLibrary::Private::FNamedShaderLibraryPtr>, TInlineAllocator<1>> RemovedSecondaries;
				{
					FRWScopeLock WriteLock(NamedLibrariesMutex, SLT_Write);
					for (TMap<FString, UE::ShaderLibrary::Private::FNamedShaderLibraryPtr>::TIterator Iter(NamedLibrariesStack); Iter; ++Iter)
					{
						if (Iter.Key().StartsWith(SecondaryKeyPrefix, ESearchCase::CaseSensitive))
						{
							RemovedSecondaries.Emplace(Iter.Key(), MoveTemp(Iter.Value()));
							Iter.RemoveCurrent();
						}
					}
				}
				// Release and notify outside the write lock (dropping the last reference runs ~FNamedShaderLibrary).
				for (TTuple<FString, UE::ShaderLibrary::Private::FNamedShaderLibraryPtr>& RemovedSecondary : RemovedSecondaries)
				{
					const EShaderPlatform SecondaryPlatform = RemovedSecondary.Value->ShaderPlatform;
					UE_LOGF(LogShaderLibrary, Display, "Closing logical shader library '%ls' with %d components", *RemovedSecondary.Key, RemovedSecondary.Value->GetNumComponents());
					RemovedSecondary.Value = nullptr;
					FShaderPipelineCache::ShaderLibraryStateChanged(FShaderPipelineCache::Closed, SecondaryPlatform, Name, -1);
				}
			}
#endif
		}

		// Inform the pipeline cache that the state of loaded libraries has changed
		FShaderPipelineCache::ShaderLibraryStateChanged(FShaderPipelineCache::Closed, ShaderPlatform, Name, -1);
	}

	void PakFileStateChangeInternal(FShaderPipelineCache::ELibraryState InStateChange, TFunctionRef<void(UE::ShaderLibrary::Private::FNamedShaderLibrary* InNamedShaderLibrary)> InStateChangeCallback)
	{
		if (IsLibraryInitializedForRuntime())
		{
			LLM_SCOPE(ELLMTag::Shaders);

			// Collect shared references under the lock, then release it before invoking the callback.
			// The callback may call OpenShaderCode which performs disk I/O, so holding NamedLibrariesMutex
			// for the entire iteration can starve writers (e.g. OpenLibrary on the GameThread) for the
			// duration of all that I/O, causing hang detection to fire. The references keep each library
			// alive for the duration, so a concurrent CloseLibrary cannot destroy one while we iterate.
			TArray<UE::ShaderLibrary::Private::FNamedShaderLibraryPtr> Libraries;
			{
				FRWScopeLock ReadLock(NamedLibrariesMutex, SLT_ReadOnly);
				Libraries.Reserve(NamedLibrariesStack.Num());
				for (TTuple<FString, UE::ShaderLibrary::Private::FNamedShaderLibraryPtr>& NamedLibraryPair : NamedLibrariesStack)
				{
					Libraries.Add(NamedLibraryPair.Value);
				}
			}

			TArray<TUniqueFunction<void()>> ShaderLibraryStateChanges;
			for (const UE::ShaderLibrary::Private::FNamedShaderLibraryPtr& NamedShaderLibrary : Libraries)
			{
				const TSet<int32> PrevComponentSet = NamedShaderLibrary->GetPresentChunks();
				InStateChangeCallback(NamedShaderLibrary.Get());
				const TSet<int32> NewComponentSet = NamedShaderLibrary->GetPresentChunks();
				const TSet<int32> ChangedComponentSet = NewComponentSet.Num() > PrevComponentSet.Num()
					? NewComponentSet.Difference(PrevComponentSet)
					: PrevComponentSet.Difference(NewComponentSet);
				for (int32 ComponentID : ChangedComponentSet)
				{
					ShaderLibraryStateChanges.Add([StateChange = InStateChange, ShaderPlatform = NamedShaderLibrary->ShaderPlatform, LogicalName = NamedShaderLibrary->LogicalName, ComponentID]() {
						FShaderPipelineCache::ShaderLibraryStateChanged(StateChange, ShaderPlatform, LogicalName, ComponentID);
					});
				}
			}
			for (TUniqueFunction<void()>& OnShaderLibraryStateChange : ShaderLibraryStateChanges)
			{
				OnShaderLibraryStateChange();
			}
		}
	}

	void OnPakFileMounted(const UE::ShaderLibrary::Private::FMountedPakFileInfo& MountInfo)
	{
		PakFileStateChangeInternal(FShaderPipelineCache::OpenedComponent, [&MountInfo](UE::ShaderLibrary::Private::FNamedShaderLibrary* InNamedShaderLibrary) {
			InNamedShaderLibrary->OnPakFileMounted(MountInfo, InNamedShaderLibrary->BaseDirectory);
		});
	}

	void OnPakFileUnmounting(const UE::ShaderLibrary::Private::FMountedPakFileInfo& MountInfo, const IPakFile* PakFile = nullptr)
	{
		PakFileStateChangeInternal(FShaderPipelineCache::Closed, [&MountInfo, PakFile](UE::ShaderLibrary::Private::FNamedShaderLibrary* InNamedShaderLibrary) {
			InNamedShaderLibrary->OnPakFileUnmounting(MountInfo, InNamedShaderLibrary->BaseDirectory, PakFile);
		});
	}

	uint32 GetShaderCount(void)
	{
		FRWScopeLock ReadLock(NamedLibrariesMutex, SLT_ReadOnly);

		int32 ShaderCount = 0;
		for (TTuple<FString, UE::ShaderLibrary::Private::FNamedShaderLibraryPtr>& NamedLibraryPair : NamedLibrariesStack)
		{
			ShaderCount += NamedLibraryPair.Value->GetShaderCount();
		}
		return ShaderCount;
	}

#if UE_SHADERLIB_WITH_INTROSPECTION
	static void DumpLibraryContentsStatic()
	{
		if (FShaderLibrariesCollection::Impl)
		{
			FShaderLibrariesCollection::Impl->DumpLibraryContents();
		}
	}

	void DumpLibraryContents()
	{
		FRWScopeLock ReadLock(NamedLibrariesMutex, SLT_ReadOnly);

		UE_LOGF(LogShaderLibrary, Display, "==== Dumping shader library contents ====");
		UE_LOGF(LogShaderLibrary, Display, "Shader platform (EShaderPlatform) is %d", static_cast<int32>(ShaderPlatform));
		UE_LOGF(LogShaderLibrary, Display, "%d named libraries open with %d shaders total", NamedLibrariesStack.Num(), GetShaderCount());
		int32 LibraryIdx = 0;
		for (TTuple<FString, UE::ShaderLibrary::Private::FNamedShaderLibraryPtr>& NamedLibraryPair : NamedLibrariesStack)
		{
			UE_LOGF(LogShaderLibrary, Display, "%d: Name='%ls' Shaders %d Components %d", 
				LibraryIdx, *NamedLibraryPair.Key, NamedLibraryPair.Value->GetShaderCount(), NamedLibraryPair.Value->GetNumComponents());

			NamedLibraryPair.Value->DumpLibraryContents(TEXT("  "));

			++LibraryIdx;
		}
		UE_LOGF(LogShaderLibrary, Display, "==== End of shader library dump ====");
	}
#endif

	EShaderPlatform GetRuntimeShaderPlatform(void)
	{
		return ShaderPlatform;
	}

	void ForEachShaderLibraryWithShaderMap(const FShaderHash& Hash, TFunctionRef<void(FShaderLibraryInstance* InLibraryInstance, int32 InShaderMapIndex)> InPerShaderMapCallback)
	{
		FRWScopeLock ReadLock(NamedLibrariesMutex, SLT_ReadOnly);
		for (TTuple<FString, UE::ShaderLibrary::Private::FNamedShaderLibraryPtr>& NamedLibraryPair : NamedLibrariesStack)
		{
			NamedLibraryPair.Value->ForEachShaderLibraryWithShaderMap(Hash, InPerShaderMapCallback);
		}
	}

	FShaderLibraryInstance::FUseGuard FindShaderLibraryForShaderMap(const FShaderHash& Hash, int32& OutShaderMapIndex, const FShaderLibraryInstance* SkipLibraryInstance = nullptr, bool bForMove = false)
	{
		using namespace UE::ShaderLibrary::Private;

		FNamedShaderLibrary::FShaderMapCopies Copies;
		bool bHasResource = false;
		{
			FRWScopeLock ReadLock(NamedLibrariesMutex, SLT_ReadOnly);
			for (TTuple<FString, FNamedShaderLibraryPtr>& NamedLibraryPair : NamedLibrariesStack)
			{
				bHasResource = NamedLibraryPair.Value->GatherShaderMapCopies(Hash, SkipLibraryInstance, bForMove, Copies);
				if (Copies.IsEmpty())
				{
					continue;
				}

				// On-demand copies may not be installed, and a later named library can hold the same shadermap: a plugin material
				// can compile to a shadermap the base game also has. Keep gathering until a copy is usable without resolving.
				const bool bHasUsableCopy = bHasResource || !Copies.Last().Instance->RequiresResolvedShaderMaps();
				if (bHasUsableCopy || !GShaderLibrarySearchAllLibrariesForShaderMap)
				{
					break;
				}
			}
		}

		if (Copies.IsEmpty())
		{
			return FShaderLibraryInstance::FUseGuard();
		}

		// Components with equal priority stay in mount order and named libraries stay in stack order, so the first copy can be an
		// on-demand one that isn't installed while a later copy is installed or mounted from disk. Take the first resolved copy, else
		// the first copy, which then fails and logs in AddResource as before. Probed after the library locks are released since it queries the I/O backends; one copy needs no probe.
		int32 Selected = 0;
		if (!bHasResource && Copies.Num() > 1)
		{
			Selected = FMath::Max(0, Copies.IndexOfByPredicate([](const FNamedShaderLibrary::FShaderMapCopy& Copy)
			{
				return Copy.Instance->IsShaderMapResourceResolved(Copy.ShaderMapIndex, /*bLogUnresolved*/ false);
			}));
		}

		OutShaderMapIndex = Copies[Selected].ShaderMapIndex;
		return MoveTemp(Copies[Selected].Instance);
	}

	FShaderLibraryInstance::FUseGuard FindShaderLibraryForShader(const FShaderHash& Hash, int32& OutShaderIndex)
	{
		FRWScopeLock ReadLock(NamedLibrariesMutex, SLT_ReadOnly);

		for (TTuple<FString, UE::ShaderLibrary::Private::FNamedShaderLibraryPtr>& NamedLibraryPair : NamedLibrariesStack)
		{
			FShaderLibraryInstance::FUseGuard Instance = NamedLibraryPair.Value->FindShaderLibraryForShader(Hash, OutShaderIndex);
			if (Instance)
			{
				return Instance;
			}
		}
		return FShaderLibraryInstance::FUseGuard();
	}

	static bool OnExternalReadCallback(const FGraphEventArray& Events, double RemainingTime)
	{
		if (Events.Num())
		{
			if (RemainingTime < 0.0)
			{
				for (const FGraphEventRef& Event : Events)
				{
					if (!Event->IsComplete())
					{
						return false;
					}
				}
				return true;
			}
			FTaskGraphInterface::Get().WaitUntilTasksComplete(Events);
		}
		return true;
	}


	TRefCountPtr<FShaderMapResource_SharedCode> LoadResource(const FShaderHash& Hash, FArchive* Ar)
	{
		int32 ShaderMapIndex = INDEX_NONE;
		FShaderLibraryInstance::FUseGuard LibraryInstance = FindShaderLibraryForShaderMap(Hash, ShaderMapIndex);
		if (LibraryInstance)
		{
			SCOPED_LOADTIMER(LoadShaderResource_Internal);

			TRefCountPtr<FShaderMapResource_SharedCode> Resource = LibraryInstance->GetResource(ShaderMapIndex);
			const bool bResourceAlreadyExisted = Resource.IsValid();

			if (!bResourceAlreadyExisted)
			{
				SCOPED_LOADTIMER(LoadShaderResource_AddResource);
				Resource = LibraryInstance->AddResource(ShaderMapIndex, Ar);
			}
			else if (FShaderCodeLibrary::AreShaderMapsPreloadedAtLoadTime())
			{
				SCOPED_LOADTIMER(LoadShaderResource_PreloadExistingResource);
				FGraphEventArray PreloadCompletionEvents;
#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
				// Don't preload for the feature level not currently targeted for rendering. Any reads there
				// will be made on-demand.
				if (!AllowRuntimeFeatureLevelSwitch() || LibraryInstance->GetPlatform() == GShaderPlatformForFeatureLevel[GetRuntimeSwitchedFeatureLevel()])
#endif
				{
					Resource->PreloadShaderMap(PreloadCompletionEvents);
				}

				if (Ar && PreloadCompletionEvents.Num() > 0)
				{
					FExternalReadCallback ExternalReadCallback = [PreloadCompletionEvents = MoveTemp(PreloadCompletionEvents)](double RemainingTime)
					{
						return OnExternalReadCallback(PreloadCompletionEvents, RemainingTime);
					};
					Ar->AttachExternalReadDependency(ExternalReadCallback);
				}
			}

			return Resource;
		}

		return TRefCountPtr<FShaderMapResource_SharedCode>();
	}

	TRefCountPtr<FRHIShader> CreateShader(EShaderFrequency Frequency, const FShaderHash& Hash)
	{
		int32 ShaderIndex = INDEX_NONE;
		FShaderLibraryInstance::FUseGuard LibraryInstance = FindShaderLibraryForShader(Hash, ShaderIndex);
		if (LibraryInstance)
		{
			TRefCountPtr<FRHIShader> Shader = LibraryInstance->GetOrCreateShader(ShaderIndex);
			check(Shader->GetFrequency() == Frequency);
			return Shader;
		}
		return TRefCountPtr<FRHIShader>();
	}

	bool PreloadShader(const FShaderHash& Hash, FArchive* Ar)
	{
		int32 ShaderIndex = INDEX_NONE;
		FShaderLibraryInstance::FUseGuard LibraryInstance = FindShaderLibraryForShader(Hash, ShaderIndex);
		if (LibraryInstance)
		{
			return LibraryInstance->PreloadShader(ShaderIndex, Ar);
		}
		return false;
	}

	bool ReleasePreloadedShader(const FShaderHash& Hash)
	{
		int32 ShaderIndex = INDEX_NONE;
		FShaderLibraryInstance::FUseGuard LibraryInstance = FindShaderLibraryForShader(Hash, ShaderIndex);
		if (LibraryInstance)
		{
			LibraryInstance->ReleasePreloadedShader(ShaderIndex);
			return true;
		}
		return false;
	}

	bool ContainsShaderCode(const FShaderHash& Hash)
	{
		int32 ShaderIndex = INDEX_NONE;
		FShaderLibraryInstance::FUseGuard LibraryInstance = FindShaderLibraryForShader(Hash, ShaderIndex);
		return !!LibraryInstance;
	}
	
	bool ContainsShaderCode(const FShaderHash& Hash, const FString& LogicalLibraryName)
	{
		int32 ShaderIndex = INDEX_NONE;
		FShaderLibraryInstance::FUseGuard LibraryInstance = FindShaderLibraryForShader(Hash, ShaderIndex);
		return LibraryInstance && LibraryInstance->Library->GetName() == LogicalLibraryName;
	}

	void ResolvePackageShaderMapsDelegate(TArrayView<const FShaderHash> ShaderMapHashes, FCoreDelegates::FIoChunkIdResolvedFunc IoChunkIdResolvedFunc)
	{
		for (const FShaderHash& ShaderMapHash : ShaderMapHashes)
		{
			// When resolving shadermaps to all of their IoChunks, we have to iterate through all shader library instances that contain such shadermap.
			// Otherwise, the order of mounted (and unmounted) library instances might break the availability of shaders.
			ForEachShaderLibraryWithShaderMap(ShaderMapHash, [&IoChunkIdResolvedFunc](FShaderLibraryInstance* LibraryInstance, int32 ShaderMapIndex) {
				LibraryInstance->ResolvePackageShaderMap(ShaderMapIndex, IoChunkIdResolvedFunc);
			});

			UE_LOGF(LogShaderLibrary, VeryVerbose, "Shadermap '%ls' resolved to IoChunks: %ls", *LexToString(ShaderMapHash), *PrintResolvedShaderMapIoChunks(ShaderMapHash));
		}
	}

	void PreloadPackageShaderMapsDelegate(TArrayView<const FShaderHash> ShaderMapHashes, FCoreDelegates::FAttachShaderReadRequestFunc AttachShaderReadRequestFunc)
	{
		LLM_SCOPE(ELLMTag::Shaders);
		for (const FShaderHash& ShaderMapHash : ShaderMapHashes)
		{
			int32 ShaderMapIndex;
			FShaderLibraryInstance::FUseGuard LibraryInstance = FindShaderLibraryForShaderMap(ShaderMapHash, ShaderMapIndex);
			if (LibraryInstance)
			{
				TRefCountPtr<FShaderMapResource_SharedCode> Resource = LibraryInstance->PreloadPackageShaderMap(ShaderMapIndex, AttachShaderReadRequestFunc);
				if (Resource)
				{
					FScopeLock ScopeLock(&ActivePreloadsCS);
					ActivePreloads.FindOrAdd(ShaderMapHash).Add(MoveTemp(Resource));
				}
			}
		}
	}

	void RaisePackageShaderMapsPreloadPriorityDelegate(TArrayView<const FShaderHash> ShaderMapHashes, int32 Priority)
	{
		for (const FShaderHash& ShaderMapHash : ShaderMapHashes)
		{
			int32 ShaderMapIndex;
			FShaderLibraryInstance::FUseGuard LibraryInstance = FindShaderLibraryForShaderMap(ShaderMapHash, ShaderMapIndex);
			if (LibraryInstance)
			{
				LibraryInstance->Library->RaiseShaderMapPreloadPriority(ShaderMapIndex, Priority);
			}
		}
	}

	void ReleasePreloadedPackageShaderMapsDelegate(TArrayView<const FShaderHash> ShaderMapHashes)
	{
		for (const FShaderHash& ShaderMapHash : ShaderMapHashes)
		{
			TRefCountPtr<FShaderMapResource_SharedCode> ResourceToRelease;
			{
				FScopeLock ScopeLock(&ActivePreloadsCS);
				if (auto* Entry = ActivePreloads.Find(ShaderMapHash))
				{
					if (!Entry->IsEmpty())
					{
						ResourceToRelease = Entry->Pop(EAllowShrinking::No);
					}
					if (Entry->IsEmpty())
					{
						ActivePreloads.Remove(ShaderMapHash);
					}
				}
			}
		}
	}

	template<typename F>
	void IterateNamedShaderLibrariesSafe(F&& Func)
	{
		FRWScopeLock NamedReadLock(NamedLibrariesMutex, SLT_ReadOnly);
		for (auto& [LogicalName, NamedShaderLibrary] : NamedLibrariesStack)
		{
			Invoke(Forward<F>(Func), LogicalName, *NamedShaderLibrary);
		}
	}

	bool MoveShaderMapResourceOwnership(FShaderMapResource_SharedCode* Resource)
	{
		check(Resource);

		// Find new shader library for this resource.
		int32 NewShaderMapIndex = INDEX_NONE;
		if (FShaderLibraryInstance::FUseGuard NewLibraryInstance = FindShaderLibraryForShaderMap(Resource->GetShaderMapHash(), NewShaderMapIndex, Resource->LibraryInstance, /*bForMove*/ true))
		{
			return Resource->AssignToNewShaderLibrary(NewLibraryInstance.Get(), NewShaderMapIndex);
		}
		return false;
	}
};

static FSharedShaderCodeRequest OnSharedShaderCodeRequest;

FShaderLibrariesCollection::FImplPtr FShaderLibrariesCollection::Impl;

static void FShaderCodeLibraryPluginMountedCallback(IPlugin& Plugin)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("FShaderCodeLibraryPluginMountedCallback");
	if (FApp::CanEverRender() && UE::ShaderLibrary::Private::PluginsToIgnoreOnMount.Remove(Plugin.GetName()) == 0)
	{
		FShaderCodeLibrary::OpenPluginShaderLibrary(Plugin);
	}
}

static void FShaderCodeLibraryPluginUnmountedCallback(IPlugin& Plugin)
{
	class FShaderCodeLibraryCleanup : public FDeferredCleanupInterface
	{
	public:
		FShaderCodeLibraryCleanup(const FString& Name)
			: Name(Name)
		{
		}

		virtual ~FShaderCodeLibraryCleanup()
		{
			FShaderCodeLibrary::CloseLibrary(Name);
		}

	private:
		FString Name;
	};

	if (Plugin.CanContainContent() && Plugin.IsEnabled())
	{
		// unload any shader libraries that may exist in this plugin
		BeginCleanup(new FShaderCodeLibraryCleanup(Plugin.GetName()));
	}
}

static void FShaderLibraryPakFileMountedCallback(const IPakFile& PakFile)
{
	using namespace UE::ShaderLibrary::Private;

	UE_LOGF(LogShaderLibrary, Verbose, "ShaderCodeLibraryPakFileMountedCallback: PakFile '%ls' (chunk index %d, root '%ls') mounted", *PakFile.PakGetPakFilename(), PakFile.PakGetPakchunkIndex(), *PakFile.PakGetMountPoint());

	FMountedPakFileInfo PakFileInfo(PakFile);
	if (PakFileInfo.ChunkId >= kChunkIdSuffixOffsetRange)
	{
		// Ids at or above the range overlap the id space that suffixed chunks are mangled into, whether or not this pak itself has a suffix
		UE_LOGF(LogShaderLibrary, Error, "Pak chunk id %d of '%ls' is at or above %d and overlaps the id space reserved for suffix-mangled chunks", PakFileInfo.ChunkId, *PakFileInfo.PakFilename, kChunkIdSuffixOffsetRange);
	}
	{
		FScopeLock PakFilesLocker(&FMountedPakFileInfo::KnownPakFilesAccessLock);
		FMountedPakFileInfo::KnownPakFiles.Add(PakFileInfo);
	}

	// If shaderlibrary has not yet been initialized, report the chunk as pending
	if (FShaderLibrariesCollection::FPin Collection = FShaderLibrariesCollection::Pin())
	{
		Collection->OnPakFileMounted(PakFileInfo);
	}
	else
	{
		UE_LOGF(LogShaderLibrary, Verbose, "ShaderCodeLibraryPakFileMountedCallback: pending pak file info (%ls)", *PakFileInfo.ToString());
	}
}

static void FShaderLibraryPakFileUnmountingCallback(const IPakFile& PakFile)
{
	using namespace UE::ShaderLibrary::Private;

    UE_LOGF(LogShaderLibrary, Verbose, "ShaderCodeLibraryPakFileUnmountingCallback: PakFile '%ls' (chunk index %d, root '%ls') unmounting", *PakFile.PakGetPakFilename(), PakFile.PakGetPakchunkIndex(), *PakFile.PakGetMountPoint());

	FMountedPakFileInfo PakFileInfo(PakFile);
	{
		FScopeLock PakFilesLocker(&FMountedPakFileInfo::KnownPakFilesAccessLock);
		FMountedPakFileInfo::KnownPakFiles.Remove(PakFileInfo);
	}

	// If shaderlibrary has not yet been initialized, report the chunk as pending
	if (FShaderLibrariesCollection::FPin Collection = FShaderLibrariesCollection::Pin())
	{
		Collection->OnPakFileUnmounting(PakFileInfo, &PakFile);
	}
	else
	{
		UE_LOGF(LogShaderLibrary, Verbose, "ShaderCodeLibraryPakFileUnmountedCallback: pending pak file info (%ls)", *PakFileInfo.ToString());
	}
}

void FShaderCodeLibrary::PreInit()
{
	// add a callback for opening later chunks
	UE::ShaderLibrary::Private::OnPakFileMountedDelegateHandle = FCoreDelegates::GetOnPakFileMounted2().AddStatic(&FShaderLibraryPakFileMountedCallback);
	UE::ShaderLibrary::Private::OnPakFileUnmountingDelegateHandle = FCoreDelegates::GetOnPakFileUnmounting().AddStatic(&FShaderLibraryPakFileUnmountingCallback);
}

void FShaderCodeLibrary::InitForRuntime(EShaderPlatform ShaderPlatform)
{
	if (FShaderLibrariesCollection::Impl != nullptr)
	{
		//cooked, can't change shader platform on the fly
		check(FShaderLibrariesCollection::Impl->GetRuntimeShaderPlatform() == ShaderPlatform);
		return;
	}

	// Cannot be enabled by the server, pointless if we can't ever render and not compatible with cook-on-the-fly
	bool bArchive = false;
	GConfig->GetBool(TEXT("/Script/UnrealEd.ProjectPackagingSettings"), TEXT("bShareMaterialShaderCode"), bArchive, GGameIni);

	// We cannot enable native shader libraries when running with NullRHI, so for consistency all libraries (both native and non-native) are disabled if FApp::CanEverRender() == false
	bool bEnable = !FPlatformProperties::IsServerOnly() && FApp::CanEverRender() && bArchive;
#if !UE_BUILD_SHIPPING
	const bool bCookOnTheFly = IsRunningCookOnTheFly(); 
	bEnable &= !bCookOnTheFly;
#endif

	if (bEnable)
	{
		FShaderLibrariesCollection::Impl = new FShaderLibrariesCollection(ShaderPlatform);
		if (FShaderLibrariesCollection::Impl->OpenLibrary(TEXT("Global"), FPaths::ProjectContentDir()))
		{
			UE::ShaderLibrary::Private::OnPluginMountedDelegateHandle = IPluginManager::Get().OnNewPluginMounted().AddStatic(&FShaderCodeLibraryPluginMountedCallback);
			UE::ShaderLibrary::Private::OnPluginUnmountedDelegateHandle = IPluginManager::Get().OnPluginUnmounted().AddStatic(&FShaderCodeLibraryPluginUnmountedCallback);
		
#if (!UE_BUILD_SHIPPING && !UE_BUILD_TEST)	// test builds are supposed to be closer to Shipping than to Development, and as such not have development features
			// support shared cooked builds by also opening the shared cooked build shader code file
			FShaderLibrariesCollection::Impl->OpenLibrary(TEXT("Global_SC"), FPaths::ProjectContentDir());
#endif

			// mount shader library from the plugins as they may also have global shaders
			auto Plugins = IPluginManager::Get().GetEnabledPluginsWithContent();
			ParallelFor(Plugins.Num(), [&](int32 Index)
			{
				FShaderCodeLibrary::OpenPluginShaderLibrary(*Plugins[Index]);
			});
		}
		else
		{
			Shutdown();
#if !WITH_EDITOR
			if (FPlatformProperties::SupportsWindowedMode())
			{
				FPlatformSplash::Hide();

				UE_LOGF(LogShaderLibrary, Error, "Failed to initialize ShaderCodeLibrary required by the project because part of the Global shader library is missing from %ls.", *FPaths::ProjectContentDir());

				FText LocalizedMsg = FText::Format(NSLOCTEXT("MessageDialog", "MissingGlobalShaderLibraryFiles_Body", "Game files required to initialize the global shader library are missing from:\n\n{0}\n\nPlease make sure the game is installed correctly."), FText::FromString(FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir())));
				FPlatformMisc::MessageBoxExt(EAppMsgType::Ok, *LocalizedMsg.ToString(), *NSLOCTEXT("MessageDialog", "MissingGlobalShaderLibraryFiles_Title", "Missing game files").ToString());
			}
			else
			{
                FMessageDialog::Open(EAppMsgType::Ok, NSLOCTEXT("MessageDialog", "MissingGlobalShaderLibraryFilesClient_Body", "Game files required to initialize the global shader and cooked content are most likely missing. Refer to Engine log for details."));
				UE_LOGF(LogShaderLibrary, Fatal, "Failed to initialize ShaderCodeLibrary required by the project because part of the Global shader library is missing from %ls.", *FPaths::ProjectContentDir());
			}
			FPlatformMisc::RequestExit(true, TEXT("FShaderCodeLibrary::InitForRuntime"));
#endif // !WITH_EDITOR	
		}
	}
}

void FShaderCodeLibrary::Shutdown()
{
	if (UE::ShaderLibrary::Private::OnPakFileMountedDelegateHandle.IsValid())
	{
		FCoreDelegates::GetOnPakFileMounted2().Remove(UE::ShaderLibrary::Private::OnPakFileMountedDelegateHandle);
		UE::ShaderLibrary::Private::OnPakFileMountedDelegateHandle.Reset();
	}
	if (UE::ShaderLibrary::Private::OnPakFileUnmountingDelegateHandle.IsValid())
	{
		FCoreDelegates::GetOnPakFileUnmounting().Remove(UE::ShaderLibrary::Private::OnPakFileUnmountingDelegateHandle);
		UE::ShaderLibrary::Private::OnPakFileUnmountingDelegateHandle.Reset();
	}
	if (UE::ShaderLibrary::Private::OnPluginMountedDelegateHandle.IsValid())
	{
		IPluginManager::Get().OnNewPluginMounted().Remove(UE::ShaderLibrary::Private::OnPluginMountedDelegateHandle);
		UE::ShaderLibrary::Private::OnPluginMountedDelegateHandle.Reset();
	}
	if (UE::ShaderLibrary::Private::OnPluginUnmountedDelegateHandle.IsValid())
	{
		IPluginManager::Get().OnPluginUnmounted().Remove(UE::ShaderLibrary::Private::OnPluginUnmountedDelegateHandle);
		UE::ShaderLibrary::Private::OnPluginUnmountedDelegateHandle.Reset();
	}

	UE::ShaderLibrary::Private::PluginsToIgnoreOnMount.Empty();

	FShaderLibrariesCollection::DestroyImpl();

	FScopeLock PakFilesLocker(&UE::ShaderLibrary::Private::FMountedPakFileInfo::KnownPakFilesAccessLock);
	UE::ShaderLibrary::Private::FMountedPakFileInfo::KnownPakFiles.Empty();
}

bool FShaderCodeLibrary::IsEnabled()
{
	return FShaderLibrariesCollection::Impl != nullptr;
}

bool FShaderCodeLibrary::AreShaderMapsPreloadedAtLoadTime()
{
	return !GRHILazyShaderCodeLoading && GPreloadShaderMaps > 0;
}

bool FShaderCodeLibrary::ContainsShaderCode(const FShaderHash& Hash)
{
	if (FShaderLibrariesCollection::Impl)
	{
		return FShaderLibrariesCollection::Impl->ContainsShaderCode(Hash);
	}
	return false;
}

bool FShaderCodeLibrary::ContainsShaderCode(const FShaderHash& Hash, const FString& LogicalLibraryName)
{
	if (FShaderLibrariesCollection::Impl)
	{
		return FShaderLibrariesCollection::Impl->ContainsShaderCode(Hash, LogicalLibraryName);
	}
	return false;
}

TRefCountPtr<FShaderMapResource> FShaderCodeLibrary::LoadResource(const FShaderHash& Hash, FArchive* Ar)
{
	if (FShaderLibrariesCollection::Impl)
	{
		SCOPED_LOADTIMER(FShaderCodeLibrary_LoadResource);
		OnSharedShaderCodeRequest.Broadcast(Hash, Ar);
		return TRefCountPtr<FShaderMapResource>(FShaderLibrariesCollection::Impl->LoadResource(Hash, Ar));
	}
	return TRefCountPtr<FShaderMapResource>();
}

bool FShaderCodeLibrary::PreloadShader(const FShaderHash& Hash, FArchive* Ar)
{
	if (FShaderLibrariesCollection::Impl)
	{
		OnSharedShaderCodeRequest.Broadcast(Hash, Ar);
		return FShaderLibrariesCollection::Impl->PreloadShader(Hash, Ar);
	}
	return false;
}

bool FShaderCodeLibrary::ReleasePreloadedShader(const FShaderHash& Hash)
{
	if (FShaderLibrariesCollection::Impl)
	{
		return FShaderLibrariesCollection::Impl->ReleasePreloadedShader(Hash);
	}
	return false;
}

FVertexShaderRHIRef FShaderCodeLibrary::CreateVertexShader(EShaderPlatform Platform, const FShaderHash& Hash)
{
	if (FShaderLibrariesCollection::Impl)
	{
		return FVertexShaderRHIRef(FShaderLibrariesCollection::Impl->CreateShader(SF_Vertex, Hash));
	}
	return nullptr;
}

FPixelShaderRHIRef FShaderCodeLibrary::CreatePixelShader(EShaderPlatform Platform, const FShaderHash& Hash)
{
	if (FShaderLibrariesCollection::Impl)
	{
		return FPixelShaderRHIRef(FShaderLibrariesCollection::Impl->CreateShader(SF_Pixel, Hash));
	}
	return nullptr;
}

FGeometryShaderRHIRef FShaderCodeLibrary::CreateGeometryShader(EShaderPlatform Platform, const FShaderHash& Hash)
{
	if (FShaderLibrariesCollection::Impl)
	{
		return FGeometryShaderRHIRef(FShaderLibrariesCollection::Impl->CreateShader(SF_Geometry, Hash));
	}
	return nullptr;
}

FComputeShaderRHIRef FShaderCodeLibrary::CreateComputeShader(EShaderPlatform Platform, const FShaderHash& Hash)
{
	if (FShaderLibrariesCollection::Impl)
	{
		return FComputeShaderRHIRef(FShaderLibrariesCollection::Impl->CreateShader(SF_Compute, Hash));
	}
	return nullptr;
}

FMeshShaderRHIRef FShaderCodeLibrary::CreateMeshShader(EShaderPlatform Platform, const FShaderHash& Hash)
{
	if (FShaderLibrariesCollection::Impl)
	{
		return FMeshShaderRHIRef(FShaderLibrariesCollection::Impl->CreateShader(SF_Mesh, Hash));
	}
	return nullptr;
}

FAmplificationShaderRHIRef FShaderCodeLibrary::CreateAmplificationShader(EShaderPlatform Platform, const FShaderHash& Hash)
{
	if (FShaderLibrariesCollection::Impl)
	{
		return FAmplificationShaderRHIRef(FShaderLibrariesCollection::Impl->CreateShader(SF_Amplification, Hash));
	}
	return nullptr;
}

FRayTracingShaderRHIRef FShaderCodeLibrary::CreateRayTracingShader(EShaderPlatform Platform, const FShaderHash& Hash, EShaderFrequency Frequency)
{
	if (FShaderLibrariesCollection::Impl)
	{
		check(Frequency >= SF_RayGen && Frequency <= SF_RayCallable);
		return FRayTracingShaderRHIRef(FShaderLibrariesCollection::Impl->CreateShader(Frequency, Hash));
	}
	return nullptr;
}

uint32 FShaderCodeLibrary::GetShaderCount(void)
{
	uint32 Num = 0;
	if (FShaderLibrariesCollection::Impl)
	{
		Num = FShaderLibrariesCollection::Impl->GetShaderCount();
	}
	return Num;
}

EShaderPlatform FShaderCodeLibrary::GetRuntimeShaderPlatform(void)
{
	EShaderPlatform Platform = SP_NumPlatforms;
	if (FShaderLibrariesCollection::Impl)
	{
		Platform = FShaderLibrariesCollection::Impl->GetRuntimeShaderPlatform();
	}
	return Platform;
}

void FShaderCodeLibrary::AddKnownChunkIDs(const int32* IDs, const int32 NumChunkIDs)
{
	using namespace UE::ShaderLibrary::Private;

	checkf(IDs, TEXT("Invalid pointer to chunk IDs passed"));
	UE_LOGF(LogShaderLibrary, Display, "AddKnownChunkIDs: adding %d chunk IDs", NumChunkIDs);

	for (int32 IdxChunkId = 0; IdxChunkId < NumChunkIDs; ++IdxChunkId)
	{
		FMountedPakFileInfo PakFileInfo(IDs[IdxChunkId]);
		if (PakFileInfo.ChunkId >= kChunkIdSuffixOffsetRange)
		{
			UE_LOGF(LogShaderLibrary, Error, "Known chunk id %d is at or above %d and overlaps the id space reserved for suffix-mangled chunks", PakFileInfo.ChunkId, kChunkIdSuffixOffsetRange);
		}
		{
			FScopeLock PakFilesLocker(&FMountedPakFileInfo::KnownPakFilesAccessLock);
			FMountedPakFileInfo::KnownPakFiles.Add(PakFileInfo);
		}

		// if shaderlibrary has not yet been initialized, add the chunk as pending
		if (FShaderLibrariesCollection::FPin Collection = FShaderLibrariesCollection::Pin())
		{
			Collection->OnPakFileMounted(PakFileInfo);
		}
		else
		{
			UE_LOGF(LogShaderLibrary, Display, "AddKnownChunkIDs: pending pak file info (%ls)", *PakFileInfo.ToString());
		}
	}
}

bool FShaderCodeLibrary::OpenLibrary(FString const& Name, FString const& Directory, bool bMonolithicOnly)
{
	bool bResult = false;
	if (FShaderLibrariesCollection::FPin Collection = FShaderLibrariesCollection::Pin())
	{
		bResult = Collection->OpenLibrary(Name, Directory, bMonolithicOnly);
	}
	return bResult;
}

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
bool FShaderCodeLibrary::OpenLibraryForPlatform(FString const& Name, FString const& Directory, EShaderPlatform InShaderPlatform)
{
	// With the switch disabled, no secondary entry may be created.
	bool bResult = false;
	if (FShaderLibrariesCollection::Impl && AllowRuntimeFeatureLevelSwitch())
	{
		bResult = FShaderLibrariesCollection::Impl->OpenLibraryForPlatform(Name, Directory, InShaderPlatform);
	}
	return bResult;
}

bool FShaderCodeLibrary::IsLibraryOpenForPlatform(FString const& Name, EShaderPlatform InShaderPlatform)
{
	return FShaderLibrariesCollection::Impl && FShaderLibrariesCollection::Impl->IsLibraryOpenForPlatform(Name, InShaderPlatform);
}
#endif // WITH_RUNTIME_FEATURE_LEVEL_SWITCH

void FShaderCodeLibrary::CloseLibrary(FString const& Name)
{
	if (FShaderLibrariesCollection::FPin Collection = FShaderLibrariesCollection::Pin())
	{
		Collection->CloseLibrary(Name);
	}
}

#if WITH_EDITOR
bool FShaderCodeLibrary::IsInlineShaderCodeForced()
{
	return bForceInlineShaderCode;
}

void FShaderCodeLibrary::SetForceInlineShaderCode(bool bForce)
{
	bForceInlineShaderCode = bForce;
}

namespace UE::ShaderLibrary
{
	/** The host a process has while no cook installs one: nothing is collected for a shader library. */
	static struct FDefaultShaderLibraryCookHost final : IShaderLibraryCookHost
	{
		virtual bool IsShaderLibraryEnabled() const override
		{
			return false;
		}

		virtual bool NeedsShaderStableKeys(EShaderPlatform ShaderPlatform) const override
		{
			return false;
		}

		virtual void AddShaderStableKeyValue(EShaderPlatform ShaderPlatform, FStableShaderKeyAndValue& StableKeyValue) override
		{
		}

		virtual bool AddShaderCode(EShaderPlatform ShaderPlatform, const FShaderMapResourceCode* Code,
			const FShaderMapAssetPaths& AssociatedAssets, FArchive& Ar) override
		{
			return false;
		}
	} GDefaultShaderLibraryCookHost;

	static std::atomic<IShaderLibraryCookHost*> GShaderLibraryCookHost{ &GDefaultShaderLibraryCookHost };

	void SetShaderLibraryCookHost(IShaderLibraryCookHost* Host)
	{
		GShaderLibraryCookHost = Host ? Host : &GDefaultShaderLibraryCookHost;
	}

	IShaderLibraryCookHost& GetShaderLibraryCookHost()
	{
		return *GShaderLibraryCookHost.load();
	}

	void BeginShaderLibraryCookCollection(UE::Cook::ICookArtifactView* InCookArtifactReader)
	{
		CookArtifactReader = InCookArtifactReader;
		FShaderLibrariesCollection::Impl = new FShaderLibrariesCollection(SP_NumPlatforms);
	}

	void EndShaderLibraryCookCollection()
	{
		FShaderLibrariesCollection::DestroyImpl();
	}
} // namespace UE::ShaderLibrary
#endif // WITH_EDITOR

void FShaderCodeLibrary::SafeAssignHash(FRHIShader* InShader, const FShaderHash& Hash)
{
	if (InShader)
	{
		InShader->SetHash(Hash);
	}
}

FDelegateHandle FShaderCodeLibrary::RegisterSharedShaderCodeRequestDelegate_Handle(const FSharedShaderCodeRequest::FDelegate& Delegate)
{
	return OnSharedShaderCodeRequest.Add(Delegate);
}

void FShaderCodeLibrary::UnregisterSharedShaderCodeRequestDelegate_Handle(FDelegateHandle Handle)
{
	OnSharedShaderCodeRequest.Remove(Handle);
}

void FShaderCodeLibrary::DontOpenPluginShaderLibraryOnMount(const FString& PluginName)
{
	check(IsInGameThread());
	if (FApp::CanEverRender())
	{
		UE::ShaderLibrary::Private::PluginsToIgnoreOnMount.Add(PluginName);
	}
}

void FShaderCodeLibrary::OpenPluginShaderLibrary(IPlugin& Plugin, bool bMonolithicOnly)
{
	if (Plugin.CanContainContent() && Plugin.IsEnabled() && FApp::CanEverRender())
	{
		// load any shader libraries that may exist in this plugin
		if (!bMonolithicOnly)
		{
			// Chunked libraries in plugins that are not built in (i.e. ones that were cooked separately as DLC) are not supported atm. This is because the main game can be cooked without chunks (-fastcook), but still needs
			// to load the same plugins, so it would not know which ChunkIDs to try.
			// Plugins that are built-in can be chunked, but their shaders don't go into a separate library (cooker doesn't separate that atm), everything goes into main project's library.
			UE_LOGF(LogShaderLibrary, Verbose, "Opening a chunked shader library for plugin '%ls' is ignored. Chunked libraries for plugins are not supported.", *Plugin.GetName());
		}
		bMonolithicOnly = true;
		FShaderCodeLibrary::OpenLibrary(Plugin.GetName(), Plugin.GetContentDir(), bMonolithicOnly);
	}
}

bool FShaderCodeLibraryInternal::MoveShaderMapResourceOwnership(FShaderMapResource_SharedCode* Resource)
{
	// Null once Shutdown() has detached the collection; a component released after that has no library left to take the resource.
	if (FShaderLibrariesCollection::Impl)
	{
		return FShaderLibrariesCollection::Impl->MoveShaderMapResourceOwnership(Resource);
	}
	return false;
}

// Singleton to defer the release of ShaderLibraryInstance components to the end of a frame.
class FDeferredShaderLibraryInstanceDeleter
{
	FCriticalSection Lock;
	FTSTicker::FDelegateHandle TickerHandle;
	TArray<FShaderLibraryInstancePriorityPair> ComponentsEnqueuedForRelease;
	bool bLeakEnqueues = false;

	// Called under Lock, possibly from a worker thread. The core ticker is safe to register with from any thread and ticks on the game thread after the frame-end sync, so the drain runs once the frame's RHI work is done with the shaders.
	void RegisterTicker()
	{
		if (!TickerHandle.IsValid())
		{
			TickerHandle = FTSTicker::GetCoreTicker().AddTicker(TEXT("FDeferredShaderLibraryInstanceDeleter"), 0.0f, [this](float)
			{
				Drain(true /* bAllowRenderStateRecreate */);
				return true;
			});
		}
	}

	// Called under Lock, only once shutdown has stopped waiting for a pinned caller: the RHI will be gone before anything could destroy these, so ownership is dropped instead of queued.
	void LeakComponents(TArrayView<FShaderLibraryInstancePriorityPair> InComponents)
	{
		for (FShaderLibraryInstancePriorityPair& Component : InComponents)
		{
			if (FShaderLibraryInstance* Leaked = Component.Value.Release())
			{
				UE_LOGF(LogShaderLibrary, Warning, "Leaking shader library component '%ls', released after shutdown stopped waiting for an in-flight operation", *Leaked->Library->GetName());
			}
		}
	}

	FDeferredShaderLibraryInstanceDeleter() = default;

public:
	FDeferredShaderLibraryInstanceDeleter(const FDeferredShaderLibraryInstanceDeleter&) = delete;
	FDeferredShaderLibraryInstanceDeleter& operator = (const FDeferredShaderLibraryInstanceDeleter&) = delete;

	void EnqueueRelease(FShaderLibraryInstancePriorityPair&& Component)
	{
		FScopeLock ScopeLock(&Lock);
		if (bLeakEnqueues)
		{
			LeakComponents(MakeArrayView(&Component, 1));
			return;
		}
		RegisterTicker();
		ComponentsEnqueuedForRelease.Add(MoveTemp(Component));
	}

	void EnqueueRelease(TArray<FShaderLibraryInstancePriorityPair>&& InComponents)
	{
		FScopeLock ScopeLock(&Lock);
		if (bLeakEnqueues)
		{
			LeakComponents(InComponents);
			return;
		}
		RegisterTicker();
		ComponentsEnqueuedForRelease.Append(MoveTemp(InComponents));
	}

	// false: shutdown flush, leaks in-use instances and returns their count.
	int32 Drain(bool bAllowRenderStateRecreate, bool bLeakFurtherEnqueues = false)
	{
		checkf(IsInGameThread(), TEXT("Shader library instances must be released on the game thread"));
		FScopeLock ScopeLock(&Lock);

		int32 NumLeaked = 0;
		TArray<FShaderLibraryInstancePriorityPair> ComponentsReadyForRelease;
		for (int32 Index = ComponentsEnqueuedForRelease.Num() - 1; Index >= 0; --Index)
		{
			if (ComponentsEnqueuedForRelease[Index].Value->CanTeardown())
			{
				ComponentsReadyForRelease.Add(MoveTemp(ComponentsEnqueuedForRelease[Index]));
				ComponentsEnqueuedForRelease.RemoveAtSwap(Index, 1, EAllowShrinking::No);
			}
			else if (!bAllowRenderStateRecreate)
			{
				const FShaderLibraryInstance* Inst = ComponentsEnqueuedForRelease[Index].Value.Release();
				UE_LOGF(LogShaderLibrary, Warning, "Leaking shader library instance '%ls' (ChunkId=%d, ActiveUses=%d) still in use at shutdown",
					*Inst->Library->GetName(), Inst->GetChunkId(), Inst->GetNumActiveUses());
				ComponentsEnqueuedForRelease.RemoveAtSwap(Index, 1, EAllowShrinking::No);
				++NumLeaked;
			}
		}

		if (!ComponentsReadyForRelease.IsEmpty())
		{
			// See whether the upcoming destruction could destroy any FRHIShaders.
			bool bAnyShaderWillBeDestroyed = false;
			if (bAllowRenderStateRecreate)
			{
				for (const FShaderLibraryInstancePriorityPair& Pair : ComponentsReadyForRelease)
				{
					if (const FShaderLibraryInstance* Inst = Pair.Value.Get())
					{
						if (Inst->HasAnyShaderRHICreated())
						{
							bAnyShaderWillBeDestroyed = true;
							break;
						}
					}
				}
			}

			auto DoUnload = [&ComponentsReadyForRelease]()
			{
				ComponentsReadyForRelease.Reset();
			};

			if (bAnyShaderWillBeDestroyed && UE::ShaderLibrary::GUnloadShaderLibraryWithRenderStateRecreate)
			{
				UE::ShaderLibrary::GUnloadShaderLibraryWithRenderStateRecreate(DoUnload);
			}
			else
			{
				DoUnload();
			}
		}

		// Set under the same lock as the drain above, so no enqueue can land between the two.
		bLeakEnqueues |= bLeakFurtherEnqueues;

		// Unregister once nothing is pending so idle frames cost nothing; the next enqueue registers again. The handle is cleared under Lock so an enqueue racing this drain re-registers.
		// RemoveTicker only blocks while another thread runs the delegate, and both the core ticker and Drain run on the game thread.
		if (ComponentsEnqueuedForRelease.IsEmpty() && TickerHandle.IsValid())
		{
			FTSTicker::RemoveTicker(TickerHandle);
			TickerHandle.Reset();
		}

		return NumLeaked;
	}

	static FDeferredShaderLibraryInstanceDeleter& Get()
	{
		static FDeferredShaderLibraryInstanceDeleter Instance;
		return Instance;
	}
};

void UE::ShaderLibrary::Private::FlushShaderLibraryInstanceReleases(bool bLeakFurtherReleases)
{
	const int32 NumLeaked = FDeferredShaderLibraryInstanceDeleter::Get().Drain(false /* bAllowRenderStateRecreate */, bLeakFurtherReleases);
	// Leftovers mean a library lookup raced shutdown.
	ensureMsgf(bLeakFurtherReleases || NumLeaked == 0, TEXT("%d shader library instance(s) still in use at shutdown, leaked"), NumLeaked);
}

// FNamedShaderLibrary methods

static void LogShaderLibraryInstanceState(const FShaderLibraryInstance* InLibraryInstance, const TCHAR* InLibraryName, const TCHAR* InStateInfo)
{
	UE_LOGF(LogShaderLibrary, Display, "Cooked Context: %ls %ls Shader Library %ls",
		InStateInfo, InLibraryInstance->Library->IsNativeLibrary() ? TEXT("Native Shared") : TEXT("Shared"), InLibraryName);
}

static void ReleaseOrMoveShaderMapResourcesBeforeClose(FShaderLibraryInstance& Instance)
{
	// Same gates as the deferred deleter: no lookup may hold a use on the instance, releasing RHI shaders needs the render state recreate bracket, and nothing runs once exit is requested since the deleter may be leaking instances by then.
	if (!IsInGameThread() || !Instance.CanTeardown() || IsEngineExitRequested())
	{
		return;
	}
	// Not expected: a game-thread wait under an FShaderWorkAdmissionScope ran a task that closes a library. Don't move here,
	// WaitShaderWorkDrained would wait for this thread's own scope; ~FShaderLibraryInstance moves at OnEndFrame.
	if (GShaderWorkGateEnabled && !ensureMsgf(UE::ShaderLibrary::Private::GShaderWorkAdmissionDepth == 0, TEXT("Shader library '%s' closed on the game thread inside an FShaderWorkAdmissionScope; its move is left to ~FShaderLibraryInstance"), *Instance.Library->GetName()))
	{
		return;
	}
	if (Instance.HasAnyShaderRHICreated() && UE::ShaderLibrary::GUnloadShaderLibraryWithRenderStateRecreate)
	{
		UE::ShaderLibrary::GUnloadShaderLibraryWithRenderStateRecreate([&Instance]() { Instance.ReleaseOrMoveShaderMapResources(); });
	}
	else
	{
		Instance.ReleaseOrMoveShaderMapResources();
	}
}

UE::ShaderLibrary::Private::FNamedShaderLibrary::~FNamedShaderLibrary()
{
	// The last reference can be dropped on any thread (e.g. by PakFileStateChangeInternal on a worker thread once
	// CloseLibrary has removed us from NamedLibrariesStack), so route the components through the deferred deleter
	// rather than destroying them inline. This mirrors CloseShaderCode and keeps the release on the game thread.
	for (const FShaderLibraryInstancePriorityPair& Component : Components)
	{
		if (const FShaderLibraryInstance* LibraryInstance = Component.Value.Get())
		{
			LogShaderLibraryInstanceState(LibraryInstance, *LibraryInstance->Library->GetName(), TEXT("Released"));
			ReleaseOrMoveShaderMapResourcesBeforeClose(*Component.Value);
			LibraryInstance->Library->OnCloseShaderCode();
		}
	}
	if (Components.Num() > 0)
	{
		FDeferredShaderLibraryInstanceDeleter::Get().EnqueueRelease(MoveTemp(Components));
	}
}

static FString PrintComponentChunkIds(const TConstArrayView<FShaderLibraryInstancePriorityPair>& InComponents)
{
	TStringBuilder<1024> OutString;
	for (const FShaderLibraryInstancePriorityPair& Component : InComponents)
	{
		if (OutString.Len() > 0)
		{
			OutString.Append(TEXT(", "));
		}
		OutString.Appendf(TEXT("%d"), Component.Value->GetChunkId());
	}
	return FString(OutString);
}

// At runtime, open shader code collection for specified shader platform. Returns true if new code was opened
bool UE::ShaderLibrary::Private::FNamedShaderLibrary::OpenShaderCode(const FString& ShaderCodeDir, FString const& Library, int32 ChunkId, int32 Priority)
{
	LLM_SCOPE(ELLMTag::Shaders);
	// check if any of the components has this content
	{
		FRWScopeLock ReadLock(ComponentsMutex, SLT_ReadOnly);
		for (const FShaderLibraryInstancePriorityPair& Component : Components)
		{
			if (Component.Value->HasContentFrom(ShaderCodeDir, Library))
			{
				// in this context, "false" means "no new library was opened"
				ensureMsgf(Component.Key == Priority,
					TEXT("Priority mismatch of shader library '%s' between new request (%d) and existing instance (%d)"),
					*Library, Priority, Component.Key);
				return false;
			}
		}
	}

	// Any shader library instance with a lower than default priority is expected to have its shadermaps resolved before requesting shaders to be created.
	// This is the case for shader libraries from on-demand containers since all IoChunks associated with their shadermaps need to be resolved before any CreateShader() requests are permitted.
	const bool bRequireResolvedShaderMaps = Priority < 0;
	FShaderLibraryInstance* LibraryInstance = FShaderLibraryInstance::Create(ShaderPlatform, ShaderCodeDir, Library, ChunkId, bRequireResolvedShaderMaps);
	if (LibraryInstance == nullptr)
	{
		UE_LOGF(LogShaderLibrary, Verbose, "Cooked Context: No Shared Shader Library for: %ls and native library not supported.", *Library);
		// PVS reports "The function was exited without releasing the 'LibraryInstance' pointer. A memory leak is possible", which is totally bogus here
		return false;
	}

	if (ChunkId != INDEX_NONE && LibraryInstance->GetNumShaders() == 0)
	{
		UE_LOGF(LogShaderLibrary, Display, "Not registering empty shader library '%ls' (chunk %d, 0 shaders); leaving the chunk id open for a populated container to claim.", *Library, ChunkId);
		FShaderLibraryInstancePriorityPair EmptyPair(Priority, LibraryInstance);
		FDeferredShaderLibraryInstanceDeleter::Get().EnqueueRelease(MoveTemp(EmptyPair));
		return false;
	}

	{
		FRWScopeLock WriteLock(ComponentsMutex, SLT_Write);

		// re-check that no one has added the same library while we were creating it. If so, delete ours
		bool bLostCreationRace = false;
		const FShaderLibraryInstance* ChunkIdCollision = nullptr;
		for (const FShaderLibraryInstancePriorityPair& Component : Components)
		{
			if (Component.Value->HasContentFrom(ShaderCodeDir, Library))
			{
				bLostCreationRace = true;
				break;
			}

			// A differently named component already owns this chunk id.
			// Suffixed libraries get an id mangled from the suffix hash, so two suffixes on the same base chunk can land on the same id, as can base chunk ids at or above kChunkIdSuffixOffsetRange.
			// Open/close no longer key on the id, but the PSO cache hookup diffs GetPresentChunks() by id, so a colliding component gets no Opened/Closed notification.
			// Monolithic libraries share INDEX_NONE by design.
			if (ChunkId != INDEX_NONE && Component.Value->GetChunkId() == ChunkId)
			{
				ChunkIdCollision = Component.Value.Get();
			}
		}

		if (!bLostCreationRace)
		{
			if (ChunkIdCollision)
			{
				UE_LOGF(LogShaderLibrary, Error, "Shader library '%ls' collides on chunk id %d with open library '%ls'", *Library, ChunkId, *ChunkIdCollision->Library->GetName());
			}

			LogShaderLibraryInstanceState(LibraryInstance, *Library, TEXT("Loaded"));

			// Insertion sort of new component by their priority.
			// This is mandatory because some shaders can be grouped across different IoChunks, some of which can be packaged into an IAD and a non-IAD container respectively.
			// When such shaders are requested from systems that don't handle deferred shader downloads (unlike IAD asset),
			// we need to ensure that shader is loaded from the non-IAD container, which is why they are assigned a higher priority.
			const int32 InsertIndex = Components.IndexOfByPredicate([Priority](const FShaderLibraryInstancePriorityPair& Entry) -> bool { return Priority > Entry.Key; });
			if (InsertIndex == INDEX_NONE)
			{
				Components.Emplace(FShaderLibraryInstancePriorityPair(Priority, LibraryInstance));
			}
			else
			{
				Components.Insert(FShaderLibraryInstancePriorityPair(Priority, LibraryInstance), InsertIndex);
			}

			// Log new set of component IDs if verbose logging is enabled
			UE_LOGF(LogShaderLibrary, Verbose, "OpenShaderCode('%ls'): Components=(%ls)", *Library, *PrintComponentChunkIds(Components));

			return true;
		}
	}

	// Defer deletion of the library instance to the game thread - the FShaderLibraryInstance destructor calls FlushRenderingCommands(), which must not run on a background thread.
	// Enqueue outside ComponentsMutex: the end-of-frame drain holds the deleter lock while taking ComponentsMutex (shadermap reparenting), so enqueueing under ComponentsMutex would invert that order and can deadlock.
	FShaderLibraryInstancePriorityPair Pair(Priority, LibraryInstance);
	FDeferredShaderLibraryInstanceDeleter::Get().EnqueueRelease(MoveTemp(Pair));

	// in this context, "false" means "no new library was opened"
	return false;
}

void UE::ShaderLibrary::Private::FNamedShaderLibrary::CloseShaderCode(const FString& ShaderCodeDir, FString const& Library, int32 ChunkId)
{
	LLM_SCOPE(ELLMTag::Shaders);

	FShaderLibraryInstancePriorityPair RemovedComponent;
	{
		FRWScopeLock WriteLock(ComponentsMutex, SLT_Write);
		for (int32 Index = 0; Index < Components.Num(); ++Index)
		{
			if (const FShaderLibraryInstance* LibraryInstance = Components[Index].Value.Get())
			{
				if (LibraryInstance->Library->GetName() == Library && LibraryInstance->GetChunkId() == ChunkId)
				{
					RemovedComponent = MoveTemp(Components[Index]);

					// Remove component. Ensure we preserve the order since non-IAD components need to be iterated before IAD components.
					Components.RemoveAt(Index);

					// Log new set of component IDs if verbose logging is enabled
					UE_LOGF(LogShaderLibrary, Verbose, "CloseShaderCode('%ls'): Components=(%ls)", *Library, *PrintComponentChunkIds(Components));

					break;
				}
			}
		}
	}

	if (const FShaderLibraryInstance* LibraryInstance = RemovedComponent.Value.Get())
	{
		LogShaderLibraryInstanceState(LibraryInstance, *Library, TEXT("Released"));

		// Move still-referenced shadermap resources to another library before the archive drops its preload data, so a create in the rest of this frame goes to the new library.
		ReleaseOrMoveShaderMapResourcesBeforeClose(*RemovedComponent.Value);

		// Give the FRHIShaderLibrary an opportunity to do cleanup before we unmount the pak file at the end of the frame.
		LibraryInstance->Library->OnCloseShaderCode();

		// Defer the actual deletion of the shader library instance to the end of a frame, since some RHI resources might still hold on to their shaders in the current frame.
		// Enqueue outside ComponentsMutex: the end-of-frame drain holds the deleter lock while taking ComponentsMutex (shadermap reparenting), so enqueueing under ComponentsMutex would invert that order and can deadlock.
		// This also means a remount of the same chunk can register a new instance before the old instance's OnCloseShaderCode runs; benign, since OnCloseShaderCode only touches the old instance's own preload state and still runs before the container unmounts, right after this delegate returns.
		FDeferredShaderLibraryInstanceDeleter::Get().EnqueueRelease(MoveTemp(RemovedComponent));
	}
}

void UE::ShaderLibrary::Private::FNamedShaderLibrary::ForEachShaderLibraryWithShaderMap(const FShaderHash& Hash, TFunctionRef<void(FShaderLibraryInstance* InLibraryInstance, int32 InShaderMapIndex)> InPerShaderMapCallback)
{
	FRWScopeLock ReadLock(ComponentsMutex, SLT_ReadOnly);

	for (const FShaderLibraryInstancePriorityPair& Instance : Components)
	{
		const int32 ShaderMapIndex = Instance.Value->Library->FindShaderMapIndex(Hash);
		if (ShaderMapIndex != INDEX_NONE)
		{
			InPerShaderMapCallback(Instance.Value.Get(), ShaderMapIndex);
		}
	}
}

bool UE::ShaderLibrary::Private::FNamedShaderLibrary::GatherShaderMapCopies(const FShaderHash& Hash, const FShaderLibraryInstance* SkipLibraryInstance, bool bForMove, FShaderMapCopies& OutCopies)
{
	FRWScopeLock ReadLock(ComponentsMutex, SLT_ReadOnly);

	for (const FShaderLibraryInstancePriorityPair& Instance : Components)
	{
		FShaderLibraryInstance* LibraryInstance = Instance.Value.Get();
		if (LibraryInstance == SkipLibraryInstance)
		{
			continue;
		}

		const int32 ShaderMapIndex = LibraryInstance->Library->FindShaderMapIndex(Hash);
		if (ShaderMapIndex == INDEX_NONE)
		{
			continue;
		}

		// Keep using a copy that already has a resource when it sorts before the first resident copy.
		// A resident copy with no resource still wins over a later on-demand copy that has one.
		// When moving ownership the copy is just another candidate.
		if (!bForMove && LibraryInstance->HasResource(ShaderMapIndex))
		{
			OutCopies.Reset();
			OutCopies.Add({ LibraryInstance->AcquireUse(), ShaderMapIndex });
			return true;
		}

		OutCopies.Add({ LibraryInstance->AcquireUse(), ShaderMapIndex });

		// A copy that needs no resolving is always usable and is what the first-match lookup returned before
		if (!LibraryInstance->RequiresResolvedShaderMaps())
		{
			break;
		}
	}

	return false;
}

FShaderLibraryInstance::FUseGuard UE::ShaderLibrary::Private::FNamedShaderLibrary::FindShaderLibraryForShader(const FShaderHash& Hash, int32& OutShaderIndex)
{
	FRWScopeLock ReadLock(ComponentsMutex, SLT_ReadOnly);

	for (const FShaderLibraryInstancePriorityPair& Instance : Components)
	{
		const int32 ShaderIndex = Instance.Value->Library->FindShaderIndex(Hash);
		if (ShaderIndex != INDEX_NONE)
		{
			OutShaderIndex = ShaderIndex;
			return Instance.Value->AcquireUse();
		}
	}
	return FShaderLibraryInstance::FUseGuard();
}

uint32 UE::ShaderLibrary::Private::FNamedShaderLibrary::GetShaderCount(void)
{
	FRWScopeLock ReadLock(ComponentsMutex, SLT_ReadOnly);

	int ShaderCount = 0;
	for (const FShaderLibraryInstancePriorityPair& Instance : Components)
	{
		ShaderCount += Instance.Value->Library->GetNumShaders();
	}
	return ShaderCount;
}

#if UE_SHADERLIB_WITH_INTROSPECTION
void UE::ShaderLibrary::Private::FNamedShaderLibrary::DumpLibraryContents(const FString& Prefix)
{
	FRWScopeLock ReadLock(ComponentsMutex, SLT_ReadOnly);

	int32 ComponentIdx = 0;
	for (const FShaderLibraryInstancePriorityPair& Instance : Components)
	{
		UE_LOGF(LogShaderLibrary, Display, "%lsComponent %d: Native=%ls Shaders: %d Name: %ls",
			*Prefix, ComponentIdx, Instance.Value->Library->IsNativeLibrary() ? TEXT("yes") : TEXT("no"), Instance.Value->GetNumShaders(), *Instance.Value->Library->GetName() );
		++ComponentIdx;
	}
}
#endif

FAutoConsoleCommandWithArgsAndOutputDevice GListShaderLibrariesCmd(
	TEXT("ListShaderLibraries"),
	TEXT("Spits out a csv table containing stats of all shader libraries"),
	FConsoleCommandWithArgsAndOutputDeviceDelegate::CreateStatic(
		[](const TArray<FString>& Params, FOutputDevice& Out)
		{
			auto Iter = [&](const FString& LogicalName, UE::ShaderLibrary::Private::FNamedShaderLibrary& NamedShaderLibrary)
			{
				FRWScopeLock ComponentReadLock(NamedShaderLibrary.ComponentsMutex, SLT_ReadOnly);
				for (const FShaderLibraryInstancePriorityPair& ShaderLibraryPair : NamedShaderLibrary.Components)
				{
					FShaderLibraryInstance* ShaderLibrary = ShaderLibraryPair.Value.Get();
					const FString& Name = ShaderLibrary->Library->GetName();
					const FString OwnerName = ShaderLibrary->Library->GetOwnerName().ToString();
					uint32 Id = ShaderLibrary->Library->GetId();
					int32 NumShaders = ShaderLibrary->GetNumShaders();
					int32 NumShaderMaps = ShaderLibrary->GetNumResources();
					uint32 LibrarySize = ShaderLibrary->GetSizeBytes();
					uint32 RHILibrarySize = ShaderLibrary->Library->GetSizeBytes();
					uint32 MapsSize = ShaderLibrary->GetShaderMapsSizeBytes();

					Out.Logf(TEXT("%s,%s,%s,%x,%d,%d,%.3f,%.3f,%.3f"),
						*Name,
						*LogicalName,
						*OwnerName,
						Id,
						NumShaders,
						NumShaderMaps,
						LibrarySize / 1024.f,
						RHILibrarySize / 1024.f,
						MapsSize / 1024.f
					);
				}
			};

			if (FShaderLibrariesCollection* Collection = FShaderLibrariesCollection::Impl)
			{
				Out.Logf(TEXT("ShaderLibraryName,LogicalName,OwnerName,Id,NumShaders,NumShaderMaps,LibrarySizeKb,RHILibrarySizeKb,ShaderMapsSizeKb"));
				Collection->IterateNamedShaderLibrariesSafe(Iter);
			}
			else
			{
				UE_LOGF(LogShaderLibrary, Warning, "ShaderLibrariesCollection is not available.");
			}
		}));
