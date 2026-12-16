// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnDemandInstallCache.h"
#include "DiskCacheGovernor.h"
#include "OnDemandConfig.h"
#include "OnDemandIoStore.h"
#include "OnDemandMisc.h"
#include "Statistics.h"

#include "Algo/Accumulate.h"
#include "Algo/Find.h"
#include "Algo/Sort.h"
#include "Algo/Transform.h"
#include "Async/Mutex.h"
#include "Async/MappedFileHandle.h"
#include "Async/SharedMutex.h"
#include "Async/UniqueLock.h"
#include "Async/SharedLock.h"
#include "Async/AsyncFileHandle.h"
#include "Async/Fundamental/Scheduler.h"
#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "HAL/IPlatformFileManagedStorageWrapper.h"
#include "HAL/PlatformFile.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Hash/CityHash.h"
#include "IO/IoChunkId.h"
#include "IO/IoChunkEncoding.h"
#include "IO/IoDispatcherConfig.h"
#include "IO/PlatformIoDispatcher.h"
#include "Logging/StructuredLog.h"
#include "IO/OnDemandError.h"
#include "Misc/App.h"
#include "Misc/DateTime.h"
#include "Misc/Paths.h"
#include "Misc/PathViews.h"
#include "Misc/ScopeExit.h"
#include "Misc/StringBuilder.h"
#include "Misc/Zip.h"
#include "Serialization/LargeMemoryWriter.h"
#include "String/ParseTokens.h"
#include "String/Split.h"
#include "Tasks/Task.h"
#include "Templates/Projection.h"
#include "ProfilingDebugging/CountersTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "ProfilingDebugging/IoStoreTrace.h"
#include "OnDemandHttpIoDispatcher.h"

#if !UE_BUILD_SHIPPING
#include "IO/OnDemandDevelopmentExtension.h"
#endif

#if WITH_IOSTORE_ONDEMAND_TESTS
#include "Logging/LogScopedVerbosityOverride.h"
#include "Misc/ScopedTemporaryDirectory.h"
#include "TestHarness.h"
#include "TestMacros/Assertions.h"
#include <catch2/generators/catch_generators.hpp>
#endif

#ifndef UE_ONDEMANDINSTALLCACHE_EXCLUSIVE_WRITE
#define UE_ONDEMANDINSTALLCACHE_EXCLUSIVE_WRITE (0)
#endif

#ifndef UE_ONDEMANDINSTALLCACHE_BAD_JOURNAL_VERSIONS
#define UE_ONDEMANDINSTALLCACHE_BAD_JOURNAL_VERSIONS EVersion::Invalid
#endif

#ifndef UE_ONDEMANDINSTALLCACHE_BAD_SNAPSHOT_VERSIONS
#define UE_ONDEMANDINSTALLCACHE_BAD_SNAPSHOT_VERSIONS EVersion::Invalid
#endif

#ifndef UE_ONDEMANDINSTALLCACHE_USE_MODTIME
#define UE_ONDEMANDINSTALLCACHE_USE_MODTIME (1)
#endif

#ifndef UE_IAD_DEBUG_CONSOLE_CMDS
#define UE_IAD_DEBUG_CONSOLE_CMDS (1 && !NO_CVARS && !UE_BUILD_SHIPPING)
#endif

// When enabled the install cache tracks its defrag progress and last write for debug displays such as the IAX debug HUD
#ifndef UE_IAD_CACHE_LAYOUT_DEBUG
#define UE_IAD_CACHE_LAYOUT_DEBUG !UE_BUILD_SHIPPING
#endif

namespace UE::IoStore
{
/*
 * Freeing space in a CAS
 *
 * Chunks are appended to the current block until it is full, and blocks are evicted oldest first by creation time.
 * Space is freed in three ways:
 *
 * - Purge (PurgeInternal) deletes whole blocks without referenced chunks, oldest first. Nothing is written.
 *
 * - Defrag (Defrag) frees the unreferenced part of blocks that also hold referenced chunks, for example when purging alone
 *   can't free enough. It moves the referenced chunks into the current block and deletes the blocks they came from. The
 *   moved chunks join the newest ones, so they are evicted after blocks that were newer than theirs. Eager defrag
 *   (EagerDefrag) does the same with the chunks an install uses from the oldest blocks, so they outlive the blocks around
 *   them.
 *
 * - Compaction (Compact, used by Prune) drops the chunks that are no longer needed, those of containers that are not
 *   kept, and keeps the order of eviction. It walks the blocks oldest first and rewrites the kept chunks into a block of
 *   its own (CompactionBlock), never the current block, dated by the blocks they came from. Data never moves past a block
 *   it keeps. Blocks with nothing kept are deleted, and a block is only rewritten once enough of it is dropped
 *   (PruneMinStaleRatio).
 *
 * So defrag keeps referenced chunks and makes them young, while compaction keeps every chunk still in use where it was.
 */

///////////////////////////////////////////////////////////////////////////////
TRACE_DECLARE_ATOMIC_INT_COUNTER(InstallCacheCompletionQueueCount, TEXT("IAX/InstallCache/CompletionQueued"));
TRACE_DECLARE_ATOMIC_INT_COUNTER(InstallCacheCompletionsByWorker, TEXT("IAX/InstallCache/CompletionsByWorker"));
TRACE_DECLARE_ATOMIC_INT_COUNTER(InstallCacheCompletionsInlineOversubscribed, TEXT("IAX/InstallCache/CompletionsInlineOversubscribed"));

CSV_DECLARE_CATEGORY_EXTERN(Iax);
CSV_DEFINE_STAT(Iax, InstallCacheCompletionsByWorker);
CSV_DEFINE_STAT(Iax, InstallCacheCompletionsInlineOversubscribed);

/** The priority the I/O dispatcher schedules chunk block decoding at, so install cache decoding runs and drains alongside it. */
static constexpr UE::Tasks::ETaskPriority InstallCacheCompletionTaskPriority = UE::Tasks::ETaskPriority::BackgroundNormal;

///////////////////////////////////////////////////////////////////////////////
namespace CVars
{
	static bool GIaxInstallCacheInlineCompletionWhenOversubscribed = true;
	static FAutoConsoleVariableRef CVar_IaxInstallCacheInlineCompletionWhenOversubscribed(
		TEXT("iax.InstallCacheInlineCompletionWhenOversubscribed"),
		GIaxInstallCacheInlineCompletionWhenOversubscribed,
		TEXT("Whether the I/O dispatcher thread completes queued install cache reads while the task scheduler is oversubscribed, ")
		TEXT("so readers that block task workers can't stall the completions they wait for")
	);

	static int32 GIaxInstallCacheCompletionWorkerCount = 4;
	static FAutoConsoleVariableRef CVar_IaxInstallCacheCompletionWorkerCount(
		TEXT("iax.InstallCacheCompletionWorkerCount"),
		GIaxInstallCacheCompletionWorkerCount,
		TEXT("Maximum number of tasks that decode and complete install cache reads at the same time (1-16)")
	);

	static bool GIoStoreOnDemandEnableDefrag = true;
	static FAutoConsoleVariableRef CVar_IoStoreOnDemandEnableDefrag(
		TEXT("iostore.EnableDefrag"),
		GIoStoreOnDemandEnableDefrag,
		TEXT("Whether to enable defrag when purging")
	);

#if DO_ENSURE
	static bool GIoStoreOnDemandVerifyReferencedChunksOnPurge = true;
#else
	static bool GIoStoreOnDemandVerifyReferencedChunksOnPurge = false;
#endif
	static FAutoConsoleVariableRef CVar_IoStoreOnDemandVerifyReferencedChunksOnPurge(
		TEXT("iostore.VerifyReferencedChunksOnPurge"),
		GIoStoreOnDemandVerifyReferencedChunksOnPurge,
		TEXT("Verify all referenced chunks are in the cache when purging")
	);

	static bool GIoStoreOnDemandVerifyCachedShaderChunks = true;
	static FAutoConsoleVariableRef CVar_IoStoreOnDemandVerifyCachedShaderChunks(
		TEXT("iostore.VerifyCachedShaderChunks"),
		GIoStoreOnDemandVerifyCachedShaderChunks,
		TEXT("Hash cached shader chunks when an install pins them and download again any that do not match")
	);

	static TAutoConsoleVariable<FString> CVar_IoStoreOnDemandEagerDefragBlockCount(
		TEXT("iostore.EagerDefragBlockCount"),
		FString(),
		TEXT("Format: 'CacheName1=2;CacheName2=3;...'")
	);

	static const TStaticArray<int32, EOnDemandInstallCasType::Count>& EagerDefragBlockCount()
	{
		auto GetFromCVar = []() -> TStaticArray<int32, EOnDemandInstallCasType::Count>
		{
			using namespace UE::String;

			TStaticArray<int32, EOnDemandInstallCasType::Count> ReturnValue(InPlace, -1);

			FString Str = CVar_IoStoreOnDemandEagerDefragBlockCount.GetValueOnAnyThread();
			ParseTokens(Str, TEXT(';'),
				[&ReturnValue](FStringView Token)
				{
					FStringView Key;
					FStringView Val;
					if (!SplitFirstChar(Token, TEXT('='), Key, Val))
					{
						UE_LOGFMT(LogIoStoreOnDemand, Error, "CVar iostore.EagerDefragBlockCount contains bad token: {Token}, skipping", Token);
						return;
					}

					EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;
					LexFromString(CasType, Key);
					if (CasType == EOnDemandInstallCasType::None)
					{
						UE_LOGFMT(LogIoStoreOnDemand, Error, "CVar iostore.EagerDefragBlockCount contains unknown EOnDemandInstallCasType: {Key}, skipping", Key);
						return;
					}

					int32 Count = 0;
					if (!LexTryParseString(Count, *TStringBuilder<16>(InPlace, Val))) // Needs a CStr, bleh
					{
						UE_LOGFMT(LogIoStoreOnDemand, Error, "CVar iostore.EagerDefragBlockCount contains non-numeric Count value: {Val}, skipping", Val);
						return;
					}

					ReturnValue[CasType] = Count;
				},
				EParseTokensOptions::SkipEmpty | EParseTokensOptions::Trim
			);

			return ReturnValue;
		};

		static const TStaticArray<int32, EOnDemandInstallCasType::Count> Values = GetFromCVar();
		return Values;
	}

	static TAutoConsoleVariable<FString> CVar_IoStoreOnDemandInstallCacheDiskQuota(
		TEXT("iostore.InstallCacheDiskQuota"),
		FString(),
		TEXT("Overrides [OnDemandInstall] <Prefix>.DiskQuota per install cache CAS type. Format: 'CasType1=Size;CasType2=Size;...', e.g. 'General=3264MB;MMap=1344MB'. ")
		TEXT("Sizes without a suffix are bytes. Read once when the install cache is created, and the -Iad.<Prefix>.DiskQuota= command line argument takes precedence. ")
		TEXT("A quota too small for the CAS's eager defrag blocks is ignored. ")
		TEXT("Keep each quota within the persistent storage category budget for its directory, or the category reports over budget. ")
		TEXT("Not for platforms using IndexedCacheStorage, which is sized from the ini quotas. On Windows, config rules that depend on the RHI apply too late to set it.")
	);

	static TStaticArray<int64, EOnDemandInstallCasType::Count> ParseInstallCacheDiskQuotas(FStringView Value)
	{
		using namespace UE::String;

		TStaticArray<int64, EOnDemandInstallCasType::Count> DiskQuotas(InPlace, int64(-1));

		ParseTokens(Value, TEXT(';'),
			[&DiskQuotas](FStringView Token)
			{
				FStringView CasTypeName;
				FStringView SizeValue;
				if (!SplitFirstChar(Token, TEXT('='), CasTypeName, SizeValue))
				{
					UE_LOGF(LogIoStoreOnDemand, Error, "CVar iostore.InstallCacheDiskQuota contains bad token '%.*ls', skipping", Token.Len(), Token.GetData());
					return;
				}

				EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;
				LexFromString(CasType, CasTypeName);
				if (CasType == EOnDemandInstallCasType::None)
				{
					UE_LOGF(LogIoStoreOnDemand, Error, "CVar iostore.InstallCacheDiskQuota contains unknown CAS type '%.*ls', skipping", CasTypeName.Len(), CasTypeName.GetData());
					return;
				}

				SizeValue = SizeValue.TrimStartAndEnd();
				const int64 DiskQuota = Config::ParseSizeParam(SizeValue);
				if (DiskQuota <= 0)
				{
					UE_LOGF(LogIoStoreOnDemand, Error, "CVar iostore.InstallCacheDiskQuota contains invalid size '%.*ls' for CAS type '%.*ls', skipping",
						SizeValue.Len(), SizeValue.GetData(), CasTypeName.Len(), CasTypeName.GetData());
					return;
				}

				DiskQuotas[CasType] = DiskQuota;
			},
			EParseTokensOptions::SkipEmpty | EParseTokensOptions::Trim
		);

		return DiskQuotas;
	}

	static const TStaticArray<int64, EOnDemandInstallCasType::Count>& InstallCacheDiskQuota()
	{
		static const TStaticArray<int64, EOnDemandInstallCasType::Count> Values = ParseInstallCacheDiskQuotas(CVar_IoStoreOnDemandInstallCacheDiskQuota.GetValueOnAnyThread());
		return Values;
	}

	static TAutoConsoleVariable<bool> CVar_UseCreationTimeForDefrag(
		TEXT("iostore.UseCreationTimeForDefrag"),
		true,
		TEXT("Defrag sorts by block creation time instead of fragmention ratio."),
		ECVF_SaveForNextBoot
	);

	static TAutoConsoleVariable<bool> CVar_ChunkCreationTimeTrackingEnabled(
		TEXT("iostore.ChunkCreationTimeTrackingEnabled"),
		false,
		TEXT("If disabled, disables tracking. Read once at startup."),
		ECVF_SaveForNextBoot
	);

	// Captured once at first call.
	static bool ChunkCreationTimeTrackingEnabled()
	{
		static const bool Value = CVar_ChunkCreationTimeTrackingEnabled.GetValueOnAnyThread();
		return Value;
	}

	static TAutoConsoleVariable<bool> CVar_PlatformIoEnabled(
		TEXT("iax.PlatformIoEnabled"),
		false,
		TEXT("When enabled, use the platform I/O dispatcher for reading data from disk."),
		ECVF_SaveForNextBoot
	);

	static bool IsPlatformIoEnabled()
	{
		static const bool Value = CVar_PlatformIoEnabled.GetValueOnAnyThread();
		return IsPlatformIoDispatcherEnabled() && Value;
	}

	static TAutoConsoleVariable<FString> CVar_InstallCacheBuildVersion(
		TEXT("iostore.InstallCacheBuildVersion"),
		FString(),
		TEXT("Build version a CAS is pruned for, FApp::GetBuildVersion() if empty. A prune is pending in each CAS until it has been pruned for this version. Read once when the install cache starts, so set it in an ini or on the command line."),
		ECVF_ReadOnly
	);
}

///////////////////////////////////////////////////////////////////////////////
/** Hash of the running build's version, never 0, which stands for a CAS that has never recorded one. */
static uint64 GetInstallCacheBuildVersion()
{
	static const uint64 BuildVersion = []() -> uint64
	{
		FString Version = CVars::CVar_InstallCacheBuildVersion.GetValueOnAnyThread();
		if (Version.IsEmpty())
		{
			Version = FApp::GetBuildVersion();
		}

		const FTCHARToUTF8 Utf8Version(*Version);
		const uint64 Hash = CityHash64(Utf8Version.Get(), Utf8Version.Length());
		return Hash != 0 ? Hash : 1;
	}();
	return BuildVersion;
}

///////////////////////////////////////////////////////////////////////////////
double ToKiB(uint64 Value)
{
	return double(Value) / 1024.0;
}

///////////////////////////////////////////////////////////////////////////////
double ToMiB(uint64 Value)
{
	return double(Value) / 1024.0 / 1024.0;
}

///////////////////////////////////////////////////////////////////////////////
// Encode (ChunkCreationTicks - BlockCreationTicks) into a signed int16 measured
// in TicksPerUnit increments. Saturates at INT16_MIN/INT16_MAX rather than
// overflowing.
static int16 EncodeChunkCreationDelta(int64 ChunkCreationTicks, int64 BlockCreationTicks, int64 TicksPerUnit)
{
	if (TicksPerUnit <= 0)
	{
		return 0;
	}

	const int64 DeltaTicks = ChunkCreationTicks - BlockCreationTicks;
	// Bias toward zero on division so positive and negative deltas clamp
	// symmetrically (truncation toward zero is the default for signed integer
	// division in C++, which is what we want).
	const int64 Units = DeltaTicks / TicksPerUnit;
	const int64 UnitsMax = std::numeric_limits<int16>::max();
	const int64 UnitsMin = std::numeric_limits<int16>::min() + 1; // Reserve std::numeric_limits<int16>::min() for invalid timestamps

	if (Units > UnitsMax)
	{
		return UnitsMax;
	}
	if (Units < UnitsMin)
	{
		return UnitsMin;
	}
	return static_cast<int16>(Units);
}

static constexpr const int16 InvalidChunkCreationDelta = std::numeric_limits<int16>::min();

// Largest disk quota that can be set at runtime (1 PiB), far beyond any disk
static constexpr uint64 MaxRuntimeDiskQuota = 1ull << 50;

static int64 DecodeChunkCreationDelta(int16 Units, int64 BlockCreationTicks, int64 TicksPerUnit)
{
	if (TicksPerUnit <= 0)
	{
		return 0;
	}

	return BlockCreationTicks + int64(Units) * TicksPerUnit;
}

///////////////////////////////////////////////////////////////////////////////
using FUniqueFileHandle				= TUniquePtr<IFileHandle>;
using FSharedFileHandle				= TSharedPtr<IFileHandle>;

using FSharedAsyncFileHandle		= TSharedPtr<IAsyncReadFileHandle>;
using FWeakAsyncFileHandle			= TWeakPtr<IAsyncReadFileHandle>;

using FSharedMappedFileHandle		= TSharedPtr<IMappedFileHandle>;
using FSharedMappedFileHandleRef	= TSharedRef<IMappedFileHandle>;
using FWeakMappedFileHandle			= TWeakPtr<IMappedFileHandle>;

///////////////////////////////////////////////////////////////////////////////
class FSharedMappedFileHandleProxy final : public IMappedFileHandle
{
public:
	FSharedMappedFileHandleProxy(EOnDemandInstallCasType InCasType, FSharedMappedFileHandleRef&& InSharedMappedFileHandle)
		: IMappedFileHandle(InSharedMappedFileHandle->GetFileSize())
		, SharedMappedFileHandle(MoveTemp(InSharedMappedFileHandle))
		, CasType(InCasType)
	{}

	virtual IMappedFileRegion* MapRegion(int64 Offset = 0, int64 BytesToMap = MAX_int64, FFileMappingFlags Flags = EMappedFileFlags::ENone) override
	{
		// GetFileSize() is the size when the file was opened. Some platforms use current file size instead, so enforce BytesToMap < GetFileSize() here.
		check(Offset < GetFileSize()); // don't map zero bytes and don't map off the end of the file
		BytesToMap = FMath::Min<int64>(BytesToMap, GetFileSize() - Offset);
		check(BytesToMap > 0); // don't map zero bytes

		if (EnumHasAnyFlags(Flags.Flags, EMappedFileFlags::EFileWritable))
		{
			FOnDemandInstallCacheStats::OnReadCompleted(CasType, EIoErrorCode::ReadError, 0);

			// Only allow read access through the mapped handle.
			checkf(false, TEXT("Writes to the OnDeamnd cache are only allowed from the OnDemandContentInstaller!"));
			return nullptr;
		}

		IMappedFileRegion* Region = SharedMappedFileHandle->MapRegion(Offset, BytesToMap, Flags);

		FOnDemandInstallCacheStats::OnReadCompleted(CasType, Region ? EIoErrorCode::Ok : EIoErrorCode::ReadError, BytesToMap);

		return Region;
	}

	virtual void Flush() override
	{
		SharedMappedFileHandle->Flush();
	}

private:
	FSharedMappedFileHandleRef SharedMappedFileHandle;
	EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;
};

///////////////////////////////////////////////////////////////////////////////
struct FCasBlockId
{
	FCasBlockId() = default;
	explicit FCasBlockId(uint32 InId)
		: Id(InId) { }

	bool IsValid() const { return Id != 0; }

	friend inline bool operator==(FCasBlockId LHS, FCasBlockId RHS)
	{
		return LHS.Id == RHS.Id;
	}

	friend inline uint32 GetTypeHash(FCasBlockId BlockId)
	{
		return GetTypeHash(BlockId.Id);
	}

	friend FArchive& operator<<(FArchive& Ar, FCasBlockId& BlockId)
	{
		Ar << BlockId.Id;
		return Ar;
	}

	static const FCasBlockId Invalid;

	uint32 Id = 0;
};

const FCasBlockId FCasBlockId::Invalid = FCasBlockId();

///////////////////////////////////////////////////////////////////////////////
struct FCasLocation
{
	bool IsValid() const { return BlockId.IsValid() && BlockOffset != MAX_uint32; }

	friend inline bool operator==(FCasLocation LHS, FCasLocation RHS)
	{
		return LHS.BlockId == RHS.BlockId && LHS.BlockOffset == RHS.BlockOffset;
	}

	friend inline uint32 GetTypeHash(FCasLocation Loc)
	{
		return HashCombine(GetTypeHash(Loc.BlockId), GetTypeHash(Loc.BlockOffset));
	}

	friend FArchive& operator<<(FArchive& Ar, FCasLocation& Loc)
	{
		Ar << Loc.BlockId;
		Ar << Loc.BlockOffset;
		return Ar;
	}

	static const FCasLocation Invalid;

	FCasBlockId	BlockId;
	uint32		BlockOffset = MAX_uint32;
};

const FCasLocation FCasLocation::Invalid = FCasLocation();

///////////////////////////////////////////////////////////////////////////////
struct FCasMetadata
{
	bool IsValid() const { return RelativeCreationTime != InvalidChunkCreationDelta; }

	friend FArchive& operator<<(FArchive& Ar, FCasMetadata& Metadata)
	{
		Ar << Metadata.RelativeCreationTime;
		return Ar;
	}

	int16 RelativeCreationTime = InvalidChunkCreationDelta;
};

///////////////////////////////////////////////////////////////////////////////
struct FCasBlockInfo
{
	// Size on Disk
	uint64	FileSize = 0;
	// Size of data with valid CAS locations (<= FileSize)
	uint64	UsedSize = 0;
	// Size of data reffed by content handles (<= UsedSize)
	uint64	RefSize = 0;

	int64	CreationTime = 0;
	// The block has open file or mapped handles. An MMap CAS block can't be deleted or defragmented while it does.
	bool	bHasOpenHandles = false;
};

using FCasBlockInfoMap = TMap<FCasBlockId, FCasBlockInfo>;

///////////////////////////////////////////////////////////////////////////////
struct FCasJournal
{
	enum class EVersion : uint32
	{
		Invalid = 0,
		Initial,

		FixSwitchBuild,
		AddMetadata,
		AddDedicatedBlock,
		// Entries may use EOnDemandInstallCasType::GfpCache. Older builds must reject the journal rather than index by it.
		AddGfpCacheType,
		// Entries may use EOnDemandInstallCasType::GfpSharedCache. Older builds must reject the journal rather than index by it.
		AddGfpSharedCacheType,
		// Entries may set a CAS's disk quota. Older builds must reject the journal rather than keep the configured quota.
		AddDiskQuota,
		// Entries may record the build a CAS was last pruned for. Older builds must reject the journal rather than drop it.
		AddBuildVersion,

		LatestPlusOne,
		Latest = LatestPlusOne - 1
	};

	enum class EErrorCode : uint32
	{
		None = 0,
		Simulated = 1,
		DefragOutOfDiskSpace = 2,
		DefragHashMismatch = 3
	};

	struct FHeader
	{
		static const inline uint8 MagicSequence[16] = { 'C', 'A', 'S', 'J', 'O', 'U', 'R', 'N', 'A', 'L', 'H', 'E', 'A', 'D', 'E', 'R' };

		bool			IsValid() const;
		static int64	Size() { return sizeof(FHeader); }

		uint8		Magic[16] = { 0 };
		EVersion	Version = EVersion::Invalid;
		uint8		Pad[12] = { 0 };
	};
	static_assert(sizeof(FHeader) == 32);

	struct FFooter
	{
		static const inline uint8 MagicSequence[16] = { 'C', 'A', 'S', 'J', 'O', 'U', 'R', 'N', 'A', 'L', 'F', 'O', 'O', 'T', 'E', 'R' };

		bool			IsValid() const;
		static int64	Size() { return sizeof(FFooter); }

		uint8 Magic[16] = { 0 };
	};
	static_assert(sizeof(FFooter) == 16);

	struct FEntry
	{
		enum class EType : uint8
		{
			None = 0,
			ChunkLocation,
			BlockCreated,
			BlockDeleted,
			BlockAccess,
			CriticalError,
			BlockModification,
			DiskQuota,
			BuildVersion,
			// New values must be added at the end
		};

		enum class EBlockFlags : uint8
		{
			None			= 0,
			// The block becomes the one being appended to. Absent on a block written complete in one go.
			CurrentBlock	= 1 << 0,
		};

		struct FChunkLocation
		{
			EType					Type = EType::ChunkLocation;
			EOnDemandInstallCasType	CasType = EOnDemandInstallCasType::General;
			FCasMetadata			CasMetadata;
			FCasLocation			CasLocation;
			FCasAddr				CasAddr;
		};
		static_assert(sizeof(FChunkLocation) == 24);

		struct FBlockOperation
		{
			EType					Type = EType::None;
			EOnDemandInstallCasType	CasType = EOnDemandInstallCasType::General;
			// Zero in journals written before EVersion::AddDedicatedBlock, which matches the legacy behaviour where
			// every created block became the current block.
			EBlockFlags				Flags = EBlockFlags::None;
			uint8					Pad[1] = { 0 };
			FCasBlockId				BlockId;
			int64					UtcTicks = 0;
			uint8					Pad1[8] = { 0 };
		};
		static_assert(sizeof(FBlockOperation) == 24);

		struct FCriticalError
		{
			EType					Type = EType::CriticalError;
			EOnDemandInstallCasType	CasType = EOnDemandInstallCasType::General;
			uint8					Pad[2] = { 0 };
			EErrorCode				ErrorCode = EErrorCode::None;
			uint8					Pad1[16] = { 0 };
		};
		static_assert(sizeof(FCriticalError) == 24);

		/** A disk quota set at runtime, which replaces the configured DiskQuota on the next start. 0 returns to the configured one. */
		struct FDiskQuota
		{
			EType					Type = EType::DiskQuota;
			EOnDemandInstallCasType	CasType = EOnDemandInstallCasType::General;
			uint8					Pad[6] = { 0 };
			uint64					DiskQuota = 0;
			uint8					Pad1[8] = { 0 };
		};
		static_assert(sizeof(FDiskQuota) == 24);

		/** The build the CAS was last pruned for, a hash of the build version. A prune is pending while it differs from the running build's. */
		struct FBuildVersion
		{
			EType					Type = EType::BuildVersion;
			EOnDemandInstallCasType	CasType = EOnDemandInstallCasType::General;
			uint8					Pad[6] = { 0 };
			uint64					BuildVersion = 0;
			uint8					Pad1[8] = { 0 };
		};
		static_assert(sizeof(FBuildVersion) == 24);

		union
		{
			FChunkLocation	ChunkLocation;
			FBlockOperation	BlockOperation;
			FCriticalError	CriticalError;
			FDiskQuota		DiskQuota;
			FBuildVersion	BuildVersion;
		};

		EType			Type() const { return *reinterpret_cast<const EType*>(this); }
		EOnDemandInstallCasType CasType() const
		{
			const uint8* pThis = reinterpret_cast<const uint8*>(this);
			return *reinterpret_cast<const EOnDemandInstallCasType*>(pThis + sizeof(EType));
		}
		static int64	Size() { return sizeof(FEntry); }

		FEntry() {}
	};
	static_assert(sizeof(FEntry) == 24);

	struct FTransaction
	{
		void			ChunkLocation(const FCasLocation& Location, const FCasAddr& Addr, FCasMetadata Metadata);
		void			BlockCreated(FCasBlockId BlockId, int64 UtcTicks, FEntry::EBlockFlags Flags = FEntry::EBlockFlags::CurrentBlock);
		void			BlockDeleted(FCasBlockId BlockId, int64 UtcTicks);
		void			CriticalError(FCasJournal::EErrorCode ErrorCode);
		void			DiskQuota(uint64 InDiskQuota);
		void			BuildVersion(uint64 InBuildVersion);

		int32			EntryCount() const { return IntCastChecked<int32>(EntryData.Num() / FEntry::Size()); }

	private:
		template <typename EntryType>
		void AddEntry(const EntryType& Entry)
		{
			static_assert(sizeof(EntryType) == sizeof(FEntry));
			EntryData.Append(reinterpret_cast<const uint8*>(&Entry), int32(sizeof(EntryType)));
		}
		
	public:

		FString					JournalFile;
		/** Serialized entry data, written to the journal verbatim. The footer is appended to this on commit. */
		TArray<uint8>			EntryData;
		EOnDemandInstallCasType	CasType = EOnDemandInstallCasType::General;
	};

	using FEntryHandler = TFunction<FResult(const FEntry&)>;

	static FResult			Replay(const FString& JournalFile, FEntryHandler&& Handler);
	static bool				IsOutOfDate(const FString& JournalFile);
	static FResult			Create(const FString& JournalFile);
	static FTransaction		Begin(EOnDemandInstallCasType InCasType, FString&& JournalFile);
	static FTransaction		Begin(EOnDemandInstallCasType InCasType, const FString& JournalFile) { return Begin(InCasType, FString(JournalFile)); }
	static FResult			Commit(FTransaction&& Transaction);
	static FResult			Commit(FTransaction&& Transaction, uint64& OutByteCount, uint32& OutOpCount);
};
ENUM_CLASS_FLAGS(FCasJournal::FEntry::EBlockFlags)

///////////////////////////////////////////////////////////////////////////////
static const TCHAR* GetErrorText(FCasJournal::EErrorCode ErrorCode)
{
	switch (ErrorCode)
	{
	case FCasJournal::EErrorCode::None:
		return TEXT("None");
	case FCasJournal::EErrorCode::Simulated:
		return TEXT("Simulated error");
	case FCasJournal::EErrorCode::DefragOutOfDiskSpace:
		return TEXT("Defrag failed due to out of disk space");
	case FCasJournal::EErrorCode::DefragHashMismatch:
		return TEXT("Found corrupt chunk while defragging");
	}

	return TEXT("Unknown");
}

///////////////////////////////////////////////////////////////////////////////
bool FCasJournal::FHeader::IsValid() const
{
	if (FMemory::Memcmp(&Magic, &FHeader::MagicSequence, sizeof(FHeader::MagicSequence)) != 0)
	{
		return false;
	}

	if (static_cast<uint32>(Version) > static_cast<uint32>(EVersion::Latest))
	{
		return false;
	}

	// Versions that can no longer be loaded. The cache must be dropped instead.
	const EVersion BadVersions[] = { UE_ONDEMANDINSTALLCACHE_BAD_JOURNAL_VERSIONS };
	for (EVersion BadVersion : BadVersions)
	{
		if (Version == BadVersion)
		{
			return false;
		}
	}

	return true;
}

bool FCasJournal::FFooter::IsValid() const
{
	return FMemory::Memcmp(Magic, FFooter::MagicSequence, sizeof(FFooter::MagicSequence)) == 0;
}

/**
 * Whether the journal on disk was written by an older version and has to be recreated.
 */
bool FCasJournal::IsOutOfDate(const FString& JournalFile)
{
	IPlatformFile& Ipf = FPlatformFileManager::Get().GetPlatformFile();

	FFileOpenResult OpenReadResult = Ipf.OpenRead(*JournalFile, IPlatformFile::EOpenReadFlags::None);
	if (OpenReadResult.HasError())
	{
		return false;
	}

	TUniquePtr<IFileHandle> FileHandle = OpenReadResult.StealValue();

	FHeader Header;
	if ((FileHandle->Read(reinterpret_cast<uint8*>(&Header), FHeader::Size()) == false) || (Header.IsValid() == false))
	{
		return false;
	}

	// IsValid() already rejects anything newer than Latest
	return Header.Version != EVersion::Latest;
}

FResult FCasJournal::Replay(const FString& JournalFile, FEntryHandler&& Handler)
{
	using namespace UE::IoStore::OnDemand;

	IPlatformFile& Ipf = FPlatformFileManager::Get().GetPlatformFile();

	if (Ipf.FileExists(*JournalFile) == false)
	{
		return MakeJournalError(ECasErrorCode::ReplayJournalFailed, EIoErrorCode::NotFound, FString::Printf(TEXT("Failed to find '%s'"), *JournalFile));
	}

	FFileOpenResult OpenReadResult = Ipf.OpenRead(*JournalFile, IPlatformFile::EOpenReadFlags::None);
	if (OpenReadResult.HasError())
	{
		return MakeJournalError(ECasErrorCode::ReplayJournalFailed, EIoErrorCode::FileOpenFailed, FString::Printf(TEXT("Failed to open '%s'"), *JournalFile), OpenReadResult.StealError());
	}

	TUniquePtr<IFileHandle> FileHandle = OpenReadResult.StealValue();

	FHeader Header;
	if ((FileHandle->Read(reinterpret_cast<uint8*>(&Header), FHeader::Size()) == false) || (Header.IsValid() == false))
	{
		return MakeJournalError(ECasErrorCode::ReplayJournalFailed, EIoErrorCode::ReadError, FString::Printf(TEXT("Failed to validate journal header in '%s'"), *JournalFile));
	}

	const int64 FileSize = FileHandle->Size();
	const int64 EntryCount = (FileSize - FHeader::Size() - FFooter::Size()) / FEntry::Size();

	if (EntryCount < 0)
	{
		return MakeJournalError(ECasErrorCode::ReplayJournalFailed, EIoErrorCode::FileCorrupt, FString::Printf(TEXT("Invalid journal file '%s'"), *JournalFile));
	}

	if (EntryCount == 0)
	{
		return MakeValue();
	}

	const int64 FooterPos = FileSize - FFooter::Size();
	if (FooterPos < 0)
	{
		return MakeJournalError(ECasErrorCode::ReplayJournalFailed, EIoErrorCode::FileCorrupt, FString::Printf(TEXT("Invalid journal footer in '%s'"), *JournalFile));
	}

	const int64 EntriesPos = FileHandle->Tell();
	if (FileHandle->Seek(FooterPos) == false)
	{
		return MakeJournalError(ECasErrorCode::ReplayJournalFailed, EIoErrorCode::FileSeekFailed, FString::Printf(TEXT("Failed to seek to footer offset %" INT64_FMT " in '%s'"), FooterPos, *JournalFile));
	}

	FFooter Footer;
	if ((FileHandle->Read(reinterpret_cast<uint8*>(&Footer), FFooter::Size()) == false) || (Footer.IsValid() == false))
	{
		return MakeJournalError(ECasErrorCode::ReplayJournalFailed, EIoErrorCode::ReadError, FString::Printf(TEXT("Failed to validate journal footer in '%s'"), *JournalFile));
	}

	if (FileHandle->Seek(EntriesPos) == false)
	{
		return MakeJournalError(ECasErrorCode::ReplayJournalFailed, EIoErrorCode::FileSeekFailed, FString::Printf(TEXT("Failed to seek to entries offset %" INT64_FMT " in '%s'"), EntriesPos, *JournalFile));
	}

	TArray<FEntry> Entries;
	Entries.SetNumZeroed(IntCastChecked<int32>(EntryCount));

	if (FileHandle->Read(reinterpret_cast<uint8*>(Entries.GetData()), FEntry::Size() * EntryCount) == false)
	{
		return MakeJournalError(ECasErrorCode::ReplayJournalFailed, EIoErrorCode::ReadError, FString::Printf(TEXT("Failed to read journal entries in '%s'"), *JournalFile));
	}

	if (Header.Version < EVersion::AddMetadata)
	{
		for (FEntry& Entry : Entries)
		{
			if (Entry.Type() == FEntry::EType::ChunkLocation)
			{
				Entry.ChunkLocation.CasMetadata = FCasMetadata{};
			}
		}
	}

	if (Header.Version < EVersion::AddDedicatedBlock)
	{
		// Dedicated blocks did not exist yet, so every block these entries created became the current one
		for (FEntry& Entry : Entries)
		{
			if (Entry.Type() == FEntry::EType::BlockCreated)
			{
				Entry.BlockOperation.Flags |= FEntry::EBlockFlags::CurrentBlock;
			}
		}
	}

	UE_LOGF(LogIoStoreOnDemand, Log, "Replaying %" INT64_FMT " CAS journal entries of total %.2lf KiB from '%ls'",
		EntryCount, ToKiB(FEntry::Size() * EntryCount), *JournalFile);

	for (const FEntry& Entry : Entries)
	{
		if (Entry.Type() == FEntry::EType::CriticalError)
		{
			const FEntry::FCriticalError& Error = Entry.CriticalError;
			UE_LOGF(LogIoStoreOnDemand, Warning, "Found critical error entry '%ls' (%d) in journal '%ls'",
				GetErrorText(Error.ErrorCode), EnumToUnderlyingType(Error.ErrorCode), *JournalFile);

			// We append "critical error" entries to the journal when we endup in an unrecoverable error state. This will cause the cache to be reset
			// at startup
			return MakeJournalError(ECasErrorCode::ReplayJournalFailed, EIoErrorCode::InvalidCode, FString::Printf(TEXT("Found critical error journal entry in '%s'"), *JournalFile));
		}

		FResult HandlerResult = Handler(Entry);
		if (HandlerResult.HasError())
		{
			return HandlerResult;
		}
	}

	return MakeValue();
}

FResult FCasJournal::Create(const FString& JournalFile)
{
	using namespace UE::IoStore::OnDemand;

	IPlatformFile& Ipf = FPlatformFileManager::Get().GetPlatformFile();
	Ipf.DeleteFile(*JournalFile);

	FFileOpenResult OpenWriteResult(Ipf.OpenWrite(*JournalFile, IPhysicalPlatformFile::EOpenWriteFlags::None));
	if (OpenWriteResult.HasError())
	{
		return MakeJournalError(
			ECasErrorCode::CreateJournalFailed, EIoErrorCode::FileOpenFailed, 
			FString::Printf(TEXT("Failed to create journal '%s'"), *JournalFile),
			OpenWriteResult.StealError());
	}

	TUniquePtr<IFileHandle> FileHandle = OpenWriteResult.StealValue();

	FHeader Header;
	FMemory::Memcpy(&Header.Magic, &FHeader::MagicSequence, sizeof(FHeader::MagicSequence));
	Header.Version = EVersion::Latest;

	if (FileHandle->Write(reinterpret_cast<uint8*>(&Header), FHeader::Size()) == false)
	{
		return MakeJournalError(ECasErrorCode::CreateJournalFailed, EIoErrorCode::WriteError, FString::Printf(TEXT("Failed to write journal header in '%s'"), *JournalFile));
	}

	FFooter Footer;
	FMemory::Memcpy(&Footer.Magic, &FFooter::MagicSequence, sizeof(FFooter::MagicSequence));
	if (FileHandle->Write(reinterpret_cast<uint8*>(&Footer), FFooter::Size()) == false)
	{
		return MakeJournalError(ECasErrorCode::CreateJournalFailed, EIoErrorCode::WriteError, FString::Printf(TEXT("Failed to write journal footer in '%s'"), *JournalFile));
	}

	return MakeValue();
}

FCasJournal::FTransaction FCasJournal::Begin(EOnDemandInstallCasType InCasType, FString&& JournalFile)
{
	return FTransaction
	{
		.JournalFile = MoveTemp(JournalFile),
		.CasType = InCasType
	};
}

FResult FCasJournal::Commit(FTransaction&& Transaction, uint64& OutByteCount, uint32& OutOpCount)
{
	using namespace UE::IoStore::OnDemand;

	OutByteCount = 0;
	OutOpCount = 0;

	if (Transaction.EntryData.IsEmpty())
	{
		return MakeValue();
	}

	IPlatformFile& Ipf = FPlatformFileManager::Get().GetPlatformFile();

	// Validate header and footer
	{
		FFileOpenResult OpenReadResult = Ipf.OpenRead(*Transaction.JournalFile, IPlatformFile::EOpenReadFlags::None);
		if (OpenReadResult.HasError())
		{
			FResult Result = MakeJournalError(
				ECasErrorCode::CommitJournalFailed, EIoErrorCode::FileOpenFailed, 
				FString::Printf(TEXT("Failed to open journal '%s'"), *Transaction.JournalFile),
				OpenReadResult.StealError());
			FOnDemandInstallCacheStats::OnJournalCommit(Transaction.CasType, Result, 0);
			return Result;
		}

		TUniquePtr<IFileHandle> FileHandle = OpenReadResult.StealValue();

		const int64 FileSize = FileHandle->Size();
		if (FileSize < FHeader::Size())
		{
			FResult Result = MakeJournalError(
				ECasErrorCode::CommitJournalFailed, EIoErrorCode::FileCorrupt, FString::Printf(TEXT("Failed to validate journal header in '%s'"), *Transaction.JournalFile));
			FOnDemandInstallCacheStats::OnJournalCommit(Transaction.CasType, Result, 0);
			return Result;
		}

		FHeader Header;
		if ((FileHandle->Read(reinterpret_cast<uint8*>(&Header), FHeader::Size()) == false) || (Header.IsValid() == false))
		{
			FResult Result = MakeJournalError(
				ECasErrorCode::CommitJournalFailed, EIoErrorCode::ReadError, FString::Printf(TEXT("Failed to validate journal header in '%s'"), *Transaction.JournalFile));
			FOnDemandInstallCacheStats::OnJournalCommit(Transaction.CasType, Result, 0);
			return Result;
		}

		const int64 FooterPos = FileSize - FFooter::Size();
		if (FileHandle->Seek(FooterPos) == false)
		{
			FResult Result = MakeJournalError(
				ECasErrorCode::CommitJournalFailed, EIoErrorCode::FileSeekFailed, FString::Printf(TEXT("Failed to validate journal footer in '%s'"), *Transaction.JournalFile));
			FOnDemandInstallCacheStats::OnJournalCommit(Transaction.CasType, Result, 0);
			return Result;
		}

		FFooter Footer;
		if ((FileHandle->Read(reinterpret_cast<uint8*>(&Footer), FFooter::Size()) == false) || (Footer.IsValid() == false))
		{
			FResult Result = MakeJournalError(
				ECasErrorCode::CommitJournalFailed, EIoErrorCode::ReadError, FString::Printf(TEXT("Found to validate journal footer in '%s'"), *Transaction.JournalFile));
			FOnDemandInstallCacheStats::OnJournalCommit(Transaction.CasType, Result, 0);
			return Result;
		}
	}

	// Append entries
	{
		FFileOpenResult			OpenWriteResult(Ipf.OpenWrite(*Transaction.JournalFile, IPhysicalPlatformFile::EOpenWriteFlags::Append));
		TUniquePtr<IFileHandle>	FileHandle = OpenWriteResult.HasValue() ? OpenWriteResult.StealValue() : nullptr;
		const int64				FileSize = FileHandle.IsValid() ? FileHandle->Size() : -1;
		const int64				EntriesPos = FileSize > 0 ? FileSize - FFooter::Size() : -1;

		if (EntriesPos < 0)
		{
			FResult Result = MakeJournalError(
				ECasErrorCode::CommitJournalFailed, EIoErrorCode::FileOpenFailed, 
				FString::Printf(TEXT("Failed to open journal '%s'"), *Transaction.JournalFile),
				OpenWriteResult.HasError() ? OpenWriteResult.StealError() : FFileSystemError(FString()));
			FOnDemandInstallCacheStats::OnJournalCommit(Transaction.CasType, Result, 0);
			return Result;
		}

		if (FileHandle->Seek(EntriesPos) == false)
		{
			FResult Result = MakeJournalError(
				ECasErrorCode::CommitJournalFailed, EIoErrorCode::FileSeekFailed, FString::Printf(TEXT("Failed to seek to journal entries offset %" INT64_FMT " in '%s'"), EntriesPos, *Transaction.JournalFile));
			FOnDemandInstallCacheStats::OnJournalCommit(Transaction.CasType, Result, 0);
			return Result;
		}

		const int32 EntryCount		= Transaction.EntryCount();
		const int64 TotalEntrySize	= Transaction.EntryData.Num();

		// Append the footer to the entry data so the whole commit is a single write.
		FFooter Footer;
		FMemory::Memcpy(&Footer.Magic, &FFooter::MagicSequence, sizeof(FFooter::MagicSequence));
		Transaction.EntryData.Append(reinterpret_cast<const uint8*>(&Footer), int32(sizeof(FFooter)));

		const int64 TotalWriteSize = Transaction.EntryData.Num();
		if (FileHandle->Write(Transaction.EntryData.GetData(), TotalWriteSize) == false)
		{
			FResult Result = MakeJournalError(
				ECasErrorCode::CommitJournalFailed, EIoErrorCode::WriteError, FString::Printf(TEXT("Failed to write journal entries and footer to '%s'"), *Transaction.JournalFile));
			FOnDemandInstallCacheStats::OnJournalCommit(Transaction.CasType, Result, 0);
			return Result;
		}
		OutOpCount++;
		OutByteCount += uint64(TotalWriteSize);

		if (FileHandle->Flush() == false)
		{
			FResult Result = MakeJournalError(
				ECasErrorCode::CommitJournalFailed, EIoErrorCode::FileFlushFailed, FString::Printf(TEXT("Failed to flush journal entries to '%s'"), *Transaction.JournalFile));
			FOnDemandInstallCacheStats::OnJournalCommit(Transaction.CasType, Result, 0);
			return Result;
		}
		OutOpCount++;

		UE_LOGF(LogIoStoreOnDemand, Log, "Committed %d CAS journal entries of total %.2lf KiB to '%ls'",
			EntryCount, ToKiB(TotalEntrySize), *Transaction.JournalFile);

		FResult Result = MakeValue();
		FOnDemandInstallCacheStats::OnJournalCommit(Transaction.CasType, Result, TotalEntrySize);
		return Result;
	}
}

FResult FCasJournal::Commit(FTransaction&& Transaction)
{
	uint64 ByteCount = 0;
	uint32 OpCount = 0;
	return Commit(MoveTemp(Transaction), ByteCount, OpCount);
}

void FCasJournal::FTransaction::ChunkLocation(const FCasLocation& Location, const FCasAddr& Addr, FCasMetadata Metadata)
{
	AddEntry(FEntry::FChunkLocation
	{
		.CasType = CasType,
		.CasMetadata = Metadata,
		.CasLocation = Location,
		.CasAddr = Addr
	});
}

void FCasJournal::FTransaction::BlockCreated(FCasBlockId BlockId, int64 UtcTicks, FEntry::EBlockFlags Flags)
{
	AddEntry(FEntry::FBlockOperation
	{
		.Type = FEntry::EType::BlockCreated,
		.CasType = CasType,
		.Flags = Flags,
		.BlockId = BlockId,
		.UtcTicks = UtcTicks
	});
}

void FCasJournal::FTransaction::BlockDeleted(FCasBlockId BlockId, int64 UtcTicks)
{
	AddEntry(FEntry::FBlockOperation
	{
		.Type = FEntry::EType::BlockDeleted,
		.CasType = CasType,
		.BlockId = BlockId,
		.UtcTicks = UtcTicks
	});
}

void FCasJournal::FTransaction::CriticalError(FCasJournal::EErrorCode ErrorCode)
{
	AddEntry(FEntry::FCriticalError
	{
		.Type = FEntry::EType::CriticalError,
		.CasType = CasType,
		.ErrorCode = ErrorCode
	});
}

void FCasJournal::FTransaction::DiskQuota(uint64 InDiskQuota)
{
	AddEntry(FEntry::FDiskQuota
	{
		.Type = FEntry::EType::DiskQuota,
		.CasType = CasType,
		.DiskQuota = InDiskQuota
	});
}

void FCasJournal::FTransaction::BuildVersion(uint64 InBuildVersion)
{
	AddEntry(FEntry::FBuildVersion
	{
		.Type = FEntry::EType::BuildVersion,
		.CasType = CasType,
		.BuildVersion = InBuildVersion
	});
}

///////////////////////////////////////////////////////////////////////////////
struct FCasSnapshot
{
	enum class EVersion : uint32
	{
		Invalid = 0,
		Initial,

		AddModificationTime,
		FixSwitchBuild,
		FixLostSnapshots,
		AddCasType,
		AddMetadata,
		RemoveLastAccessTime,
		// CAS states may use EOnDemandInstallCasType::GfpCache. Older builds must reject the snapshot rather than index by it.
		AddGfpCacheType,
		// CAS states may use EOnDemandInstallCasType::GfpSharedCache. Older builds must reject the snapshot rather than index by it.
		AddGfpSharedCacheType,
		// CAS states may hold a disk quota set at runtime. Older builds must reject the snapshot rather than keep the configured quota.
		AddDiskQuota,
		// CAS states may hold the build they were last pruned for
		AddBuildVersion,

		LatestPlusOne,
		Latest = LatestPlusOne - 1
	};

	static const FGuid CustomVersionGuid;

	struct FHeader
	{
		static const inline uint8 MagicSequence[16] = {'+', 'S', 'N', 'A', 'P', 'S', 'H', 'O', 'T', 'H', 'E', 'A', 'D', 'E', 'R', '+'};

		bool			IsValid() const;
		static int64	Size() { return sizeof(FHeader); }

		uint8		Magic[16] = {0};
		EVersion	Version = EVersion::Invalid;
		uint8		Pad[12] = {0};
	};
	static_assert(sizeof(FHeader) == 32);

	struct FFooter
	{
		static const inline uint8 MagicSequence[16] = {'+', 'S', 'N', 'A', 'P', 'S', 'H', 'O', 'T', 'F', 'O', 'O', 'T', 'E', 'R', '+'};

		static int64	Size() { return sizeof(FFooter); }
		bool			IsValid() const;

		uint8 Magic[16] = {0};
	};
	static_assert(sizeof(FFooter) == 16);

	struct FBlock
	{
		friend FArchive& operator<<(FArchive& Ar, FBlock& Block)
		{
			Ar << Block.BlockId;

			if (Ar.CustomVer(FCasSnapshot::CustomVersionGuid) < static_cast<int32>(EVersion::RemoveLastAccessTime))
			{
				int64 LastAccess = 0;
				Ar << LastAccess;
			}

			if (Ar.CustomVer(FCasSnapshot::CustomVersionGuid) >= static_cast<int32>(EVersion::AddModificationTime))
			{
				Ar << Block.CreationTime;
			}

			return Ar;
		}

		FCasBlockId BlockId;
		int64		CreationTime = 0; // Formerly ModTime, CreationTime going forward
	};

	using FChunkLocation = TPair<FCasAddr, FCasLocation>;
	using FChunkMetadata = TPair<FCasAddr, FCasMetadata>;

	struct FCasState
	{
		friend FArchive& operator<<(FArchive& Ar, FCasState& InCasState)
		{
			Ar << InCasState.Blocks;
			Ar << InCasState.ChunkLocations;

			if (Ar.CustomVer(FCasSnapshot::CustomVersionGuid) >= static_cast<int32>(EVersion::AddMetadata))
			{
				Ar << InCasState.ChunkMetadata;
			}

			Ar << InCasState.CurrentBlockId;

			if (Ar.CustomVer(FCasSnapshot::CustomVersionGuid) >= static_cast<int32>(EVersion::AddCasType))
			{
				using UnderType = std::underlying_type<EOnDemandInstallCasType>::type;
				UnderType Val = static_cast<UnderType>(InCasState.CasType);
				if (Ar.IsLoading())
				{
					Ar << Val;
					InCasState.CasType = static_cast<EOnDemandInstallCasType>(Val);
					if (InCasState.CasType >= EOnDemandInstallCasType::Count)
					{
						Ar.SetError();
					}
				}
				else
				{
					Ar << Val;
				}
			}

			if (Ar.CustomVer(FCasSnapshot::CustomVersionGuid) >= static_cast<int32>(EVersion::AddDiskQuota))
			{
				Ar << InCasState.DiskQuota;
			}

			if (Ar.CustomVer(FCasSnapshot::CustomVersionGuid) >= static_cast<int32>(EVersion::AddBuildVersion))
			{
				Ar << InCasState.BuildVersion;
			}

			return Ar;
		}

		TArray<FBlock>						Blocks;
		TArray<FChunkLocation>				ChunkLocations;
		TArray<FChunkMetadata>				ChunkMetadata;
		FCasBlockId							CurrentBlockId;
		EOnDemandInstallCasType				CasType{ EOnDemandInstallCasType::None };
		/** Disk quota set at runtime, 0 if the configured DiskQuota applies. */
		uint64								DiskQuota = 0;
		/** Build version hash the CAS was last pruned for, 0 if never recorded. */
		uint64								BuildVersion = 0;
	};

	static TResult<FCasSnapshot>		FromJournal(const FString& JournalFile, FCasSnapshot&& BaseSnapshot);
	static TResult<FCasSnapshot>		Load(const FString& SnapshotFile, int64* OutFileSize = nullptr);
	static TResult<int64>				Save(const FCasSnapshot& Snapshot, const FString& SnapshotFile);
	/** 
	 * Append the journal file to the snapshot and reset the journal file.
	 *
	 * @param SnapshotFile	The snapshot file to appened the journal to. May not exist yet.
	 * @param JournalFile	The journal file to append to the snapshot, and then reset.
	 *
	 * Note: If this operation fails, it will leave behind temporary files, call TempFilesExist() check for them.
	 * There is no provided method to cleanup temporary files. If they are discovered, the
	 * cache is in an inconsistent state and should be reset.
	 */
	static TResult<int64>				AppendAndResetJournal(
											const FString& SnapshotFile, 
											const FString& JournalFile);

	/**
	 * There is no provided method to cleanup temporary files. If they are discovered, the
	 * cacche is in an inconsistent state and should be reset.
	 */
	static bool TempFilesExist(const FString& SnapshotFile, const FString& JournalFile);

	static FString MakeTempFileName(const FString& FileName)
	{
		const bool bIncludeDot = true;
		const FString Extension = FPaths::GetExtension(FileName, bIncludeDot) + TEXT("tmp");
		return FPaths::ChangeExtension(FileName, Extension);
	}

	TArray<FCasState> CasState;

private:
	FCasState& FindOrAddCasState(EOnDemandInstallCasType CasType)
	{
		FCasState* Found = Algo::FindBy(CasState, CasType, &FCasState::CasType);
		if (Found)
		{
			return *Found;
		}

		CasState.Emplace_GetRef().CasType = CasType;

		Algo::SortBy(CasState, &FCasState::CasType);

		Found = Algo::FindBy(CasState, CasType, &FCasState::CasType);
		return *Found;
	}
};

///////////////////////////////////////////////////////////////////////////////
struct FCasBlockState
{
	uint32 Size = 0;
	uint32 HandleCount = 0;
	int64 CreationUtcTicks = 0;
	TVariant<FWeakAsyncFileHandle, FWeakMappedFileHandle, FIoFileHandle> WeakHandle; // TODO: Possibly make two flavors of FCasBlockState to avoid TVariant overhead
	TOptional<FSharedEventRef> PendingDefragEvent;	// Currently only used for MMap CAS
	bool bCloseAfterRead = false;
};

struct FCas
{
	static constexpr uint32		DeleteBlockMaxWaitTimeMs = 10000;

	using FLookup				= TMap<FCasAddr, FCasLocation>;
	using FMetadataLookup		= TMap<FCasAddr, FCasMetadata>; // TODO: Reduce overhead by having two flavors of FLookup instead of a second map for Metadata
	using FBlockStates			= TMap<FCasBlockId, FCasBlockState>;
	using FBlockFileSizes		= TMap<FCasBlockId, uint64>;

	struct FMaybeLock
	{
		TDynamicUniqueLock<const FCas> Lock;

		FMaybeLock(const FCas* Cas, const UE::FDeferLock* SkipLock)
			: Lock(SkipLock ? TDynamicUniqueLock(*Cas, *SkipLock) : TDynamicUniqueLock(*Cas))
		{}
	};

	FCas(EOnDemandInstallCasType InType);

	void						Lock() const		{ Mutex.Lock(); }
	void						Unlock() const		{ Mutex.Unlock(); }

	FResult						Configure(const FOnDemandInstallCasConfig& Config);
	FResult						Open(FStringView Directory, bool bDeleteExisting = false);
	void						Close();
	FCasLocation				FindChunk(const FCasAddr& ChunkAddr, const UE::FDeferLock* SkipLock = nullptr) const;
	FCasLocation				FindChunk(const FCasAddr& ChunkAddr, FCasMetadata& OutChunkMetadata, const UE::FDeferLock* SkipLock = nullptr) const;
	FCasBlockId					CreateBlock(int64 UtcTicks);
	bool						ContainsBlock(FCasBlockId BlockId) const;
	FResult						DeleteBlock(FCasBlockId BlockId, TFunctionRef<void(const FCasAddr&, FCasMetadata)> OutAddrs);
	bool						RemoveChunkLocation(const FCasAddr& ChunkAddr, const UE::FDeferLock* SkipLock = nullptr);
	FString						GetBlockFilename(FCasBlockId BlockId) const;
	TResult<FSharedFileHandle>	OpenRead(FCasBlockId BlockId, bool bAllowReadFromMMapCas = false);
	TResult<FSharedAsyncFileHandle>	OpenAsyncRead(FCasBlockId BlockId);
	TResult<FSharedMappedFileHandle> OpenMapped(FCasBlockId BlockId, int64 MaxSize, TOptional<FSharedEventRef>* OutBlockDeletedEvent = nullptr, const UE::FDeferLock* SkipLock = nullptr);
	TResult<FIoFileHandle>		BeginRead(FCasBlockId BlockId, bool bAllowWrite, bool bAllowReadFromMMapCas = false);
	void						EndRead(FCasBlockId BlockId);
	void						EndWrite(FCasBlockId BlockId);
	void						OnFileHandleDeleted(FCasBlockId BlockId);
	bool						SetPendingDefrag(FCasBlockId BlockId, const UE::FDeferLock* SkipLock = nullptr);
	void						ResetAllPendingDefrag(const UE::FDeferLock* SkipLock = nullptr);
	TResult<FUniqueFileHandle>	OpenWrite(FCasBlockId BlockId, bool bAppend) const;
	void						UpdateBlock(
									FCasBlockId BlockId, 
									uint32 BytesWritten, 
									TConstArrayView<FCasAddr> ChunkAddrs,
									TConstArrayView<int64> ChunkOffsets,
									TConstArrayView<FCasMetadata> ChunkMetadata,
									TFunctionRef<void(const FCasAddr&, const FCasLocation&, FCasMetadata)> OutAddrs);
	int64						GetBlockCreationUtcTicks(FCasBlockId BlockId) const;
	uint64						GetBlockSize(FCasBlockId BlockId) const;
	uint64						GetBlockInfo(FCasBlockInfoMap& OutBlockInfo) const;
	uint64						GetTotalBlockSize() const;
	FBlockFileSizes				FindAllBlockFiles() const;
	void						Compact();
	FResult						Verify(TArray<FCasAddr>& OutRemovedChunksAddrs, TMap<FCasBlockId, uint64>& OutOverBudgetBlocks);
	void						LoadSnapshot(FCasSnapshot::FCasState&& Snapshot);
	FResult						ApplyJournalEntry(const FCasJournal::FEntry& JournalEntry);

	// Returns the place holder timestamp to use if a timestamp is not found
	static int64				GetTimestampForMissingValue();

	// Return the minimum value for a valid timestamp
	static int64				GetMinimumTimestamp();

	uint32						GetMinBlockSize()
	{
		return MinBlockSize;
	}
	uint32						GetMaxBlockSize() const
	{
		return MaxBlockSize;
	}

	const FString&				GetRootDirectory() const { return RootDirectory; }

	EOnDemandInstallCasType		GetType() const { return CasType; }

	bool						IsChunkCreationTimeEnabled() const { return ChunkCreationTimeTicksPerUnit > 0; }
	int64						GetChunkCreationTimeTicksPerUnit() const { return ChunkCreationTimeTicksPerUnit; }

private:
	FResult						CloseBlockFileHandle(FCasBlockId BlockId, FCasBlockState& BlockState);

	FString					RootDirectory;
public: // TODO: FIXME: encapsulate these members
	FLookup					Lookup;
private:
	FMetadataLookup			MetadataLookup;
	FBlockStates			BlockIds;
	FEventRef				BlockReadsDoneEvent;
	int64					ChunkCreationTimeTicksPerUnit = 0;
	uint32					MinBlockSize = 32 << 19;
	uint32					MaxBlockSize = 32 << 20;
	EOnDemandInstallCasType	CasType{ EOnDemandInstallCasType::None };
	mutable UE::FMutex		Mutex;
};

const FGuid FCasSnapshot::CustomVersionGuid(0x217bee7d, 0x23a54a23, 0x9ef080d2, 0x3df768b1);

///////////////////////////////////////////////////////////////////////////////
bool FCasSnapshot::FHeader::IsValid() const
{
	if (FMemory::Memcmp(&Magic, &FHeader::MagicSequence, sizeof(FHeader::MagicSequence)) != 0)
	{
		return false;
	}

	if (static_cast<uint32>(Version) > static_cast<uint32>(EVersion::Latest))
	{
		return false;
	}

	// Drop all snapshots from before we fixed snapshots not being propogated
	if (static_cast<uint32>(Version) < static_cast<uint32>(EVersion::FixLostSnapshots))
	{
		return false;
	}

	// Versions that can no longer be loaded. The cache must be dropped instead.
	const EVersion BadVersions[] = { UE_ONDEMANDINSTALLCACHE_BAD_SNAPSHOT_VERSIONS };
	for (EVersion BadVersion : BadVersions)
	{
		if (Version == BadVersion)
		{
			return false;
		}
	}

	return true;
}

bool FCasSnapshot::FFooter::IsValid() const
{
	return FMemory::Memcmp(Magic, FFooter::MagicSequence, sizeof(FFooter::MagicSequence)) == 0;
}

TResult<FCasSnapshot> FCasSnapshot::FromJournal(const FString& JournalFile, FCasSnapshot&& BaseSnapshot)
{
	TOptional<FCas::FLookup>				CasLookupByType[EOnDemandInstallCasType::Count];
	TOptional<FCas::FMetadataLookup>		CasMetadataLookupByType[EOnDemandInstallCasType::Count];
	TOptional<TMap<FCasBlockId, FBlock>>	BlockMapByType[EOnDemandInstallCasType::Count];
	TOptional<FCasBlockId>					CurrentBlockIdByType[EOnDemandInstallCasType::Count];
	TOptional<uint64>						DiskQuotaByType[EOnDemandInstallCasType::Count];
	TOptional<uint64>						BuildVersionByType[EOnDemandInstallCasType::Count];

	for (FCasState& BaseState : BaseSnapshot.CasState)
	{
		if (BaseState.DiskQuota > 0)
		{
			DiskQuotaByType[BaseState.CasType] = BaseState.DiskQuota;
		}

		if (BaseState.BuildVersion != 0)
		{
			BuildVersionByType[BaseState.CasType] = BaseState.BuildVersion;
		}

		FCas::FLookup&				CasLookup = CasLookupByType[BaseState.CasType].Emplace();
		FCas::FMetadataLookup&		CasMetadataLookup = CasMetadataLookupByType[BaseState.CasType].Emplace();
		TMap<FCasBlockId, FBlock>&	BlockMap = BlockMapByType[BaseState.CasType].Emplace();
		FCasBlockId&				CurrentBlockId = CurrentBlockIdByType[BaseState.CasType].Emplace();

		CasLookup.Reserve(BaseState.ChunkLocations.Num());
		for (TPair<FCasAddr, FCasLocation>& Kv : BaseState.ChunkLocations)
		{
			CasLookup.Add(MoveTemp(Kv));
		}

		CasMetadataLookup.Reserve(BaseState.ChunkMetadata.Num());
		for (TPair<FCasAddr, FCasMetadata>& Kv : BaseState.ChunkMetadata)
		{
			CasMetadataLookup.Add(MoveTemp(Kv));
		}

		BlockMap.Reserve(BaseState.Blocks.Num());
		for (const FCasSnapshot::FBlock& Block : BaseState.Blocks)
		{
			BlockMap.Add(Block.BlockId, Block);
		}

		CurrentBlockId = BaseState.CurrentBlockId;
	}

	FResult ReplayResult = FCasJournal::Replay(
		JournalFile,
		[&JournalFile, &CasLookupByType, &CasMetadataLookupByType, &BlockMapByType, &CurrentBlockIdByType, &DiskQuotaByType, &BuildVersionByType](const FCasJournal::FEntry& JournalEntry) -> FResult
		{
			EOnDemandInstallCasType		CasType = JournalEntry.CasType();
			if (CasType >= EOnDemandInstallCasType::Count)
			{
				using namespace UE::IoStore::OnDemand;
				return MakeJournalError(ECasErrorCode::ReplayJournalFailed, EIoErrorCode::FileCorrupt,
					FString::Printf(TEXT("Invalid CAS type %u in journal '%s'"), uint32(CasType), *JournalFile));
			}

			FCas::FLookup&				CasLookup = CasLookupByType[CasType].GetValueOrEmplace();
			FCas::FMetadataLookup&		CasMetadataLookup = CasMetadataLookupByType[CasType].GetValueOrEmplace();
			TMap<FCasBlockId, FBlock>&	BlockMap = BlockMapByType[CasType].GetValueOrEmplace();
			FCasBlockId&				CurrentBlockId = CurrentBlockIdByType[CasType].GetValueOrEmplace();

			switch(JournalEntry.Type())
			{
			case FCasJournal::FEntry::EType::ChunkLocation:
			{
				const FCasJournal::FEntry::FChunkLocation& ChunkLocation = JournalEntry.ChunkLocation;
				if (ChunkLocation.CasLocation.IsValid())
				{
					FCasLocation& Loc = CasLookup.FindOrAdd(ChunkLocation.CasAddr);
					Loc = ChunkLocation.CasLocation;

					// Preserve any existing metadata when making a snapshot, even if currently disabled
					if (ChunkLocation.CasMetadata.IsValid())
					{
						CasMetadataLookup.Add(ChunkLocation.CasAddr, ChunkLocation.CasMetadata);
					}
				}
				else
				{
					CasLookup.Remove(ChunkLocation.CasAddr);
					CasMetadataLookup.Remove(ChunkLocation.CasAddr);
				}
				break;
			}
			case FCasJournal::FEntry::EType::BlockCreated:
			{
				const FCasJournal::FEntry::FBlockOperation& Op = JournalEntry.BlockOperation;
				// A dedicated block is written complete and is never appended to, so it must not displace the block
				// that still is being appended to.
				if (EnumHasAnyFlags(Op.Flags, FCasJournal::FEntry::EBlockFlags::CurrentBlock))
				{
					CurrentBlockId = Op.BlockId;
				}
				BlockMap.Emplace(Op.BlockId, FBlock{ .BlockId = Op.BlockId, .CreationTime = Op.UtcTicks });
				break;
			}
			case FCasJournal::FEntry::EType::BlockDeleted:
			{
				const FCasJournal::FEntry::FBlockOperation& Op = JournalEntry.BlockOperation;
				BlockMap.Remove(Op.BlockId);
				if (CurrentBlockId == Op.BlockId)
				{
					CurrentBlockId = FCasBlockId::Invalid; 
				}
				break;
			}
			case FCasJournal::FEntry::EType::BlockAccess:
			{
				// We no longer track block last access
				break;
			}
			case FCasJournal::FEntry::EType::BlockModification:
			{
				// We no longer track block modifications and just use creation time instead.
				// Older journals may still contain these entries.
				break;
			}
			case FCasJournal::FEntry::EType::DiskQuota:
			{
				DiskQuotaByType[CasType] = JournalEntry.DiskQuota.DiskQuota;
				break;
			}
			case FCasJournal::FEntry::EType::BuildVersion:
			{
				BuildVersionByType[CasType] = JournalEntry.BuildVersion.BuildVersion;
				break;
			}
			};

			return MakeValue();
		});

	if (ReplayResult.HasError())
	{
		return MakeError(ReplayResult.StealError());
	}

	FCasSnapshot Snapshot;

	for (EOnDemandInstallCasType CasType : TEnumRange<EOnDemandInstallCasType>())
	{
		if (BlockMapByType[CasType].IsSet())
		{
			BlockMapByType[CasType].GetValue().GenerateValueArray(Snapshot.FindOrAddCasState(CasType).Blocks);
		}

		if (CasLookupByType[CasType].IsSet())
		{
			Snapshot.FindOrAddCasState(CasType).ChunkLocations = CasLookupByType[CasType].GetValue().Array();
		}

		if (CasMetadataLookupByType[CasType].IsSet())
		{
			Snapshot.FindOrAddCasState(CasType).ChunkMetadata = CasMetadataLookupByType[CasType].GetValue().Array();
		}

		if (CurrentBlockIdByType[CasType].IsSet())
		{
			Snapshot.FindOrAddCasState(CasType).CurrentBlockId = CurrentBlockIdByType[CasType].GetValue();
		}

		if (DiskQuotaByType[CasType].IsSet())
		{
			Snapshot.FindOrAddCasState(CasType).DiskQuota = DiskQuotaByType[CasType].GetValue();
		}

		if (BuildVersionByType[CasType].IsSet())
		{
			Snapshot.FindOrAddCasState(CasType).BuildVersion = BuildVersionByType[CasType].GetValue();
		}
	}

	return MakeValue(Snapshot);
}

TResult<int64> FCasSnapshot::Save(const FCasSnapshot& Snapshot, const FString& SnapshotFile)
{
	using namespace UE::IoStore::OnDemand;

	IFileManager& Ifm = IFileManager::Get();

	TUniquePtr<FArchive> Ar(Ifm.CreateFileWriter(*SnapshotFile));
	if (Ar.IsValid() == false)
	{
		return MakeSnapshotError<int64>(ECasErrorCode::SaveSnapshotFailed, EIoErrorCode::FileOpenFailed, FString::Printf(TEXT("Failed to open file '%s' for writing"), *SnapshotFile));
	}

	FHeader Header;
	FMemory::Memcpy(&Header.Magic, &FHeader::MagicSequence, sizeof(FHeader::MagicSequence));
	Header.Version = EVersion::Latest;

	Ar->SetCustomVersion(CustomVersionGuid, static_cast<int32>(Header.Version), "CasSnapshotVersion");

	Ar->Serialize(reinterpret_cast<uint8*>(&Header), FHeader::Size());
	if (Ar->IsError())
	{
		const uint32 LastError = FPlatformMisc::GetLastError();
		Ar.Reset();
		return MakeSnapshotError<int64>(ECasErrorCode::SaveSnapshotFailed, EIoErrorCode::WriteError, FString::Printf(TEXT("Failed to write snapshot header to '%s'"), *SnapshotFile), LastError);
	}

	FCasSnapshot& NonConst = *const_cast<FCasSnapshot*>(&Snapshot);
	*Ar << NonConst.CasState;

	if (Ar->IsError())
	{
		const uint32 LastError = FPlatformMisc::GetLastError();
		Ar.Reset();
		return MakeSnapshotError<int64>(ECasErrorCode::SaveSnapshotFailed, EIoErrorCode::WriteError, FString::Printf(TEXT("Failed to write snapshot to '%s'"), *SnapshotFile), LastError);
	}

	FFooter Footer;
	FMemory::Memcpy(&Footer.Magic, &FFooter::MagicSequence, sizeof(FFooter::MagicSequence));
	Ar->Serialize(reinterpret_cast<uint8*>(&Footer), FFooter::Size());
	if (Ar->IsError())
	{
		const uint32 LastError = FPlatformMisc::GetLastError();
		Ar.Reset();
		return MakeSnapshotError<int64>(ECasErrorCode::SaveSnapshotFailed, EIoErrorCode::WriteError, FString::Printf(TEXT("Failed to write snapshot footer to '%s'"), *SnapshotFile), LastError);
	}

	const int64 FileSize = Ar->TotalSize();
	if (Ar->Close() == false)
	{
		const uint32 LastError = FPlatformMisc::GetLastError();
		Ar.Reset();
		return MakeSnapshotError<int64>(ECasErrorCode::SaveSnapshotFailed, EIoErrorCode::WriteError, FString::Printf(TEXT("Failed to close snapshot footer to '%s'"), *SnapshotFile), LastError);
	}

	return MakeValue(FileSize);
}

TResult<FCasSnapshot> FCasSnapshot::Load(const FString& SnapshotFile, int64* OutFileSize)
{
	using namespace UE::IoStore::OnDemand;

	IFileManager& Ifm = IFileManager::Get();

	if (Ifm.FileExists(*SnapshotFile) == false)
	{
		return MakeSnapshotError<FCasSnapshot>(ECasErrorCode::LoadSnapshotFailed, EIoErrorCode::NotFound, FString::Printf(TEXT("Failed to find snapshot '%s'"), *SnapshotFile));
	}

	TUniquePtr<FArchive> Ar(Ifm.CreateFileReader(*SnapshotFile));
	if (Ar.IsValid() == false)
	{
		return MakeSnapshotError<FCasSnapshot>(ECasErrorCode::LoadSnapshotFailed, EIoErrorCode::FileOpenFailed, FString::Printf(TEXT("Failed open snapshot '%s'"), *SnapshotFile));
	}

	FHeader Header;
	Ar->Serialize(reinterpret_cast<uint8*>(&Header), FHeader::Size());
	if (Ar->IsError() || Header.IsValid() == false)
	{
		return MakeSnapshotError<FCasSnapshot>(ECasErrorCode::LoadSnapshotFailed, EIoErrorCode::ReadError, FString::Printf(TEXT("Failed to validate snapshot header in '%s'"), *SnapshotFile));
	}

	Ar->SetCustomVersion(CustomVersionGuid, static_cast<int32>(Header.Version), "CasSnapshotVersion");

	FCasSnapshot Snapshot;

	if (Ar->CustomVer(FCasSnapshot::CustomVersionGuid) < static_cast<int32>(EVersion::AddCasType))
	{
		*Ar << Snapshot.FindOrAddCasState(EOnDemandInstallCasType::General);
	}
	else
	{
		*Ar << Snapshot.CasState;
	}

	if (Ar->IsError())
	{
		return MakeSnapshotError<FCasSnapshot>(ECasErrorCode::LoadSnapshotFailed, EIoErrorCode::FileCorrupt, FString::Printf(TEXT("Failed to read CAS states in snapshot '%s'"), *SnapshotFile));
	}

	FFooter Footer;
	Ar->Serialize(reinterpret_cast<uint8*>(&Footer), FFooter::Size());
	if (Ar->IsError() || Footer.IsValid() == false)
	{
		return MakeSnapshotError<FCasSnapshot>(ECasErrorCode::LoadSnapshotFailed, EIoErrorCode::ReadError, FString::Printf(TEXT("Failed to validate snapshot footer in '%s'"), *SnapshotFile));
	}

	if (OutFileSize != nullptr)
	{
		*OutFileSize = Ar->Tell();
	}

	return MakeValue(MoveTemp(Snapshot));
}

TResult<int64> FCasSnapshot::AppendAndResetJournal(const FString& SnapshotFile, const FString& JournalFile)
{
	using namespace UE::IoStore::OnDemand;

	IFileManager& Ifm = IFileManager::Get();

	if (Ifm.FileExists(*JournalFile) == false)
	{
		return MakeSnapshotError<int64>(
			ECasErrorCode::CreateSnapshotFailed,
			EIoErrorCode::NotFound,
			FString::Printf(TEXT("Cannot create snapshot, failed to find journal file '%s'"), *JournalFile));
	}

	// Load the previous snapshot if it exists
	TResult<FCasSnapshot> SnapshotResult = FCasSnapshot::Load(SnapshotFile);
	if (SnapshotResult.HasError())
	{
		const FCasSnapshotError* Payload = SnapshotResult.GetError().GetErrorContext<CasSnapshotError>();
		if (Payload == nullptr || Payload->IoErrorCode != EIoErrorCode::NotFound)
		{
			return MakeError(SnapshotResult.StealError());
		}
	}

	if (SnapshotResult.HasValue() == false)
	{
		SnapshotResult = MakeValue(FCasSnapshot());
	}

	// Load the snapshot from the journal
	FCasSnapshot BaseSnapshot = SnapshotResult.StealValue();
	SnapshotResult = FCasSnapshot::FromJournal(JournalFile, MoveTemp(BaseSnapshot));
	if (SnapshotResult.HasError())
	{
		return MakeError(SnapshotResult.StealError());
	}

	const FString TmpSnapFile		= FCasSnapshot::MakeTempFileName(SnapshotFile);
	const FString TmpJournalFile	= FCasSnapshot::MakeTempFileName(JournalFile);
	
	// Save the snapshot
	int64 SnapshotSize			= -1;
	FCasSnapshot Snapshot		= SnapshotResult.StealValue();
	TResult<int64> SnapshotSaveResult	= FCasSnapshot::Save(Snapshot, TmpSnapFile);
	if (SnapshotSaveResult.HasValue())
	{
		SnapshotSize = SnapshotSaveResult.GetValue();
	}
	else
	{
		return SnapshotSaveResult;
	}

	// Try create a new empty journal 
	if (FResult Result = FCasJournal::Create(TmpJournalFile); Result.HasError())
	{
		return MakeError(Result.StealError());
	}

	if (Ifm.Move(*SnapshotFile, *TmpSnapFile) == false)
	{
		const uint32 LastError = FPlatformMisc::GetLastError();

		return MakeSnapshotError<int64>(
			ECasErrorCode::CreateSnapshotFailed,
			EIoErrorCode::FileMoveFailed,
			FString::Printf(TEXT("Failed to move tmp snapshot file '%s' -> '%s'"), *TmpSnapFile, *SnapshotFile),
			LastError);
	}

	if (Ifm.Move(*JournalFile, *TmpJournalFile) == false)
	{
		const uint32 LastError = FPlatformMisc::GetLastError();

		return MakeSnapshotError<int64>(
			ECasErrorCode::CreateSnapshotFailed,
			EIoErrorCode::FileMoveFailed,
			FString::Printf(TEXT("Failed to move tmp journal file '%s' -> '%s'"), *TmpJournalFile, *JournalFile),
			LastError);
	}

	return MakeValue(SnapshotSize);
}

bool FCasSnapshot::TempFilesExist(const FString& SnapshotFile, const FString& JournalFile)
{
	IFileManager& Ifm = IFileManager::Get();

	const FString TmpSnapFile = MakeTempFileName(SnapshotFile);
	const FString TmpJournalFile = MakeTempFileName(JournalFile);

	if (Ifm.FileExists(*TmpSnapFile))
	{
		return true;
	}

	if (Ifm.FileExists(*TmpJournalFile))
	{
		return true;
	}

	return false;
}

///////////////////////////////////////////////////////////////////////////////
FCas::FCas(EOnDemandInstallCasType InType)
	: CasType(InType)
{}

FResult FCas::Configure(const FOnDemandInstallCasConfig& Config)
{
	using namespace UE::IoStore::OnDemand;

	// Chunks are staged in units of at least a MiB, so a block smaller than that cannot hold one.
	const uint32 MinSupportedBlockSize = (1 << 20);
	const uint32 MaxSupportedBlockSize = (256 << 20);

	if (Config.MinBlockSize > MaxSupportedBlockSize)
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::InitializeFailed, EIoErrorCode::InvalidParameter, FString::Printf(TEXT("MinBlockSize must be less than %i"), MaxSupportedBlockSize));
	}

	if (Config.MaxBlockSize > MaxSupportedBlockSize)
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::InitializeFailed, EIoErrorCode::InvalidParameter, FString::Printf(TEXT("MaxBlockSize must be less than %i"), MaxSupportedBlockSize));
	}

	if (Config.MaxBlockSize < MinSupportedBlockSize)
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::InitializeFailed, EIoErrorCode::InvalidParameter,
			FString::Printf(TEXT("MaxBlockSize must be at least %u, is a KB/MB/GB suffix missing?"), MinSupportedBlockSize));
	}

	if (Config.MinBlockSize > Config.MaxBlockSize)
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::InitializeFailed, EIoErrorCode::InvalidParameter, FString::Printf(TEXT("MinBlockSize cannot be greater than MaxBlockSize")));
	}

	MinBlockSize = static_cast<uint32>(Config.MinBlockSize);
	MaxBlockSize = static_cast<uint32>(Config.MaxBlockSize);

	const bool bChunkCreationTimeEnabled = CVars::ChunkCreationTimeTrackingEnabled() && Config.ChunkCreationTimeUnitSeconds > 0;
	ChunkCreationTimeTicksPerUnit = bChunkCreationTimeEnabled
		? FTimespan::FromSeconds(Config.ChunkCreationTimeUnitSeconds).GetTicks()
		: 0;

	return MakeValue();
}

///////////////////////////////////////////////////////////////////////////////
FResult FCas::Open(FStringView Directory, bool bDeleteExisting)
{
	using namespace UE::IoStore::OnDemand;

	RootDirectory = Directory;

	for (TPair<FCasBlockId, FCasBlockState>& Kv : BlockIds)
	{
		if (FResult Result = CloseBlockFileHandle(Kv.Key, Kv.Value); Result.HasError())
		{
			return Result;
		}
	}

	Lookup.Empty();
	BlockIds.Empty();

	IFileManager& Ifm = IFileManager::Get();

	if (bDeleteExisting)
	{
		bool bRequireExists = false;
		const bool bTree	= true;

		if (Ifm.DeleteDirectory(*RootDirectory, bRequireExists, bTree) == false)
		{
			return MakeCasError<void>(
				CasType, ECasErrorCode::InitializeFailed, EIoErrorCode::DeleteError, FString::Printf(TEXT("Failed to delete CAS blocks directory '%s'"), *RootDirectory));
		}
	}

	if (Ifm.DirectoryExists(*RootDirectory) == false)
	{
		const bool bTree = true;
		if (Ifm.MakeDirectory(*RootDirectory, bTree) == false)
		{
			return MakeCasError<void>(
				CasType, ECasErrorCode::InitializeFailed, EIoErrorCode::WriteError, FString::Printf(TEXT("Failed to create CAS blocks directory '%s'"), *RootDirectory));
		}
	}

	return MakeValue();
};

void FCas::Close()
{
	UE::TUniqueLock Lock(Mutex);
	for (TPair<FCasBlockId, FCasBlockState>& Kv : BlockIds)
	{
		if (FResult Result = CloseBlockFileHandle(Kv.Key, Kv.Value); Result.HasError())
		{
			UE_LOGFMT(LogIoStoreOnDemand, Error, "Failed to close block file handle while closing the CAS, reason: '{Error}'",
				Result.GetError());
		}
	}
}

FCasLocation FCas::FindChunk(const FCasAddr& ChunkAddr, const UE::FDeferLock* SkipLock) const
{
	const uint32 TypeHash	= GetTypeHash(ChunkAddr);
	{
		FMaybeLock Lock(this, SkipLock);
		if (const FCasLocation* Loc = Lookup.FindByHash(TypeHash, ChunkAddr))
		{
			return *Loc;
		}
	}

	return FCasLocation{};
}

FCasLocation FCas::FindChunk(const FCasAddr& ChunkAddr, FCasMetadata& OutChunkMetadata, const UE::FDeferLock* SkipLock) const
{
	const uint32 TypeHash = GetTypeHash(ChunkAddr);
	{
		FMaybeLock Lock(this, SkipLock);
		if (const FCasLocation* Loc = Lookup.FindByHash(TypeHash, ChunkAddr))
		{
			const FCasMetadata* Metadata = 
				IsChunkCreationTimeEnabled() ? MetadataLookup.FindByHash(TypeHash, ChunkAddr) : nullptr;
			OutChunkMetadata = Metadata ? *Metadata : FCasMetadata{};

			return *Loc;
		}
	}

	OutChunkMetadata = FCasMetadata{};
	return FCasLocation{};
}

FCasBlockId FCas::CreateBlock(int64 UtcTicks)
{
	IPlatformFile&	Ipf = FPlatformFileManager::Get().GetPlatformFile();
	FCasBlockId		Out = FCasBlockId::Invalid;

	UE::TUniqueLock Lock(Mutex);

	for (uint32 Id = 1; Id < MAX_uint32 && !Out.IsValid(); Id++)
	{
		const FCasBlockId BlockId(Id);
		if (BlockIds.Contains(BlockId))
		{
			continue;
		}

		const FString Filename = GetBlockFilename(BlockId);
		if (Ipf.FileExists(*Filename))
		{
			UE_LOGF(LogIoStoreOnDemand, Warning, "Unused CAS block id %u already exists on disk", BlockId.Id);
			continue;
		}

		FCasBlockState& BlockState = BlockIds.Add(BlockId);
		BlockState.CreationUtcTicks = UtcTicks;
		Out = BlockId;
	}

	return Out;
}

bool FCas::ContainsBlock(FCasBlockId BlockId) const
{
	UE::TUniqueLock Lock(Mutex);

	return BlockIds.Contains(BlockId);
}

FResult FCas::DeleteBlock(FCasBlockId BlockId, TFunctionRef<void(const FCasAddr&, FCasMetadata)> OutAddrs)
{
	using namespace UE::IoStore::OnDemand;

	IPlatformFile& Ipf = FPlatformFileManager::Get().GetPlatformFile();
	const FString Filename = GetBlockFilename(BlockId);

	UE::TDynamicUniqueLock Lock(Mutex, UE::FDeferLock());

	// Wait for pending reads to flush before deleting block
	uint32			StartTimeCycles	= FPlatformTime::Cycles();
	const uint32	WaitTimeMs		= 1000;

	FCasBlockState* BlockState = nullptr;

	for (;;)
	{
		Lock.Lock();

		BlockState = BlockIds.Find(BlockId);

		if (CasType == EOnDemandInstallCasType::MMap)
		{
			if (BlockState && BlockState->HandleCount > 0)
			{
				return MakeCasError<void>(
					CasType, ECasErrorCode::DeleteBlockFailed, EIoErrorCode::FileHandleOpen,
					FString::Printf(TEXT("Cannot delete CAS block %u while it has open mapped handles"), BlockId.Id));
			}

			// Leave mutex locked until it goes out of scope
			break;
		}

		const int32 RequestCount = BlockState ? BlockState->HandleCount : 0;
		if (RequestCount)
		{
			Lock.Unlock();

			if (FPlatformTime::ToMilliseconds(FPlatformTime::Cycles() - StartTimeCycles) > DeleteBlockMaxWaitTimeMs)
			{
				return MakeCasError<void>(
					CasType, ECasErrorCode::DeleteBlockFailed, EIoErrorCode::Timeout, FString::Printf(TEXT("Timed out waiting for pending read(s) when deleting CAS block %u"), BlockId.Id));
			}

			BlockReadsDoneEvent->Wait(WaitTimeMs);
		}
		else
		{
			// Leave mutex locked until it goes out of scope
			break;
		}
	}

	if (BlockState != nullptr)
	{
		if (FResult Result = CloseBlockFileHandle(BlockId, *BlockState); Result.HasError())
		{
			return Result;
		}
	}

	UE_LOGF(LogIoStoreOnDemand, Log, "Deleting CAS block '%ls'", *Filename);
	if (Ipf.DeleteFile(*Filename) == false &&
		Ipf.FileExists(*Filename)) // It's possible that the file was never created. CreateBlock() doesn't open a file - its deferred until we flush data to the block.
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::DeleteBlockFailed, EIoErrorCode::DeleteError, FString::Printf(TEXT("Failed to delete CAS block %u"), BlockId.Id));
	}

	if (BlockState && BlockState->PendingDefragEvent)
	{
		BlockState->PendingDefragEvent.GetValue()->Trigger();
	}

	BlockIds.Remove(BlockId);

	for (auto It = Lookup.CreateIterator(); It; ++It)
	{
		if (It->Value.BlockId == BlockId)
		{
			const FCasAddr& CasAddr = It->Key;

			FCasMetadata ChunkMetadata;
			if (IsChunkCreationTimeEnabled())
			{
				MetadataLookup.RemoveAndCopyValue(CasAddr, ChunkMetadata);
			}

			OutAddrs(CasAddr, ChunkMetadata);
			It.RemoveCurrent();
		}
	}

	return MakeValue();
}

bool FCas::RemoveChunkLocation(const FCasAddr& ChunkAddr, const UE::FDeferLock* SkipLock)
{
	FMaybeLock MaybeLock(this, SkipLock);
	const bool bRemoved = Lookup.Remove(ChunkAddr) != 0;
	MetadataLookup.Remove(ChunkAddr);
	return bRemoved;
}

FString FCas::GetBlockFilename(FCasBlockId BlockId) const
{
	check(BlockId.IsValid());
	const uint32 Id = NETWORK_ORDER32(BlockId.Id);
	FString Hex;
	BytesToHexLower(reinterpret_cast<const uint8*>(&Id), sizeof(int32), Hex);
	TStringBuilder<256> Path;
	FPathViews::Append(Path, RootDirectory, Hex);
	Path << TEXT(".ucas");

	return FString(Path.ToView());
}

TResult<FSharedFileHandle> FCas::OpenRead(FCasBlockId BlockId, bool bAllowReadFromMMapCas)
{
	using namespace UE::IoStore::OnDemand;

	const FString	Filename = GetBlockFilename(BlockId);
	IPlatformFile&	Ipf = FPlatformFileManager::Get().GetPlatformFile();

	if (!bAllowReadFromMMapCas && CasType == EOnDemandInstallCasType::MMap)
	{
		return MakeCasError<FSharedFileHandle>(
			CasType, ECasErrorCode::ReadBlockFailed, EIoErrorCode::InvalidCode,
			FString::Printf(TEXT("MMap CAS Cannot open CAS block '%s' for read"), *Filename));
	}

	UE::TUniqueLock Lock(Mutex);

	FCasBlockState* BlockState = BlockIds.Find(BlockId);
	if (BlockState == nullptr)
	{
		return MakeCasError<FSharedFileHandle>(
			CasType, ECasErrorCode::ReadBlockFailed, EIoErrorCode::NotFound, FString::Printf(TEXT("Could not find block state for '%s'"), *Filename));
	}

	FFileOpenResult Result = Ipf.OpenRead(*Filename, IPlatformFile::EOpenReadFlags::AllowWrite);
	if (Result.HasValue())
	{
		BlockState->HandleCount++;

		FSharedFileHandle NewHandle(
			Result.GetValue().Release(),
			[this, BlockId](IFileHandle* RawHandle)
			{
				delete RawHandle;
				OnFileHandleDeleted(BlockId);
			}
		);

		return MakeValue(MoveTemp(NewHandle));
	}

	return MakeCasError<FSharedFileHandle>(
		CasType, ECasErrorCode::ReadBlockFailed, EIoErrorCode::FileOpenFailed,
		FString::Printf(TEXT("Failed to open CAS block '%s'"), *Filename),
		Result.StealError());
}

TResult<FSharedAsyncFileHandle> FCas::OpenAsyncRead(FCasBlockId BlockId)
{
	using namespace UE::IoStore::OnDemand;

	if (CasType == EOnDemandInstallCasType::MMap)
	{
		return MakeCasError<FSharedAsyncFileHandle>(
			CasType, ECasErrorCode::ReadBlockFailed, EIoErrorCode::InvalidCode,
			FString::Printf(TEXT("MMap CAS Cannot open CAS block '%s' for async read"), *GetBlockFilename(BlockId)));
	}

	UE::TUniqueLock Lock(Mutex);

	FCasBlockState* BlockState = BlockIds.Find(BlockId);
	if (BlockState == nullptr)
	{
		return MakeCasError<FSharedAsyncFileHandle>(
			CasType, ECasErrorCode::ReadBlockFailed, EIoErrorCode::NotFound, FString::Printf(TEXT("Could not find block state for '%s'"), *GetBlockFilename(BlockId)));
	}

	if (FWeakAsyncFileHandle* MaybeHandle = BlockState->WeakHandle.TryGet<FWeakAsyncFileHandle>())
	{
		if (FSharedAsyncFileHandle Handle = MaybeHandle->Pin(); Handle.IsValid())
		{
			return MakeValue(MoveTemp(Handle));
		}
	}

	const FString			Filename = GetBlockFilename(BlockId);

	IPlatformFile&			Ipf = FPlatformFileManager::Get().GetPlatformFile();
	FFileOpenAsyncResult	HandleResult(Ipf.OpenAsyncRead(*Filename, IPlatformFile::EOpenReadFlags::AllowWrite));

	if (HandleResult.HasValue())
	{
		BlockState->HandleCount++;

		FSharedAsyncFileHandle NewHandle(
			HandleResult.GetValue().Release(),
			[this, BlockId](IAsyncReadFileHandle* RawHandle)
			{
				delete RawHandle;
				OnFileHandleDeleted(BlockId);
			}
		);
		BlockState->WeakHandle.Set<FWeakAsyncFileHandle>(NewHandle);
		
		return MakeValue(MoveTemp(NewHandle));
	}

	return MakeCasError<FSharedAsyncFileHandle>(
		CasType, ECasErrorCode::ReadBlockFailed, EIoErrorCode::FileOpenFailed,
		FString::Printf(TEXT("Failed to open async CAS block '%s'"), *Filename),
		HandleResult.StealError());
}

TResult<FSharedMappedFileHandle> FCas::OpenMapped(FCasBlockId BlockId, int64 MaxSize, TOptional<FSharedEventRef>* OutBlockDeletedEvent, const UE::FDeferLock* SkipLock)
{
	using namespace UE::IoStore::OnDemand;

	if (CasType != EOnDemandInstallCasType::MMap)
	{
		return MakeCasError<FSharedMappedFileHandle>(
			CasType, ECasErrorCode::OpenMappedFailed, EIoErrorCode::InvalidCode,
			FString::Printf(TEXT("%s CAS Cannot open CAS block '%s' for mapped read"), LexToString(CasType), *GetBlockFilename(BlockId)));
	}

	FMaybeLock Lock(this, SkipLock);

	FCasBlockState* BlockState = BlockIds.Find(BlockId);
	if (BlockState == nullptr)
	{
		return MakeCasError<FSharedMappedFileHandle>(
			CasType, ECasErrorCode::OpenMappedFailed, EIoErrorCode::NotFound, FString::Printf(TEXT("Could not find block state for '%s'"), *GetBlockFilename(BlockId)));
	}

	// We can't open a mapped block if it is being defragged
	if (BlockState->PendingDefragEvent)
	{
		if (OutBlockDeletedEvent)
		{
			*OutBlockDeletedEvent = BlockState->PendingDefragEvent;
		}

		return MakeCasError<FSharedMappedFileHandle>(
			CasType, ECasErrorCode::OpenMappedFailed, EIoErrorCode::PendingDelete,
			FString::Printf(TEXT("Cannot delete CAS block %u while it is being defragged"), BlockId.Id));
	}

	if (FWeakMappedFileHandle* MaybeHandle = BlockState->WeakHandle.TryGet<FWeakMappedFileHandle>())
	{
		if (FSharedMappedFileHandle Handle = MaybeHandle->Pin(); Handle.IsValid())
		{
			// If the block has grown since this handle was cached, open a new one
			// 
			// On windows this could be more optimal by reusing the underlying file handle and 
			// just making a new mapping, but we'd need to add platform level support for that.
			// On Nix platforms, no mapping mapping really happens until MapRegion and MaxSize is just an
			// an assert - so we could also re-use the file handle.
			//
			// We should consider adding some kind of Remap() API to reuse the same platform file handle but with
			// a new IMappedFileHandle instead of opening a new platform handle every time.
			if (Handle->GetFileSize() >= MaxSize)
			{
				return MakeValue(MoveTemp(Handle));
			}
		}
	}

	const FString Filename = GetBlockFilename(BlockId);

	IPlatformFile& Ipf = FPlatformFileManager::Get().GetPlatformFile();
	FOpenMappedResult HandleResult(Ipf.OpenMappedEx2(*Filename, 
		IPlatformFile::EOpenMappedFlags::OpenExisting | IPlatformFile::EOpenMappedFlags::AllowWrite));

	if (HandleResult.HasValue())
	{
		BlockState->HandleCount++;

		//UE_LOGF(LogIoStoreOnDemand, Warning, "IAD Mapped Handle Opened: %x, %d", HandleResult.GetValue().Get(), BlockId.Id);

		FSharedMappedFileHandle NewHandle(
			HandleResult.GetValue().Release(),
			[this, BlockId](IMappedFileHandle* RawHandle)
			{
				delete RawHandle;
				OnFileHandleDeleted(BlockId);
				//UE_LOGF(LogIoStoreOnDemand, Warning, "IAD Mapped Handle Deleted: %x, %d", RawHandle, BlockId.Id);
			}
		);

		check(NewHandle->GetFileSize() >= MaxSize);

		BlockState->WeakHandle.Set<FWeakMappedFileHandle>(NewHandle);

		return MakeValue(MoveTemp(NewHandle));
	}

	return MakeCasError<FSharedMappedFileHandle>(
		CasType, ECasErrorCode::OpenMappedFailed, EIoErrorCode::FileOpenFailed,
		FString::Printf(TEXT("Failed to open mapped CAS block '%s'"), *Filename),
		HandleResult.StealError());
}

TResult<FIoFileHandle> FCas::BeginRead(FCasBlockId BlockId, bool bAllowWrite, bool bAllowReadFromMMapCas)
{
	using namespace UE::IoStore::OnDemand;

	const FString Filename = GetBlockFilename(BlockId);

	if (!bAllowReadFromMMapCas && CasType == EOnDemandInstallCasType::MMap)
	{
		return MakeCasError<FIoFileHandle>(
			CasType, ECasErrorCode::ReadBlockFailed, EIoErrorCode::InvalidCode,
			FString::Printf(TEXT("MMap CAS Cannot open CAS block '%s' for reading"), *Filename));
	}

	UE::TUniqueLock Lock(Mutex);

	FCasBlockState* BlockState = BlockIds.Find(BlockId);
	if (BlockState == nullptr)
	{
		return MakeCasError<FIoFileHandle>(
			CasType, ECasErrorCode::ReadBlockFailed, EIoErrorCode::NotFound,
			FString::Printf(TEXT("Could not find block state for '%s'"), *Filename));
	}

	if (FIoFileHandle* Handle = BlockState->WeakHandle.TryGet<FIoFileHandle>(); Handle != nullptr && Handle->IsValid())
	{
		BlockState->HandleCount++;
		return MakeValue(*Handle);
	}

	// NOTE: The parameters are mainly used to determine whether hardware compression is possible or not.
	// The content can have any number compression formats so let's just assume Oodle and that
	// the content can be signed and encrypted for now.
	static const FName DefaultCompressionFormat = "Oodle";
	FIoOpenFileReadParams Params;
	Params.CompressionMethods = TConstArrayView<FName>(&DefaultCompressionFormat, 1);
	Params.Flags = EIoOpenFileReadFlags::Signed | EIoOpenFileReadFlags::Encrypted;
	if (bAllowWrite)
	{
		Params.Flags |= EIoOpenFileReadFlags::AllowWrite;
	}

	TIoStatusOr<FIoFileHandle> Status = FPlatformIoDispatcher::Get().OpenFileRead(*Filename, Params);
	if (Status.IsOk() == false)
	{
		return MakeCasError<FIoFileHandle>(
			CasType, ECasErrorCode::ReadBlockFailed, EIoErrorCode::FileOpenFailed,
			FString::Printf(TEXT("Failed to open CAS block '%s'"), *Filename));
	}

	BlockState->WeakHandle.Set<FIoFileHandle>(Status.ConsumeValueOrDie());
	BlockState->HandleCount++;

	return MakeValue(BlockState->WeakHandle.Get<FIoFileHandle>());
}

void FCas::EndRead(FCasBlockId BlockId)
{
	UE::TUniqueLock Lock(Mutex);

	FCasBlockState& BlockState	= BlockIds.FindChecked(BlockId);
	const int32 Count			= --BlockState.HandleCount;

	check(Count >= 0);
	if (Count == 0)
	{
		if (BlockState.bCloseAfterRead)
		{
			BlockState.bCloseAfterRead = false;
			if (FResult Result = CloseBlockFileHandle(BlockId, BlockState); Result.HasError())
			{
				UE_LOGFMT(LogIoStoreOnDemand, Error, "Failed to close block file handle after read, reason: '{Error}'",
					Result.GetError());
			}
		}
		BlockReadsDoneEvent->Trigger();
	}
}

void FCas::EndWrite(FCasBlockId BlockId)
{
	if (CVars::IsPlatformIoEnabled() == false)
	{
		return;
	}

	// Reopen the cache block as readonly when the cache block is full
	UE::TUniqueLock Lock(Mutex);

	FCasBlockState& BlockState = BlockIds.FindChecked(BlockId);
	if (BlockState.HandleCount == 0)
	{
		if (FResult Result = CloseBlockFileHandle(BlockId, BlockState); Result.HasError())
		{
			UE_LOGFMT(LogIoStoreOnDemand, Error, "Failed to close block file handle after write, reason: '{Error}'",
				Result.GetError());
		}
	}
	else
	{
		BlockState.bCloseAfterRead = true;
	}
}

void FCas::OnFileHandleDeleted(FCasBlockId BlockId)
{
	UE::TUniqueLock Lock(Mutex);
	const int32 Count = --BlockIds.FindChecked(BlockId).HandleCount;
	check(Count >= 0);
	if (Count == 0)
	{
		BlockReadsDoneEvent->Trigger();
	}
}

bool FCas::SetPendingDefrag(FCasBlockId BlockId, const UE::FDeferLock* SkipLock)
{
	if (CasType != EOnDemandInstallCasType::MMap)
	{
		return true;
	}

	FMaybeLock Lock(this, SkipLock);

	FCasBlockState* BlockState = BlockIds.Find(BlockId);
	if (!ensureMsgf(BlockState, TEXT("Expected block to exist during defrag!")))
	{
		return false;
	}

	if (BlockState->HandleCount > 0)
	{
		return false;
	}

	BlockState->PendingDefragEvent.Emplace(EEventMode::ManualReset);
	return true;
}

void FCas::ResetAllPendingDefrag(const UE::FDeferLock* SkipLock)
{
	if (CasType != EOnDemandInstallCasType::MMap)
	{
		return;
	}

	FMaybeLock Lock(this, SkipLock);

	for (TPair<FCasBlockId, FCasBlockState>& Kv : BlockIds)
	{
		FCasBlockState& BlockState = Kv.Value;
		if (BlockState.PendingDefragEvent)
		{
			// Make sure no thread are still waiting on this
			BlockState.PendingDefragEvent.GetValue()->Trigger();
			BlockState.PendingDefragEvent.Reset();
		}
	}
}

TResult<FUniqueFileHandle> FCas::OpenWrite(FCasBlockId BlockId, const bool bAppend) const
{
	using namespace UE::IoStore::OnDemand;

	IPlatformFile&	Ipf = FPlatformFileManager::Get().GetPlatformFile();
	const FString	Filename = GetBlockFilename(BlockId);

	IPhysicalPlatformFile::EOpenWriteFlags OpenWriteFlags = IPhysicalPlatformFile::EOpenWriteFlags::AllowRead;
	if (bAppend)
	{
		OpenWriteFlags |= IPhysicalPlatformFile::EOpenWriteFlags::Append;
	}

	FFileOpenResult OpenWriteResult(Ipf.OpenWrite(*Filename, OpenWriteFlags));
	if (OpenWriteResult.HasValue())
	{
		return MakeValue(OpenWriteResult.StealValue());
	}

	return MakeCasError<FUniqueFileHandle>(
		CasType, ECasErrorCode::WriteBlockFailed, EIoErrorCode::FileOpenFailed,
		FString::Printf(TEXT("Failed to open CAS block '%s' for writing"), *Filename),
		OpenWriteResult.StealError());
}

void FCas::UpdateBlock(
	FCasBlockId BlockId,
	uint32 BytesWritten,
	TConstArrayView<FCasAddr> ChunkAddrs,
	TConstArrayView<int64> ChunkOffsets,
	TConstArrayView<FCasMetadata> ChunkMetadatas,
	TFunctionRef<void(const FCasAddr&, const FCasLocation&, FCasMetadata)> OutAddrs)
{
	check(ChunkAddrs.Num() == ChunkOffsets.Num());
	check(BlockId.IsValid());

	TUniqueLock Lock(Mutex);

	BlockIds.FindChecked(BlockId).Size += BytesWritten;

	for (int32 Idx = 0, Count = ChunkOffsets.Num(); Idx < Count; ++Idx)
	{
		const FCasAddr&		ChunkAddr = ChunkAddrs[Idx];
		const uint32		ChunkOffset = IntCastChecked<uint32>(ChunkOffsets[Idx]);
		const FCasMetadata	ChunkMetadata = ChunkMetadatas[Idx];

		FCasLocation& Loc = Lookup.FindOrAdd(ChunkAddr);
		Loc.BlockId = BlockId;
		Loc.BlockOffset = ChunkOffset;

		if (IsChunkCreationTimeEnabled() && ChunkMetadata.IsValid())
		{
			MetadataLookup.Add(ChunkAddr, ChunkMetadata);
		}

		OutAddrs(ChunkAddr, Loc, ChunkMetadata);
	}
}

int64 FCas::GetBlockCreationUtcTicks(FCasBlockId BlockId) const
{
	TUniqueLock Lock(Mutex);

	const FCasBlockState& BlockState = BlockIds.FindChecked(BlockId);
	return BlockState.CreationUtcTicks;
}

uint64 FCas::GetBlockSize(FCasBlockId BlockId) const
{
	TUniqueLock Lock(Mutex);

	const FCasBlockState* BlockState = BlockIds.Find(BlockId);
	return BlockState ? uint64(BlockState->Size) : 0;
}

uint64 FCas::GetBlockInfo(FCasBlockInfoMap& OutBlockInfo) const
{
	uint64 TotalSize = 0;

	{
		TUniqueLock Lock(Mutex);

		OutBlockInfo.Empty(BlockIds.Num());
		for (const TPair<FCasBlockId, FCasBlockState>& Kv : BlockIds)
		{
			const FCasBlockId BlockId = Kv.Key;
			const uint32 FileSize = Kv.Value.Size;
			const int64 CreationUtcTicks = Kv.Value.CreationUtcTicks;

			OutBlockInfo.Add(BlockId, FCasBlockInfo
			{
				.FileSize = uint64(FileSize),
				.CreationTime = CreationUtcTicks,
				.bHasOpenHandles = Kv.Value.HandleCount > 0
			});

			TotalSize += uint64(FileSize);
		}
	}

	return TotalSize;
}

uint64 FCas::GetTotalBlockSize() const
{
	uint64 TotalSize = 0;

	TUniqueLock Lock(Mutex);

	for (const TPair<FCasBlockId, FCasBlockState>& Kv : BlockIds)
	{
		const uint32 FileSize = Kv.Value.Size;
		TotalSize += uint64(FileSize);
	}

	return TotalSize;
}

FCas::FBlockFileSizes FCas::FindAllBlockFiles() const
{
	struct FDirectoryVisitor final
		: public IPlatformFile::FDirectoryStatVisitor
	{
		FDirectoryVisitor(FBlockFileSizes& InBlockFileSizes)
			: BlockFileSizes(InBlockFileSizes)
		{
		}

		virtual bool Visit(const TCHAR* FilenameOrDirectory, const FFileStatData& StatData) override
		{
			if (StatData.bIsDirectory)
			{
				return true;
			}

			const FStringView Filename(FilenameOrDirectory);
			if (FPathViews::GetExtension(Filename) == TEXTVIEW("ucas") == false)
			{
				return true;
			}

			const FStringView	IndexHex = FPathViews::GetBaseFilename(Filename);
			const FCasBlockId	BlockId(FParse::HexNumber(WriteToString<128>(IndexHex).ToString()));

			if (BlockId.IsValid() == false || StatData.FileSize < 0)
			{
				UE_LOGF(LogIoStoreOnDemand, Warning, "Found invalid CAS block '%ls', FileSize=%" INT64_FMT,
					FilenameOrDirectory, StatData.FileSize);
				return true;
			}

			if (BlockFileSizes.Contains(BlockId))
			{
				UE_LOGF(LogIoStoreOnDemand, Warning, "Found duplicate CAS block '%ls'", FilenameOrDirectory);
				return true;
			}

			BlockFileSizes.Add(BlockId, uint64(StatData.FileSize));

			return true;
		}

		FBlockFileSizes&	BlockFileSizes;
	};

	FBlockFileSizes OutBlockFileSizes;

	IPlatformFile& Ipf = FPlatformFileManager::Get().GetPlatformFile();
	FDirectoryVisitor Visitor(OutBlockFileSizes);
	Ipf.IterateDirectoryStat(*RootDirectory, Visitor);

	return OutBlockFileSizes;
}

void FCas::Compact()
{
	UE::TUniqueLock Lock(Mutex);
	Lookup.Compact();
	BlockIds.Compact();
}

FResult FCas::Verify(TArray<FCasAddr>& OutRemovedChunksAddrs, TMap<FCasBlockId, uint64>& OutOverBudgetBlocks)
{
	using namespace UE::IoStore::OnDemand;

	const FBlockFileSizes	BlockFiles = FindAllBlockFiles();
	uint64					TotalVerifiedBytes = 0;
	FResult					Result = MakeValue();

	const int64 Now = FDateTime::UtcNow().GetTicks();

	IPlatformFile& Ipf = FPlatformFileManager::Get().GetPlatformFile();

	auto VerifyTimestamp = [this, &Ipf, Now](
		int64& InOutUtcTicks, const FCasBlockId BlockId, const TCHAR* TimestampName)
	{
		const int64 TimestampValueIfMissing = FCas::GetTimestampForMissingValue();
		const int64 MinimumTimestamp = FCas::GetMinimumTimestamp();

		const FString Filename = FCas::GetBlockFilename(BlockId);

		bool bTimestampOk = false;
		if (InOutUtcTicks == 0)
		{
			UE_LOGF(LogIoStoreOnDemand, Warning, "Found missing %ls time for CAS block '%ls'", TimestampName, *Filename);
		}
		else if (InOutUtcTicks < 0)
		{
			UE_LOGF(LogIoStoreOnDemand, Warning, "Found negative %ls time for CAS block '%ls'", TimestampName, *Filename);
		}
		else if (InOutUtcTicks < MinimumTimestamp)
		{
			UE_LOGF(LogIoStoreOnDemand, Warning, "Found invalid %ls time for CAS block '%ls'", TimestampName, *Filename);
		}
		else if (InOutUtcTicks > Now)
		{
			UE_LOGF(LogIoStoreOnDemand, Warning, "Found future %ls time for CAS block '%ls'", TimestampName, *Filename);
			InOutUtcTicks = Now;
			bTimestampOk = true;
		}
		else
		{
			bTimestampOk = true;
		}

		if (bTimestampOk)
		{
			return;
		}

	#if UE_ONDEMANDINSTALLCACHE_USE_MODTIME
		FDateTime ModTime = Ipf.GetTimeStamp(*Filename);
		if (ensure(ModTime > FDateTime::MinValue()))
		{
			if (ModTime < MinimumTimestamp)
			{
				UE_LOGF(LogIoStoreOnDemand, Warning, "Unusable %ls time and found invalid file mod time for CAS block '%ls'", TimestampName, *Filename);
				InOutUtcTicks = TimestampValueIfMissing;
			}
			else if (ModTime > Now)
			{
				UE_LOGF(LogIoStoreOnDemand, Warning, "Unusable %ls time and found future file mod time so using now time for CAS block '%ls'", TimestampName, *Filename);
				InOutUtcTicks = Now;
			}
			else
			{
				UE_LOGF(LogIoStoreOnDemand, Warning, "Unusable %ls time so using file mod time %ls for CAS block '%ls'", TimestampName, *ModTime.ToString(), *Filename);
				InOutUtcTicks = ModTime.GetTicks();
			}
		}
		else
	#endif // UE_ONDEMANDINSTALLCACHE_USE_MODTIME
		{
			// Failed to get mod time
			UE_LOGF(LogIoStoreOnDemand, Warning, "Unusable %ls time for CAS block '%ls'", TimestampName, *Filename);
			InOutUtcTicks = TimestampValueIfMissing;
		}
	};

	UE::TUniqueLock Lock(Mutex);

	for (auto BlockIt = BlockIds.CreateIterator(); BlockIt; ++BlockIt)
	{
		const FCasBlockId BlockId = BlockIt->Key;
		FCasBlockState& BlockState = BlockIt->Value;

		FString ErrorMessage;

		if (const uint64* FileSize = BlockFiles.Find(BlockId))
		{
			VerifyTimestamp(BlockState.CreationUtcTicks,	BlockId, TEXT("creation"));

			if (*FileSize > GetMaxBlockSize())
			{
				OutOverBudgetBlocks.Add(BlockId, *FileSize);
			}

			if (*FileSize <= std::numeric_limits<uint32>::max())
			{
				BlockState.Size = uint32(*FileSize);
				TotalVerifiedBytes += *FileSize;
				continue;
			}

			const FString Filename = GetBlockFilename(BlockId);
			ErrorMessage = FString::Printf(TEXT("Invalid file size %" UINT64_FMT " for CAS block '%s'"), *FileSize, *Filename);
			UE_LOGF(LogIoStoreOnDemand, Warning, "%ls", *ErrorMessage);
		}
		else
		{
			const FString Filename = GetBlockFilename(BlockId);
			ErrorMessage = FString::Printf(TEXT("Missing CAS block '%s'"), *Filename);
			UE_LOGF(LogIoStoreOnDemand, Warning, "%ls", *ErrorMessage);
		}

		BlockIt.RemoveCurrent();
		Result = MakeCasError<void>(CasType, ECasErrorCode::VerifyFailed, EIoErrorCode::NotFound, MoveTemp(ErrorMessage));
	}

	UE_LOGF(LogIoStoreOnDemand, Log, "Verified %d CAS blocks of total %.2lf MiB",
		BlockIds.Num(), ToMiB(TotalVerifiedBytes));

	for (const TPair<FCasBlockId, uint64>& Kv : BlockFiles)
	{
		const FCasBlockId BlockId = Kv.Key;
		if (BlockIds.Contains(BlockId))
		{
			continue;
		}

		const FString Filename = GetBlockFilename(BlockId);
		if (Ipf.DeleteFile(*Filename))
		{
			UE_LOGF(LogIoStoreOnDemand, Warning, "Deleted orphaned CAS block '%ls'", *Filename);
		}
	}

	TSet<FString> MissingReferencedBlocks;
	for (auto It = Lookup.CreateIterator(); It; ++It)
	{
		if (!BlockIds.Contains(It->Value.BlockId))
		{
			FString Filename		= GetBlockFilename(It->Value.BlockId);
			FString ErrorMessage	= FString::Printf(TEXT("Missing CAS block '%s'"), *Filename);
			MissingReferencedBlocks.Add(MoveTemp(Filename));

			OutRemovedChunksAddrs.Add(It->Key);
			It.RemoveCurrent();

			Result = MakeCasError<void>(CasType, ECasErrorCode::VerifyFailed, EIoErrorCode::NotFound, MoveTemp(ErrorMessage));
		}
	}

	for (const FString& Filename : MissingReferencedBlocks)
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, "Lookup references missing CAS block '%ls'", *Filename);
	}

	return Result;
}

int64 FCas::GetTimestampForMissingValue()
{
	const FDateTime Now = FDateTime::UtcNow();
	const FTimespan FourWeeks = FTimespan::FromDays(4*7);
	const FDateTime FourWeeksAgo = Now - FourWeeks;
	return FourWeeksAgo.GetTicks();
}

int64 FCas::GetMinimumTimestamp()
{
	// FCas didn't exist prior to 2024.4.24 so no date before then is valid.
	FDateTime MinTime = FDateTime(2024, 4, 24);
	return MinTime.GetTicks();
}

FResult FCas::CloseBlockFileHandle(FCasBlockId BlockId, FCasBlockState& BlockState)
{
	using namespace UE::IoStore::OnDemand;

	FIoFileHandle* Handle = BlockState.WeakHandle.TryGet<FIoFileHandle>();
	if (Handle == nullptr || Handle->IsValid() == false)
	{
		return MakeValue();
	}

	if (FIoStatus Status = FPlatformIoDispatcher::Get().CloseFile(*Handle); Status.IsOk() == false)
	{
		const FString Filename = GetBlockFilename(BlockId);
		return MakeCasError<void>(
			CasType,
			ECasErrorCode::CloseBlockFailed, Status.GetErrorCode(),
			FString::Printf(TEXT("Failed to close cache block '%s'"), *Filename));
	}

	BlockState.WeakHandle.Set<FIoFileHandle>(FIoFileHandle());
	return MakeValue();
}

///////////////////////////////////////////////////////////////////////////////
void FCas::LoadSnapshot(FCasSnapshot::FCasState&& Snapshot)
{
	TUniqueLock Lock(Mutex);

	Lookup.Reserve(Snapshot.ChunkLocations.Num());
	for (TPair<FCasAddr, FCasLocation>& Kv : Snapshot.ChunkLocations)
	{
		Lookup.Add(MoveTemp(Kv));
	}

	MetadataLookup.Reserve(Snapshot.ChunkMetadata.Num());
	for (TPair<FCasAddr, FCasMetadata>& Kv : Snapshot.ChunkMetadata)
	{
		MetadataLookup.Add(MoveTemp(Kv));
	}

	BlockIds.Reserve(Snapshot.Blocks.Num());
	for (const FCasSnapshot::FBlock& Block : Snapshot.Blocks)
	{
		FCasBlockState& BlockState = BlockIds.Add(Block.BlockId);
		BlockState.CreationUtcTicks = Block.CreationTime;
	}
}

///////////////////////////////////////////////////////////////////////////////
FResult FCas::ApplyJournalEntry(const FCasJournal::FEntry& JournalEntry)
{
	switch (JournalEntry.Type())
	{
	case FCasJournal::FEntry::EType::ChunkLocation:
	{
		const FCasJournal::FEntry::FChunkLocation& ChunkLocation = JournalEntry.ChunkLocation;
		if (ChunkLocation.CasLocation.IsValid())
		{
			FCasLocation& Loc = Lookup.FindOrAdd(ChunkLocation.CasAddr);
			Loc = ChunkLocation.CasLocation;
			if (IsChunkCreationTimeEnabled() && ChunkLocation.CasMetadata.IsValid())
			{
				MetadataLookup.Add(ChunkLocation.CasAddr, ChunkLocation.CasMetadata);
			}
		}
		else
		{
			Lookup.Remove(ChunkLocation.CasAddr);
			MetadataLookup.Remove(ChunkLocation.CasAddr);
		}
		break;
	}
	case FCasJournal::FEntry::EType::BlockCreated:
	{
		const FCasJournal::FEntry::FBlockOperation& Op = JournalEntry.BlockOperation;
		FCasBlockState& BlockState = BlockIds.FindOrAdd(Op.BlockId);
		BlockState.CreationUtcTicks = Op.UtcTicks;
		break;
	}
	case FCasJournal::FEntry::EType::BlockDeleted:
	{
		const FCasJournal::FEntry::FBlockOperation& Op = JournalEntry.BlockOperation;
		BlockIds.Remove(Op.BlockId);
		break;
	}
	case FCasJournal::FEntry::EType::BlockAccess:
	{
		// Noop, kept for backwards compatibility
		break;
	}
	case FCasJournal::FEntry::EType::BlockModification:
	{
		// Noop, kept for backwards compatibility
		break;
	}
	case FCasJournal::FEntry::EType::DiskQuota:
	{
		// Applied by FOnDemandInstallCache, the CAS does not enforce its quota
		break;
	}
	case FCasJournal::FEntry::EType::BuildVersion:
	{
		// Tracked by FOnDemandInstallCache
		break;
	}
	};

	return MakeValue();
}

///////////////////////////////////////////////////////////////////////////////
// Defrag, purge and prune compaction can move a chunk to another block and delete the one it was in between looking the
// chunk up and opening the block. A read whose open fails looks the chunk up again and retries, at most this many times.
static constexpr int32 MaxChunkMovesPerRead = 2;

/**
 * After opening the block at InOutLoc failed, whether the chunk has moved to another block since it was looked up.
 * @param InOutLoc	The chunk's location, updated to the one it moved to.
 */
static bool FindMovedChunk(const FCas& Cas, const FCasAddr& ChunkAddr, FCasLocation& InOutLoc)
{
	const FCasLocation MovedLoc = Cas.FindChunk(ChunkAddr);
	if (MovedLoc.IsValid() == false || MovedLoc == InOutLoc)
	{
		return false;
	}

	UE_LOGF(LogIoStoreOnDemand, Verbose, "CAS %ls chunk moved from block %u to block %u before it was read",
		LexToString(Cas.GetType()), InOutLoc.BlockId.Id, MovedLoc.BlockId.Id);
	InOutLoc = MovedLoc;
	return true;
}

///////////////////////////////////////////////////////////////////////////////
FInstallCacheHandle::~FInstallCacheHandle() = default;

class FInstallCacheHandleImpl : public FInstallCacheHandle
{
public:
	TStaticArray<TArray<FEagerDefragChunkList>, EOnDemandInstallCasType::Count> EagerDefragCandidateChunks;
	TStaticArray<bool, EOnDemandInstallCasType::Count> bUsed{ InPlace, false };
};

///////////////////////////////////////////////////////////////////////////////
class FOnDemandInstallCache final
	: public IOnDemandInstallCache 
{
#if WITH_IOSTORE_ONDEMAND_TESTS
	friend struct FOnDemandInstallCacheTestAccess;
#endif

	using FSharedBackendContextRef	= TSharedRef<const FIoDispatcherBackendContext>;
	using FSharedBackendContext		= TSharedPtr<const FIoDispatcherBackendContext>;

	struct FChunkRequest
	{
		explicit FChunkRequest(
			FIoRequestImpl* Request,
			FOnDemandChunkInfo&& Info,
			FIoOffsetAndLength Range,
			uint64 RequestedRawSize)
				: DispatcherRequest(Request)
				, ChunkInfo(MoveTemp(Info))
				, RawSize(RequestedRawSize)
				, ChunkRange(Range)
		{
			check(DispatcherRequest != nullptr);
			check(ChunkInfo.IsValid());
			check(Request->NextRequest == nullptr);
			check(Request->BackendData == nullptr);
		}

		FMutableMemoryView AllocBuffer(uint64 Size)
		{
			if (Buffer.GetSize() != Size)
			{
				Buffer = FIoBuffer(Size);
			}

			return Buffer.GetMutableView();
		}

		static FChunkRequest* Get(FIoRequestImpl& Request)
		{
			return static_cast<FChunkRequest*>(Request.BackendData);
		}

		static FChunkRequest& GetRef(FIoRequestImpl& Request)
		{
			check(Request.BackendData);
			return *static_cast<FChunkRequest*>(Request.BackendData);
		}

		static FChunkRequest& Attach(FIoRequestImpl& Request, FChunkRequest* ChunkRequest)
		{
			check(Request.BackendData == nullptr);
			check(ChunkRequest != nullptr);
			Request.BackendData = ChunkRequest;
			return *ChunkRequest;
		}

		static TUniquePtr<FChunkRequest> Detach(FIoRequestImpl& Request)
		{
			void* ChunkRequest = nullptr;
			Swap(ChunkRequest, Request.BackendData);
			return TUniquePtr<FChunkRequest>(static_cast<FChunkRequest*>(ChunkRequest));
		}

		/**
		 * Called by the async read's callback and by ReadAsync once FileReadRequest is stored, in either order and possibly on
		 * the same thread. Returns true for the second of the two, which queues the completion.
		 */
		bool ArriveAtReadCompletion()
		{
			return PendingReadParties.fetch_sub(1, std::memory_order_acq_rel) == 1;
		}

		FSharedAsyncFileHandle			SharedFileHandle;
		TUniquePtr<IAsyncReadRequest>	FileReadRequest;
		FIoFileReadRequest				IoFileReadRequest;
		FIoRequestImpl*					DispatcherRequest = nullptr;
		FOnDemandChunkInfo				ChunkInfo;
		FIoBuffer						Buffer;
		uint64							RawSize = 0;
		FIoOffsetAndLength				ChunkRange;
		FCasBlockId						BlockId;
		EOnDemandInstallCasType			CasType = EOnDemandInstallCasType::None;
		std::atomic<int32>				PendingReadParties{ 2 };
		/** The status to complete with, set before the request is queued for completion. */
		EIoErrorCode					CompletionStatus = EIoErrorCode::Ok;
	};

	struct FPendingChunks
	{
		void Configure(uint64 InMaxSize, bool bInChunkCreationTimeEnabled)
		{
			MaxSize						= FMath::Clamp(InMaxSize, 1ull << 20, 64ull << 20);
			bChunkCreationTimeEnabled	= bInChunkCreationTimeEnabled;
		}

		bool IsEmpty() const
		{
			check(Chunks.Num() == ChunkAddrs.Num());
			return TotalSize == 0 && Chunks.IsEmpty() && ChunkAddrs.IsEmpty();
		}

		void Append(FIoBuffer&& Chunk, const FCasAddr& ChunkAddr, int64 InCreationUtcTicks)
		{
			check(Chunks.Num() == ChunkAddrs.Num());
			TotalSize += Chunk.GetSize();
			ChunkAddrs.Add(ChunkAddr);
			Chunks.Add(MoveTemp(Chunk));
			if (bChunkCreationTimeEnabled)
			{
				CreationUtcTicks.Add(InCreationUtcTicks);
			}
		}

		void Reset()
		{
			Chunks.Reset();
			ChunkAddrs.Reset();
			CreationUtcTicks.Reset();
			TotalSize = 0;
		}

		/** Creation time of the next block a flush creates for these chunks */
		int64 TakeNewBlockUtcTicks() const
		{
			// Each block gets a later time than the one before, so blocks created by one flush keep their order
			LastNewBlockUtcTicks = NewBlockUtcTicks > 0 ? NewBlockUtcTicks++ : FDateTime::UtcNow().GetTicks();
			return LastNewBlockUtcTicks;
		}

		void Dequeue(int32 Num)
		{
			check(Chunks.Num() == ChunkAddrs.Num());
			const int32 Count = FMath::Min(Num, Chunks.Num());

			uint64 SizeTrimmed = 0;
			for (int32 i = 0; i < Count; ++i)
			{
				SizeTrimmed += Chunks[i].GetSize();
			}

			check(TotalSize >= SizeTrimmed);
			TotalSize -= SizeTrimmed;

			Chunks.RemoveAt(0, Count, EAllowShrinking::No);
			ChunkAddrs.RemoveAt(0, Count, EAllowShrinking::No);
			if (bChunkCreationTimeEnabled)
			{
				CreationUtcTicks.RemoveAt(0, Count, EAllowShrinking::No);
			}
		}

		const FIoBuffer* FindChunk(const FCasAddr& ChunkAddr) const
		{
			const int32 PendingIdx = ChunkAddrs.IndexOfByKey(ChunkAddr);
			return (PendingIdx == INDEX_NONE) ? nullptr : &Chunks[PendingIdx];
		}

		bool ContainsChunk(const FCasAddr& ChunkAddr) const
		{
			return ChunkAddrs.Contains(ChunkAddr);
		}

		bool IsMaxSizeExceeded() const { return TotalSize >= MaxSize; }

		TArray<FIoBuffer>		Chunks;
		TArray<FCasAddr>		ChunkAddrs;
		TArray<int64>			CreationUtcTicks;
		uint64					TotalSize = 0;
		uint64					MaxSize = 0;
		// Creation time given to the next block created to hold these chunks, now if 0. Compaction dates the blocks it
		// writes by the blocks their chunks came from, so they keep their place in the eviction order.
		mutable int64			NewBlockUtcTicks = 0;
		// Creation time of the last block created to hold these chunks, 0 if none
		mutable int64			LastNewBlockUtcTicks = 0;
		// Flush to FCacheState::CompactionBlock, which is never journaled as current, instead of the current block
		bool					bCompactionOutput = false;
		mutable FSharedMutex	SharedMutex;
		bool					bChunkCreationTimeEnabled = false;
	};

	struct FCacheState
	{
		FCacheState(EOnDemandInstallCasType InType) : Cas(InType) {}

		FCas						Cas;
		FPendingChunks				PendingChunks;
		std::atomic<FCasBlockId>	CurrentBlock{ FCasBlockId::Invalid };
		// The block compaction is appending to, if any. Not the current block, but written to like it.
		std::atomic<FCasBlockId>	CompactionBlock{ FCasBlockId::Invalid };
		FSharedMutex				PurgeDefragMutex;
		// Use GetDiskQuota and StoreDiskQuota
		std::atomic<uint64>			DiskQuota{ 0 };
		// Configured DiskQuota. The starting quota, the smallest that can be set at runtime, and the quota after a reset.
		uint64						MinDiskQuota{ 0 };
		// Hash of the build version the CAS was last pruned for, 0 if it never recorded one. Written on startup, reset
		// or prune, and only compared, so relaxed accesses are enough.
		std::atomic<uint64>			BuildVersion{ 0 };
		uint32						EagerDefragBlockCount{ 0 };
#if UE_IAD_CACHE_LAYOUT_DEBUG
		// Progress of the running defrag for debug displays, all zero or invalid when no defrag is running. Each value is
		// read on its own, so a reader can see them from slightly different moments.
		std::atomic<FCasBlockId>	DefragSourceBlock{ FCasBlockId::Invalid };
		std::atomic<int32>			DefragBlockCount{ 0 };
		std::atomic<int32>			DefraggedBlockCount{ 0 };
		std::atomic<uint64>			DefragMoveSize{ 0 };
		std::atomic<uint64>			DefragMovedSize{ 0 };
		// Chunk bytes of the last write cycle, for debug displays
		std::atomic<uint64>			LastWriteSize{ 0 };
		// Block the last write cycle wrote chunks to, for debug displays
		std::atomic<FCasBlockId>	LastWriteBlock{ FCasBlockId::Invalid };
#endif
		// See FOnDemandInstallCasConfig::PruneMinStaleRatio
		float						PruneMinStaleRatio{ 0.0f };
		FString						StorageCategory;
#if UE_ONDEMANDINSTALLCACHE_EXCLUSIVE_WRITE
		FMutex						CurrentBlockWriteMutex;
#endif // UE_ONDEMANDINSTALLCACHE_EXCLUSIVE_WRITE

		// The quota is only written by one thread at a time, on startup, reset or a resize, and no other data is published
		// through it, so readers on other threads only need an untorn value
		uint64						GetDiskQuota() const { return DiskQuota.load(std::memory_order_relaxed); }
		void						StoreDiskQuota(uint64 InDiskQuota) { DiskQuota.store(InDiskQuota, std::memory_order_relaxed); }
		// The disk quota less one MaxBlockSize kept free for defrag
		uint64						GetMaxCacheSize() const { return GetMaxCacheSize(GetDiskQuota()); }
		uint64						GetMaxCacheSize(uint64 InDiskQuota) const { return InDiskQuota - Cas.GetMaxBlockSize(); }
		// The MMap CAS can't be pruned, so it never has a prune pending
		bool						IsPrunePending() const { return Cas.GetType() != EOnDemandInstallCasType::MMap && BuildVersion.load(std::memory_order_relaxed) != GetInstallCacheBuildVersion(); }
		bool						IsBlockBeingWritten(FCasBlockId BlockId) const { return BlockId == CurrentBlock.load() || BlockId == CompactionBlock.load(); }
	};

	/** A chunk that defrag or compaction moves out of a block */
	struct FDefragBlockReferencedChunk
	{
		FOnDemandChunkHash	Hash;
		FIoChunkId			ChunkId;
		uint32				BlockOffset = 0;
		uint32				DiskSize = 0;
	};

	/** A block that defrag or compaction rewrites, with the chunks that are moved out of it before it is deleted */
	struct FDefragBlock
	{
		FCasBlockId BlockId;
		int64 CreationTime = 0;
		// Bytes dropped with the block, for stats
		uint64 EvictionSize = 0;
		TArray<FDefragBlockReferencedChunk> ReferencedChunks;
		TArray<FCasMetadata> ReferencedChunkMetadata;

		FDefragBlock(const FCasBlockId InBlockId, const FCasBlockInfo& InBlockInfo)
			: BlockId(InBlockId)
			, CreationTime(InBlockInfo.CreationTime)
			, EvictionSize(ensure(InBlockInfo.RefSize <= InBlockInfo.UsedSize) ? InBlockInfo.UsedSize - InBlockInfo.RefSize : 0)
		{ }
	};

	/** The chunks a compaction keeps, by the block they are in */
	struct FLiveBlock
	{
		uint64 LiveSize = 0;
		TArray<FDefragBlockReferencedChunk> Chunks;
		TArray<FCasMetadata> ChunkMetadata;
	};
	using FLiveBlockMap = TMap<FCasBlockId, FLiveBlock>;

	/** What writing one dedicated CAS block cost. Populated even when the write fails part way through. */
	struct FDedicatedBlockWrite
	{
		int32	FlushedChunkCount = 0;
		uint64	CasBytes = 0;
		uint64	JournalBytes = 0;
		uint32	OpCount = 0;
	};

	enum EVisitedChunk : uint8
	{
		None = 0,
		Cached = (1 << 0),
		Referenced = (1 << 1)
	};
	FRIEND_ENUM_CLASS_FLAGS(EVisitedChunk);

public:
	FOnDemandInstallCache(const FOnDemandInstallCacheConfig& Config, FString RootDirectory, FOnDemandIoStore& IoStore, IDiskCacheGovernor& Governor);
	virtual ~FOnDemandInstallCache();

	// IIoDispatcherBackend
	virtual void								Initialize(FSharedBackendContextRef Context) override;
	virtual void								Shutdown() override;
	virtual void								ResolveIoRequests(FIoRequestList Requests, FIoRequestList& OutUnresolved) override;
	virtual FIoRequestImpl*						GetCompletedIoRequests() override;
	virtual void								CancelIoRequest(FIoRequestImpl* Request) override;
	virtual void								UpdatePriorityForIoRequest(FIoRequestImpl* Request) override;
	virtual bool								DoesChunkExist(const FIoChunkId& ChunkId) const override;
	virtual TIoStatusOr<uint64>					GetSizeForChunk(const FIoChunkId& ChunkId) const override;
	virtual TIoStatusOr<FIoMappedRegion>		OpenMapped(const FIoChunkId& ChunkId, const FIoReadOptions& Options) override;
	virtual const TCHAR*						GetName() const override;

	// IOnDemandInstallCache
	virtual TUniquePtr<FInstallCacheHandle>		BeginInstall() override;
	virtual void								BeginPinCachedChunks(FInstallCacheHandle& Handle) override;
	virtual void								PinCachedChunks(
													FInstallCacheHandle& Handle,
													FOnDemandChunkInfoList& Chunks,
													TFunctionRef<void(int32, bool)> OnChunkFound) override;
	virtual FResult								PinPendingChunks(FInstallCacheHandle& Handle) override;
	virtual void								PinWhenFlushed(FInstallCacheHandle& Handle, FOnDemandChunkInfoList& Chunks, int32 EntryIndex) override;
	virtual void								ReleaseDeferredPins(FInstallCacheHandle& Handle) override;
	virtual FResult								PutChunk(EOnDemandInstallCasType CasType, FIoBuffer&& Chunk, const FCasAddr& ChunkHash) override;
	virtual void								PostPutChunk(FInstallCacheHandle& Handle, EOnDemandInstallCasType CasType) override;
	virtual FInstallCachePurgeHandle			BeginPurge(EOnDemandInstallCasType CasType) override;
	virtual void								AddToPurge(FInstallCachePurgeHandle& Handle, EOnDemandInstallCasType CasType, uint64 Size) override;
	virtual FResult								Purge(const FInstallCachePurgeHandle& Handle) override;
	virtual FResult								PurgeAllUnreferenced(EOnDemandInstallCasType CasType, bool bDefrag, const uint64* BytesToPurge = nullptr) override;
	virtual FResult								DefragAll(EOnDemandInstallCasType CasType, const uint64* BytesToFree = nullptr) override;
	virtual FResult								SetDiskQuota(EOnDemandInstallCasType CasType, TOptional<uint64> DiskQuota, uint64& OutOldDiskQuota, uint64& OutNewDiskQuota) override;
	virtual TOptional<uint64>					GetDiskQuota(EOnDemandInstallCasType CasType) const override;
	virtual FResult								Prune(EOnDemandInstallCasType CasType, TConstArrayView<FString> MountIds, uint64& OutPrunedSize, uint64& OutRewrittenSize) override;
	virtual bool								IsPrunePending(EOnDemandInstallCasType CasType) const override;
	virtual TStaticArray<FOnDemandInstallCacheEstimate, EOnDemandInstallCasType::Count> EstimateInstall(
													const TStaticArray<uint64, EOnDemandInstallCasType::Count>& DownloadSizeByCasType,
													const TStaticArray<uint64, EOnDemandInstallCasType::Count>& InFlightSizeByCasType) override;
	virtual FResult								EagerDefrag(FInstallCacheHandle& Handle) override;
	virtual bool								IsEagerDefragRequired(FInstallCacheHandle& Handle) override;
	virtual FResult								ConditionallyFlushInstall(FInstallCacheHandle& Handle) override;
	virtual FResult								Verify() override;
	virtual FOnDemandInstallCacheUsage			GetCacheUsage(EOnDemandGetCacheUsageOptions Options) override;

private:
	void										RegisterConsoleCommands();
	FResult										Reset();
	FResult										InitialVerify();
	void										AddReferencesToBlocks(
													const FCacheState& CacheState,
													const TArray<FSharedOnDemandContainer>& Containers, 
													const TArray<TBitArray<>>& ChunkEntryIndices,
													FCasBlockInfoMap& BlockInfoMap,
													uint64& OutTotalReferencedBytes,
													bool bVerifyReferences = true) const;
	FResult										PurgeInternal(
													FCacheState& CacheState, 
													FCasBlockInfoMap& BlockInfo, 
													uint64 TotalBytesToPurge, 
													uint64& OutTotalPurgedBytes);
	FResult										Defrag(
													FCacheState& CacheState,
													const TArray<FSharedOnDemandContainer>& Containers,
													const TArray<TBitArray<>>& ChunkEntryIndices,
													FCasBlockInfoMap& BlockInfo, 
													const uint64* TotalBytesToFree = nullptr,
													uint64* OutTotalFreedBytes = nullptr);
	FResult										RewriteDefragBlock(
													FCacheState& CacheState,
													FDefragBlock& DefragBlock,
													FPendingChunks& DefragPendingChunks,
													uint64 TotalCachedBytes,
													uint64 RequestedBytes,
													bool bFromDefrag = true);
	void										CollectLiveChunks(
													const FCacheState& CacheState,
													const TArray<FSharedOnDemandContainer>& Containers,
													const TArray<TBitArray<>>& IsChunkEntryKept,
													FLiveBlockMap& OutLiveBlocks) const;
	FResult										Compact(
													FCacheState& CacheState,
													FLiveBlockMap& LiveBlocks,
													double MinStaleRatio,
													uint64& OutFreedBytes,
													uint64& OutRewrittenBytes);
	FResult										FlushPendingChunksForPrune(FCacheState& CacheState);
	FResult										PruneContainers(
													FCacheState& CacheState,
													TArray<FSharedOnDemandContainer>&& Containers,
													TArray<TBitArray<>>&& IsChunkEntryKept,
													TConstArrayView<FSharedOnDemandContainer> ListedContainers,
													TConstArrayView<FString> MountIds,
													uint64& OutPrunedSize,
													uint64& OutRewrittenSize);
	FResult										CommitBuildVersion(FCacheState& CacheState);
	bool										Resolve(FIoRequestImpl* Request);
	void										ResolveFromAttachedChunk(FIoRequestImpl* Request, FOnDemandChunkInfo&& ChunkInfo, const FOnDemandAttachedChunkEntry& AttachedChunk);
	/** Reads the requested range of the chunk whose encoded data is at ChunkFileOffset in the file. OnRead runs first when the read completes or fails to issue. */
	void										ReadPlatformIo(FIoRequestImpl* Request, FIoFileHandle FileHandle, uint64 ChunkFileOffset, TFunction<void(FIoRequestImpl&, const FIoFileReadResult&)> OnRead);
	void										ReadAsync(FIoRequestImpl* Request, FSharedAsyncFileHandle FileHandle, uint64 ChunkFileOffset);
	void										ReadAttachedChunkFile(FIoRequestImpl* Request, FOnDemandAttachedChunkFile& File, uint64 ChunkFileOffset);
	bool										ResolveFromCas(FCacheState& CacheState, FIoRequestImpl* Request);
#if UE_ONDEMANDINSTALLCACHE_EXCLUSIVE_WRITE
	void										ResolveFromBlockBeingWritten(FCacheState& CacheState, FIoRequestImpl* Request, const FCasLocation& CasLoc);
#endif
	void										CompleteRequest(FIoRequestImpl* Request, EIoErrorCode Status);
	void										EnqueueCompletion(FIoRequestImpl* Request, EIoErrorCode Status);
	FIoRequestImpl*								DequeueCompletion();
	void										ExecuteCompletion(FIoRequestImpl* Request);
	void										ExecuteCompletionsWhileOversubscribed();
	void										LaunchCompletionWorker();
	void										RunCompletionWorker();
	void										ReleaseCompletionWorker();
	void										WaitForCompletionsIdle();
	static bool									IsOversubscribed();
	FResult										FlushPendingChunks(FCacheState& CacheState, FPendingChunks& Chunks);
	FResult										ForceFlushPendingChunks(FCacheState& CacheState, FPendingChunks& Chunks);
	FResult										FlushPendingChunksImpl(FCacheState& CacheState, const FPendingChunks& Chunks, int32& OutFlushedChunkCount);
	FResult										WriteDedicatedCasBlock(FCacheState& CacheState, const FPendingChunks& Chunks, int32 ChunkIdx, FDedicatedBlockWrite& OutWritten);
	FResult										FlushCas(FCacheState& CacheState);
	void										AddDeferredPin(FInstallCacheHandle& Handle, FOnDemandChunkInfoList& Chunks, int32 EntryIndex);
	void										ApplyDeferredPins(const FCacheState& CacheState);
	bool										VerifyCachedChunk(FCacheState& CacheState, const FOnDemandChunkInfoList& Chunks, int32 EntryIndex, const FCasLocation& CasLoc, FIoBuffer& Buffer);
	FString										GetJournalFilename() const { return CacheDirectory / TEXT("cas.jrn"); }
	FString										GetSnapshotFilename() const { return CacheDirectory / TEXT("cas.snp"); }
	FCacheState*								GetCacheState(EOnDemandInstallCasType CacheType);
	const FCacheState*							GetCacheState(EOnDemandInstallCasType CacheType) const;
	FResult										PurgeInternal(EOnDemandInstallCasType CasType, uint64 BytesToInstall, bool* bOutDidDefrag = nullptr);
	FResult										EagerDefragInternal(EOnDemandInstallCasType CasType, TConstArrayView<FEagerDefragChunkList> ChunkHahses);
	FResult										PutChunkInternal(EOnDemandInstallCasType CasType, FIoBuffer&& Chunk, const FCasAddr& ChunkAddr, int64 ChunkCreationTime);
	static void									ApplyDiskQuota(FCacheState& CacheState, uint64 DiskQuota);
	// Report the cache size to the stats, which only a purge for an install otherwise updates
	static void									ReportCacheSize(const FCacheState& CacheState);
	void										UpdateStorageCategoryQuotas() const;
	UE::IoStore::OnDemand::FInstallCacheErrorState MakeInstallCacheErrorState(FCacheState& CacheState, uint64 TotalCachedBytes = 0, uint64 RequestedBytes = 0, uint32 LineNo = __builtin_LINE());
	void										HandleSignatureError(FCacheState& CacheState, FIoRequestImpl& DispatcherRequest, uint32 BlockId);

	FOnDemandIoStore&			IoStore;
	IDiskCacheGovernor&			Governor;
	FString						CacheDirectory;
	FSharedBackendContext		BackendContext;
	FIoRequestList				CompletedRequests;
	FMutex						Mutex;

	/**
	 * Reads waiting to be decoded and completed, by up to iax.InstallCacheCompletionWorkerCount tasks, or by the I/O
	 * dispatcher thread while the task scheduler is oversubscribed. Each request's status is in its FChunkRequest.
	 */
	FIoRequestList				CompletionQueue;
	FMutex						CompletionQueueMutex;
	int32						ActiveCompletionWorkerCount = 0;
	std::atomic<int32>			RunningCompletionTaskCount{ 0 };
	bool						bCompletionShuttingDown = false;
	uint64						MaxJournalSize;

	TArray<FCacheState>			CacheStates;
	FEventRef					ShutdownEvent{EEventMode::ManualReset};

	struct FDeferredPin
	{
		FInstallCacheHandle*	Handle = nullptr;
		// Points into the install request's resolved chunk entries array. Safe only because that array is filled
		// before pinning and never grows while pins exist; ReleaseDeferredPins must run before it is moved or emptied.
		FOnDemandChunkInfoList*	Chunks = nullptr;
		int32					EntryIndex = INDEX_NONE;
	};
	// References to MMap chunks that were only in the pending buffer, added once a flush writes them to disk
	TArray<FDeferredPin>		DeferredPins;
	FMutex						DeferredPinsMutex;
	// Cached chunks read back and verified this session, keyed by hash with the location that was read
	TMap<FCasAddr, FCasLocation>	VerifiedChunks;
	FMutex							VerifiedChunksMutex;
	static constexpr int32			MaxVerifiedChunks = 16 * 1024;

#if UE_IAD_DEBUG_CONSOLE_CMDS
	TArray<IConsoleCommand*> ConsoleCommands;
#endif // UE_IAD_DEBUG_CONSOLE_CMDS
};

///////////////////////////////////////////////////////////////////////////////
ENUM_CLASS_FLAGS(FOnDemandInstallCache::EVisitedChunk)

///////////////////////////////////////////////////////////////////////////////
FOnDemandInstallCache::FOnDemandInstallCache(const FOnDemandInstallCacheConfig& Config, FString RootDirectory, FOnDemandIoStore& InIoStore, IDiskCacheGovernor& InGovernor)
	: IoStore(InIoStore)
	, Governor(InGovernor)
	, CacheDirectory(MoveTemp(RootDirectory))
	, MaxJournalSize(Config.JournalMaxSize)
{
	using namespace UE::IoStore::OnDemand;

	const TStaticArray<int32, EOnDemandInstallCasType::Count>& CVarEagerDefragBlockCountByType = CVars::EagerDefragBlockCount();
	const TStaticArray<int64, EOnDemandInstallCasType::Count>& CVarDiskQuotaByType = CVars::InstallCacheDiskQuota();

	FResult InitResult = MakeValue();

	FOnDemandInstallCacheStats::OnInstallCacheInitialize();

	CacheStates.Empty(Config.CasConfig.Num());
	for (const FOnDemandInstallCasConfig& CasConfig : Config.CasConfig)
	{
		if (ensureAlways(CasConfig.Type != EOnDemandInstallCasType::None) == false)
		{
			continue;
		}

		FCacheState& CacheState = CacheStates.Emplace_GetRef(CasConfig.Type);
		FOnDemandInstallCacheStats::OnCasConfigured(CasConfig.Type);

		InitResult = CacheState.Cas.Configure(CasConfig);
		if (InitResult.HasError())
		{
			UE_LOGFMT(LogIoStoreOnDemand, Fatal, "Failed to configure install cache CAS {CasType}, error: {Error}", LexToString(CasConfig.Type), InitResult.GetError());
			return;
		}

		CacheState.PendingChunks.Configure(Config.MemoryQuota, CacheState.Cas.IsChunkCreationTimeEnabled());

		const int32 CVarEagerDefragBlockCount = CVarEagerDefragBlockCountByType[CasConfig.Type];
		auto GetMaxBlockCount = [&CacheState, &CasConfig](uint64 InDiskQuota) -> uint64
		{
			return (InDiskQuota - CacheState.Cas.GetMaxBlockSize()) / CasConfig.MaxBlockSize;
		};

		// One block of the quota is reserved for defragmentation overhead
		const uint64 SmallestDiskQuota = 2 * CacheState.Cas.GetMaxBlockSize();

		uint64 DiskQuota = CasConfig.DiskQuota;
		if (const int64 CVarDiskQuota = CVarDiskQuotaByType[CasConfig.Type]; CVarDiskQuota > 0 && !CasConfig.bDiskQuotaFromCommandLine)
		{
			// The CVar can come from a remote config rule, so a quota too small for the cache is ignored rather than fatal below
			const uint64 SmallestEagerDefragBlockCount = CVarEagerDefragBlockCount >= 0
				? FMath::Min<uint64>(CVarEagerDefragBlockCount, CasConfig.EagerDefragBlockCount)
				: CasConfig.EagerDefragBlockCount;
			if (uint64(CVarDiskQuota) < SmallestDiskQuota || GetMaxBlockCount(uint64(CVarDiskQuota)) <= SmallestEagerDefragBlockCount)
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Ignoring CVar iostore.InstallCacheDiskQuota of %.2lf MiB for CAS %ls, it can't hold %" UINT64_FMT " eager defrag blocks",
					ToMiB(uint64(CVarDiskQuota)), LexToString(CasConfig.Type), SmallestEagerDefragBlockCount);
			}
			else
			{
				DiskQuota = uint64(CVarDiskQuota);
			}
		}

		UE_LOGF(LogIoStoreOnDemand, Log, "Initializing install cache CAS %ls, MaxMemoryCacheSize=%.2lf MiB, DiskQuota=%.2lf MiB, MaxJournalSize=%.2lf KiB, MaxBlockSize=%.2lf MiB, MinBlockSize=%.2lf MiB",
			LexToString(CasConfig.Type), ToMiB(CacheState.PendingChunks.MaxSize), ToMiB(DiskQuota), ToKiB(MaxJournalSize), ToMiB(CacheState.Cas.GetMaxBlockSize()), ToMiB(CacheState.Cas.GetMinBlockSize()));

		if (DiskQuota < SmallestDiskQuota)
		{
			UE_LOGF(LogIoStoreOnDemand, Fatal, "Failed to initialize install cache CAS %ls - disk quota must be at least %.2lf MiB", LexToString(CasConfig.Type), ToMiB(SmallestDiskQuota));
			return;
		}

		TStringBuilder<256> CasDirectory;
		FPathViews::Append(CasDirectory, CacheDirectory, CasConfig.CasSubdirectory);

		CacheState.EagerDefragBlockCount = CasConfig.EagerDefragBlockCount;
		CacheState.PruneMinStaleRatio = CasConfig.PruneMinStaleRatio;

		const uint64 MaxBlockCount = GetMaxBlockCount(DiskQuota);
		if (CVarEagerDefragBlockCount >= 0)
		{
			if (MaxBlockCount <= CVarEagerDefragBlockCount)
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "CAS %ls - CVar iostore.EagerDefragBlockCount must be less than the maximum number of blocks the cache can accomodate. Ignoring CVar value.", LexToString(CasConfig.Type));
			}
			else
			{
				CacheState.EagerDefragBlockCount = CVarEagerDefragBlockCount;
			}
		}
		
		if (MaxBlockCount <= CacheState.EagerDefragBlockCount)
		{
			UE_LOGF(LogIoStoreOnDemand, Fatal, "Failed to initialize install cache CAS %ls - EagerDefragBlockCount must be less than the maximum number of blocks the cache can accomodate", LexToString(CasConfig.Type));
			return;
		}

		// Runtime quotas can only grow from here, so the checks above hold for all of them
		CacheState.MinDiskQuota = DiskQuota;
		CacheState.StorageCategory = CasConfig.StorageCategory;
		ApplyDiskQuota(CacheState, CacheState.MinDiskQuota);

		InitResult = CacheState.Cas.Open(CasDirectory);
		if (InitResult.HasError())
		{
			UE_LOGFMT(LogIoStoreOnDemand, Fatal, "Failed to initialize install cache CAS {CasType}, error: {Error}", LexToString(CasConfig.Type), InitResult.GetError());
			return;
		}
	}

	if (CacheStates.IsEmpty())
	{
		UE_LOGF(LogIoStoreOnDemand, Fatal, UTF8TEXT("Failed to configure install cache CAS! No valid configurations!"));
	}

	const FString SnapshotFilename = GetSnapshotFilename();
	const FString JournalFilename = GetJournalFilename();

	// Check for any temp files that indicate we are in an incosistent state
	if (InitResult.HasValue())
	{
		if (FCasSnapshot::TempFilesExist(SnapshotFilename, JournalFilename))
		{
			InitResult = MakeSnapshotError<void>(
				ECasErrorCode::InitializeFailed, EIoErrorCode::FileCorrupt, 
				FString::Printf(TEXT("Last snapshot update is incomplete, snapshot is in an inconsistent state")));
		}
	}

	// Check if the snapshot should be updated
	if (InitResult.HasValue())
	{
		IFileManager& Ifm = IFileManager::Get();

		// An out of date journal is recreated as well as an oversized one. Commit() only appends, so entries this
		// version writes would otherwise land under the old header and a build that predates them would accept the
		// journal and misread them. Folding it into the snapshot first keeps every chunk location.
		const int64 JournalSize = Ifm.FileSize(*JournalFilename);
		if (JournalSize > int64(MaxJournalSize) || FCasJournal::IsOutOfDate(JournalFilename))
		{
			TResult<int64> SnapshotResult = FCasSnapshot::AppendAndResetJournal(SnapshotFilename, JournalFilename);
			if (SnapshotResult.HasValue())
			{
				UE_LOGF(LogIoStoreOnDemand, Log, "Saved CAS snapshot '%ls' %.2lf KiB", *SnapshotFilename, ToKiB(SnapshotResult.GetValue()));
			}
			else
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Failed to update CAS snapshot from journal '%ls', error '%ls'",
					*JournalFilename, *SnapshotResult.GetError().GetErrorMessage(true).ToString());

				InitResult = MakeError(SnapshotResult.StealError());
			}
		}
	}

	// Try read the journal snapshot
	if (InitResult.HasValue())
	{
		int64 SnapshotSize = -1;
		TResult<FCasSnapshot> SnapshotResult = FCasSnapshot::Load(SnapshotFilename, &SnapshotSize);
		if (SnapshotResult.HasValue())
		{
			FCasSnapshot Snapshot = SnapshotResult.StealValue();
			
			UE_LOGF(LogIoStoreOnDemand, Log, "Loaded CAS snapshot '%ls' %.2lf KiB", *SnapshotFilename, ToKiB(SnapshotSize));

			for (FCacheState& CacheState : CacheStates)
			{
				FCasSnapshot::FCasState* SnapshotCasState = Algo::FindBy(Snapshot.CasState, CacheState.Cas.GetType(), &FCasSnapshot::FCasState::CasType);
				if (SnapshotCasState)
				{
					UE_LOGF(LogIoStoreOnDemand, Log, "Loaded %ls CAS state from snapshot with %d blocks and %d chunk locations",
						LexToString(CacheState.Cas.GetType()), SnapshotCasState->Blocks.Num(), SnapshotCasState->ChunkLocations.Num());

					CacheState.CurrentBlock = SnapshotCasState->CurrentBlockId;
					if (SnapshotCasState->DiskQuota > 0)
					{
						ApplyDiskQuota(CacheState, SnapshotCasState->DiskQuota);
					}
					CacheState.BuildVersion.store(SnapshotCasState->BuildVersion, std::memory_order_relaxed);
					CacheState.Cas.LoadSnapshot(MoveTemp(*SnapshotCasState));
				}
			}
		}
		else if (const FCasSnapshotError* Payload = SnapshotResult.GetError().GetErrorContext<CasSnapshotError>())
		{
			// It's ok for the snapshot to not exist, other errors are significant
			if (Payload->IoErrorCode != EIoErrorCode::NotFound)
			{
				InitResult = MakeError(SnapshotResult.StealError());
			}
		}
	}

	if (InitResult.HasValue())
	{
		// Replay the journal 
		InitResult = FCasJournal::Replay(JournalFilename, [this](const FCasJournal::FEntry& JournalEntry)
		{
			FResult Result = MakeValue();
			FCacheState* CacheState = Algo::FindBy(CacheStates, JournalEntry.CasType(), Projection(&FCacheState::Cas, &FCas::GetType));
			if (CacheState == nullptr)
			{
				// This cache state is not currently configured and there's no way to partially cleanup the cache right now.
				// For now, just issue an error and wipe the cache.
				// TODO: IadMultiCAS: Need a way to reset a cache type if we remove it.
				//		TODO: Scan root dir for cache subdirs that are unknown and delete them.
				//		TODO: When making a snapshot, strip any cache types that aren't currently configured.
				return MakeJournalError(ECasErrorCode::ReplayJournalFailed, EIoErrorCode::InvalidParameter, 
					FString::Printf(TEXT("Journal Entry references an invalid cache type %s"), LexToString(JournalEntry.CasType())));
			}

			Result = CacheState->Cas.ApplyJournalEntry(JournalEntry);
			if (Result.HasError())
			{
				return Result;
			}

			switch(JournalEntry.Type())
			{
			case FCasJournal::FEntry::EType::BlockCreated:
			{
				const FCasJournal::FEntry::FBlockOperation& Op = JournalEntry.BlockOperation;
				// ApplyJournalEntry above has already registered the block. A dedicated block is written complete,
				// so it must not displace the block that is still being appended to.
				if (EnumHasAnyFlags(Op.Flags, FCasJournal::FEntry::EBlockFlags::CurrentBlock))
				{
					CacheState->CurrentBlock = Op.BlockId;
				}
				break;
			}
			case FCasJournal::FEntry::EType::BlockDeleted:
			{
				const FCasJournal::FEntry::FBlockOperation& Op = JournalEntry.BlockOperation;
				FCasBlockId MaybeCurrentBlock = Op.BlockId;
				CacheState->CurrentBlock.compare_exchange_strong(MaybeCurrentBlock, FCasBlockId::Invalid);
				break;
			}
			case FCasJournal::FEntry::EType::DiskQuota:
			{
				ApplyDiskQuota(*CacheState, JournalEntry.DiskQuota.DiskQuota);
				break;
			}
			case FCasJournal::FEntry::EType::BuildVersion:
			{
				CacheState->BuildVersion.store(JournalEntry.BuildVersion.BuildVersion, std::memory_order_relaxed);
				break;
			}
			};

			return Result;
		});
	}

	// If the CAS journal is not found we assume we are initializing the cache for the first time
	if (InitResult.HasError())
	{
		if (const FCasJournalError* Payload = InitResult.GetError().GetErrorContext<CasJournalError>())
		{
			if (Payload->CasErrorCode == ECasErrorCode::ReplayJournalFailed &&
				Payload->IoErrorCode == EIoErrorCode::NotFound)
			{
				if (InitResult = FCasJournal::Create(JournalFilename); InitResult.HasValue())
				{
					UE_LOGF(LogIoStoreOnDemand, Log, "Created CAS journal '%ls'", *JournalFilename);

					for (FCacheState& CacheState : CacheStates)
					{
						// Make sure that there are no existing blocks when starting from an empty cache
						FString CasRootDir = CacheState.Cas.GetRootDirectory();
						const bool bDeleteExisting = true;
						InitResult = CacheState.Cas.Open(CasRootDir, bDeleteExisting);
						if (InitResult.HasError())
						{
							break;
						}
					}
				}
			}
		}
	}

	// Verify the current state of the cache
	if (InitResult.HasValue())
	{
		InitResult = InitialVerify();
	}

	// Send even if successful
	FOnDemandInstallCacheStats::OnStartupError(InitResult);

	// Try to reset the cache if something has gone wrong 
	if (InitResult.HasError())
	{
		UE_LOGFMT(LogIoStoreOnDemand, Error, "Resetting install cache, reason: {Error}", *InitResult.GetError().GetErrorMessage(true).ToString());
		InitResult = Reset();
	}

	if (InitResult.HasValue())
	{
		UE_LOGF(LogIoStoreOnDemand, Log, "Install cache Ok! (Mode='%s')", CVars::IsPlatformIoEnabled() ? "Platform I/O Dispatcher" : "Async I/O");
		RegisterConsoleCommands();
		for (FCacheState& CacheState : CacheStates)
		{
			CacheState.Cas.Compact();

			// An empty CAS holds nothing to prune
			if (CacheState.IsPrunePending() && CacheState.Cas.GetTotalBlockSize() == 0)
			{
				if (FResult Result = CommitBuildVersion(CacheState); Result.HasError())
				{
					UE_LOGFMT(LogIoStoreOnDemand, Warning, "Failed to record the build version of empty install cache CAS {CasType}, error: {Error}",
						LexToString(CacheState.Cas.GetType()), Result.GetError());
				}
			}
			UE_CLOGF(CacheState.IsPrunePending(), LogIoStoreOnDemand, Log, "Install cache CAS %ls has not been pruned for this build", LexToString(CacheState.Cas.GetType()));
			UE_LOGF(LogIoStoreOnDemand, Log, "Install cache CAS %ls DiskQuota=%.2lf MiB, MaxCacheSize=%.2lf MiB without defragmentation space",
				LexToString(CacheState.Cas.GetType()), ToMiB(CacheState.GetDiskQuota()), ToMiB(CacheState.GetMaxCacheSize()));
			ReportCacheSize(CacheState);
		}
		UpdateStorageCategoryQuotas();
	}
	else
	{
		UE_LOGFMT(LogIoStoreOnDemand, Fatal, "Failed to initialize install cache, reason: {Error}", *InitResult.GetError().GetErrorMessage(true).ToString());
	}
}

FOnDemandInstallCache::~FOnDemandInstallCache()
{
}

void FOnDemandInstallCache::Initialize(FSharedBackendContextRef Context)
{
	BackendContext = Context;
}

void FOnDemandInstallCache::Shutdown()
{
	ShutdownEvent->Trigger();
	WaitForCompletionsIdle();

	for (FCacheState& CacheState : CacheStates)
	{
		if (FResult Result = FlushCas(CacheState); Result.HasError())
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "Failed to flush pending chunks on shutdown for %ls, reason '%ls'", 
				LexToString(CacheState.Cas.GetType()), *Result.GetError().GetErrorMessage(true).ToString());
		}
	}

	for (FCacheState& CacheState : CacheStates)
	{
		CacheState.Cas.Close();
	}

#if UE_IAD_DEBUG_CONSOLE_CMDS
	for (IConsoleCommand* Cmd : ConsoleCommands)
	{
		IConsoleManager::Get().UnregisterConsoleObject(Cmd);
	}
#endif // UE_IAD_DEBUG_CONSOLE_CMDS
}

void FOnDemandInstallCache::ResolveIoRequests(FIoRequestList Requests, FIoRequestList& OutUnresolved)
{
	uint32 ResolvedRequestCount = 0;
	while (FIoRequestImpl* Request = Requests.PopHead())
	{
		if (Resolve(Request) == false)
		{
			OutUnresolved.AddTail(Request);
		}
		else
		{
			ResolvedRequestCount++;
		}
	}

	FOnDemandIoBackendStats::Get()->OnResolveRequest(UE::IoStore::EHttpRequestType::Installed, ResolvedRequestCount);
}

FIoRequestImpl* FOnDemandInstallCache::GetCompletedIoRequests()
{
	// The dispatcher calls this when it wakes, which includes every time the task scheduler reaches its oversubscription limit
	if (CVars::GIaxInstallCacheInlineCompletionWhenOversubscribed)
	{
		ExecuteCompletionsWhileOversubscribed();
	}

	FIoRequestList LocalCompleted;
	{
		UE::TUniqueLock Lock(Mutex);
		LocalCompleted = MoveTemp(CompletedRequests);
		CompletedRequests = FIoRequestList();
	}

	for (FIoRequestImpl& DispatcherRequest : LocalCompleted)
	{
		TUniquePtr<FChunkRequest> ChunkRequest = FChunkRequest::Detach(DispatcherRequest);

		if (ChunkRequest.IsValid() && ChunkRequest->FileReadRequest.IsValid())
		{
			// The read callback can complete the request before the async read request is marked complete, and deleting the
			// async read request before that is fatal
			ChunkRequest->FileReadRequest->WaitCompletion();
		}

		if (ChunkRequest.IsValid() && ChunkRequest->IoFileReadRequest.IsValid())
		{
			FPlatformIoDispatcher::Get().DeleteRequest(ChunkRequest->IoFileReadRequest);
			check(DispatcherRequest.GetBuffer().GetSize() > 0 || (DispatcherRequest.IsFailed() || DispatcherRequest.IsCancelled()));
		}
	}

	return LocalCompleted.GetHead();
}

void FOnDemandInstallCache::CancelIoRequest(FIoRequestImpl* Request)
{
	check(Request != nullptr);
	if (FChunkRequest* ChunkRequest = FChunkRequest::Get(*Request))
	{
		if (ChunkRequest->FileReadRequest.IsValid())
		{
			ChunkRequest->FileReadRequest->Cancel();
		}
		else if (ChunkRequest->IoFileReadRequest.IsValid())
		{
			FPlatformIoDispatcher::Get().CancelRequest(ChunkRequest->IoFileReadRequest);
		}
	}
}

void FOnDemandInstallCache::UpdatePriorityForIoRequest(FIoRequestImpl* Request)
{
	if (FChunkRequest* ChunkRequest = FChunkRequest::Get(*Request))
	{
		if (ChunkRequest->IoFileReadRequest.IsValid())
		{
			FPlatformIoDispatcher::Get().UpdatePriority(ChunkRequest->IoFileReadRequest, Request->Priority);
		}
	}
}

bool FOnDemandInstallCache::DoesChunkExist(const FIoChunkId& ChunkId) const
{
	EIoErrorCode ErrorCode = EIoErrorCode::UnknownChunkID;
	TOptional<FOnDemandAttachedChunkEntry> AttachedChunk;
	FOnDemandChunkInfo ChunkInfo = IoStore.GetReadableChunkInfo(ChunkId, ErrorCode, AttachedChunk);
	if (AttachedChunk.IsSet())
	{
		return true;
	}

	if (ChunkInfo.IsValid())
	{
		for (const FCacheState& CacheState : CacheStates)
		{
			const bool bAllowReadFromPendingChunks = CacheState.Cas.GetType() != EOnDemandInstallCasType::MMap;
			if (bAllowReadFromPendingChunks)
			{
				TSharedLock SharedLock(CacheState.PendingChunks.SharedMutex);

				if (CacheState.PendingChunks.ContainsChunk(ChunkInfo.Hash()))
				{
					return true;
				}
			}

			const FCasLocation CasLoc = CacheState.Cas.FindChunk(ChunkInfo.Hash());
			if (CasLoc.IsValid())
			{
				return true;
			}
		}
	}

	return false;
}

TIoStatusOr<uint64> FOnDemandInstallCache::GetSizeForChunk(const FIoChunkId& ChunkId) const
{
	EIoErrorCode ErrorCode = EIoErrorCode::UnknownChunkID;
	TOptional<FOnDemandAttachedChunkEntry> AttachedChunk;
	if (FOnDemandChunkInfo ChunkInfo = IoStore.GetReadableChunkInfo(ChunkId, ErrorCode, AttachedChunk))
	{
		return ChunkInfo.RawSize();
	}

	return FIoStatus(ErrorCode);
}

TIoStatusOr<FIoMappedRegion> FOnDemandInstallCache::OpenMapped(const FIoChunkId& ChunkId, const FIoReadOptions& Options)
{
	if (!FPlatformProperties::SupportsMemoryMappedFiles())
	{
		return FIoStatus(EIoErrorCode::Unknown, TEXT("Platform does not support memory mapped files"));
	}

#if UE_ONDEMANDINSTALLCACHE_EXCLUSIVE_WRITE
	return FIoStatus(EIoErrorCode::Unknown, TEXT("OpenMapped is not supported with EXCLUSIVE_WRITE"));
#else

	if (Options.GetTargetVa() != nullptr)
	{
		return FIoStatus(EIoErrorCode::InvalidParameter, TEXT("Invalid read options"));
	}

	EIoErrorCode ErrorCode = EIoErrorCode::UnknownChunkID;
	FOnDemandChunkInfo ChunkInfo = IoStore.GetInstalledChunkInfo(ChunkId, ErrorCode);
	if (ChunkInfo.IsValid() == false)
	{
		if (ErrorCode == EIoErrorCode::NotInstalled)
		{
#if !UE_BUILD_SHIPPING
			if (IOnDemandDevelopmentExtension* Ext = IoStore.TryGetDevelopmentExtension())
			{
				TUtf8StringBuilder<128> Filename;
				TStringBuilder<128> Sb;
				FStringView PackageName = TryConvertChunkIdToPackageName(ChunkId, Filename, Sb);

				if (Ext->GetUnreferencedIoChunkStatus(
					ChunkId,
					Filename.ToView(),
					PackageName,
					IsDevModeEnabled()) != EIoErrorCode::NotInstalled)
				{
					return FIoStatus(EIoErrorCode::NotFound);
				}
			}
#endif
			FOnDemandInstallCacheStats::OnReadCompleted(EOnDemandInstallCasType::None, EIoErrorCode::NotInstalled, 0);
			return FIoStatus(EIoErrorCode::NotInstalled);
		}
		return FIoStatus(EIoErrorCode::NotFound);
	}

	if (ChunkInfo.IsEncrypted())
	{
		return FIoStatus(EIoErrorCode::InvalidCode, TEXT("Encrypted chunks cannot be memory mapped"));
	}

	const uint64 RequestSize = FMath::Min<uint64>(
		Options.GetSize(),
		ChunkInfo.RawSize() - Options.GetOffset());

	TIoStatusOr<FIoOffsetAndLength> MaybeChunkRange = FIoChunkEncoding::GetChunkRange(
		ChunkInfo.RawSize(),
		ChunkInfo.BlockSize(),
		ChunkInfo.Blocks(),
		Options.GetOffset(),
		RequestSize);

	if (MaybeChunkRange.IsOk() == false)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to get chunk range for OpenMapped");
		FOnDemandInstallCacheStats::OnReadCompleted(EOnDemandInstallCasType::None, MaybeChunkRange.Status().GetErrorCode(), 0);
		return MaybeChunkRange.Status();
	}

	const FIoOffsetAndLength ChunkRange = MaybeChunkRange.ConsumeValueOrDie();

	// OpenMapped is not async and may be called from any thread so it needs to hold the Cas lock from this point forward to avoid
	// racing with a possible purge or defrag being called from an installer task. Normally, DeleteBlock waits for pending reads to
	// flush but a mapped file handle may be held indefinitely so any block with open mmap handles cannot be deleted.
	TDynamicUniqueLock<FCas> CasUniqueLock;

	FCasLocation CasLoc;
	FCacheState *pCacheState = nullptr;
	for (FCacheState& CacheState : CacheStates)
	{
		TDynamicUniqueLock LocalLock(CacheState.Cas);
		CasLoc = CacheState.Cas.FindChunk(ChunkInfo.Hash(), &UE::DeferLock);
		if (CasLoc.IsValid())
		{
			pCacheState = &CacheState;
			CasUniqueLock = MoveTemp(LocalLock);
			break;
		}
	}

	TResult<FSharedMappedFileHandle> FileOpenResult = MakeError(UE::IoStore::OnDemand::CasError());

	for(;;)
	{
		if (CasLoc.IsValid() == false)
		{
			// Chunk is referenced but not in any cache. This should probably never happen currently.
			// If pinning of unreferenced chunks was allowed, then this would be expected...
			FOnDemandInstallCacheStats::OnReadCompleted(EOnDemandInstallCasType::None, EIoErrorCode::NotInstalled, 0);
			return FIoStatus(EIoErrorCode::NotInstalled, TEXT("IoChunk should be installed but was not found!"));
		}

		// Cas is now locked by CasUniqueLock so skip locking on remaining API calls

		check(pCacheState);
		FCacheState& CacheState = *pCacheState;

		const int64 MaxSize = CasLoc.BlockOffset + ChunkRange.GetOffset() + ChunkRange.GetLength();

		TOptional<FSharedEventRef> BlockDeletedEvent;
		FileOpenResult = CacheState.Cas.OpenMapped(CasLoc.BlockId, MaxSize, &BlockDeletedEvent, &UE::DeferLock);
		if (FileOpenResult.HasError())
		{
			using namespace UE::IoStore::OnDemand;

			if (BlockDeletedEvent)
			{
				CasUniqueLock.Unlock();

				// Wait for delete event from defrag
				BlockDeletedEvent.GetValue()->Wait();

				// Retry
				CasUniqueLock.Lock();
				CasLoc = CacheState.Cas.FindChunk(ChunkInfo.Hash(), &UE::DeferLock);
				continue;
			}

			const FString Filename = CacheState.Cas.GetBlockFilename(CasLoc.BlockId);
			UE_LOGF(LogIoStoreOnDemand, Error, "Failed to open CAS block '%ls' in CAS %ls for mapped reading, reason '%ls'",
				*Filename, LexToString(CacheState.Cas.GetType()), *FileOpenResult.GetError().GetErrorMessage(true).ToString());

			if (const FCasError* Payload = FileOpenResult.GetError().GetErrorContext<CasError>())
			{
				FIoStatus Status(Payload->IoErrorCode, Payload->SystemErrorCode, *LexToString(FileOpenResult.GetError()));
				FOnDemandInstallCacheStats::OnReadCompleted(CacheState.Cas.GetType(), Status.GetErrorCode(), 0);
				return Status;
			}

			FIoStatus Status(EIoErrorCode::FileOpenFailed, *LexToString(FileOpenResult.GetError()));
			FOnDemandInstallCacheStats::OnReadCompleted(CacheState.Cas.GetType(), Status.GetErrorCode(), 0);
			return Status;
		}

		break;
	}

	//UE_LOGF(LogIoStoreOnDemand, Warning, "IAD Mapped Handle Opened for chunk %ls in block %d", *LexToString(ChunkInfo.Hash()), CasLoc.BlockId.Id);

	// The file is open the and the Cas block has a non-0 handle count, so the lock can released
	CasUniqueLock.Unlock();

	const FCacheState& CacheState = *pCacheState;

	FSharedMappedFileHandle MappedHandle = FileOpenResult.StealValue();
	IMappedFileRegion* MappedRegion = MappedHandle->MapRegion(CasLoc.BlockOffset + ChunkRange.GetOffset(), ChunkRange.GetLength());
	if (MappedRegion == nullptr)
	{
		const FString Filename = CacheState.Cas.GetBlockFilename(CasLoc.BlockId);
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to map region for chunk in %ls", *Filename);
		FIoStatus Status(EIoErrorCode::ReadError, TEXT("Failed to map region"));
		FOnDemandInstallCacheStats::OnReadCompleted(CacheState.Cas.GetType(), Status.GetErrorCode(), 0);
		return Status;
	}

	FOnDemandInstallCacheStats::OnReadCompleted(CacheState.Cas.GetType(), EIoErrorCode::Ok, ChunkRange.GetLength());

	return FIoMappedRegion
	{
		.MappedFileHandle = new FSharedMappedFileHandleProxy(CacheState.Cas.GetType(), MappedHandle.ToSharedRef()),
		.MappedFileRegion = MappedRegion
	};
#endif
}

const TCHAR* FOnDemandInstallCache::GetName() const
{
	return TEXT("OnDemandInstallCache");
}

bool FOnDemandInstallCache::Resolve(FIoRequestImpl* Request)
{
	EIoErrorCode ErrorCode = EIoErrorCode::UnknownChunkID;
	TOptional<FOnDemandAttachedChunkEntry> AttachedChunk;
	FOnDemandChunkInfo ChunkInfo = IoStore.GetReadableChunkInfo(Request->ChunkId, ErrorCode, AttachedChunk);
	if (AttachedChunk.IsSet())
	{
		ResolveFromAttachedChunk(Request, MoveTemp(ChunkInfo), *AttachedChunk);
		return true;
	}

	if (ChunkInfo.IsValid() == false)
	{
		if (ErrorCode == EIoErrorCode::NotInstalled)
		{
#if !UE_BUILD_SHIPPING
			if (IOnDemandDevelopmentExtension* Ext = IoStore.TryGetDevelopmentExtension())
			{
				TUtf8StringBuilder<128> Filename;
				TStringBuilder<128> Sb;
				FStringView PackageName = TryConvertChunkIdToPackageName(Request->ChunkId, Filename, Sb);

				if (Ext->GetUnreferencedIoChunkStatus(
					Request->ChunkId,
					Filename.ToView(),
					PackageName,
					IsDevModeEnabled()) != EIoErrorCode::NotInstalled)
				{
					return false;
				}
			}
#endif			
			CompleteRequest(Request, EIoErrorCode::NotInstalled);
			return true;
		}
		return false;
	}

	const uint64 RequestSize = FMath::Min<uint64>(
		Request->Options.GetSize(),
		ChunkInfo.RawSize() - Request->Options.GetOffset());

	TIoStatusOr<FIoOffsetAndLength> ChunkRange = FIoChunkEncoding::GetChunkRange(
		ChunkInfo.RawSize(),
		ChunkInfo.BlockSize(),
		ChunkInfo.Blocks(),
		Request->Options.GetOffset(),
		RequestSize);

	if (ChunkRange.IsOk() == false)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to get chunk range");
		CompleteRequest(Request, ChunkRange.Status().GetErrorCode());
		return true;
	}

	// TODO: Should this support GetTargetVa() ?

	// The internal request parameters are attached/owned by the I/O request via
	// the backend data parameter.
	FChunkRequest::Attach(*Request, new FChunkRequest(
		Request,
		MoveTemp(ChunkInfo),
		ChunkRange.ConsumeValueOrDie(),
		RequestSize));

	bool bFoundInCas = false;
	for (FCacheState& CacheState : CacheStates)
	{
		if (ResolveFromCas(CacheState, Request))
		{
			bFoundInCas = true;
			break;
		}
	}

	if (!bFoundInCas)
	{
		// Chunk is referenced but not in any cache. This should probably never happen currently.
		// If pinning of unreferenced chunks was allowed, then this would be expected...

		FChunkRequest& ChunkRequest = FChunkRequest::GetRef(*Request);
		UE_LOGF(LogIoStoreOnDemand, Error, "Pinned chunk was not found in the cache, Id: %ls, Hash: %ls", 
			*LexToString(ChunkRequest.ChunkInfo.Id()), *LexToString(ChunkRequest.ChunkInfo.Hash()));
		ensure(false);

		CompleteRequest(Request, EIoErrorCode::NotInstalled);
	}

	return true;
}

#if UE_ONDEMANDINSTALLCACHE_EXCLUSIVE_WRITE
/**
 * Read a chunk from a block that may be being written. Open writes can make async reads fail on some platforms, so the
 * read happens on a background task that waits for the open writes to complete and holds off further writes.
 */
void FOnDemandInstallCache::ResolveFromBlockBeingWritten(FCacheState& CacheState, FIoRequestImpl* Request, const FCasLocation& CasLoc)
{
	UE::Tasks::Launch(UE_SOURCE_LOCATION, [this, &CacheState, Request, CasLoc]
	{
		FChunkRequest& ChunkRequest = FChunkRequest::GetRef(*Request);
		EIoErrorCode Status = EIoErrorCode::FileOpenFailed;

		// wait for FlushPendingChunksImpl to write this block
		TUniqueLock<FMutex> Lock(CacheState.CurrentBlockWriteMutex);

		// The write lock is held, so the chunk can be read from whichever block it moved to
		FCasLocation ChunkLoc = CasLoc;
		TResult<FSharedFileHandle> FileOpenResult = CacheState.Cas.OpenRead(ChunkLoc.BlockId);
		for (int32 ChunkMoves = 0;
			FileOpenResult.HasError() && ChunkMoves < MaxChunkMovesPerRead && FindMovedChunk(CacheState.Cas, ChunkRequest.ChunkInfo.Hash(), ChunkLoc);
			++ChunkMoves)
		{
			FileOpenResult = CacheState.Cas.OpenRead(ChunkLoc.BlockId);
		}
		const FString Filename = CacheState.Cas.GetBlockFilename(ChunkLoc.BlockId);
		if (FileOpenResult.HasValue())
		{
			Status = EIoErrorCode::ReadError;

			TSharedPtr<IFileHandle> FileHandle = FileOpenResult.StealValue();
			const int64 CasBlockOffset = ChunkLoc.BlockOffset + ChunkRequest.ChunkRange.GetOffset();
			if (Request->IsCancelled())
			{
				UE_LOGF(LogIoStoreOnDemand, Verbose, "Cancelled request - skipped seek to offset %" INT64_FMT " in CAS block '%ls' in CAS %ls", 
					CasBlockOffset, *Filename, LexToString(CacheState.Cas.GetType()));
			}
			else if (FileHandle->Seek(CasBlockOffset))
			{
				FMutableMemoryView Dst = ChunkRequest.AllocBuffer(ChunkRequest.ChunkRange.GetLength());
				const bool bOk = FileHandle->Read(reinterpret_cast<uint8*>(Dst.GetData()), Dst.GetSize());
				if (bOk)
				{
					Status = EIoErrorCode::Ok;
				}
				else
				{
					UE_LOGF(LogIoStoreOnDemand, Error, "Failed to read %" UINT64_FMT " bytes at offset %" INT64_FMT " in CAS block '%ls' in CAS %ls",
						Dst.GetSize(), CasBlockOffset, *Filename, LexToString(CacheState.Cas.GetType()));
				}
			}
			else
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Failed to seek to offset %" INT64_FMT " in CAS block '%ls' in CAS %ls", 
					CasBlockOffset, *Filename, LexToString(CacheState.Cas.GetType()));
			}
		}
		else
		{
			UE_LOGFMT(LogIoStoreOnDemand, Error, "Failed to open CAS block '{Filename}' in CAS {CasType} for reading ({Error})", 
				*Filename, LexToString(CacheState.Cas.GetType()), FileOpenResult.GetError().GetErrorMessage(true).ToString());
		}

		UE::Tasks::Launch(UE_SOURCE_LOCATION, [this, Request, Status]
		{
			CompleteRequest(Request, Status);
		});
	}, UE::Tasks::ETaskPriority::BackgroundHigh);
}
#endif // UE_ONDEMANDINSTALLCACHE_EXCLUSIVE_WRITE

void FOnDemandInstallCache::ResolveFromAttachedChunk(FIoRequestImpl* Request, FOnDemandChunkInfo&& ChunkInfo, const FOnDemandAttachedChunkEntry& AttachedChunk)
{
	const uint64 RawOffset		= Request->Options.GetOffset();
	const uint64 RequestSize	= RawOffset < ChunkInfo.RawSize()
		? FMath::Min<uint64>(Request->Options.GetSize(), ChunkInfo.RawSize() - RawOffset)
		: 0;

	// An empty range would complete without a buffer
	if (RequestSize == 0)
	{
		CompleteRequest(Request, EIoErrorCode::InvalidParameter);
		return;
	}

	TIoStatusOr<FIoOffsetAndLength> MaybeChunkRange = FIoChunkEncoding::GetChunkRange(
		ChunkInfo.RawSize(),
		ChunkInfo.BlockSize(),
		ChunkInfo.Blocks(),
		RawOffset,
		RequestSize);

	if (MaybeChunkRange.IsOk() == false)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to get chunk range of attached chunk '%ls'", *LexToString(Request->ChunkId));
		CompleteRequest(Request, MaybeChunkRange.Status().GetErrorCode());
		return;
	}

	const FIoOffsetAndLength ChunkRange = MaybeChunkRange.ConsumeValueOrDie();
	if (ChunkRange.GetOffset() + ChunkRange.GetLength() > AttachedChunk.Size)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Chunk range out of bounds of attached chunk '%ls'", *LexToString(Request->ChunkId));
		CompleteRequest(Request, EIoErrorCode::ReadError);
		return;
	}

	FChunkRequest& ChunkRequest = FChunkRequest::Attach(*Request, new FChunkRequest(
		Request,
		MoveTemp(ChunkInfo),
		ChunkRange,
		RequestSize));

	// The chunk request keeps the container alive through its chunk info, and with it the TOC storage or file
	const FOnDemandContainer& Container = *ChunkRequest.ChunkInfo.SharedContainer;
	if (FOnDemandAttachedChunkFile* File = Container.AttachedChunkFile.Get())
	{
		ReadAttachedChunkFile(Request, *File, uint64(File->SectionOffset) + AttachedChunk.Offset);
		return;
	}

	// The attached chunk is used in place from the container's TOC storage. The decode runs on a task, like a read from
	// the pending chunks.
	const FMemoryView EncodedRange = Container.AttachedChunks.Mid(AttachedChunk.Offset, AttachedChunk.Size).Mid(ChunkRange.GetOffset(), ChunkRange.GetLength());
	ChunkRequest.Buffer = FIoBuffer(FIoBuffer::Wrap, EncodedRange.GetData(), EncodedRange.GetSize());

	EnqueueCompletion(Request, EIoErrorCode::Ok);
}

void FOnDemandInstallCache::ReadAttachedChunkFile(FIoRequestImpl* Request, FOnDemandAttachedChunkFile& File, uint64 ChunkFileOffset)
{
	TRACE_IOSTORE_BACKEND_REQUEST_STARTED(Request, this);

	if (CVars::IsPlatformIoEnabled())
	{
		FIoFileHandle FileHandle;
		{
			UE::TUniqueLock Lock(File.Mutex);
			if (File.PlatformHandle.IsValid() == false)
			{
				// See FCas::BeginRead, the parameters only decide whether hardware decompression can be used
				static const FName DefaultCompressionFormat = "Oodle";
				FIoOpenFileReadParams Params;
				Params.CompressionMethods	= TConstArrayView<FName>(&DefaultCompressionFormat, 1);
				Params.Flags				= EIoOpenFileReadFlags::Signed | EIoOpenFileReadFlags::Encrypted;

				TIoStatusOr<FIoFileHandle> Status = FPlatformIoDispatcher::Get().OpenFileRead(*File.Path, Params);
				if (Status.IsOk())
				{
					File.PlatformHandle = Status.ConsumeValueOrDie();
				}
				else
				{
					UE_LOGF(LogIoStoreOnDemand, Error, "Failed to open TOC file '%ls' to read attached chunks, reason '%ls'", *File.Path, *Status.Status().ToString());
				}
			}
			FileHandle = File.PlatformHandle;
		}

		if (FileHandle.IsValid() == false)
		{
			CompleteRequest(Request, EIoErrorCode::FileOpenFailed);
			return;
		}

		ReadPlatformIo(Request, FileHandle, ChunkFileOffset, nullptr);
		return;
	}

	FSharedAsyncFileHandle FileHandle;
	{
		UE::TUniqueLock Lock(File.Mutex);
		if (File.AsyncHandle.IsValid() == false)
		{
			IPlatformFile& Ipf = FPlatformFileManager::Get().GetPlatformFile();
			if (FFileOpenAsyncResult Result = Ipf.OpenAsyncRead(*File.Path, IPlatformFile::EOpenReadFlags::None); Result.HasValue())
			{
				File.AsyncHandle = FSharedAsyncFileHandle(Result.StealValue().Release());
			}
			else
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Failed to open TOC file '%ls' to read attached chunks, reason '%ls'", *File.Path, *Result.GetError().GetMessage());
			}
		}
		FileHandle = File.AsyncHandle;
	}

	if (FileHandle.IsValid() == false)
	{
		CompleteRequest(Request, EIoErrorCode::FileOpenFailed);
		return;
	}

	ReadAsync(Request, MoveTemp(FileHandle), ChunkFileOffset);
}

bool FOnDemandInstallCache::ResolveFromCas(FCacheState& CacheState, FIoRequestImpl* Request)
{
	FChunkRequest& ChunkRequest = FChunkRequest::GetRef(*Request);

	const bool bAllowResolve = CacheState.Cas.GetType() != EOnDemandInstallCasType::MMap;

	// Must check pending chunks before CAS because otherwise
	// a chunk could be flushed after checking the CAS and before checking pending.
	// Otherise we'd need take both locks.
	{
		TDynamicSharedLock SharedLock(CacheState.PendingChunks.SharedMutex);

		const FIoBuffer* PendingChunk = CacheState.PendingChunks.FindChunk(ChunkRequest.ChunkInfo.Hash());
		if (PendingChunk != nullptr)
		{
			ChunkRequest.CasType = CacheState.Cas.GetType();

			if (bAllowResolve == false)
			{
				// Can't use the Resolve API to read this data
				UE_LOGF(LogIoStoreOnDemand, Error, "Not allowed to resolve the chunk %ls from CAS, ChunkId='%ls', Hash='%ls', Type='%ls'", LexToString(CacheState.Cas.GetType()), *LexToString(Request->ChunkId), *LexToString(ChunkRequest.ChunkInfo.Hash()), *LexToString(Request->ChunkId.GetChunkType()));
				CompleteRequest(Request, EIoErrorCode::FileOpenFailed);
				return true;
			}

			FMutableMemoryView Dst = ChunkRequest.AllocBuffer(ChunkRequest.ChunkRange.GetLength());
			FMemoryView Src = PendingChunk->GetView().Mid(ChunkRequest.ChunkRange.GetOffset(), Dst.GetSize());
			Dst.CopyFrom(Src);

			SharedLock.Unlock();

			EnqueueCompletion(Request, EIoErrorCode::Ok);

			return true;
		}
	}

	FCasLocation CasLoc = CacheState.Cas.FindChunk(ChunkRequest.ChunkInfo.Hash());
	if (CasLoc.IsValid() == false)
	{
		return false;
	}

	ChunkRequest.CasType = CacheState.Cas.GetType();

	if (bAllowResolve == false)
	{
		// Can't use the Resolve API to read this data
		UE_LOGF(LogIoStoreOnDemand, Error, "Not allowed to resolve the chunk %ls from CAS, ChunkId='%ls', Hash='%ls', Type='%ls'", LexToString(CacheState.Cas.GetType()), *LexToString(Request->ChunkId), *LexToString(ChunkRequest.ChunkInfo.Hash()), *LexToString(Request->ChunkId.GetChunkType()));
		CompleteRequest(Request, EIoErrorCode::FileOpenFailed);
		return true;
	}

	TRACE_IOSTORE_BACKEND_REQUEST_STARTED(Request, this);

	// If the open fails because the chunk moved, resolve it again from where it is now, which can be a block being written
	const bool bPlatformIo = CVars::IsPlatformIoEnabled();
	FIoFileHandle PlatformFileHandle;
	FSharedAsyncFileHandle AsyncFileHandle;
	for (int32 ChunkMoves = 0;; ++ChunkMoves)
	{
#if UE_ONDEMANDINSTALLCACHE_EXCLUSIVE_WRITE
		if (CacheState.IsBlockBeingWritten(CasLoc.BlockId))
		{
			ResolveFromBlockBeingWritten(CacheState, Request, CasLoc);
			return true;
		}
#endif // UE_ONDEMANDINSTALLCACHE_EXCLUSIVE_WRITE

		FResult OpenResult = MakeValue();
		if (bPlatformIo)
		{
			TResult<FIoFileHandle> FileOpenResult = CacheState.Cas.BeginRead(CasLoc.BlockId, CacheState.IsBlockBeingWritten(CasLoc.BlockId));
			if (FileOpenResult.HasValue())
			{
				PlatformFileHandle = FileOpenResult.StealValue();
				break;
			}
			OpenResult = MakeError(FileOpenResult.StealError());
		}
		else
		{
			TResult<FSharedAsyncFileHandle> FileOpenResult = CacheState.Cas.OpenAsyncRead(CasLoc.BlockId);
			if (FileOpenResult.HasValue())
			{
				AsyncFileHandle = FileOpenResult.StealValue();
				break;
			}
			OpenResult = MakeError(FileOpenResult.StealError());
		}

		if (ChunkMoves < MaxChunkMovesPerRead && FindMovedChunk(CacheState.Cas, ChunkRequest.ChunkInfo.Hash(), CasLoc))
		{
			continue;
		}

		const FString Filename = CacheState.Cas.GetBlockFilename(CasLoc.BlockId);
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to open CAS block '%ls' in CAS %ls for async reading, reason '%ls'",
			*Filename, LexToString(CacheState.Cas.GetType()), *OpenResult.GetError().GetErrorMessage(true).ToString());
		CompleteRequest(Request, EIoErrorCode::FileOpenFailed);
		return true;
	}

	const uint64 ChunkFileOffset = CasLoc.BlockOffset;
	if (bPlatformIo)
	{
		ChunkRequest.BlockId = CasLoc.BlockId;
		ReadPlatformIo(Request, PlatformFileHandle, ChunkFileOffset,
			[this, &CacheState](FIoRequestImpl& DispatcherRequest, const FIoFileReadResult& Result)
			{
				CacheState.Cas.EndRead(FChunkRequest::GetRef(DispatcherRequest).BlockId);
				if (Result.ErrorCode == EIoErrorCode::SignatureError && !DispatcherRequest.IsCancelled())
				{
					HandleSignatureError(CacheState, DispatcherRequest, Result.FailedBlockId);
				}
			});
	}
	else
	{
		ReadAsync(Request, MoveTemp(AsyncFileHandle), ChunkFileOffset);
	}

	return true;
}

void FOnDemandInstallCache::ReadPlatformIo(
	FIoRequestImpl* Request,
	FIoFileHandle FileHandle,
	uint64 ChunkFileOffset,
	TFunction<void(FIoRequestImpl&, const FIoFileReadResult&)> OnRead)
{
	FChunkRequest& ChunkRequest = FChunkRequest::GetRef(*Request);

	if (Request->Options.GetTargetVa() != nullptr)
	{
		// Create the buffer using the preallocated memory
		Request->CreateBuffer(ChunkRequest.RawSize);
	}
	else
	{
		// Create an empty buffer and let the platform I/O dispatcher allocate the memory
		Request->SetResult(FIoBuffer());
	}

	const FOnDemandChunkInfo& ChunkInfo			= ChunkRequest.ChunkInfo;
	const TConstArrayView<uint32>& BlockSizes	= ChunkInfo.Blocks();
	const TConstArrayView<uint32>& BlockHashes	= ChunkInfo.BlockHashes();

	FIoScatterGatherRequestParams ScatterGather(FileHandle, Request->GetBuffer(), ChunkRequest.RawSize, Request, Request->Priority);

	const uint32 BlockCount				= ChunkInfo.Blocks().Num();
	const uint32 BlockSize				= ChunkInfo.BlockSize();
	const uint64 RawOffset				= Request->Options.GetOffset();
	const uint64 RawSize				= ChunkRequest.RawSize;
	const uint64 LastRawBlockSize		= ChunkInfo.RawSize() - uint64(BlockSize) * (BlockCount - 1);
	const uint32 FirstBlockIndex		= uint32(RawOffset / BlockSize);
	const uint32 LastBlockIndex			= uint32((RawOffset + RawSize - 1) / BlockSize);
	uint64 RequestStartOffsetInBlock	= RawOffset - (FirstBlockIndex * BlockSize);
	uint64 RequestRemainingBytes		= RawSize;
	uint64 DstOffset					= 0;
	uint64 BlockFileOffset				= ChunkFileOffset + ChunkRequest.ChunkRange.GetOffset();

	for (uint32 BlockIndex = FirstBlockIndex; BlockIndex <= LastBlockIndex; ++BlockIndex)
	{
		const uint32 BlockKey				= IntCastChecked<uint32>(BlockFileOffset);
		const uint32 BlockCompressedSize	= BlockSizes[BlockIndex];
		const uint32 BlockUncompressedSize	= BlockIndex == BlockCount - 1 ? IntCastChecked<uint32>(LastRawBlockSize) : BlockSize;
		const uint32 BlockFileSize			= Align(BlockCompressedSize, FAES::AESBlockSize);
		const uint64 ScatterOffset			= RequestStartOffsetInBlock;
		const uint64 ScatterSize			= FMath::Min<uint64>(BlockUncompressedSize - RequestStartOffsetInBlock, RequestRemainingBytes);
		FMemoryView BlockHash				= MakeMemoryView(&BlockHashes[BlockIndex], sizeof(FIoBlockHash));
		FMemoryView EncryptionKeyView		= ChunkInfo.IsEncrypted() ? ChunkInfo.EncryptionKey() : FMemoryView();
		const FName CompressionFormat		= BlockCompressedSize < BlockUncompressedSize ? ChunkInfo.CompressionFormat() : NAME_None;

		ScatterGather.Scatter(
			BlockFileOffset, 
			BlockKey,
			BlockCompressedSize,
			BlockUncompressedSize,
			ScatterOffset,
			ScatterSize,
			DstOffset,
			CompressionFormat,
			EncryptionKeyView,
			BlockHash,
			FIoBlockCipherParams(),
			EIoSignatureHashFunction::IoHash);

		BlockFileOffset				+= BlockFileSize;
		RequestRemainingBytes		-= ScatterSize; 
		DstOffset					+= ScatterSize;
		RequestStartOffsetInBlock	= 0;
	}

	check(RequestRemainingBytes == 0);
	check(DstOffset == ChunkRequest.RawSize);

	ChunkRequest.IoFileReadRequest = FPlatformIoDispatcher::Get().ReadScatterGather(
		MoveTemp(ScatterGather),
		[this, OnRead](FIoFileReadResult&& Result)
		{
			FIoRequestImpl* DispatcherRequest	= reinterpret_cast<FIoRequestImpl*>(Result.UserData);
			FChunkRequest& ChunkRequest			= FChunkRequest::GetRef(*DispatcherRequest);

			if (OnRead)
			{
				OnRead(*DispatcherRequest, Result);
			}
			FOnDemandInstallCacheStats::OnReadCompleted(ChunkRequest.CasType, Result.ErrorCode, ChunkRequest.ChunkRange.GetLength());

			if (Result.ErrorCode == EIoErrorCode::Ok || DispatcherRequest->IsCancelled())
			{
				if (const uint64 StartTimeCycles = DispatcherRequest->GetStartTime(); StartTimeCycles > 0 && !DispatcherRequest->IsCancelled())
				{
					const uint64 DurationMs = (uint64)FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - StartTimeCycles);
					FOnDemandIoBackendStats::Get()->OnCompleteRequest(EHttpRequestType::Installed, DurationMs);
				}

				TRACE_IOSTORE_BACKEND_REQUEST_COMPLETED(
					DispatcherRequest, DispatcherRequest->IsCancelled() || !DispatcherRequest->HasBuffer()
						? 0
						: DispatcherRequest->GetBuffer().GetSize());
			}
			else
			{
				TRACE_IOSTORE_BACKEND_REQUEST_FAILED(DispatcherRequest);
				DispatcherRequest->SetLastBackendError(Result.ErrorCode);
			}
			{
				UE::TUniqueLock Lock(Mutex);
				CompletedRequests.AddTail(DispatcherRequest);
			}
			BackendContext->WakeUpDispatcherThreadDelegate.Execute();
		});

	if (ChunkRequest.IoFileReadRequest.IsValid() == false)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to issue I/O request, ChunkId='%ls'", *LexToString(Request->ChunkId));

		Request->SetFailed();
		if (OnRead)
		{
			OnRead(*Request, FIoFileReadResult{ .UserData = Request, .ErrorCode = EIoErrorCode::ReadError });
		}
		FOnDemandInstallCacheStats::OnReadCompleted(ChunkRequest.CasType, EIoErrorCode::ReadError, 0);
		TRACE_IOSTORE_BACKEND_REQUEST_FAILED(Request);
		{
			UE::TUniqueLock Lock(Mutex);
			CompletedRequests.AddTail(Request);
		}
		BackendContext->WakeUpDispatcherThreadDelegate.Execute();
	}
}

void FOnDemandInstallCache::ReadAsync(FIoRequestImpl* Request, FSharedAsyncFileHandle FileHandle, uint64 ChunkFileOffset)
{
	FChunkRequest& ChunkRequest = FChunkRequest::GetRef(*Request);
	ChunkRequest.SharedFileHandle = MoveTemp(FileHandle);

	// The callback can run before ReadRequest returns. ArriveAtReadCompletion keeps the completion, which frees ChunkRequest,
	// from being queued before FileReadRequest is stored. The callback runs on an I/O thread, so it only queues the decode.
	FAsyncFileCallBack Callback = [this, Request](bool bWasCancelled, IAsyncReadRequest* ReadRequest)
	{
		FChunkRequest& CallbackChunkRequest = FChunkRequest::GetRef(*Request);
		CallbackChunkRequest.CompletionStatus = bWasCancelled ? EIoErrorCode::ReadError : EIoErrorCode::Ok;
		if (CallbackChunkRequest.ArriveAtReadCompletion())
		{
			EnqueueCompletion(Request, CallbackChunkRequest.CompletionStatus);
		}
	};

	FMutableMemoryView Dst = ChunkRequest.AllocBuffer(ChunkRequest.ChunkRange.GetLength());
	TUniquePtr<IAsyncReadRequest> ReadRequest(ChunkRequest.SharedFileHandle->ReadRequest(
		ChunkFileOffset + ChunkRequest.ChunkRange.GetOffset(),
		ChunkRequest.ChunkRange.GetLength(),
		EAsyncIOPriorityAndFlags::AIOP_BelowNormal,
		&Callback,
		reinterpret_cast<uint8*>(Dst.GetData())));

	if (ReadRequest.IsValid())
	{
		ChunkRequest.FileReadRequest = MoveTemp(ReadRequest);
		if (ChunkRequest.ArriveAtReadCompletion())
		{
			EnqueueCompletion(Request, ChunkRequest.CompletionStatus);
		}
	}
	else
	{
		TRACE_IOSTORE_BACKEND_REQUEST_FAILED(Request);
		CompleteRequest(Request, EIoErrorCode::ReadError);
	}
}

TUniquePtr<FInstallCacheHandle> FOnDemandInstallCache::BeginInstall()
{
	return MakeUnique<FInstallCacheHandleImpl>();
}

void FOnDemandInstallCache::BeginPinCachedChunks(FInstallCacheHandle& InHandle)
{
	FInstallCacheHandleImpl* Handle = static_cast<FInstallCacheHandleImpl*>(&InHandle);

	for (EOnDemandInstallCasType CasType : TEnumRange<EOnDemandInstallCasType>())
	{
		Handle->EagerDefragCandidateChunks[CasType].Reset();
	}
}

void FOnDemandInstallCache::PinCachedChunks(
	FInstallCacheHandle& InHandle,
	FOnDemandChunkInfoList& Chunks,
	TFunctionRef<void(int32, bool)> OnChunkFound)
{
	FInstallCacheHandleImpl* Handle = static_cast<FInstallCacheHandleImpl*>(&InHandle);

	TConstArrayView<FSharedInstallCache> AllCachesForRead = IoStore.GetInstallCachesForRead();

	TStaticArray<int32, EOnDemandInstallCasType::Count> DefragContainerChunksIndex(EInPlace::InPlace, INDEX_NONE);
	FIoBuffer VerifyBuffer;

	for (FOnDemandChunkInfoIndex& Idx : Chunks)
	{
		const int32 EntryIndex = Idx.ChunkIndex();
		const FOnDemandChunkHash& Hash = Chunks.Hash(EntryIndex);

		bool bCached = false;
		for (const FSharedInstallCache& InstallCache : AllCachesForRead)
		{
			FOnDemandInstallCache* ReadCache = static_cast<FOnDemandInstallCache*>(InstallCache.Get());
			const bool bAllowWrite = (ReadCache == this);

			const FCacheState* FoundCacheState = nullptr;
			bool bFoundOnlyPending = false;
			FCasLocation FoundLoc;
			for (const FCacheState& CacheState : ReadCache->CacheStates)
			{
				// Do not check for EOnDemandInstallCasFlags::AllowReadFromPendingChunks here because if the chunk
				// is pending we don't want to make another request for it regardless of the CAS its in.

				TSharedLock SharedLock(CacheState.PendingChunks.SharedMutex);
				if (CacheState.PendingChunks.ContainsChunk(Hash))
				{
					FoundCacheState = &CacheState;
					// An eager defrag copy is pending while the chunk is still readable at its old location
					bFoundOnlyPending = !CacheState.Cas.FindChunk(Hash).IsValid();
					break;
				}

				// TODO: this list could be smaller if we filtered out the locs we don't care about here
				// instead of waiting for EagerDefragInternal to do it.
				const FCasLocation Loc = CacheState.Cas.FindChunk(Hash);
				if (Loc.IsValid())
				{
					FoundCacheState = &CacheState;
					FoundLoc = Loc;
					break;
				}
			}

			if (FoundCacheState && FoundLoc.IsValid() && bAllowWrite)
			{
				const EOnDemandInstallCasType CasType = FoundCacheState->Cas.GetType();

				// A cached chunk is otherwise trusted without being read, and shader reads have no recovery path.
				// A chunk that fails is no longer cached, so look in the next cache or download it
				const bool bVerifyChunk = CVars::GIoStoreOnDemandVerifyCachedShaderChunks && Chunks.Id(EntryIndex).GetChunkType() == EIoChunkType::ShaderCode;
				if (bVerifyChunk && !VerifyCachedChunk(*GetCacheState(CasType), Chunks, EntryIndex, FoundLoc, VerifyBuffer))
				{
					continue;
				}

				if (FoundCacheState->EagerDefragBlockCount > 0)
				{
					int32& DefragContainerIndex = DefragContainerChunksIndex[CasType];
					if (DefragContainerIndex == INDEX_NONE)
					{
						DefragContainerIndex = Handle->EagerDefragCandidateChunks[CasType].Emplace(Chunks.SharedContainer);
					}
					Handle->EagerDefragCandidateChunks[CasType][DefragContainerIndex].Add(EntryIndex);
				}
			}

			if (FoundCacheState)
			{
				const EOnDemandInstallCasType CasType = FoundCacheState->Cas.GetType();
				if (bAllowWrite)
				{
					Handle->bUsed[CasType] = true;
				}

				// A referenced chunk is treated as readable, and a memory mapped chunk can't be read from the pending
				// buffer, so it is referenced once it is flushed to disk
				if (bAllowWrite && bFoundOnlyPending && CasType == EOnDemandInstallCasType::MMap)
				{
					// Checks again under the pending lock, since a flush may have written the chunk since the lookup above
					PinWhenFlushed(InHandle, Chunks, EntryIndex);
				}
				else
				{
					Chunks.AddRef(Idx);
				}
				bCached = true;
				break;
			}
		}

		OnChunkFound(EntryIndex, bCached);
	}
}

bool FOnDemandInstallCache::VerifyCachedChunk(FCacheState& CacheState, const FOnDemandChunkInfoList& Chunks, int32 EntryIndex, const FCasLocation& CasLoc, FIoBuffer& Buffer)
{
	const FOnDemandChunkHash& Hash = Chunks.Hash(EntryIndex);
	{
		// A chunk that was purged and downloaded again, or moved by defrag or compaction, has a new location and is read again
		TUniqueLock Lock(VerifiedChunksMutex);
		if (const FCasLocation* VerifiedLoc = VerifiedChunks.Find(Hash); VerifiedLoc && *VerifiedLoc == CasLoc)
		{
			return true;
		}
	}

	// A chunk that cannot be read stays cached, so an I/O error cannot drop an installed chunk from a request that does not download, such as a dry run
	const uint32 DiskSize = Chunks.DiskSize(EntryIndex);
	const bool bAllowReadFromMMapCas = true;
	TResult<FSharedFileHandle> OpenResult = CacheState.Cas.OpenRead(CasLoc.BlockId, bAllowReadFromMMapCas);
	if (OpenResult.HasError())
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, "Could not open the cache block to verify a cached chunk, ChunkId='%ls', CasType=%ls, BlockId=%u, Error='%ls'",
			*LexToString(Chunks.Id(EntryIndex)), LexToString(CacheState.Cas.GetType()), CasLoc.BlockId.Id, *OpenResult.GetError().GetErrorMessage(true).ToString());
		return true;
	}

	FSharedFileHandle FileHandle = OpenResult.GetValue();
	if (Buffer.GetSize() < DiskSize)
	{
		Buffer = FIoBuffer(DiskSize);
	}

	if (FileHandle->Seek(int64(CasLoc.BlockOffset)) == false || FileHandle->Read(Buffer.GetData(), DiskSize) == false)
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, "Could not read a cached chunk to verify it, ChunkId='%ls', CasType=%ls, BlockId=%u, BlockOffset=%u, DiskSize=%u",
			*LexToString(Chunks.Id(EntryIndex)), LexToString(CacheState.Cas.GetType()), CasLoc.BlockId.Id, CasLoc.BlockOffset, DiskSize);
		return true;
	}

	const FOnDemandChunkHash ActualHash = FOnDemandChunkHash::HashBuffer(Buffer.GetView().Left(DiskSize));
	FileHandle.Reset();

	if (ActualHash == Hash)
	{
		TUniqueLock Lock(VerifiedChunksMutex);
		if (VerifiedChunks.Num() >= MaxVerifiedChunks)
		{
			VerifiedChunks.Reset();
		}
		VerifiedChunks.Add(Hash, CasLoc);
		return true;
	}

	UE_LOGF(LogIoStoreOnDemand, Error, "Cached chunk failed verification and will be downloaded again, ChunkId='%ls', Type=%ls, Hash='%ls', ActualHash='%ls', CasType=%ls, BlockId=%u, BlockOffset=%u, DiskSize=%u",
		*LexToString(Chunks.Id(EntryIndex)), *LexToString(Chunks.Id(EntryIndex).GetChunkType()), *LexToString(Hash), *LexToString(ActualHash), LexToString(CacheState.Cas.GetType()), CasLoc.BlockId.Id, CasLoc.BlockOffset, DiskSize);

	if (CacheState.Cas.RemoveChunkLocation(Hash))
	{
		FCasJournal::FTransaction Transaction = FCasJournal::Begin(CacheState.Cas.GetType(), GetJournalFilename());
		Transaction.ChunkLocation(FCasLocation::Invalid, Hash, FCasMetadata{});
		if (FResult Result = FCasJournal::Commit(MoveTemp(Transaction)); Result.HasError())
		{
			UE_LOGFMT(LogIoStoreOnDemand, Error, "Failed to journal the removal of a cached chunk that failed verification ({Error})", Result.GetError());
		}
	}

	return false;
}

FResult FOnDemandInstallCache::PinPendingChunks(FInstallCacheHandle& Handle)
{
	int32 DeferredPinCount = 0;
	{
		TUniqueLock Lock(DeferredPinsMutex);
		for (const FDeferredPin& Pin : DeferredPins)
		{
			DeferredPinCount += Pin.Handle == &Handle ? 1 : 0;
		}
	}

	if (DeferredPinCount == 0)
	{
		return MakeValue();
	}

	FCacheState* MMapCacheState = GetCacheState(EOnDemandInstallCasType::MMap);
	checkf(MMapCacheState, TEXT("CAS %s is not configured! How has it been used?"), LexToString(EOnDemandInstallCasType::MMap));

	if (FResult Result = FlushCas(*MMapCacheState); Result.HasError())
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to flush %d pending chunk(s) before pinning them in CAS %ls, reason '%ls'",
			DeferredPinCount, LexToString(EOnDemandInstallCasType::MMap), *Result.GetError().GetErrorMessage(true).ToString());
		return Result;
	}

	// A flush with nothing pending doesn't apply deferred pins, and another flush may have written these chunks already
	ApplyDeferredPins(*MMapCacheState);

	return MakeValue();
}

void FOnDemandInstallCache::PinWhenFlushed(FInstallCacheHandle& Handle, FOnDemandChunkInfoList& Chunks, int32 EntryIndex)
{
	if (const FCacheState* MMapCacheState = GetCacheState(EOnDemandInstallCasType::MMap))
	{
		const FOnDemandChunkHash& Hash = Chunks.Hash(EntryIndex);

		// Held until the pin is deferred, so a flush either sees it or has already written the chunk
		TSharedLock SharedLock(MMapCacheState->PendingChunks.SharedMutex);
		if (MMapCacheState->PendingChunks.ContainsChunk(Hash) && !MMapCacheState->Cas.FindChunk(Hash).IsValid())
		{
			AddDeferredPin(Handle, Chunks, EntryIndex);
			return;
		}
	}

	Chunks.AddRef(EntryIndex);
}

void FOnDemandInstallCache::ReleaseDeferredPins(FInstallCacheHandle& Handle)
{
	TUniqueLock Lock(DeferredPinsMutex);
	DeferredPins.RemoveAllSwap([&Handle](const FDeferredPin& Pin) { return Pin.Handle == &Handle; });
}

void FOnDemandInstallCache::AddDeferredPin(FInstallCacheHandle& Handle, FOnDemandChunkInfoList& Chunks, int32 EntryIndex)
{
	TUniqueLock Lock(DeferredPinsMutex);
	DeferredPins.Add(FDeferredPin{ .Handle = &Handle, .Chunks = &Chunks, .EntryIndex = EntryIndex });
}

void FOnDemandInstallCache::ApplyDeferredPins(const FCacheState& CacheState)
{
	if (CacheState.Cas.GetType() != EOnDemandInstallCasType::MMap)
	{
		return;
	}

	// Lock order matches PinWhenFlushed: pending chunks, then deferred pins, then the CAS
	TSharedLock SharedLock(CacheState.PendingChunks.SharedMutex);
	TUniqueLock Lock(DeferredPinsMutex);
	DeferredPins.RemoveAllSwap([&CacheState](const FDeferredPin& Pin)
	{
		const FOnDemandChunkHash& Hash = Pin.Chunks->Hash(Pin.EntryIndex);
		if (CacheState.PendingChunks.ContainsChunk(Hash) || !CacheState.Cas.FindChunk(Hash).IsValid())
		{
			return false;
		}

		Pin.Chunks->AddRef(Pin.EntryIndex);
		return true;
	});
}

FResult FOnDemandInstallCache::PutChunk(EOnDemandInstallCasType CasType, FIoBuffer&& Chunk, const FCasAddr& ChunkAddr)
{
	return PutChunkInternal(CasType, MoveTemp(Chunk), ChunkAddr, 0);
}

void FOnDemandInstallCache::PostPutChunk(FInstallCacheHandle& InHandle, EOnDemandInstallCasType CasType)
{
	FInstallCacheHandleImpl* Handle = static_cast<FInstallCacheHandleImpl*>(&InHandle);
	Handle->bUsed[CasType] = true;
}

FResult FOnDemandInstallCache::PutChunkInternal(EOnDemandInstallCasType CasType, FIoBuffer&& Chunk, const FCasAddr& ChunkAddr, int64 InChunkCreationTime)
{
	FCacheState* CacheState = GetCacheState(CasType);
	if (CacheState == nullptr)
	{
		using namespace UE::IoStore::OnDemand;
		return MakeCasError<void>(
			CasType, ECasErrorCode::WriteBlockFailed, EIoErrorCode::InvalidParameter, FString::Printf(TEXT("CAS %s is not configured"), LexToString(CasType)));
	}

	if (CacheState->PendingChunks.IsMaxSizeExceeded())
	{
		if (FResult Result = FlushPendingChunks(*CacheState, CacheState->PendingChunks); Result.HasError())
		{
			return Result;
		}
		check(CacheState->PendingChunks.IsEmpty());
	}

	FOnDemandInstallCacheStats::OnPutChunk(CasType, Chunk.GetSize());

	const int64 ChunkCreationTime = InChunkCreationTime ? InChunkCreationTime : FDateTime::UtcNow().GetTicks();
	{
		TUniqueLock Lock(CacheState->PendingChunks.SharedMutex);
		CacheState->PendingChunks.Append(MoveTemp(Chunk), ChunkAddr, ChunkCreationTime);
	}

	return MakeValue();
}

FInstallCachePurgeHandle FOnDemandInstallCache::BeginPurge(EOnDemandInstallCasType CasType)
{
	FInstallCachePurgeHandle Handle;
	Handle.CasType = CasType;
	return Handle;
}

void FOnDemandInstallCache::AddToPurge(FInstallCachePurgeHandle& Handle, EOnDemandInstallCasType CasType, uint64 Size)
{
	if (CasType == Handle.CasType)
	{
		Handle.BytesToPurge += Size;
	}
}

FResult FOnDemandInstallCache::Purge(const FInstallCachePurgeHandle& Handle)
{
	return PurgeInternal(Handle.CasType, Handle.BytesToPurge);
}

FResult FOnDemandInstallCache::PurgeInternal(EOnDemandInstallCasType CasType, uint64 BytesToInstall, bool* bOutDidDefrag /*= nullptr*/)
{
	using namespace UE::IoStore::OnDemand;

	if (bOutDidDefrag)
	{
		*bOutDidDefrag = false;
	}

	FCacheState* CacheState = GetCacheState(CasType);
	if (CacheState == nullptr)
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::DeleteBlockFailed, EIoErrorCode::InvalidParameter, FString::Printf(TEXT("CAS %s is not configured"), LexToString(CasType)));
	}

	TUniqueLock Lock(CacheState->PurgeDefragMutex);

	FCasBlockInfoMap	BlockInfo;
	const uint64		TotalCachedBytes = CacheState->Cas.GetBlockInfo(BlockInfo);

	TArray<FSharedOnDemandContainer>	Containers;
	TArray<TBitArray<>>					ChunkEntryIndices;

	IoStore.GetReferencedContent(Containers, ChunkEntryIndices);
	check(Containers.Num() == ChunkEntryIndices.Num());

	uint64 ReferencedBytes = 0;
	uint64 FragmentedBytes = 0;
	uint64 TotalReferencedBlockBytes = 0;

	AddReferencesToBlocks(*CacheState, Containers, ChunkEntryIndices, BlockInfo, ReferencedBytes);
	for (const TPair<FCasBlockId, FCasBlockInfo>& Kv : BlockInfo)
	{
		const FCasBlockInfo& Info = Kv.Value;

		if (Info.FileSize > CacheState->Cas.GetMaxBlockSize())
		{
			// A chunk larger than a whole block gets an over sized block of its own, 
			// and any blocks written before MaxBlockSize might have been lowered survive on disk until reclaimed.
			// The block still purges and defrags normally.
			UE_LOGFMT(LogIoStoreOnDemand, Warning, "CAS {CasType} Block {BlockId} has total size {BlockSize} which is greater than max block size {MaxBlockSize}",
				LexToString(CacheState->Cas.GetType()), Kv.Key.Id, Info.FileSize, CacheState->Cas.GetMaxBlockSize());
		}

		if (Info.RefSize < Info.FileSize)
		{
			FragmentedBytes += (Info.FileSize - Info.RefSize);
		}
		else if (Info.RefSize > Info.FileSize)
		{
			UE_LOGFMT(LogIoStoreOnDemand, Error, "CAS {CasType} Block {BlockId} has RefSize {RefSize} which is greater than total size {BlockSize}",
				LexToString(CacheState->Cas.GetType()), Kv.Key.Id, Info.RefSize, Info.FileSize);
			ensure(false);
		}

		if (Info.RefSize > 0)
		{
			TotalReferencedBlockBytes += Info.FileSize;
		}
	}

	FOnDemandInstallCacheStats::OnCacheUsage(
		CacheState->Cas.GetType(), CacheState->GetMaxCacheSize(), TotalCachedBytes, TotalReferencedBlockBytes, ReferencedBytes, FragmentedBytes);

	const uint64 TotalUncachedBytes = BytesToInstall + CacheState->PendingChunks.TotalSize;
	const uint64 TotalRequiredBytes = TotalCachedBytes + TotalUncachedBytes;
	if (TotalRequiredBytes <= CacheState->GetMaxCacheSize())
	{
		UE_LOGF(LogIoStoreOnDemand, Verbose, "Skipping cache purge for %ls, MaxCacheSize=%.2lf MiB, CacheSize=%.2lf MiB, ReferencedBlockSize=%.2lf MiB, ReferencedSize=%.2lf MiB, FragmentedBytes=%.2lf MiB, UncachedSize=%.2lf MiB",
			LexToString(CacheState->Cas.GetType()), ToMiB(CacheState->GetMaxCacheSize()), ToMiB(TotalCachedBytes), ToMiB(TotalReferencedBlockBytes), ToMiB(ReferencedBytes), ToMiB(FragmentedBytes), ToMiB(TotalUncachedBytes));
		return MakeValue();
	}

	UE_LOGF(LogIoStoreOnDemand, Log, "Purging install cache %ls, MaxCacheSize=%.2lf MiB, CacheSize=%.2lf MiB, ReferencedBlockSize=%.2lf MiB, ReferencedSize=%.2lf MiB, FragmentedBytes=%.2lf MiB, UncachedSize=%.2lf MiB",
		LexToString(CacheState->Cas.GetType()), ToMiB(CacheState->GetMaxCacheSize()), ToMiB(TotalCachedBytes), ToMiB(TotalReferencedBlockBytes), ToMiB(ReferencedBytes), ToMiB(FragmentedBytes), ToMiB(TotalUncachedBytes));

	const uint64	TotalBytesToPurge	= TotalRequiredBytes - CacheState->GetMaxCacheSize();
	uint64			TotalPurgedBytes	= 0;
	FResult			Result				= PurgeInternal(*CacheState, BlockInfo, TotalBytesToPurge, TotalPurgedBytes);

	if (TotalPurgedBytes > 0)
	{
		UE_LOGF(LogIoStoreOnDemand, Log, "Purged %.2lf MiB (%.2lf%%) from install cache %ls",
			ToMiB(TotalPurgedBytes), 100.0 * (double(TotalPurgedBytes) / double(TotalCachedBytes)), LexToString(CacheState->Cas.GetType()));
	}

	const uint64 NewCachedBytes = TotalCachedBytes - TotalPurgedBytes;
	UE_CLOGF(NewCachedBytes > CacheState->GetMaxCacheSize(),
		LogIoStoreOnDemand, Warning, "Max install cache size exceeded by %.2lf MiB (%.2lf%%) for cache %ls",
			ToMiB(NewCachedBytes - CacheState->GetMaxCacheSize()), 100.0 * (double(NewCachedBytes - CacheState->GetMaxCacheSize()) / double(CacheState->GetMaxCacheSize())), LexToString(CacheState->Cas.GetType()));

	uint64 DefragPurgedBytes = 0;
	if (Result.HasError() == false && TotalPurgedBytes < TotalBytesToPurge)
	{
		if (UE::IoStore::CVars::GIoStoreOnDemandEnableDefrag)
		{
			// Attempt to defrag
			const uint64 DefragBytesToPurge = TotalBytesToPurge - TotalPurgedBytes;
			Result = Defrag(*CacheState, Containers, ChunkEntryIndices, BlockInfo, &DefragBytesToPurge, &DefragPurgedBytes);
			if (bOutDidDefrag)
			{
				*bOutDidDefrag = true;
			}
		}
		else
		{
			FInstallCacheErrorState State = MakeInstallCacheErrorState(*CacheState, TotalCachedBytes, BytesToInstall);
			Result = MakeError(InstallCachePurgeError(MoveTemp(State)));
		}
	}

	FOnDemandInstallCacheStats::OnPurge(CacheState->Cas.GetType(), Result, CacheState->GetMaxCacheSize(), NewCachedBytes, TotalBytesToPurge, TotalPurgedBytes + DefragPurgedBytes);
	return Result;
}

FResult FOnDemandInstallCache::PurgeAllUnreferenced(EOnDemandInstallCasType CasType, bool bDefrag, const uint64* BytesToPurge /*= nullptr*/)
{
	using namespace UE::IoStore::OnDemand;

	FCacheState* CacheState = GetCacheState(CasType);
	if (CacheState == nullptr)
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::DeleteBlockFailed, EIoErrorCode::InvalidParameter, FString::Printf(TEXT("CAS %s is not configured"), LexToString(CasType)));
	}

	TUniqueLock Lock(CacheState->PurgeDefragMutex);

	FCasBlockInfoMap	BlockInfo;
	const uint64		TotalCachedBytes = CacheState->Cas.GetBlockInfo(BlockInfo);

	TArray<FSharedOnDemandContainer>	Containers;
	TArray<TBitArray<>>					ChunkEntryIndices;

	IoStore.GetReferencedContent(Containers, ChunkEntryIndices);
	check(Containers.Num() == ChunkEntryIndices.Num());

	uint64 ReferencedBytes = 0;
	AddReferencesToBlocks(*CacheState, Containers, ChunkEntryIndices, BlockInfo, ReferencedBytes);

	const uint64 TotalReferencedBytes = Algo::TransformAccumulate(BlockInfo,
		[](const TPair<FCasBlockId, FCasBlockInfo>& Kv) { return (Kv.Value.RefSize > 0) ? Kv.Value.FileSize : uint64(0); },
		uint64(0));

	UE_LOGF(LogIoStoreOnDemand, Log, "Purging install cache %ls, MaxCacheSize=%.2lf MiB, CacheSize=%.2lf MiB, ReferencedBytes=%.2lf MiB",
		LexToString(CacheState->Cas.GetType()), ToMiB(CacheState->GetMaxCacheSize()), ToMiB(TotalCachedBytes), ToMiB(TotalReferencedBytes));

	// TODO: should probably default to TotalCachedBytes and not MaxCacheSize
	const uint64	TotalBytesToPurge	= BytesToPurge ? *BytesToPurge : CacheState->GetMaxCacheSize();
	uint64			TotalPurgedBytes	= 0;
	FResult			Result				= PurgeInternal(*CacheState, BlockInfo, TotalBytesToPurge, TotalPurgedBytes);

	if (TotalPurgedBytes > 0)
	{
		UE_LOGF(LogIoStoreOnDemand, Log, "Purged %.2lf MiB (%.2lf%%) from install cache %ls",
			ToMiB(TotalPurgedBytes), 100.0 * (double(TotalPurgedBytes) / double(TotalCachedBytes)), LexToString(CacheState->Cas.GetType()));
	}

	const uint64 NewCachedBytes = TotalCachedBytes - TotalPurgedBytes;
	UE_CLOGF(NewCachedBytes > CacheState->GetMaxCacheSize(),
		LogIoStoreOnDemand, Warning, "Max install cache size exceeded by %.2lf MiB (%.2lf%%) for cache %ls",
			ToMiB(NewCachedBytes - CacheState->GetMaxCacheSize()), 100.0 * (double(NewCachedBytes - CacheState->GetMaxCacheSize()) / double(CacheState->GetMaxCacheSize())), LexToString(CacheState->Cas.GetType()));

	// Keep a purge error rather than replace it. BlockInfo still lists a block that failed to delete, so don't defrag from it.
	if (!Result.HasError())
	{
		if (BytesToPurge)
		{
			if (bDefrag)
			{
				// Attempt to defrag
				const uint64 DefragBytesToPurge = TotalBytesToPurge > TotalPurgedBytes ? TotalBytesToPurge - TotalPurgedBytes : 0;
				Result = Defrag(*CacheState, Containers, ChunkEntryIndices, BlockInfo, &DefragBytesToPurge);
			}
			else if (TotalPurgedBytes < TotalBytesToPurge)
			{
				FInstallCacheErrorState State = MakeInstallCacheErrorState(*CacheState, TotalCachedBytes, TotalBytesToPurge);
				Result = MakeError(InstallCachePurgeError(MoveTemp(State)));
			}
		}
		else if (bDefrag)
		{
			Result = Defrag(*CacheState, Containers, ChunkEntryIndices, BlockInfo);
		}
	}

	FOnDemandInstallCacheStats::OnPurge(CacheState->Cas.GetType(), Result, CacheState->GetMaxCacheSize(), NewCachedBytes, TotalBytesToPurge, TotalPurgedBytes);
	return Result;
}

FResult FOnDemandInstallCache::DefragAll(EOnDemandInstallCasType CasType, const uint64* BytesToFree /*= nullptr*/)
{
	using namespace UE::IoStore::OnDemand;

	FCacheState* CacheState = GetCacheState(CasType);
	if (CacheState == nullptr)
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::DeleteBlockFailed, EIoErrorCode::InvalidParameter, FString::Printf(TEXT("CAS %s is not configured"), LexToString(CasType)));
	}

	TUniqueLock Lock(CacheState->PurgeDefragMutex);

	FCasBlockInfoMap	BlockInfo;
	const uint64		TotalCachedBytes = CacheState->Cas.GetBlockInfo(BlockInfo);

	TArray<FSharedOnDemandContainer>	Containers;
	TArray<TBitArray<>>					ChunkEntryIndices;

	IoStore.GetReferencedContent(Containers, ChunkEntryIndices);
	check(Containers.Num() == ChunkEntryIndices.Num());

	uint64 ReferencedBytes = 0;
	AddReferencesToBlocks(*CacheState, Containers, ChunkEntryIndices, BlockInfo, ReferencedBytes);

	const uint64 TotalReferencedBlockBytes = Algo::TransformAccumulate(BlockInfo,
		[](const TPair<FCasBlockId, FCasBlockInfo>& Kv) { return (Kv.Value.RefSize > 0) ? Kv.Value.FileSize : uint64(0); },
		uint64(0));

	UE_LOGF(LogIoStoreOnDemand, Log, "Defragmenting install cache %ls, MaxCacheSize=%.2lf MiB, CacheSize=%.2lf MiB, ReferencedBlockSize=%.2lf MiB, ReferencedSize=%.2lf MiB",
		LexToString(CacheState->Cas.GetType()), ToMiB(CacheState->GetMaxCacheSize()), ToMiB(TotalCachedBytes), ToMiB(TotalReferencedBlockBytes), ToMiB(ReferencedBytes));

	return Defrag(*CacheState, Containers, ChunkEntryIndices, BlockInfo, BytesToFree);
}

void FOnDemandInstallCache::ReportCacheSize(const FCacheState& CacheState)
{
	FOnDemandInstallCacheStats::OnCacheSize(CacheState.Cas.GetType(), CacheState.GetMaxCacheSize(), CacheState.Cas.GetTotalBlockSize());
}

void FOnDemandInstallCache::ApplyDiskQuota(FCacheState& CacheState, uint64 DiskQuota)
{
	CacheState.StoreDiskQuota(FMath::Clamp(DiskQuota, CacheState.MinDiskQuota, MaxRuntimeDiskQuota));
}

void FOnDemandInstallCache::UpdateStorageCategoryQuotas() const
{
#if PLATFORM_USE_PLATFORM_FILE_MANAGED_STORAGE_WRAPPER
	if (FPersistentStorageManager::IsReady() == false)
	{
		return;
	}

	// Optional quotas are int64, so saturate rather than overflow with very large quotas or journal limits
	auto AddToQuota = [](int64& Quota, uint64 Bytes)
	{
		Quota += int64(FMath::Min(Bytes, uint64(MAX_int64 - Quota)));
	};

	// Several CAS can share a category. The journal is in the cache root, which holds the General CAS, so it is counted
	// in the General CAS's category.
	TMap<FString, int64, TInlineSetAllocator<EOnDemandInstallCasType::Count>> QuotaByCategory;
	for (const FCacheState& CacheState : CacheStates)
	{
		if (CacheState.StorageCategory.IsEmpty())
		{
			continue;
		}

		int64& Quota = QuotaByCategory.FindOrAdd(CacheState.StorageCategory, 0);
		AddToQuota(Quota, CacheState.GetDiskQuota());
		if (CacheState.Cas.GetType() == EOnDemandInstallCasType::General)
		{
			AddToQuota(Quota, MaxJournalSize);
		}
	}

	for (const TPair<FString, int64>& Kv : QuotaByCategory)
	{
		const bool bFound = FPersistentStorageManager::Get().SetCategoryOptionalQuota(Kv.Key, Kv.Value);
		UE_CLOGF(!bFound, LogIoStoreOnDemand, Warning, "Install cache StorageCategory '%ls' is not a persistent storage category", *Kv.Key);
	}
#endif // PLATFORM_USE_PLATFORM_FILE_MANAGED_STORAGE_WRAPPER
}

FResult FOnDemandInstallCache::SetDiskQuota(EOnDemandInstallCasType CasType, TOptional<uint64> DiskQuota, uint64& OutOldDiskQuota, uint64& OutNewDiskQuota)
{
	using namespace UE::IoStore::OnDemand;

	FCacheState* CacheState = GetCacheState(CasType);
	if (CacheState == nullptr)
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::None, EIoErrorCode::InvalidParameter, FString::Printf(TEXT("CAS %s is not configured"), LexToString(CasType)));
	}

	OutOldDiskQuota = CacheState->GetDiskQuota();
	OutNewDiskQuota = OutOldDiskQuota;

	uint64 NewDiskQuota = DiskQuota.Get(CacheState->MinDiskQuota);
	if (NewDiskQuota > MaxRuntimeDiskQuota)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Requested disk quota %.2lf MiB for CAS %ls is above the maximum %.2lf MiB",
			ToMiB(NewDiskQuota), LexToString(CasType), ToMiB(MaxRuntimeDiskQuota));
		NewDiskQuota = MaxRuntimeDiskQuota;
	}
	else if (NewDiskQuota < CacheState->MinDiskQuota)
	{
		UE_LOGF(LogIoStoreOnDemand, Display, "Requested disk quota %.2lf MiB for CAS %ls is below its configured quota %.2lf MiB",
			ToMiB(NewDiskQuota), LexToString(CasType), ToMiB(CacheState->MinDiskQuota));
		NewDiskQuota = CacheState->MinDiskQuota;
	}

	// Purge before lowering the quota. Defrag fails, and marks the cache for a reset, if the cache is over its MaxCacheSize,
	// so purge under a limit that holds the whole cache even if it is already over the current one.
	// Chunks waiting in the pending buffer need room in the quota too. Nothing adds to the buffer while a resize runs.
	FResult PurgeResult = MakeValue();
	const uint64 MaxBlockSize = CacheState->Cas.GetMaxBlockSize();
	const uint64 PendingSize = CacheState->PendingChunks.TotalSize;
	if (const uint64 TotalBlockSize = CacheState->Cas.GetTotalBlockSize(); TotalBlockSize + PendingSize + MaxBlockSize > NewDiskQuota)
	{
		if (TotalBlockSize > CacheState->GetMaxCacheSize())
		{
			ApplyDiskQuota(*CacheState, TotalBlockSize + MaxBlockSize);
		}

		const uint64 BytesToPurge = TotalBlockSize + PendingSize + MaxBlockSize - NewDiskQuota;
		const bool bDefrag = true;
		PurgeResult = PurgeAllUnreferenced(CasType, bDefrag, &BytesToPurge);
	}

	// Never set a quota the cache is already over, so referenced blocks that could not be purged keep the quota above the request
	if (const uint64 RequiredDiskQuota = CacheState->Cas.GetTotalBlockSize() + PendingSize + MaxBlockSize; RequiredDiskQuota > NewDiskQuota)
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, "Disk quota for CAS %ls is %.2lf MiB instead of the requested %.2lf MiB, the cache still holds %.2lf MiB it could not purge",
			LexToString(CasType), ToMiB(RequiredDiskQuota), ToMiB(NewDiskQuota), ToMiB(RequiredDiskQuota - MaxBlockSize));
		NewDiskQuota = RequiredDiskQuota;
	}

	// Returning to the configured quota persists 0, so later starts follow the configured DiskQuota even if it changes
	const bool bFollowConfiguredQuota = DiskQuota.IsSet() == false && NewDiskQuota == CacheState->MinDiskQuota;
	FCasJournal::FTransaction Transaction = FCasJournal::Begin(CasType, GetJournalFilename());
	Transaction.DiskQuota(bFollowConfiguredQuota ? 0 : NewDiskQuota);
	if (FResult Result = FCasJournal::Commit(MoveTemp(Transaction)); Result.HasError())
	{
		ApplyDiskQuota(*CacheState, OutOldDiskQuota);
		return Result;
	}

	ApplyDiskQuota(*CacheState, NewDiskQuota);
	UpdateStorageCategoryQuotas();
	ReportCacheSize(*CacheState);
	OutNewDiskQuota = NewDiskQuota;

	UE_LOGF(LogIoStoreOnDemand, Log, "Set disk quota for CAS %ls from %.2lf MiB to %.2lf MiB, MaxCacheSize=%.2lf MiB",
		LexToString(CasType), ToMiB(OutOldDiskQuota), ToMiB(OutNewDiskQuota), ToMiB(CacheState->GetMaxCacheSize()));

	return PurgeResult;
}

/**
 * What downloading DownloadSize bytes into a cache would do. KeptCacheSize is the part of the cache that can't be
 * evicted, such as referenced chunks. Pending bytes are kept too, and include anything that will be written before the
 * download, such as other requests' downloads. Everything else in the cache can be evicted.
 */
static FOnDemandInstallCacheEstimate EstimateCacheInstall(uint64 MaxCacheSize, uint64 CacheSize, uint64 PendingSize, uint64 KeptCacheSize, uint64 DownloadSize)
{
	const uint64 RequiredSize	= CacheSize + PendingSize + DownloadSize;
	const uint64 KeptSize		= KeptCacheSize + PendingSize;

	FOnDemandInstallCacheEstimate Estimate;
	Estimate.DownloadSize	= DownloadSize;
	Estimate.EvictSize		= DownloadSize > 0 && RequiredSize > MaxCacheSize ? RequiredSize - MaxCacheSize : 0;
	Estimate.bWouldFail		= DownloadSize > 0 && (KeptSize > MaxCacheSize || DownloadSize > MaxCacheSize - KeptSize);
	return Estimate;
}

TStaticArray<FOnDemandInstallCacheEstimate, EOnDemandInstallCasType::Count> FOnDemandInstallCache::EstimateInstall(
	const TStaticArray<uint64, EOnDemandInstallCasType::Count>& DownloadSizeByCasType,
	const TStaticArray<uint64, EOnDemandInstallCasType::Count>& InFlightSizeByCasType)
{
	TArray<FSharedOnDemandContainer>	Containers;
	TArray<TBitArray<>>					ChunkEntryIndices;
	bool								bGatheredReferencedContent = false;

	TStaticArray<FOnDemandInstallCacheEstimate, EOnDemandInstallCasType::Count> Estimates;
	for (EOnDemandInstallCasType CasType : TEnumRange<EOnDemandInstallCasType>())
	{
		FCacheState* CacheState = GetCacheState(CasType);
		if (CacheState == nullptr)
		{
			continue;
		}

		// Without a download nothing is evicted and nothing can fail, so the cache need not be measured. Looking up every
		// chunk entry of every container in the CAS is most of the cost of a dry run for content that is already installed.
		if (DownloadSizeByCasType[CasType] == 0)
		{
			Estimates[CasType].CasType = CasType;
			continue;
		}

		if (bGatheredReferencedContent == false)
		{
			IoStore.GetReferencedContent(Containers, ChunkEntryIndices);
			check(Containers.Num() == ChunkEntryIndices.Num());
			bGatheredReferencedContent = true;
		}

		FCasBlockInfoMap	BlockInfo;
		const uint64		CacheSize = CacheState->Cas.GetBlockInfo(BlockInfo);
		uint64				ReferencedSize = 0;
		AddReferencesToBlocks(*CacheState, Containers, ChunkEntryIndices, BlockInfo, ReferencedSize);

		// What an install can't evict: referenced chunks, whole referenced blocks without defrag (only whole
		// unreferenced blocks are purged then), the current block when it has references (purge only deletes
		// unreferenced blocks and defrag never rewrites the current block), and MMap CAS blocks with open mapped
		// handles, which can neither be deleted nor defragmented until the handles close (see PurgeInternal and
		// SetPendingDefrag)
		const bool bDefrag				= CVars::GIoStoreOnDemandEnableDefrag;
		const bool bKeepOpenBlocks		= CasType == EOnDemandInstallCasType::MMap;
		const FCasBlockId CurrentBlock	= CacheState->CurrentBlock;
		uint64 KeptSize = 0;
		for (const TPair<FCasBlockId, FCasBlockInfo>& Kv : BlockInfo)
		{
			const FCasBlockInfo& Info = Kv.Value;
			const bool bWholeBlockKept =
				(bKeepOpenBlocks && Info.bHasOpenHandles) ||
				(Info.RefSize > 0 && (bDefrag == false || Kv.Key == CurrentBlock));
			if (bWholeBlockKept)
			{
				KeptSize += Info.FileSize;
			}
			else
			{
				KeptSize += Info.RefSize;
			}
		}

		uint64 PendingSize = InFlightSizeByCasType[CasType];
		{
			TSharedLock Lock(CacheState->PendingChunks.SharedMutex);
			PendingSize += CacheState->PendingChunks.TotalSize;
		}

		Estimates[CasType]			= EstimateCacheInstall(CacheState->GetMaxCacheSize(), CacheSize, PendingSize, KeptSize, DownloadSizeByCasType[CasType]);
		Estimates[CasType].CasType	= CasType;
	}

	return Estimates;
}

TOptional<uint64> FOnDemandInstallCache::GetDiskQuota(EOnDemandInstallCasType CasType) const
{
	if (const FCacheState* CacheState = GetCacheState(CasType))
	{
		return CacheState->GetDiskQuota();
	}
	return TOptional<uint64>();
}

FResult FOnDemandInstallCache::EagerDefrag(FInstallCacheHandle& InHandle)
{
	FInstallCacheHandleImpl* Handle = static_cast<FInstallCacheHandleImpl*>(&InHandle);

	FResult Result = MakeValue();
	for (EOnDemandInstallCasType CasType : TEnumRange<EOnDemandInstallCasType>())
	{
		const TArray<FEagerDefragChunkList>& EagerDefragCandidateChunks = Handle->EagerDefragCandidateChunks[CasType];
		if (EagerDefragCandidateChunks.IsEmpty())
		{
			continue;
		}

		if (FResult TypeResult = EagerDefragInternal(CasType, EagerDefragCandidateChunks); TypeResult.HasError())
		{
			if (!Result.HasError())
			{
				Result = MoveTemp(TypeResult);
			}
			//else if (TypeResult.HasError())
			//{
			//	// TODO: This doesn't work right. I can only have one of each context type?
			//	// How do I not lose other error codes?  What if I don't know the type?
			//	//Result.GetError().PushErrorContext(*TypeResult.GetError().GetErrorContext())
			//}
		}
	}
	return Result;
}

bool FOnDemandInstallCache::IsEagerDefragRequired(FInstallCacheHandle& InHandle)
{
	FInstallCacheHandleImpl* Handle = static_cast<FInstallCacheHandleImpl*>(&InHandle);

	for (EOnDemandInstallCasType CasType : TEnumRange<EOnDemandInstallCasType>())
	{
		if (!Handle->EagerDefragCandidateChunks[CasType].IsEmpty())
		{
			return true;
		}
	}

	return false;
}

FResult FOnDemandInstallCache::EagerDefragInternal(EOnDemandInstallCasType CasType, TConstArrayView<FEagerDefragChunkList> ChunkHahses)
{
	// Move any chunks that are in the oldest EagerDefragBlockCount blocks to the current block

	using namespace UE::IoStore::OnDemand;

	if (ChunkHahses.IsEmpty())
	{
		return MakeValue();
	}

	FCacheState* CacheState = GetCacheState(CasType);
	if (CacheState == nullptr)
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::DeleteBlockFailed, EIoErrorCode::InvalidParameter, FString::Printf(TEXT("CAS %s is not configured"), LexToString(CasType)));
	}

	const uint32 EagerDefragBlockCount = CacheState->EagerDefragBlockCount;
	if (EagerDefragBlockCount == 0)
	{
		return MakeValue();
	}

	FCasBlockInfoMap BlockInfoMap;
	CacheState->Cas.GetBlockInfo(BlockInfoMap);

	// Don't consider the current block. The current block can't change while this runs because all changes happen in the same pipe.
	// Theoretically, this shouldn't be necessary because current block should always be the most recent but I want this here to be as
	// cautious as possible.
	BlockInfoMap.Remove(CacheState->CurrentBlock);

	if (static_cast<uint32>(BlockInfoMap.Num()) <= EagerDefragBlockCount)
	{
		return MakeValue();
	}

	BlockInfoMap.ValueSort([](const FCasBlockInfo& LHS, const FCasBlockInfo& RHS)
	{
		return LHS.CreationTime < RHS.CreationTime;
	});

	auto IsInOldBlock = [&BlockInfoMap, EagerDefragBlockCount](const FCasLocation& Loc) -> const FCasBlockInfo*
	{
		uint32 i = 0;
		for (auto It = BlockInfoMap.CreateConstIterator(); It && i < EagerDefragBlockCount; ++It)
		{
			if (It.Key() == Loc.BlockId)
			{
				return &It.Value();
			}
			++i;
		}

		return nullptr;
	};

	struct FDefragChunk
	{
		FOnDemandChunkHash	Hash;
		FIoChunkId			ChunkId;
		FCasLocation		CasLoc;
		uint32				DiskSize = 0;
	};

	struct FDefragChunkMetadata
	{
		int64 CreationTime = 0; // Default to invalid
	};

	TArray<FDefragChunk, TInlineAllocator<64>> DefragChunks;
	TArray<FDefragChunkMetadata, TInlineAllocator<64>> DefragChunksMetadata;
	// Containers can share chunks, and each copy of the same hash would be harvested into the pending buffer
	TSet<FCasAddr> HarvestedHashes;

	{
		TUniqueLock Lock(CacheState->Cas);

		for (const FEagerDefragChunkList& ChunkInfoList : ChunkHahses)
		{
			for (FOnDemandChunkInfoIndex Idx : ChunkInfoList)
			{
				const int32 i = Idx.ChunkIndex();
				const FOnDemandChunkHash& Hash = ChunkInfoList.Hash(i);

				// If chunk creation time tracking is disabled, we will lose track of existing metadata on defrag.
				FCasMetadata ChunkMetadata;
				FCasLocation CasLoc = CacheState->Cas.FindChunk(Hash, ChunkMetadata, &UE::DeferLock);
				if (!ensure(CasLoc.IsValid()))
				{
					continue;
				}

				if (const FCasBlockInfo* OldBlockInfo = IsInOldBlock(CasLoc))
				{
					//UE_LOGF(LogIoStoreOnDemand, Warning, "Eager Defrag found chunk %ls in block %d", *LexToString(Hash), CasLoc.BlockId.Id);

					bool bAlreadyHarvested = false;
					HarvestedHashes.Add(Hash, &bAlreadyHarvested);
					if (bAlreadyHarvested)
					{
						continue;
					}

					DefragChunks.Add(FDefragChunk
						{
							.Hash = Hash,
							.ChunkId = ChunkInfoList.Id(i),
							.CasLoc = CasLoc,
							.DiskSize = ChunkInfoList.DiskSize(i)
						});

					if (CacheState->Cas.IsChunkCreationTimeEnabled())
					{
						// Propogate creation time if enabled
						FDefragChunkMetadata DefragMetadata;
						if (ChunkMetadata.IsValid())
						{
							DefragMetadata.CreationTime = DecodeChunkCreationDelta(
								ChunkMetadata.RelativeCreationTime,
								OldBlockInfo->CreationTime,
								CacheState->Cas.GetChunkCreationTimeTicksPerUnit());
						}

						DefragChunksMetadata.Add(DefragMetadata);
					}
				}
			}
		}
	}

	if (DefragChunks.IsEmpty())
	{
		return MakeValue();
	}

	// Pull from the oldest block first so that if we incur a purge mid eager defrag, the
	// oldest block is fully drained first and is therefore the first to become purge eligible. Chunks within a
	// block stay ordered by offset for sequential reads; ties on creation time fall back to block id for
	// stable ordering.
	auto SortPredicate = [&BlockInfoMap](const FDefragChunk& A, const FDefragChunk& B)
	{
		if (A.CasLoc.BlockId == B.CasLoc.BlockId)
		{
			return A.CasLoc.BlockOffset < B.CasLoc.BlockOffset;
		}

		const int64 CreationTimeA = BlockInfoMap.FindChecked(A.CasLoc.BlockId).CreationTime;
		const int64 CreationTimeB = BlockInfoMap.FindChecked(B.CasLoc.BlockId).CreationTime;
		if (CreationTimeA != CreationTimeB)
		{
			return CreationTimeA < CreationTimeB;
		}

		return A.CasLoc.BlockId.Id < B.CasLoc.BlockId.Id;
	};

	if (DefragChunksMetadata.Num())
	{
		Algo::SortBy(
			UE::Zip(DefragChunks, DefragChunksMetadata),
			[](const auto&& Pair) -> const FDefragChunk& { return GetElementByIndex<0>(Pair); },
			SortPredicate);
	}
	else
	{
		Algo::Sort(DefragChunks, SortPredicate);
	}

	auto RemovePendingChunksFromCas = [this, CasType, CacheState]() -> FResult
	{
		FCasJournal::FTransaction Transaction = FCasJournal::Begin(CasType, GetJournalFilename());
		{
			TSharedLock SharedLock(CacheState->PendingChunks.SharedMutex);
			TUniqueLock<FCas> CasUniqueLock(CacheState->Cas);
			const UE::FDeferLock* SkipLock = &UE::DeferLock;

			for (const FCasAddr& Addr : CacheState->PendingChunks.ChunkAddrs)
			{
				if (CacheState->Cas.RemoveChunkLocation(Addr, SkipLock))
				{
					Transaction.ChunkLocation(FCasLocation::Invalid, Addr, FCasMetadata{});
				}
			}
		}
		
		FResult Result = FCasJournal::Commit(MoveTemp(Transaction));
		return Result;
	};

	FCasBlockId LastDefragBlock;
	FSharedFileHandle FileHandle;
	
	FResult OutResult = MakeValue();

	const bool bUsingMetadata = DefragChunksMetadata.Num() > 0;

	TArrayView<FDefragChunk> DefragChunksView(DefragChunks);
	TArrayView<FDefragChunkMetadata> DefragChunksMetadataView(DefragChunksMetadata);
	while (DefragChunksView.Num() > 0)
	{
		const FDefragChunk Chunk = DefragChunksView[0];
		DefragChunksView.RightChopInline(1);

		const FDefragChunkMetadata ChunkMetadata = bUsingMetadata ? DefragChunksMetadataView[0] : FDefragChunkMetadata{};
		if (bUsingMetadata)
		{
			DefragChunksMetadataView.RightChopInline(1);
			check(DefragChunksView.Num() == DefragChunksMetadataView.Num());
		}

		if (!Chunk.CasLoc.IsValid())
		{
			// Chunk got invalidated before the loop reached it, see below
			continue;
		}

		if (Chunk.CasLoc.BlockId != LastDefragBlock)
		{
			constexpr bool bAllowReadFromMMapCas = true;
			TResult<FSharedFileHandle> FileOpenResult = CacheState->Cas.OpenRead(Chunk.CasLoc.BlockId, bAllowReadFromMMapCas);
			if (FileOpenResult.HasError())
			{
				UE_LOGFMT(LogIoStoreOnDemand, Error, "Eager Defrag failed to open CAS block for reading: {Error}", FileOpenResult.GetError().GetErrorMessage(true).ToString());

				OutResult = MakeCasError<void>(
					CacheState->Cas.GetType(),
					ECasErrorCode::ReadBlockFailed, EIoErrorCode::FileOpenFailed, FString::Printf(TEXT("Failed to open cache block %u"),
						Chunk.CasLoc.BlockId.Id));
				break;
			}

			LastDefragBlock = Chunk.CasLoc.BlockId;
			FileHandle = FileOpenResult.StealValue();
		}

		FIoBuffer	Buffer(Chunk.DiskSize);
		FResult		ReadResult = MakeValue();

		for (int32 Attempt = 0, MaxAttempts = 3; Attempt < MaxAttempts; ++Attempt)
		{
			if (FileHandle->Seek(Chunk.CasLoc.BlockOffset) == false)
			{
				ReadResult = MakeCasError<void>(
					CacheState->Cas.GetType(),
					ECasErrorCode::ReadBlockFailed, EIoErrorCode::FileSeekFailed, FString::Printf(TEXT("Failed to seek to offset %u in cache block %u"),
						Chunk.CasLoc.BlockOffset, Chunk.CasLoc.BlockId.Id));
				continue;
			}
			if (FileHandle->Read(Buffer.GetData(), Buffer.GetSize()) == false)
			{
				ReadResult = MakeCasError<void>(
					CacheState->Cas.GetType(),
					ECasErrorCode::ReadBlockFailed, EIoErrorCode::ReadError, FString::Printf(TEXT("Failed to read %" UINT64_FMT " bytes at offset %u in cache block %u"),
						Buffer.GetSize(), Chunk.CasLoc.BlockOffset, Chunk.CasLoc.BlockId.Id));
				continue;
			}

			ReadResult = MakeValue();
			break;
		}

		if (ReadResult.HasError())
		{
			UE_LOGFMT(LogIoStoreOnDemand, Error, "Eager Defrag failed to read CAS block: {Error}", ReadResult.GetError().GetErrorMessage(true).ToString());
			OutResult = MoveTemp(ReadResult);
			break;
		}

		const FOnDemandChunkHash ChunkHash = FOnDemandChunkHash::HashBuffer(Buffer.GetView());
		if (ChunkHash != Chunk.Hash)
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "Found chunk with invalid hash during eager defrag, ChunkId='%ls', ExpectedHash='%ls', ActualHash='%ls', BlockId=%u, BlockOffset=%u",
				*LexToString(Chunk.ChunkId), *LexToString(Chunk.Hash), *LexToString(ChunkHash), Chunk.CasLoc.BlockId.Id, Chunk.CasLoc.BlockOffset);

			// Append a critical error entry to clear the cache at next startup
			FCasJournal::FTransaction Transaction = FCasJournal::Begin(CacheState->Cas.GetType(), GetJournalFilename());
			Transaction.CriticalError(FCasJournal::EErrorCode::DefragHashMismatch);
			if (FResult CommitResult = FCasJournal::Commit(MoveTemp(Transaction)); CommitResult.HasError())
			{
				UE_LOGFMT(LogIoStoreOnDemand, Error, "Failed to commit critical errors to CAS journal ({Error})", CommitResult.GetError());
			}

			OutResult = MakeError(InstallCacheDefragHashMismatchError(
				FInstallCacheDefragHashMismatchError
				{
					.ChunkId = Chunk.ChunkId, // May not be unique, just return the first found for debugging purposes
					.ExpectedHash = LexToString(Chunk.Hash),
					.ActualHash = LexToString(ChunkHash),
					.CasType = CacheState->Cas.GetType()
				}));
			break;
		}

		// Let the normal PutChunk path update the CAS
		FResult PutResult = PutChunkInternal(CasType, MoveTemp(Buffer), Chunk.Hash, ChunkMetadata.CreationTime);
		if (PutResult.HasError() && PutResult.GetError() != OnDemand::InstallerCacheFullError)
		{
			OutResult = MoveTemp(PutResult);
		}
		else if (PutResult.HasError() && PutResult.GetError() == OnDemand::InstallerCacheFullError)
		{
			uint64 PendingSize = Chunk.DiskSize;
			for (const FDefragChunk& PendingChunk : DefragChunksView)
			{
				if (PendingChunk.CasLoc.IsValid())
				{
					PendingSize += PendingChunk.DiskSize;
				}
			}

			// Remove any already harvested pending chunks from the CAS before purging so they don't pin the block.
			// Flushed chunks will have already been removed. Memory mapped chunks keep their location, see below.
			if (CasType != EOnDemandInstallCasType::MMap)
			{
				OutResult = RemovePendingChunksFromCas();
			}
			if (!OutResult.HasError())
			{
				// A purge or defrag here may invalidate DefragChunksView
				// Purge should be safe becuse it will only remove unreffed blocks.
				// Defrag may move reffed chunks.

				// Release our read handle so the purge or defrag can delete the block without waiting on it.
				// The next iteration reopens the block.
				FileHandle.Reset();
				LastDefragBlock = FCasBlockId::Invalid;

				bool bDidJitDefrag = false;
				OutResult = PurgeInternal(CasType, PendingSize, &bDidJitDefrag);
				if (!OutResult.HasError())
				{
					// If purging caused a JIT defrag, invalidate any eager defrag chunk that got moved
					if (bDidJitDefrag)
					{
						TUniqueLock<FCas> CasUniqueLock(CacheState->Cas);
						const UE::FDeferLock* SkipLock = &UE::DeferLock;
						for (FDefragChunk& PendingDefragChunk : DefragChunksView)
						{
							const FCasLocation NewCasLoc = CacheState->Cas.FindChunk(PendingDefragChunk.Hash, SkipLock);
							if (PendingDefragChunk.CasLoc != NewCasLoc)
							{
								PendingDefragChunk.CasLoc = FCasLocation::Invalid;
							}
						}

						const FCasLocation NewCasLoc = CacheState->Cas.FindChunk(Chunk.Hash, SkipLock);
						if (Chunk.CasLoc != NewCasLoc)
						{
							// Chunk got moved by JIT defrag, skip
							continue;
						}
					}

					PutResult = PutChunkInternal(CasType, MoveTemp(Buffer), Chunk.Hash, ChunkMetadata.CreationTime);
					if (PutResult.HasError())
					{
						if (PutResult.GetError() == InstallerCacheFullError)
						{
							UE_LOGF(LogIoStoreOnDemand, Error, "Insufficient cache space after eager defrag purge, this should never happen. CasType: %ls", LexToString(CasType));
							ensure(false);
						}

						OutResult = MoveTemp(PutResult);
					}
				}
			}
		}

		if (OutResult.HasError())
		{
			UE_LOGF(LogIoStoreOnDemand, Warning, "Eager Defrag put chunk %ls failed with result %ls", 
				*LexToString(Chunk.Hash), *OutResult.GetError().GetErrorMessage(true).ToString());
			break;
		}
		else
		{
			UE_LOGF(LogIoStoreOnDemand, VeryVerbose, "Eager Defrag put chunk %ls ok", *LexToString(Chunk.Hash));
		}
	}

	// Memory mapped chunks keep their on-disk location until the flush points it at the new copy, since they can't
	// be read from the pending buffer in between
	if (!OutResult.HasError() && CasType != EOnDemandInstallCasType::MMap)
	{
		// Do this one final time in case a purge happens before the chunks get flushed
		OutResult = RemovePendingChunksFromCas();
	}

	return OutResult;
}

FResult FOnDemandInstallCache::ConditionallyFlushInstall(FInstallCacheHandle& InHandle)
{
	FInstallCacheHandleImpl* Handle = static_cast<FInstallCacheHandleImpl*>(&InHandle);

	FResult Result = MakeValue();

	// Cannot read from pending buffer for MMap chunks, must flush to disk
	if (!Handle->bUsed[EOnDemandInstallCasType::MMap])
	{
		return Result;
	}

	// TODO: this could be a partial flush if pending chunks was sorted by request
	
	FCacheState* CacheState = GetCacheState(EOnDemandInstallCasType::MMap);
	checkf(CacheState, TEXT("CAS %s is not configured! How has it been used?"), LexToString(EOnDemandInstallCasType::MMap));

	Result = FlushCas(*CacheState);

	return Result;
}

FResult FOnDemandInstallCache::Verify()
{
	struct FChunkLookup
	{
		TMap<FCasAddr, int32> AddrToIndex;
	};

	struct FCasAddrLocation
	{
		FCasAddr		Addr;
		FCasLocation	Location;

		bool operator<(const FCasAddrLocation& Other) const
		{
			if (Location.BlockId == Other.Location.BlockId)
			{
				return Location.BlockOffset < Other.Location.BlockOffset;
			}
			return Location.BlockId.Id < Other.Location.BlockId.Id;
		}
	};

	uint32		CorruptChunkCount = 0;
	uint32		MissingChunkCount = 0;
	uint32		ReadErrorCount = 0;
	uint64		TotalVerifiedBytes = 0;
	uint32		TotalChunkCount = 0;

	TArray<FSharedOnDemandContainer>	Containers = IoStore.GetMountedContainers(EOnDemandContainerFlags::InstallOnDemand);
	TArray<FChunkLookup>				ChunkLookups;

	ChunkLookups.Reserve(Containers.Num());
	for (int32 Idx = 0; Idx < Containers.Num(); ++Idx)
	{
		FSharedOnDemandContainer& Container = Containers[Idx];
		FChunkLookup& Lookup				= ChunkLookups.AddDefaulted_GetRef();

		Lookup.AddrToIndex.Reserve(Container->ChunkEntries.Num());
		for (int32 EntryIndex = 0; const FOnDemandChunkEntry& Entry : Container->ChunkEntries)
		{
			const FCasAddr& Addr = Entry.Hash;
			Lookup.AddrToIndex.Add(Addr, EntryIndex++);
		}
	}

	auto FindChunkEntry = [&ChunkLookups](const FCasAddr& Addr, int32& OutContainerIndex) -> int32
	{
		OutContainerIndex = INDEX_NONE;
		for (int32 Idx = 0; Idx < ChunkLookups.Num(); ++Idx)
		{
			FChunkLookup& Lookup = ChunkLookups[Idx];
			if (const int32* EntryIndex = Lookup.AddrToIndex.Find(Addr))
			{
				OutContainerIndex = Idx;
				return *EntryIndex;
			}
		}

		return INDEX_NONE;
	};

	for (FCacheState& CacheState : CacheStates)
	{
		TArray<FCasAddrLocation>			ChunkLocations;

		{
			TUniqueLock Lock(CacheState.Cas);
			ChunkLocations.Reserve(CacheState.Cas.Lookup.Num());
			for (const TPair<FCasAddr, FCasLocation>& Kv : CacheState.Cas.Lookup)
			{
				ChunkLocations.Add(FCasAddrLocation
				{
					.Addr		= Kv.Key,
					.Location	= Kv.Value
				});
			}
		}
		ChunkLocations.Sort();

		const int32	ChunkCount = ChunkLocations.Num();
		TotalChunkCount += ChunkCount;

		if (ChunkCount == 0)
		{
			UE_LOGF(LogIoStoreOnDemand, Log, "Verify skipped CAS %ls, install cache is empty", LexToString(CacheState.Cas.GetType()));
			continue;
		}

		FIoBuffer	Chunk(1 << 20);

		UE_LOGF(LogIoStoreOnDemand, Log, "Verifying %d installed chunks in CAS %ls...", ChunkCount, LexToString(CacheState.Cas.GetType()));
		for (int32 ChunkIndex = 0; const FCasAddrLocation& ChunkLocation : ChunkLocations)
		{
			constexpr bool bAllowReadFromMMapCas = true;
			TResult<FSharedFileHandle> OpenResult = CacheState.Cas.OpenRead(ChunkLocation.Location.BlockId, bAllowReadFromMMapCas);
			if (OpenResult.HasError())
			{
				UE_LOGFMT(LogIoStoreOnDemand, Error, "Failed to open block {BlockId} for reading ({Error})", ChunkLocation.Location.BlockId.Id, OpenResult.GetError());

				ReadErrorCount++;
				ChunkIndex++;
				continue;
			}

			int32 ContainerIndex	= INDEX_NONE;
			int32 EntryIndex		= FindChunkEntry(ChunkLocation.Addr, ContainerIndex);

			if (EntryIndex == INDEX_NONE)
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Failed to find chunk entry for CAS address '%ls'", *LexToString(ChunkLocation.Addr));

				MissingChunkCount++;
				ChunkIndex++;
				continue;
			}

			const FSharedOnDemandContainer& Container	= Containers[ContainerIndex];
			const FIoChunkId& ChunkId					= Container->ChunkIds[EntryIndex];
			const FOnDemandChunkEntry& ChunkEntry		= Container->ChunkEntries[EntryIndex];
			FSharedFileHandle FileHandle				= OpenResult.GetValue();
			const int64 ChunkSize						= ChunkEntry.GetDiskSize();
			TotalVerifiedBytes							+= ChunkSize;

			if (int64(Chunk.GetSize()) < ChunkSize)
			{
				Chunk = FIoBuffer(ChunkSize);
			}

			if (FileHandle->Seek(int64(ChunkLocation.Location.BlockOffset)) == false)
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Chunk %d/%d SEEK FAILED, Container='%ls', ChunkId='%ls', ChunkSize=%" INT64_FMT ", Hash='%ls', Block=%u, BlockOffset=%u",
					ChunkIndex + 1, ChunkCount, *Container->Name(), *LexToString(ChunkId), ChunkSize, *LexToString(ChunkEntry.Hash),
					ChunkLocation.Location.BlockId.Id, ChunkLocation.Location.BlockOffset);

				ReadErrorCount++;
				ChunkIndex++;
				continue;
			}

			if (FileHandle->Read(reinterpret_cast<uint8*>(Chunk.GetData()), ChunkSize) == false)
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Chunk %d/%d READ FAILED, Container='%ls', ChunkId='%ls', ChunkSize=%" INT64_FMT ", Hash='%ls', Block=%u, BlockOffset=%u",
					ChunkIndex + 1, ChunkCount, *Container->Name(), *LexToString(ChunkId), ChunkSize, *LexToString(ChunkEntry.Hash),
					ChunkLocation.Location.BlockId.Id, ChunkLocation.Location.BlockOffset);

				ReadErrorCount++;
				ChunkIndex++;
				continue;
			}

			const FOnDemandChunkHash ChunkHash = FOnDemandChunkHash::HashBuffer(Chunk.GetView().Left(ChunkSize));

			if (ChunkHash == ChunkEntry.Hash)
			{
				UE_LOGF(LogIoStoreOnDemand, VeryVerbose, "Chunk %d/%d OK, Container='%ls', ChunkId='%ls', ChunkSize=%" INT64_FMT ", Hash='%ls', Block=%u, BlockOffset=%u",
					ChunkIndex + 1, ChunkCount, *Container->Name(), *LexToString(ChunkId), ChunkSize, *LexToString(ChunkEntry.Hash),
					ChunkLocation.Location.BlockId.Id, ChunkLocation.Location.BlockOffset);
			}
			else
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Chunk %d/%d CORRUPT, Container='%ls', ChunkId='%ls', ChunkSize=%" INT64_FMT ", Hash='%ls', ActualHash='%ls', Block=%u, BlockOffset=%u",
					ChunkIndex + 1, ChunkCount, *Container->Name(), *LexToString(ChunkId), ChunkSize, *LexToString(ChunkEntry.Hash), *LexToString(ChunkHash),
					ChunkLocation.Location.BlockId.Id, ChunkLocation.Location.BlockOffset);

				CorruptChunkCount++;
			}

			ChunkIndex++;
		}
	}

	if (CorruptChunkCount > 0 || MissingChunkCount > 0 || ReadErrorCount > 0)
	{
		const FString Reason = FString::Printf(TEXT("Verify install cache failed, Corrupt=%u, Missing=%u, ReadErrors=%u"),
			CorruptChunkCount, MissingChunkCount, ReadErrorCount);

		if (CorruptChunkCount > 0 || ReadErrorCount > 0)
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "%ls", *Reason);
		}
		else
		{
			UE_LOGF(LogIoStoreOnDemand, Warning, "%ls", *Reason);
		}

		return MakeError(UE::IoStore::OnDemand::InstallCacheVerificationError(
			UE::IoStore::OnDemand::FInstallCacheVerificationError
			{
				.CorruptChunkCount	= CorruptChunkCount,
				.MissingChunkCount	= MissingChunkCount,
				.ReadErrorCount		= ReadErrorCount
			}));
	}

	UE_LOGF(LogIoStoreOnDemand, Log, "Successfully verified %d chunk(s) of total %.2lf MiB",
		TotalChunkCount, ToMiB(TotalVerifiedBytes));

	return MakeValue();
}

void FOnDemandInstallCache::RegisterConsoleCommands()
{
#if UE_IAD_DEBUG_CONSOLE_CMDS
	ConsoleCommands.Emplace(
	IConsoleManager::Get().RegisterConsoleCommand(
		TEXT("iostore.SimulateCriticalInstallCacheError"),
		TEXT(""),
		FConsoleCommandDelegate::CreateLambda([this]()
		{
			UE_LOGF(LogIoStoreOnDemand, Log, "Simulating critical install cache error");

			FCasJournal::FTransaction Transaction = FCasJournal::Begin(EOnDemandInstallCasType::General, GetJournalFilename());
			Transaction.CriticalError(FCasJournal::EErrorCode::Simulated);
			if (FResult Result = FCasJournal::Commit(MoveTemp(Transaction)); Result.HasError())
			{
				UE_LOGF(LogIoStoreOnDemand, Warning, "Failed to append critical error to journal, error '%ls'",
					*LexToString(Result.GetError()));
			}
		}),
		ECVF_Default)
	);
#endif // UE_IAD_DEBUG_CONSOLE_CMDS
}

FResult FOnDemandInstallCache::Reset()
{
	using namespace UE::IoStore::OnDemand;

	UE_LOGF(LogIoStoreOnDemand, Log, "Resetting install cache in directory '%ls'", *CacheDirectory);

	IFileManager& Ifm	= IFileManager::Get();
	const bool bTree	= true;

	if (Ifm.DeleteDirectory(*CacheDirectory, false, bTree) == false)
	{
		return MakeCasError<void>(
			EOnDemandInstallCasType::None, ECasErrorCode::InitializeFailed, EIoErrorCode::DeleteError, FString::Printf(TEXT("Failed to delete cache directory '%s'"), *CacheDirectory));
	}

	if (Ifm.MakeDirectory(*CacheDirectory, bTree) == false)
	{
		return MakeCasError<void>(
			EOnDemandInstallCasType::None, ECasErrorCode::InitializeFailed, EIoErrorCode::WriteError, FString::Printf(TEXT("Failed to create cache directory '%s'"), *CacheDirectory));
	}

	for (FCacheState& CacheState : CacheStates)
	{
		FString CasRootDir = CacheState.Cas.GetRootDirectory();
		if (FResult Result = CacheState.Cas.Open(CasRootDir); Result.HasError())
		{
			return Result;
		}

		CacheState.CurrentBlock = FCasBlockId::Invalid;
		// The persisted quota and build version were deleted with the journal and snapshot. The constructor records the
		// build version again once the cache is open, as the CAS is empty.
		ApplyDiskQuota(CacheState, CacheState.MinDiskQuota);
		CacheState.BuildVersion.store(0, std::memory_order_relaxed);
	}
	UpdateStorageCategoryQuotas();

	const FString JournalFile = GetJournalFilename();
	if (FResult Result = FCasJournal::Create(JournalFile); Result.HasError())
	{
		return Result;
	}

	UE_LOGF(LogIoStoreOnDemand, Log, "Created CAS journal '%ls'", *JournalFile);
	return MakeValue();
}

FResult FOnDemandInstallCache::InitialVerify()
{
	// TODO: IadMultiCAS: there's no way to verify each CAS in isolation right now, so if we detect an error everything will be reset
	for (FCacheState& CacheState : CacheStates)
	{
		// Verify the blocks on disk with the current state of the CAS
		{
			TArray<FCasAddr> RemovedChunks;
			TMap<FCasBlockId, uint64> OverBudgetBlocks;
			FResult Verify = CacheState.Cas.Verify(RemovedChunks, OverBudgetBlocks);

			uint64 TotalBlockBytesOverBudget = 0;
			for (const TPair<FCasBlockId, uint64>& Kv : OverBudgetBlocks)
			{
				if (ensure(Kv.Value > CacheState.Cas.GetMaxBlockSize()))
				{
					TotalBlockBytesOverBudget += (Kv.Value - CacheState.Cas.GetMaxBlockSize());
				}
			}

			FOnDemandInstallCacheStats::OnCasVerification(CacheState.Cas.GetType(), Verify, RemovedChunks.Num(), TotalBlockBytesOverBudget);

			if (Verify.HasError())
			{
				// Remove all entries that doesn't have a valid cache block 
				FCasJournal::FTransaction Transaction = FCasJournal::Begin(CacheState.Cas.GetType(), GetJournalFilename());
				for (const FCasAddr& Addr : RemovedChunks)
				{
					Transaction.ChunkLocation(FCasLocation::Invalid, Addr, FCasMetadata{});
				}

				if (FResult Result = FCasJournal::Commit(MoveTemp(Transaction)); Result.HasError())
				{
					return Result;
				}
			}
		}

		// Check if the cache is over budget
		{
			FCasBlockInfoMap	BlockInfo;
			uint64				CacheSize = CacheState.Cas.GetBlockInfo(BlockInfo);

			if (CacheSize > CacheState.GetMaxCacheSize())
			{
				const uint64	TotalBytesToPurge = CacheSize - CacheState.GetMaxCacheSize();
				uint64			TotalPurgedBytes = 0;

				UE_LOGF(LogIoStoreOnDemand, Warning, "Cache size is greater than disk quota for CAS %ls - Purging install cache, MaxCacheSize=%.2lf MiB, TotalSize=%.2lf MiB, TotalBytesToPurge=%.2lf MiB",
					LexToString(CacheState.Cas.GetType()), ToMiB(CacheState.GetMaxCacheSize()), ToMiB(CacheSize), ToMiB(TotalBytesToPurge));

				if (FResult Result = PurgeInternal(CacheState, BlockInfo, TotalBytesToPurge, TotalPurgedBytes); Result.HasError())
				{
					const FString ErrorMessage = FString::Printf(TEXT("Failed to purge %.2lf MiB from CAS %s reason '%s'"),
						ToMiB(TotalBytesToPurge), LexToString(CacheState.Cas.GetType()), *LexToString(Result.GetError()));

					UE_LOGF(LogIoStoreOnDemand, Error, "%ls", *ErrorMessage);
					return Result;
				}

				if (TotalPurgedBytes < TotalBytesToPurge)
				{
					// This should never happen since we don't have any referenced cache blocks at startup
					const FString ErrorMessage = FString::Printf(TEXT("Failed to purge %.2lf MiB from CAS %s. Actually purged %.2lf MiB"),
						ToMiB(TotalBytesToPurge), LexToString(CacheState.Cas.GetType()), ToMiB(TotalPurgedBytes));

					UE_LOGF(LogIoStoreOnDemand, Error, "%ls", *ErrorMessage);
					UE::IoStore::OnDemand::FInstallCacheErrorState State = MakeInstallCacheErrorState(CacheState, CacheSize, TotalBytesToPurge);
					return MakeError(UE::IoStore::OnDemand::InstallCachePurgeError(MoveTemp(State)));
				}

				UE_LOGF(LogIoStoreOnDemand, Log, "Successfully purged %.2lf MiB from CAS %ls", ToMiB(TotalPurgedBytes), LexToString(CacheState.Cas.GetType()));
			}
		}

		if (!CacheState.Cas.ContainsBlock(CacheState.CurrentBlock))
		{
			const FCasBlockId OldCurrentBlock = CacheState.CurrentBlock.exchange(FCasBlockId::Invalid);
			if (OldCurrentBlock != FCasBlockId::Invalid)
			{
				UE_LOGF(LogIoStoreOnDemand, Warning, "Current Block %u was not found for CAS %ls, resetting", OldCurrentBlock.Id, LexToString(CacheState.Cas.GetType()));
			}
		}
	}

	return MakeValue();
}

void FOnDemandInstallCache::AddReferencesToBlocks(
	const FCacheState& InCacheState,
	const TArray<FSharedOnDemandContainer>& Containers, 
	const TArray<TBitArray<>>& ChunkEntryIndices, 
	FCasBlockInfoMap& BlockInfoMap,
	uint64& OutTotalReferencedBytes,
	bool bVerifyReferences) const
{
	// Callers that only sample the cache pass bVerifyReferences false, because a sample can race with a flush.
	// A chunk may then point at a block written after BlockInfoMap was taken. It is skipped without an error and counted by the next sample.
	OutTotalReferencedBytes = 0;

	TConstArrayView<FSharedInstallCache> AllCachesForRead = IoStore.GetInstallCachesForRead();

	// Because the same hash can appear in multiple chunk entries with 
	// independent referenced / unreferenced status across containers,
	// we need to avoid double counting or undercounting.

	TMap<FCasAddr, EVisitedChunk> VisitedCasChunks;
	auto AlreadyVisitedCasChunk = [&VisitedCasChunks]
		(const FCasAddr& Addr, const bool bIsReferenced) -> EVisitedChunk
		{
			EVisitedChunk& Visited = VisitedCasChunks.FindOrAdd(Addr, EVisitedChunk::None);
			const EVisitedChunk OutAlreadyVisited = Visited;
			Visited |= EVisitedChunk::Cached;
			if (bIsReferenced)
			{
				Visited |= EVisitedChunk::Referenced;
			};
			
			return OutAlreadyVisited;
		};

	for (int32 Index = 0; FSharedOnDemandContainer Container : Containers)
	{
		const TBitArray<>& IsReferenced = ChunkEntryIndices[Index++];
		for (int32 EntryIndex = 0; const FOnDemandChunkEntry& Entry : Container->ChunkEntries)
		{
			const bool bIsReferenced = IsReferenced[EntryIndex];

			if (!bIsReferenced)
			{
				if (FCasLocation Loc = InCacheState.Cas.FindChunk(Entry.Hash); Loc.IsValid())
				{
					EVisitedChunk AlreadyVisited = AlreadyVisitedCasChunk(Entry.Hash, bIsReferenced);
					if (!EnumHasAnyFlags(AlreadyVisited, EVisitedChunk::Cached))
					{
						if (FCasBlockInfo* BlockInfo = BlockInfoMap.Find(Loc.BlockId))
						{
							BlockInfo->UsedSize += Entry.GetDiskSize();
						}
						else if (bVerifyReferences)
						{
							UE_LOGF(LogIoStoreOnDemand, Error, "Failed to find CAS block info for valid CAS Location, CAS=%ls, ChunkId='%ls', Container='%ls'",
								LexToString(InCacheState.Cas.GetType()), *LexToString(Container->ChunkIds[EntryIndex]), *Container->Name());
						}
					}
				}

				EntryIndex++;
				continue;
			}

			auto VisitChunk = 
				[&InCacheState, &BlockInfoMap, &OutTotalReferencedBytes, &AlreadyVisitedCasChunk, &Container, &Entry, EntryIndex, bVerifyReferences]
				(const FCacheState& CacheState, const FOnDemandChunkHash& Hash, bool bSearchPending) -> bool
			{
				bool bFound = false;
				if (FCasLocation Loc = CacheState.Cas.FindChunk(Hash); Loc.IsValid())
				{
					bFound = true;
					if (&CacheState == &InCacheState)
					{
						EVisitedChunk AlreadyVisited = AlreadyVisitedCasChunk(Entry.Hash, /*bIsReferenced*/ true);
						if (!EnumHasAllFlags(AlreadyVisited, EVisitedChunk::Cached | EVisitedChunk::Referenced))
						{
							FCasBlockInfo* BlockInfo = BlockInfoMap.Find(Loc.BlockId);
							if (!BlockInfo)
							{
								UE_CLOGF(bVerifyReferences, LogIoStoreOnDemand, Error, "Failed to find CAS block info for referenced chunk, CAS=%ls, ChunkId='%ls', Container='%ls'",
									LexToString(CacheState.Cas.GetType()), *LexToString(Container->ChunkIds[EntryIndex]), *Container->Name());
							}
							else
							{
								const uint64 ChunkDiskSize = Entry.GetDiskSize();
								if (!EnumHasAnyFlags(AlreadyVisited, EVisitedChunk::Cached))
								{
									BlockInfo->UsedSize += ChunkDiskSize;
								}
								if (!EnumHasAnyFlags(AlreadyVisited, EVisitedChunk::Referenced))
								{
									BlockInfo->RefSize += ChunkDiskSize;
									OutTotalReferencedBytes += Entry.GetDiskSize();
								}
							}
						}
					}
				}
				else if (bSearchPending)
				{
					// Check pending list
					TSharedLock SharedLock(CacheState.PendingChunks.SharedMutex);
					bFound = CacheState.PendingChunks.ContainsChunk(Hash);
				}

				return bFound;
			};

			if (CVars::GIoStoreOnDemandVerifyReferencedChunksOnPurge && bVerifyReferences)
			{
				bool bFound = false;
				constexpr bool bSearchPendingTrue = true;
				for (const FCacheState& CacheState : CacheStates)
				{
					bFound = VisitChunk(CacheState, Entry.Hash, bSearchPendingTrue);

					if (bFound)
					{
						break;
					}

				}

				if (!bFound)
				{
					// A forked child pins chunks that are resident only in the parent cache, so a
					// reference can legitimately resolve against a read-only cache instead of this one.
					for (const FSharedInstallCache& InstallCache : AllCachesForRead)
					{
						const FOnDemandInstallCache* ReadCache = static_cast<const FOnDemandInstallCache*>(InstallCache.Get());
						if (ReadCache == nullptr || ReadCache == this)
						{
							continue;
						}

						for (const FCacheState& CacheState : ReadCache->CacheStates)
						{
							bFound = VisitChunk(CacheState, Entry.Hash, bSearchPendingTrue);

							if (bFound)
							{
								break;
							}
						}

						if (bFound)
						{
							break;
						}
					}
				}

				UE_CLOGF(!bFound, LogIoStoreOnDemand, Error, "Failed to find CAS location or pending chunk for chunk reference, CAS=%ls, ChunkId='%ls', Container='%ls'",
					LexToString(InCacheState.Cas.GetType()), *LexToString(Container->ChunkIds[EntryIndex]), *Container->Name());

				ensure(bFound);
			}
			else
			{
				constexpr bool bSearchPendingFalse = false;
				VisitChunk(InCacheState, Entry.Hash, bSearchPendingFalse);
			}

			EntryIndex++;
		}
	}
}

FResult FOnDemandInstallCache::PurgeInternal(
	FCacheState& CacheState, 
	FCasBlockInfoMap& BlockInfo, 
	const uint64 TotalBytesToPurge, 
	uint64& OutTotalPurgedBytes)
{
	BlockInfo.ValueSort([](const FCasBlockInfo& LHS, const FCasBlockInfo& RHS)
	{
		return LHS.CreationTime < RHS.CreationTime;
	});

	OutTotalPurgedBytes = 0;
	ON_SCOPE_EXIT
	{
		if (OutTotalPurgedBytes > 0)
		{
			ReportCacheSize(CacheState);
		}
	};

	for (auto It = BlockInfo.CreateIterator(); It; ++It)
	{
		const FCasBlockId BlockId = It->Key;
		const FCasBlockInfo& Info = It->Value;
		if (Info.RefSize > 0)
		{
			continue;
		}

		FCasJournal::FTransaction Transaction = FCasJournal::Begin(CacheState.Cas.GetType(), GetJournalFilename());
		FOnDemandInstallCacheStats::FChunkAgeBucketTracker RemovedChunkCreationTicks;

		auto HandleChunkRemoved = [
			&Transaction,
			&RemovedChunkCreationTicks,
			BlockCreationTime = Info.CreationTime,
			TicksPerUnit = CacheState.Cas.GetChunkCreationTimeTicksPerUnit()]
			(const FCasAddr& Addr, FCasMetadata ChunkMetadata)
			{
				if (ChunkMetadata.IsValid())
				{
					RemovedChunkCreationTicks.OnChunkRemoved(
						DecodeChunkCreationDelta(ChunkMetadata.RelativeCreationTime, BlockCreationTime, TicksPerUnit));
				}

				Transaction.ChunkLocation(FCasLocation::Invalid, Addr, ChunkMetadata);
			};

		if (FResult Result = CacheState.Cas.DeleteBlock(BlockId, HandleChunkRemoved); Result.HasError())
		{
			// Skip any blocks with open MMap handles. They can't be deleted currently.
			if (CacheState.Cas.GetType() == EOnDemandInstallCasType::MMap)
			{
				using namespace UE::IoStore::OnDemand;

				if (const FCasError* Payload = Result.GetError().GetErrorContext<CasError>();
					Payload && Payload->CasErrorCode == ECasErrorCode::DeleteBlockFailed && Payload->IoErrorCode == EIoErrorCode::FileHandleOpen)
				{
					continue;
				}
			}

			return Result;
		}

		constexpr bool bFromDefragFalse = false;
		FOnDemandInstallCacheStats::OnBlockDeleted(
			CacheState.Cas.GetType(), Info.CreationTime, RemovedChunkCreationTicks, Info.UsedSize, bFromDefragFalse);

		// This should be the only thread writing to CurrentBlock
		FCasBlockId MaybeCurrentBlock = BlockId;
		CacheState.CurrentBlock.compare_exchange_strong(MaybeCurrentBlock, FCasBlockId::Invalid);

		OutTotalPurgedBytes += Info.FileSize;

		It.RemoveCurrent();
		Transaction.BlockDeleted(BlockId, FDateTime::UtcNow().GetTicks());

		if (FResult Result = FCasJournal::Commit(MoveTemp(Transaction)); Result.HasError())
		{
			return Result;
		}
		
		if (OutTotalPurgedBytes >= TotalBytesToPurge)
		{
			break;
		}
	}

	return MakeValue();
}

/**
 * Move the chunks listed in DefragBlock to DefragPendingChunks' output block, which is created with
 * DefragPendingChunks.NewBlockUtcTicks if needed, and then delete the block. bFromDefrag is for stats.
 */
FResult FOnDemandInstallCache::RewriteDefragBlock(
	FCacheState& CacheState,
	FDefragBlock& DefragBlock,
	FPendingChunks& DefragPendingChunks,
	const uint64 TotalCachedBytes,
	const uint64 RequestedBytes,
	const bool bFromDefrag)
{
	using namespace UE::IoStore::OnDemand;

	if (DefragBlock.ReferencedChunks.IsEmpty() == false)
	{
		constexpr bool bAllowReadFromMMapCas = true;
		TResult<FSharedFileHandle> FileOpenResult = CacheState.Cas.OpenRead(DefragBlock.BlockId, bAllowReadFromMMapCas);
		if (FileOpenResult.HasError())
		{
			UE_LOGFMT(LogIoStoreOnDemand, Error, "Defrag failed to open CAS block for reading {Error}", FileOpenResult.GetError());

			FInstallCacheErrorState State = MakeInstallCacheErrorState(CacheState, TotalCachedBytes, RequestedBytes);
			FileOpenResult.GetError().PushErrorContext(FInstallCacheErrorContext{.State = MoveTemp(State)});
			return MakeError(FileOpenResult.StealError());
		}

		FSharedFileHandle FileHandle = FileOpenResult.StealValue();

		if (DefragBlock.ReferencedChunkMetadata.Num())
		{
			Algo::SortBy(
				UE::Zip(DefragBlock.ReferencedChunks, DefragBlock.ReferencedChunkMetadata),
				[](const auto&& Pair) { return GetElementByIndex<0>(Pair).BlockOffset; });
		}
		else
		{
			Algo::SortBy(DefragBlock.ReferencedChunks, &FDefragBlockReferencedChunk::BlockOffset);
		}

		for (int32 ChunkIdx = 0; ChunkIdx < DefragBlock.ReferencedChunks.Num(); ++ChunkIdx)
		{
			const FDefragBlockReferencedChunk& ReffedChunk = DefragBlock.ReferencedChunks[ChunkIdx];

			FIoBuffer	Buffer(ReffedChunk.DiskSize);
			FResult		ReadResult = MakeValue();

			for (int32 Attempt = 0, MaxAttempts = 3; Attempt < MaxAttempts; ++Attempt)
			{
				if (FileHandle->Seek(ReffedChunk.BlockOffset) == false)
				{
					ReadResult = MakeCasError<void>(
						CacheState.Cas.GetType(),
						ECasErrorCode::ReadBlockFailed, EIoErrorCode::FileSeekFailed, FString::Printf(TEXT("Failed to seek to offset %u in cache block %u"),
							ReffedChunk.BlockOffset, DefragBlock.BlockId.Id));
					continue;
				}
				if (FileHandle->Read(Buffer.GetData(), Buffer.GetSize()) == false)
				{
					ReadResult = MakeCasError<void>(
						CacheState.Cas.GetType(),
						ECasErrorCode::ReadBlockFailed, EIoErrorCode::ReadError, FString::Printf(TEXT("Failed to read %" UINT64_FMT " bytes at offset %u in cache block %u"),
							Buffer.GetSize(), ReffedChunk.BlockOffset, DefragBlock.BlockId.Id));
					continue;
				}

				ReadResult = MakeValue();
				break;
			}

			if (ReadResult.HasError())
			{
				FInstallCacheErrorState State = MakeInstallCacheErrorState(CacheState, TotalCachedBytes, RequestedBytes);
				ReadResult.GetError().PushErrorContext(FInstallCacheErrorContext{.State = MoveTemp(State)});
				return MakeError(ReadResult.StealError());
			}

			const FOnDemandChunkHash ChunkHash = FOnDemandChunkHash::HashBuffer(Buffer.GetView());
			if (ChunkHash != ReffedChunk.Hash)
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Found chunk with invalid hash while defragging block, ChunkId='%ls', BlockId=%u, BlockOffset=%u",
					*LexToString(ReffedChunk.ChunkId), DefragBlock.BlockId.Id, ReffedChunk.BlockOffset);

				// Append a critical error entry to clear the cache at next startup
				FCasJournal::FTransaction Transaction = FCasJournal::Begin(CacheState.Cas.GetType(), GetJournalFilename());
				Transaction.CriticalError(FCasJournal::EErrorCode::DefragHashMismatch);
				if (FResult CommitResult = FCasJournal::Commit(MoveTemp(Transaction)); CommitResult.HasError())
				{
					UE_LOGFMT(LogIoStoreOnDemand, Error, "Failed to commit critical errors to CAS journal ({Error})", CommitResult.GetError());
				}

				if (FResult Result = ForceFlushPendingChunks(CacheState, DefragPendingChunks); Result.HasError())
				{
					return Result;
				}
				check(DefragPendingChunks.IsEmpty());

				return MakeError(InstallCacheDefragHashMismatchError(
					FInstallCacheDefragHashMismatchError
					{
						.ChunkId = ReffedChunk.ChunkId, // May not be unique, just return the first found for debugging purposes
						.ExpectedHash = LexToString(ReffedChunk.Hash),
						.ActualHash = LexToString(ChunkHash),
						.CasType = CacheState.Cas.GetType()
					}));
			}

			if (DefragPendingChunks.IsMaxSizeExceeded())
			{
				if (FResult Result = ForceFlushPendingChunks(CacheState, DefragPendingChunks); Result.HasError())
				{
					return Result;
				}
				check(DefragPendingChunks.IsEmpty());
			}

			int64 ChunkCreationTime = 0; // Default to invalid
			if (DefragBlock.ReferencedChunkMetadata.Num())
			{
			 	const FCasMetadata ChunkMetadata = DefragBlock.ReferencedChunkMetadata[ChunkIdx];
				if (ChunkMetadata.IsValid())
				{
					ChunkCreationTime = DecodeChunkCreationDelta(
						ChunkMetadata.RelativeCreationTime, 
						DefragBlock.CreationTime, 
						CacheState.Cas.GetChunkCreationTimeTicksPerUnit());
				}
			}

			DefragPendingChunks.Append(MoveTemp(Buffer), ReffedChunk.Hash, ChunkCreationTime);

#if UE_IAD_CACHE_LAYOUT_DEBUG
			// Compaction also rewrites blocks but never sets the defrag source block
			if (CacheState.DefragSourceBlock.load(std::memory_order_relaxed) == DefragBlock.BlockId)
			{
				CacheState.DefragMovedSize.fetch_add(ReffedChunk.DiskSize, std::memory_order_relaxed);
			}
#endif
		}

		FileHandle.Reset();

		if (FResult Result = ForceFlushPendingChunks(CacheState, DefragPendingChunks); Result.HasError())
		{
			return Result;
		}
		check(DefragPendingChunks.IsEmpty());
	}

	FCasJournal::FTransaction Transaction = FCasJournal::Begin(CacheState.Cas.GetType(), GetJournalFilename());
	FOnDemandInstallCacheStats::FChunkAgeBucketTracker RemovedChunkCreationTicks;

	auto HandleChunkRemoved = [
		&Transaction,
		&RemovedChunkCreationTicks,
		BlockCreationTime = DefragBlock.CreationTime,
		TicksPerUnit = CacheState.Cas.GetChunkCreationTimeTicksPerUnit()]
		(const FCasAddr& Addr, FCasMetadata ChunkMetadata)
		{
			if (ChunkMetadata.IsValid())
			{
				RemovedChunkCreationTicks.OnChunkRemoved(
					DecodeChunkCreationDelta(ChunkMetadata.RelativeCreationTime, BlockCreationTime, TicksPerUnit));
			}

			Transaction.ChunkLocation(FCasLocation::Invalid, Addr, ChunkMetadata);
		};

	// Flushing should overwrite the lookup info for the cas addr to point at the new block.
	// Can now remove the old block
	if (FResult Result = CacheState.Cas.DeleteBlock(DefragBlock.BlockId, HandleChunkRemoved); Result.HasError())
	{
		return Result;
	}

	FOnDemandInstallCacheStats::OnBlockDeleted(
		CacheState.Cas.GetType(), DefragBlock.CreationTime, RemovedChunkCreationTicks, DefragBlock.EvictionSize, bFromDefrag);

	Transaction.BlockDeleted(DefragBlock.BlockId, FDateTime::UtcNow().GetTicks());

	FResult Result = FCasJournal::Commit(MoveTemp(Transaction));
	ReportCacheSize(CacheState);
	return Result;
}

FResult FOnDemandInstallCache::Defrag(
	FCacheState& CacheState,
	const TArray<FSharedOnDemandContainer>& Containers,
	const TArray<TBitArray<>>& ChunkEntryIndices,
	FCasBlockInfoMap& BlockInfo, 
	const uint64* TotalBytesToFree /*= nullptr*/,
	uint64* OutTotalFreedBytes /*= nullptr*/)
{
	using namespace UE::IoStore::OnDemand;

	if (OutTotalFreedBytes)
	{
		*OutTotalFreedBytes = 0;
	}

	if (TotalBytesToFree && *TotalBytesToFree == 0)
	{
		return MakeValue();
	}

	uint64 TotalCachedBytes				= 0;
	uint64 TotalFragmentedBytes			= 0;
	uint64 BlocksToDefragFragmentedSize	= 0;
	uint64 BlocksToDefragTotalSize		= 0;

	// Build the list of blocks to defrag and determine if its possible to free enough data through defragging
	TArray<FDefragBlock> BlocksToDefrag;
	
	if (CVars::CVar_UseCreationTimeForDefrag.GetValueOnAnyThread())
	{
		// Start with oldest blocks
		BlockInfo.ValueSort([](const FCasBlockInfo& LHS, const FCasBlockInfo& RHS)
		{
			return LHS.CreationTime < RHS.CreationTime;
		});
	}
	else
	{
		// Start with the least referenced blocks
		BlockInfo.ValueSort([](const FCasBlockInfo& LHS, const FCasBlockInfo& RHS)
		{
			return LHS.RefSize < RHS.RefSize;
		});
	}

	// If an error occurs, cleanup any blocks marked as pending defrag
	ON_SCOPE_EXIT
	{
		CacheState.Cas.ResetAllPendingDefrag();

#if UE_IAD_CACHE_LAYOUT_DEBUG
		CacheState.DefragSourceBlock.store(FCasBlockId::Invalid, std::memory_order_relaxed);
		CacheState.DefragBlockCount.store(0, std::memory_order_relaxed);
		CacheState.DefraggedBlockCount.store(0, std::memory_order_relaxed);
		CacheState.DefragMoveSize.store(0, std::memory_order_relaxed);
		CacheState.DefragMovedSize.store(0, std::memory_order_relaxed);
#endif
	};

	TDynamicUniqueLock<FCas> CasUniqueLock;
	const UE::FDeferLock* SkipLock = nullptr;
	if (CacheState.Cas.GetType() == EOnDemandInstallCasType::MMap)
	{
		// Any blocks added to BlocksToDefrag must be marked in the CAS as pending defrag,
		// OpenMapped will wait until they have been defragged.
		CasUniqueLock = TDynamicUniqueLock(CacheState.Cas);
		SkipLock = &UE::DeferLock;
	}

	if (TotalBytesToFree)
	{
		// Partial defrag
		bool bPossibleToFreeBytes = false;

		uint64 FreedBlockBytes = 0;
		uint64 NewBlockBytes = 0;

		for (const TPair<FCasBlockId, FCasBlockInfo>& Kv : BlockInfo)
		{
			const FCasBlockId BlockId = Kv.Key;
			const FCasBlockInfo& Info = Kv.Value;

			TotalCachedBytes += Info.FileSize;
			TotalFragmentedBytes += ensure(Info.RefSize <= Info.FileSize) ?
				(Info.FileSize - Info.RefSize) : 0;

			// Excluded as a defrag source but still counted above, so the totals keep describing the whole cache
			if (BlockId == CacheState.CurrentBlock)
			{
				continue;
			}

			if (!bPossibleToFreeBytes && Info.RefSize < Info.FileSize)
			{
				// Block is fragmented
				if (CacheState.Cas.SetPendingDefrag(BlockId, SkipLock))
				{
					BlocksToDefragFragmentedSize += (Info.FileSize - Info.RefSize);
					BlocksToDefragTotalSize += Info.FileSize;

					FreedBlockBytes += Info.FileSize;
					// Blocks grow only as they are written, so survivors cost their own size whether they fill the
					// current block or start a new one. The net below is just the unreferenced bytes being dropped.
					NewBlockBytes += Info.RefSize;

					BlocksToDefrag.Emplace(BlockId, Info);

					if (FreedBlockBytes >= NewBlockBytes && FreedBlockBytes - NewBlockBytes >= *TotalBytesToFree)
					{
						bPossibleToFreeBytes = true;
					}
				}
			}
			else if (Info.FileSize < CacheState.Cas.GetMinBlockSize())
			{
				// Block is too small whether or not its fragmented
				if (CacheState.Cas.SetPendingDefrag(BlockId, SkipLock))
				{
					if (ensure(Info.RefSize <= Info.FileSize))
					{
						BlocksToDefragFragmentedSize += (Info.FileSize - Info.RefSize);
					}

					BlocksToDefragTotalSize += Info.FileSize;

					BlocksToDefrag.Emplace(BlockId, Info);
				}
			}
		}

		if (!bPossibleToFreeBytes)
		{
			FInstallCacheErrorState State = MakeInstallCacheErrorState(CacheState, TotalCachedBytes, *TotalBytesToFree);
			FResult Result = MakeError(InstallCacheDefragError_TooMuchInUse(CacheState.Cas.GetType(), MoveTemp(State)));
			UE_LOGFMT(LogIoStoreOnDemand, Error, "{Result}", Result.GetError());
			FOnDemandInstallCacheStats::OnDefrag(CacheState.Cas.GetType(), Result, TotalFragmentedBytes, TotalCachedBytes, BlocksToDefragFragmentedSize, BlocksToDefragTotalSize);
			return Result;
		}
	}
	else
	{
		bool bSkippedFragmentedBlock = false;

		// Full defrag
		for (const TPair<FCasBlockId, FCasBlockInfo>& Kv : BlockInfo)
		{
			const FCasBlockId BlockId = Kv.Key;
			const FCasBlockInfo& Info = Kv.Value;

			TotalCachedBytes += Info.FileSize;
			TotalFragmentedBytes += ensure(Info.RefSize <= Info.FileSize) ?
				(Info.FileSize - Info.RefSize) : 0;

			// Excluded as a defrag source but still counted above, so the totals keep describing the whole cache
			if (BlockId == CacheState.CurrentBlock)
			{
				continue;
			}

			if (Info.RefSize < Info.FileSize)
			{
				// Block is fragmented
				if (CacheState.Cas.SetPendingDefrag(BlockId, SkipLock))
				{
					BlocksToDefragFragmentedSize += (Info.FileSize - Info.RefSize);
					BlocksToDefragTotalSize += Info.FileSize;

					BlocksToDefrag.Emplace(BlockId, Info);
				}
				else
				{
					bSkippedFragmentedBlock = true;
				}
			}
			else if (Info.FileSize < CacheState.Cas.GetMinBlockSize())
			{
				// Block is too small whether or not its fragmented
				if (CacheState.Cas.SetPendingDefrag(BlockId, SkipLock))
				{
					if (ensure(Info.RefSize <= Info.FileSize))
					{
						BlocksToDefragFragmentedSize += (Info.FileSize - Info.RefSize);
					}

					BlocksToDefragTotalSize += Info.FileSize;

					BlocksToDefrag.Emplace(BlockId, Info);
				}
				else
				{
					bSkippedFragmentedBlock = true;
				}
			}
		}

		if (BlocksToDefrag.IsEmpty())
		{
			if (bSkippedFragmentedBlock)
			{
				UE_LOGF(LogIoStoreOnDemand, Display, "No %ls cache blocks are eligable for defrag.", LexToString(CacheState.Cas.GetType()));
			}
			else
			{
				// Already defragged
				UE_LOGF(LogIoStoreOnDemand, Display, "%ls cache not fragmented.", LexToString(CacheState.Cas.GetType()));
			}
			
			FResult Result = MakeValue();
			FOnDemandInstallCacheStats::OnDefrag(CacheState.Cas.GetType(), Result, TotalFragmentedBytes, TotalCachedBytes, BlocksToDefragFragmentedSize, BlocksToDefragTotalSize);
			return Result;
		}
	}
	
	if (CasUniqueLock)
	{
		CasUniqueLock.Unlock();
		SkipLock = nullptr;
	}	

	UE_LOGF(LogIoStoreOnDemand, Display, "Defrag found %" UINT64_FMT " fragmented bytes of %" UINT64_FMT " total bytes in %i blocks.", 
		BlocksToDefragFragmentedSize, BlocksToDefragTotalSize, BlocksToDefrag.Num()); 

	if (TotalCachedBytes > CacheState.GetMaxCacheSize())
	{
		// Ruh-Roh! There's not enough of the disk quota left to run a defrag!
		FInstallCacheErrorState State = MakeInstallCacheErrorState(CacheState, TotalCachedBytes, TotalBytesToFree ? *TotalBytesToFree : TotalFragmentedBytes);
		FResult Result = MakeError(InstallCacheDefragError_OverQuota(CacheState.Cas.GetType(), CacheState.GetMaxCacheSize(), MoveTemp(State)));
		UE_LOGFMT(LogIoStoreOnDemand, Error, "{Result}", Result.GetError());

		// Append a critical error entry to clear the cache at next startup
		FCasJournal::FTransaction Transaction = FCasJournal::Begin(CacheState.Cas.GetType(), GetJournalFilename());
		Transaction.CriticalError(FCasJournal::EErrorCode::DefragOutOfDiskSpace);
		if (FResult CommitResult = FCasJournal::Commit(MoveTemp(Transaction)); CommitResult.HasError())
		{
			UE_LOGFMT(LogIoStoreOnDemand, Error, "Failed to commit critical errors to CAS journal ({Error})", CommitResult.GetError());
		}

		FOnDemandInstallCacheStats::OnDefrag(CacheState.Cas.GetType(), Result, TotalFragmentedBytes, TotalCachedBytes, BlocksToDefragFragmentedSize, BlocksToDefragTotalSize);
		return Result;
	}

	// The current block is excluded as a defrag source above, so chunks can only move into it, never out of it.
	// FlushPendingChunksImpl determines the slack by opening a write handle and reading the offset, so it does not have to be known here.

	uint64 TotalRefBytes = 0;

	// Determine chunks that need to be moved for each defrag block
	for (int32 Index = 0; FSharedOnDemandContainer Container : Containers)
	{
		const TBitArray<>& IsReferenced = ChunkEntryIndices[Index++];
		for (int32 EntryIndex = 0; const FOnDemandChunkEntry& Entry : Container->ChunkEntries)
		{
			const FIoChunkId& ChunkId = Container->ChunkIds[EntryIndex];
			if (bool bIsReferenced = IsReferenced[EntryIndex++]; bIsReferenced == false)
			{
				continue;
			}

			// If chunk creation time tracking is disabled, we will lose track of existing metadata on defrag.
			FCasMetadata ChunkMetadata;
			if (FCasLocation Loc = CacheState.Cas.FindChunk(Entry.Hash, ChunkMetadata); Loc.IsValid())
			{
				if (FDefragBlock* DefragBlock = Algo::FindBy(BlocksToDefrag, Loc.BlockId, &FDefragBlock::BlockId))
				{
					// TODO: Should this be a map?
					if (nullptr == Algo::FindBy(DefragBlock->ReferencedChunks, Entry.Hash, &FDefragBlockReferencedChunk::Hash))
					{
						DefragBlock->ReferencedChunks.Add(FDefragBlockReferencedChunk
						{
							.Hash = Entry.Hash,
							.ChunkId = ChunkId,  // May not be unique, just return the first found for debugging purposes
							.BlockOffset = Loc.BlockOffset,
							.DiskSize = Entry.GetDiskSize(),
						});

						if (CacheState.Cas.IsChunkCreationTimeEnabled())
						{
							DefragBlock->ReferencedChunkMetadata.Add(ChunkMetadata);
						}

						TotalRefBytes += Entry.GetDiskSize();
					}
				}
			}
		}
	}

	if (BlocksToDefragTotalSize - BlocksToDefragFragmentedSize != TotalRefBytes)
	{
		UE_LOGFMT(LogIoStoreOnDemand, Error, "Possibly corrupt CAS blocks - TotalBlockSize {TotalBlockSize}, FragmentedBytes {FragmentedBytes}, TotalRefBytes {TotalRefBytes}", 
			BlocksToDefragTotalSize, BlocksToDefragFragmentedSize, TotalRefBytes);
		ensure(false);
	}

	// Move chunks to new blocks and delete old blocks
	FPendingChunks DefragPendingChunks;
	DefragPendingChunks.Configure(CacheState.PendingChunks.MaxSize, CacheState.Cas.IsChunkCreationTimeEnabled());
#if UE_IAD_CACHE_LAYOUT_DEBUG
	CacheState.DefragBlockCount.store(BlocksToDefrag.Num(), std::memory_order_relaxed);
	CacheState.DefragMoveSize.store(TotalRefBytes, std::memory_order_relaxed);
#endif
	for (FDefragBlock& DefragBlock : BlocksToDefrag)
	{
#if UE_IAD_CACHE_LAYOUT_DEBUG
		CacheState.DefragSourceBlock.store(DefragBlock.BlockId, std::memory_order_relaxed);
#endif

		const uint64 RequestedBytes = TotalBytesToFree ? *TotalBytesToFree : TotalFragmentedBytes;
		if (FResult Result = RewriteDefragBlock(CacheState, DefragBlock, DefragPendingChunks, TotalCachedBytes, RequestedBytes); Result.HasError())
		{
			FOnDemandInstallCacheStats::OnDefrag(CacheState.Cas.GetType(), Result, TotalFragmentedBytes, TotalCachedBytes, BlocksToDefragFragmentedSize, BlocksToDefragTotalSize);
			return Result;
		}

#if UE_IAD_CACHE_LAYOUT_DEBUG
		CacheState.DefraggedBlockCount.fetch_add(1, std::memory_order_relaxed);
#endif
	}

	UE_LOGF(LogIoStoreOnDemand, Display, "Defrag removed %" UINT64_FMT " fragmented bytes of %" UINT64_FMT " total bytes in %i blocks from CAS %ls.",
		BlocksToDefragFragmentedSize, BlocksToDefragTotalSize, BlocksToDefrag.Num(), LexToString(CacheState.Cas.GetType()));

	if (OutTotalFreedBytes)
	{
		*OutTotalFreedBytes = BlocksToDefragFragmentedSize;
	}

	FResult Result = MakeValue();
	FOnDemandInstallCacheStats::OnDefrag(CacheState.Cas.GetType(), Result, TotalFragmentedBytes, TotalCachedBytes, BlocksToDefragFragmentedSize, BlocksToDefragTotalSize);
	return Result;
}

void FOnDemandInstallCache::CollectLiveChunks(
	const FCacheState& CacheState,
	const TArray<FSharedOnDemandContainer>& Containers,
	const TArray<TBitArray<>>& IsChunkEntryKept,
	FLiveBlockMap& OutLiveBlocks) const
{
	check(Containers.Num() == IsChunkEntryKept.Num());

	// The same chunk can be in several containers but is only stored once
	TSet<FCasAddr> VisitedChunks;
	for (int32 Index = 0; const FSharedOnDemandContainer& Container : Containers)
	{
		const TBitArray<>& IsKept = IsChunkEntryKept[Index++];
		for (int32 EntryIndex = 0; const FOnDemandChunkEntry& Entry : Container->ChunkEntries)
		{
			const FIoChunkId& ChunkId = Container->ChunkIds[EntryIndex];
			if (IsKept[EntryIndex++] == false)
			{
				continue;
			}

			FCasMetadata ChunkMetadata;
			const FCasLocation Loc = CacheState.Cas.FindChunk(Entry.Hash, ChunkMetadata);
			if (Loc.IsValid() == false)
			{
				continue;
			}

			bool bAlreadyVisited = false;
			VisitedChunks.Add(Entry.Hash, &bAlreadyVisited);
			if (bAlreadyVisited)
			{
				continue;
			}

			FLiveBlock& LiveBlock = OutLiveBlocks.FindOrAdd(Loc.BlockId);
			LiveBlock.Chunks.Add(FDefragBlockReferencedChunk
			{
				.Hash = Entry.Hash,
				.ChunkId = ChunkId, // May not be unique, just keep the first found for debugging purposes
				.BlockOffset = Loc.BlockOffset,
				.DiskSize = Entry.GetDiskSize(),
			});
			if (CacheState.Cas.IsChunkCreationTimeEnabled())
			{
				LiveBlock.ChunkMetadata.Add(ChunkMetadata);
			}
			LiveBlock.LiveSize += Entry.GetDiskSize();
		}
	}
}

/** What order-preserving compaction does with a block */
enum class ECompactStep : uint8
{
	// Nothing in the block is kept
	Delete,
	// The kept chunks are appended to the open output block and the block is deleted
	Rewrite,
	// The block is left as it is, which seals the open output block
	Keep,
};

struct FCompactBlock
{
	FCasBlockId	BlockId;
	uint64		FileSize = 0;
	// Bytes of chunks that are kept
	uint64		LiveSize = 0;
	// Whether a fully kept block may be merged into a small output block. Not the current block, which later installs append to.
	bool		bCanMerge = true;
};

/**
 * Decide what compaction does with each block, walking Blocks from oldest to newest. Data only ever moves into a block
 * that is no older than the blocks it came from, and never past a block that is kept, so blocks keep their order of
 * eviction.
 *
 * A block with nothing kept is deleted. A block with at least MinStaleRatio of its bytes not kept is rewritten into the
 * open output block. Any other block is kept, which seals the output block, unless the output block is below
 * MinBlockSize and the block fits in it whole. Rewriting it then saves leaving a small block behind.
 *
 * Step does the work and sets OutOutputSize to the bytes in the open output block afterwards, 0 if none is open. A block
 * rollover can leave it below the bytes rewritten so far, and Keep seals the output block.
 *
 * @param MinStaleRatio	Fraction of a block that must not be kept for it to be rewritten. 0 rewrites any block with bytes not kept.
 * @param OutFreedBytes	Bytes freed, the size of deleted blocks less the bytes rewritten from them.
 */
static FResult CompactBlocksInOrder(
	TConstArrayView<FCompactBlock> Blocks,
	uint64 MinBlockSize,
	uint64 MaxBlockSize,
	double MinStaleRatio,
	TFunctionRef<FResult(const FCompactBlock& Block, ECompactStep Step, uint64& OutOutputSize)> Step,
	uint64& OutFreedBytes)
{
	OutFreedBytes = 0;

	uint64 OutputSize = 0;
	for (const FCompactBlock& Block : Blocks)
	{
		const uint64 LiveSize	= FMath::Min(Block.LiveSize, Block.FileSize);
		const uint64 StaleSize	= Block.FileSize - LiveSize;
		ECompactStep BlockStep	= ECompactStep::Keep;
		if (LiveSize == 0)
		{
			BlockStep = ECompactStep::Delete;
		}
		else if (StaleSize > 0 && double(StaleSize) >= MinStaleRatio * double(Block.FileSize))
		{
			BlockStep = ECompactStep::Rewrite;
		}
		else if (Block.bCanMerge && OutputSize > 0 && OutputSize < MinBlockSize && OutputSize + Block.FileSize <= MaxBlockSize)
		{
			BlockStep = ECompactStep::Rewrite;
		}

		if (FResult Result = Step(Block, BlockStep, OutputSize); Result.HasError())
		{
			return Result;
		}

		if (BlockStep != ECompactStep::Keep)
		{
			OutFreedBytes += Block.FileSize - LiveSize;
		}
	}

	return MakeValue();
}

/**
 * Compact a non-MMap CAS, keeping the chunks in LiveBlocks and dropping everything else. Rewritten chunks go to blocks
 * of their own, dated no earlier than the blocks they came from and later than every block walked before them, so every
 * block keeps its place in the eviction order. Those blocks are never made current, so the journal's current block only
 * changes if compaction deletes it, and a later flush then starts a new one.
 */
FResult FOnDemandInstallCache::Compact(
	FCacheState& CacheState,
	FLiveBlockMap& LiveBlocks,
	double MinStaleRatio,
	uint64& OutFreedBytes,
	uint64& OutRewrittenBytes)
{
	using namespace UE::IoStore::OnDemand;

	// MMap CAS blocks can't be rewritten while mapped. Defrag waits for them with SetPendingDefrag, compaction does not.
	check(CacheState.Cas.GetType() != EOnDemandInstallCasType::MMap);

	OutFreedBytes		= 0;
	OutRewrittenBytes	= 0;

	FCasBlockInfoMap	BlockInfo;
	const uint64		TotalCachedBytes = CacheState.Cas.GetBlockInfo(BlockInfo);

	TArray<FCompactBlock> Blocks;
	Blocks.Reserve(BlockInfo.Num());
	for (const TPair<FCasBlockId, FCasBlockInfo>& Kv : BlockInfo)
	{
		const FLiveBlock* LiveBlock = LiveBlocks.Find(Kv.Key);
		const uint64 LiveSize = LiveBlock ? LiveBlock->LiveSize : 0;
		ensureMsgf(LiveSize <= Kv.Value.FileSize, TEXT("CAS %s block %u holds %" UINT64_FMT " kept bytes but is %" UINT64_FMT " bytes"),
			LexToString(CacheState.Cas.GetType()), Kv.Key.Id, LiveSize, Kv.Value.FileSize);
		Blocks.Add(FCompactBlock
		{ 
			.BlockId = Kv.Key,
			.FileSize = Kv.Value.FileSize,
			.LiveSize = LiveSize,
			.bCanMerge = Kv.Key != CacheState.CurrentBlock.load()
		});
	}

	// Oldest first. The current block holds the newest chunks, so it is walked last whatever its creation time.
	const FCasBlockId CurrentBlock = CacheState.CurrentBlock;
	Algo::Sort(Blocks, [&BlockInfo, CurrentBlock](const FCompactBlock& LHS, const FCompactBlock& RHS)
	{
		if ((LHS.BlockId == CurrentBlock) != (RHS.BlockId == CurrentBlock))
		{
			return RHS.BlockId == CurrentBlock;
		}
		const int64 LHSTime = BlockInfo.FindChecked(LHS.BlockId).CreationTime;
		const int64 RHSTime = BlockInfo.FindChecked(RHS.BlockId).CreationTime;
		return LHSTime != RHSTime ? LHSTime < RHSTime : LHS.BlockId.Id < RHS.BlockId.Id;
	});

	FPendingChunks DefragPendingChunks;
	DefragPendingChunks.Configure(CacheState.PendingChunks.MaxSize, CacheState.Cas.IsChunkCreationTimeEnabled());
	DefragPendingChunks.bCompactionOutput = true;
	check(CacheState.CompactionBlock.load().IsValid() == false);

	auto SealOutputBlock = [&CacheState]()
	{
		if (const FCasBlockId OutputBlock = CacheState.CompactionBlock; OutputBlock.IsValid())
		{
			CacheState.Cas.EndWrite(OutputBlock);
			CacheState.CompactionBlock = FCasBlockId::Invalid;
		}
	};

	// The newest creation time walked or given to a block so far
	int64 NewestCreationTime = 0;
	bool bChanged = false;

	auto Step = [this, &CacheState, &BlockInfo, &LiveBlocks, &DefragPendingChunks, &SealOutputBlock, &NewestCreationTime, &bChanged,
		&OutRewrittenBytes, TotalCachedBytes](const FCompactBlock& Block, ECompactStep BlockStep, uint64& OutOutputSize) -> FResult
	{
		const FCasBlockInfo& Info = BlockInfo.FindChecked(Block.BlockId);

		if (BlockStep == ECompactStep::Keep)
		{
			SealOutputBlock();
			NewestCreationTime = FMath::Max(NewestCreationTime, Info.CreationTime);
			OutOutputSize = 0;
			return MakeValue();
		}

		FDefragBlock DefragBlock(Block.BlockId, Info);
		DefragBlock.EvictionSize = Block.FileSize - FMath::Min(Block.LiveSize, Block.FileSize);

		if (BlockStep == ECompactStep::Rewrite)
		{
			// The kept chunks are written before the block is deleted, which the block kept free for defrag covers
			if (const uint64 TotalBlockSize = CacheState.Cas.GetTotalBlockSize(); TotalBlockSize > CacheState.GetMaxCacheSize())
			{
				FInstallCacheErrorState State = MakeInstallCacheErrorState(CacheState, TotalBlockSize, TotalCachedBytes);
				return MakeError(InstallCachePruneError_OverQuota(CacheState.Cas.GetType(), CacheState.GetMaxCacheSize(), MoveTemp(State)));
			}

			FLiveBlock& LiveBlock = LiveBlocks.FindChecked(Block.BlockId);
			DefragBlock.ReferencedChunks = MoveTemp(LiveBlock.Chunks);
			DefragBlock.ReferencedChunkMetadata = MoveTemp(LiveBlock.ChunkMetadata);

			// A block created for these chunks is no older than the block they come from, and newer than every block
			// walked before it, even one created in the same tick. It can tie with, or be dated one tick after, a later
			// block from that tick.
			DefragPendingChunks.NewBlockUtcTicks = FMath::Max(Info.CreationTime, NewestCreationTime + 1);
		}

		bChanged = true;
		// A block deleted whole is evicted, one whose chunks are moved is defragmented
		const bool bFromDefrag = BlockStep == ECompactStep::Rewrite;
		FResult Result = RewriteDefragBlock(CacheState, DefragBlock, DefragPendingChunks, TotalCachedBytes, TotalCachedBytes, bFromDefrag);

		if (CacheState.Cas.ContainsBlock(Block.BlockId) == false)
		{
			// The journal clears its current block with the BlockDeleted entry, so a later flush starts a new block
			FCasBlockId MaybeCurrentBlock = Block.BlockId;
			CacheState.CurrentBlock.compare_exchange_strong(MaybeCurrentBlock, FCasBlockId::Invalid);
		}

		if (BlockStep == ECompactStep::Rewrite)
		{
			// Newest of the blocks walked so far and the last block created for their chunks
			NewestCreationTime	= FMath::Max3(NewestCreationTime, Info.CreationTime, DefragPendingChunks.LastNewBlockUtcTicks);
			OutRewrittenBytes	+= Result.HasValue() ? Block.LiveSize : 0;
		}

		// 0 if no output block is open
		OutOutputSize = CacheState.Cas.GetBlockSize(CacheState.CompactionBlock);
		return Result;
	};

	FResult Result = CompactBlocksInOrder(
		Blocks, CacheState.Cas.GetMinBlockSize(), CacheState.Cas.GetMaxBlockSize(), MinStaleRatio, Step, OutFreedBytes);
	SealOutputBlock();

	if (Result.HasError())
	{
		// The block that failed may or may not have been deleted, so go by what is left
		const uint64 TotalBlockSize = CacheState.Cas.GetTotalBlockSize();
		OutFreedBytes = TotalCachedBytes > TotalBlockSize ? TotalCachedBytes - TotalBlockSize : 0;
	}

	UE_CLOGF(bChanged, LogIoStoreOnDemand, Display, "Compacted CAS %ls, freed %.2lf MiB of %.2lf MiB, rewrote %.2lf MiB",
		LexToString(CacheState.Cas.GetType()), ToMiB(OutFreedBytes), ToMiB(TotalCachedBytes), ToMiB(OutRewrittenBytes));

	return Result;
}

FResult FOnDemandInstallCache::CommitBuildVersion(FCacheState& CacheState)
{
	const uint64 BuildVersion = GetInstallCacheBuildVersion();

	FCasJournal::FTransaction Transaction = FCasJournal::Begin(CacheState.Cas.GetType(), GetJournalFilename());
	Transaction.BuildVersion(BuildVersion);
	if (FResult Result = FCasJournal::Commit(MoveTemp(Transaction)); Result.HasError())
	{
		return Result;
	}

	CacheState.BuildVersion.store(BuildVersion, std::memory_order_relaxed);
	return MakeValue();
}

FResult FOnDemandInstallCache::Prune(EOnDemandInstallCasType CasType, TConstArrayView<FString> MountIds, uint64& OutPrunedSize, uint64& OutRewrittenSize)
{
	using namespace UE::IoStore::OnDemand;

	OutPrunedSize		= 0;
	OutRewrittenSize	= 0;

	FCacheState* CacheState = GetCacheState(CasType);
	if (CacheState == nullptr)
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::None, EIoErrorCode::InvalidParameter, FString::Printf(TEXT("CAS %s is not configured"), LexToString(CasType)));
	}

	if (CasType == EOnDemandInstallCasType::MMap)
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::None, EIoErrorCode::InvalidParameter, FString::Printf(TEXT("CAS %s can't be pruned"), LexToString(CasType)));
	}

	if (FResult Result = FlushPendingChunksForPrune(*CacheState); Result.HasError())
	{
		return Result;
	}

	TUniqueLock Lock(CacheState->PurgeDefragMutex);

	TArray<FSharedOnDemandContainer>	Containers;
	TArray<TBitArray<>>					ReferencedChunkEntries;
	IoStore.GetReferencedContent(Containers, ReferencedChunkEntries);

	// A container still being mounted with one of the MountIds would have its chunks dropped
	TArray<FSharedOnDemandContainer> ListedContainers;
	if (FIoStatus Status = IoStore.GetContainersWithMountIds(MountIds, ListedContainers); Status.IsOk() == false)
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::None, Status.GetErrorCode(), FString::Printf(TEXT("Not pruning CAS %s, %s"), LexToString(CasType), *Status.ToString()));
	}

	return PruneContainers(*CacheState, MoveTemp(Containers), MoveTemp(ReferencedChunkEntries), ListedContainers, MountIds, OutPrunedSize, OutRewrittenSize);
}

/**
 * Chunks still in the pending buffer have no CAS location, so compaction can't drop them. Flush them before pruning.
 * Call it before taking PurgeDefragMutex, as flushing to a full cache purges.
 */
FResult FOnDemandInstallCache::FlushPendingChunksForPrune(FCacheState& CacheState)
{
	bool bHasPendingChunks = false;
	{
		TSharedLock PendingLock(CacheState.PendingChunks.SharedMutex);
		bHasPendingChunks = CacheState.PendingChunks.IsEmpty() == false;
	}
	return bHasPendingChunks ? FlushCas(CacheState) : MakeValue();
}

/**
 * Prune, keeping the chunk entries set in IsChunkEntryKept and every chunk entry of ListedContainers.
 * @param Containers		The containers GetReferencedContent returned.
 * @param IsChunkEntryKept	For each of Containers, the referenced chunk entries GetReferencedContent returned.
 * @param ListedContainers	The containers GetContainersWithMountIds returned for MountIds.
 * Fails without changing anything if MountIds is empty or names a MountId without a container.
 */
FResult FOnDemandInstallCache::PruneContainers(
	FCacheState& CacheState,
	TArray<FSharedOnDemandContainer>&& Containers,
	TArray<TBitArray<>>&& IsChunkEntryKept,
	TConstArrayView<FSharedOnDemandContainer> ListedContainers,
	TConstArrayView<FString> MountIds,
	uint64& OutPrunedSize,
	uint64& OutRewrittenSize)
{
	using namespace UE::IoStore::OnDemand;

	check(Containers.Num() == IsChunkEntryKept.Num());

	OutPrunedSize		= 0;
	OutRewrittenSize	= 0;

	const EOnDemandInstallCasType CasType = CacheState.Cas.GetType();
	if (MountIds.IsEmpty())
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::None, EIoErrorCode::InvalidParameter,
			FString::Printf(TEXT("Pruning CAS %s needs the MountIds of the containers to keep"), LexToString(CasType)));
	}

	// Keep every chunk of the listed containers, including those still waiting on an encryption key or host group, whose
	// chunk entries are known already. Every other container keeps its referenced chunks.
	TBitArray<> IsMountIdMounted(false, MountIds.Num());
	for (const FSharedOnDemandContainer& Container : ListedContainers)
	{
		// Mark every MountId the container matches, as MountIds may repeat one in a different case
		bool bListed = false;
		for (int32 MountIdIndex = 0; MountIdIndex < MountIds.Num(); ++MountIdIndex)
		{
			if (MountIds[MountIdIndex] == Container->MountId)
			{
				IsMountIdMounted[MountIdIndex] = true;
				bListed = true;
			}
		}
		ensureMsgf(bListed, TEXT("Container '%s' has MountId '%s', which isn't one of the MountIds to keep"), *Container->Name(), *Container->MountId);

		int32 Index = Containers.Find(Container);
		if (Index == INDEX_NONE)
		{
			Index = Containers.Add(Container);
			IsChunkEntryKept.AddDefaulted();
		}
		IsChunkEntryKept[Index].Init(true, Container->ChunkEntries.Num());
	}

	// The chunks of a MountId that isn't mounted would be dropped, so refuse rather than guess
	int32 MissingMountIdCount = 0;
	TStringBuilder<512> MissingMountIds;
	for (int32 MountIdIndex = 0; MountIdIndex < MountIds.Num(); ++MountIdIndex)
	{
		if (IsMountIdMounted[MountIdIndex] == false)
		{
			MissingMountIds << (MissingMountIdCount++ > 0 ? TEXT(", ") : TEXT("")) << TEXT("'") << MountIds[MountIdIndex] << TEXT("'");
		}
	}
	if (MissingMountIdCount > 0)
	{
		return MakeCasError<void>(
			CasType, ECasErrorCode::None, EIoErrorCode::NotFound,
			FString::Printf(TEXT("Not pruning CAS %s, no container is mounted with MountId %s"), LexToString(CasType), MissingMountIds.ToString()));
	}

	FLiveBlockMap LiveBlocks;
	CollectLiveChunks(CacheState, Containers, IsChunkEntryKept, LiveBlocks);

	const uint64 TotalCachedBytes	= CacheState.Cas.GetTotalBlockSize();
	const uint64 LiveBytes			= Algo::TransformAccumulate(LiveBlocks, [](const TPair<FCasBlockId, FLiveBlock>& Kv) { return Kv.Value.LiveSize; }, uint64(0));
	UE_LOGF(LogIoStoreOnDemand, Display, "Pruning install cache %ls, CacheSize=%.2lf MiB, KeptSize=%.2lf MiB, MountIds=%d, ListedContainers=%d, MinStaleRatio=%.2f",
		LexToString(CasType), ToMiB(TotalCachedBytes), ToMiB(LiveBytes), MountIds.Num(), ListedContainers.Num(), CacheState.PruneMinStaleRatio);

	// InitialVerify purges the cache below its MaxCacheSize at startup and flushes never go over it, so the block kept
	// free for defrag is there for compaction
	FResult Result = Compact(CacheState, LiveBlocks, CacheState.PruneMinStaleRatio, OutPrunedSize, OutRewrittenSize);
	if (Result.HasValue())
	{
		Result = CommitBuildVersion(CacheState);
	}

	UE_LOGF(LogIoStoreOnDemand, Display, "Pruned %.2lf MiB from install cache %ls, rewrote %.2lf MiB, CacheSize=%.2lf MiB, Result='%ls'",
		ToMiB(OutPrunedSize), LexToString(CasType), ToMiB(OutRewrittenSize), ToMiB(CacheState.Cas.GetTotalBlockSize()),
		Result.HasError() ? *LexToString(Result.GetError()) : TEXT("Ok"));

	return Result;
}

bool FOnDemandInstallCache::IsPrunePending(EOnDemandInstallCasType CasType) const
{
	const FCacheState* CacheState = GetCacheState(CasType);
	return CacheState != nullptr && CacheState->IsPrunePending();
}

FOnDemandInstallCacheUsage FOnDemandInstallCache::GetCacheUsage(EOnDemandGetCacheUsageOptions Options)
{
	// If this is called from a thread other than the OnDemandIoStore tick thread
	// then its possible the block info and containers may not be in sync with each other
	// or the current state of the tick thread.
	// This should only be used for debugging and telemetry purposes.

	FOnDemandInstallCacheUsage CacheUsage;

	// Walking the referenced content is the expensive part, so it is shared by every CAS
	TArray<FSharedOnDemandContainer>	Containers;
	TArray<TBitArray<>>					ChunkEntryIndices;
	IoStore.GetReferencedContent(Containers, ChunkEntryIndices);
	check(Containers.Num() == ChunkEntryIndices.Num());

	for (EOnDemandInstallCasType CasType : TEnumRange<EOnDemandInstallCasType>())
	{
		FOnDemandInstallCacheUsage::FCasUsage& CasUsage = CacheUsage.CasUsage[CasType];
		CasUsage.CasType = CasType;

		FCacheState* CacheState = GetCacheState(CasType);
		if (CacheState == nullptr)
		{
			continue;
		}

		FCasBlockInfoMap	BlockInfo;
		const uint64		TotalCachedBytes = CacheState->Cas.GetBlockInfo(BlockInfo);

		uint64 ReferencedBytes = 0;
		constexpr bool bVerifyReferences = false;
		AddReferencesToBlocks(*CacheState, Containers, ChunkEntryIndices, BlockInfo, ReferencedBytes, bVerifyReferences);

		uint64 FragmentedBytes = 0;
		uint64 ReferencedBlockBytes = 0;
		for (const TPair<FCasBlockId, FCasBlockInfo>& Kv : BlockInfo)
		{
			const FCasBlockId BlockId = Kv.Key;
			const FCasBlockInfo& Info = Kv.Value;

			if (Info.RefSize < Info.FileSize)
			{
				FragmentedBytes += (Info.FileSize - Info.RefSize);
			}

			if (Info.RefSize > 0)
			{
				ReferencedBlockBytes += Info.FileSize;
			}
		}

#if UE_IAD_CACHE_LAYOUT_DEBUG
		CasUsage.NumDefragBlocks = CacheState->DefragBlockCount.load(std::memory_order_relaxed);
		CasUsage.NumDefraggedBlocks = CacheState->DefraggedBlockCount.load(std::memory_order_relaxed);
		CasUsage.DefragMoveSize = CacheState->DefragMoveSize.load(std::memory_order_relaxed);
		CasUsage.DefragMovedSize = CacheState->DefragMovedSize.load(std::memory_order_relaxed);
		CasUsage.LastWriteSize = CacheState->LastWriteSize.load(std::memory_order_relaxed);

		if (EnumHasAnyFlags(Options, EOnDemandGetCacheUsageOptions::IncludeLayout))
		{
			const FCasBlockId DefragSourceBlock = CacheState->DefragSourceBlock.load(std::memory_order_relaxed);
			const FCasBlockId LastWriteBlock = CacheState->LastWriteBlock.load(std::memory_order_relaxed);
			CasUsage.Blocks.Reserve(BlockInfo.Num());
			for (const TPair<FCasBlockId, FCasBlockInfo>& Kv : BlockInfo)
			{
				const FCasBlockInfo& Info = Kv.Value;
				CasUsage.Blocks.Add(FOnDemandInstallCacheBlockUsage
				{
					.FileSize = Info.FileSize,
					.UsedSize = Info.UsedSize,
					.ReferencedSize = Info.RefSize,
					.CreationUtcTicks = Info.CreationTime,
					.bHasOpenHandles = Info.bHasOpenHandles,
					.bDefragSource = Kv.Key == DefragSourceBlock,
					.bLastWritten = Kv.Key == LastWriteBlock
				});
			}
			Algo::SortBy(CasUsage.Blocks, &FOnDemandInstallCacheBlockUsage::CreationUtcTicks);
		}
#endif

		// Read the quota once so MaxSize matches it while a resize is applying a new quota
		const uint64 DiskQuota = CacheState->GetDiskQuota();
		CasUsage.MaxSize = CacheState->GetMaxCacheSize(DiskQuota);
		CasUsage.TotalSize = TotalCachedBytes;
		CasUsage.ReferencedBlockSize = ReferencedBlockBytes;
		CasUsage.ReferencedSize = ReferencedBytes;
		CasUsage.FragmentedChunksSize = FragmentedBytes;
		CasUsage.DiskQuota = DiskQuota;
		CasUsage.MinDiskQuota = CacheState->MinDiskQuota;

#if UE_IAD_CACHE_LAYOUT_DEBUG
		{
			TSharedLock Lock(CacheState->PendingChunks.SharedMutex);
			CasUsage.PendingSize = CacheState->PendingChunks.TotalSize;
			CasUsage.MaxPendingSize = CacheState->PendingChunks.MaxSize;
			CasUsage.NumPendingChunks = CacheState->PendingChunks.ChunkAddrs.Num();
		}
#endif
	}

	return CacheUsage;
}

FResult FOnDemandInstallCache::FlushPendingChunks(FCacheState& CacheState, FPendingChunks& Chunks)
{
	const uint64 TotalBlockSize = CacheState.Cas.GetTotalBlockSize();
	if (TotalBlockSize + Chunks.TotalSize > CacheState.GetMaxCacheSize())
	{
		// Special error for a full cache so the calling code can decide what to do
		return MakeError(OnDemand::InstallerCacheFullError(CacheState.Cas.GetType()));
	}

	return ForceFlushPendingChunks(CacheState, Chunks);
}

FResult FOnDemandInstallCache::ForceFlushPendingChunks(FCacheState& CacheState, FPendingChunks& Chunks)
{
	if (Chunks.IsEmpty())
	{
		return MakeValue();
	}

	int32 FlushedChunkCount = 0;
	FResult Result = FlushPendingChunksImpl(CacheState, Chunks, FlushedChunkCount);

	{
		TUniqueLock Lock(Chunks.SharedMutex);
		if (!Result.HasError())
		{
			Chunks.Reset();
		}
		else
		{
			Chunks.Dequeue(FlushedChunkCount);
		}
	}

	if (&Chunks == &CacheState.PendingChunks)
	{
		ApplyDeferredPins(CacheState);
	}

	return Result;
}

/**
 * Whether a chunk of ChunkSize has to go to a new CAS block rather than the one currently holding BlockBytes.
 *
 * BlockBytes covers everything already committed to the block, both bytes appended by an earlier flush and chunks
 * staged by the current one. An empty block always accepts the chunk, otherwise
 * a chunk larger than a whole block could never be written at all.
 */
static bool ShouldStartNewCasBlock(uint64 BlockBytes, uint64 ChunkSize, uint64 MaxBlockSize)
{
	return BlockBytes > 0 && BlockBytes + ChunkSize > MaxBlockSize;
}

/**
 * Whether a chunk that does not fit in the current block should get a block of its own rather than sealing the
 * current block. Only meaningful once ShouldStartNewCasBlock() has returned true.
 *
 * MinBlockSize is already the smallest block worth keeping on its own, so a chunk at least that big justifies one: it
 * would leave most of a shared block unusable, and the block holding it is never a small-block defrag candidate.
 * Zero disables this, which also disables the small-block defrag rule, so the two stay consistent.
 */
static bool ShouldUseDedicatedCasBlock(uint64 ChunkSize, uint64 MinBlockSize)
{
	return MinBlockSize > 0 && ChunkSize >= MinBlockSize;
}

/** Why the chunk packing loop stopped filling a CAS block. Only a full block is worth sealing. */
enum class ECasPackStop : uint8
{
	ChunksDrained,				// Every pending chunk was packed
	BlockFull,					// The next chunk does not fit in this block
	DedicatedBlockRequired,		// The next chunk is large enough to warrant a block of its own
	GovernorAllowanceReached,	// This cycle's write allowance is spent
};

/**
 * Write a single chunk to a CAS block of its own, in one self-contained journal transaction.
 *
 * Used for a chunk large enough that sharing a block would waste most of it. The block is complete when this
 * returns and is never appended to, so the caller's partially filled block stays current.
 */
FResult FOnDemandInstallCache::WriteDedicatedCasBlock(
	FCacheState& CacheState, const FPendingChunks& Chunks, int32 ChunkIdx, FDedicatedBlockWrite& OutWritten)
{
	using namespace UE::IoStore::OnDemand;

	const FIoBuffer&	Chunk		= Chunks.Chunks[ChunkIdx];
	const uint64		ChunkSize	= Chunk.GetSize();

	if (ChunkSize > uint64(CacheState.Cas.GetMaxBlockSize()))
	{
		// The chunk gets an oversized block of its own rather than failing the install
		UE_LOGFMT(LogIoStoreOnDemand, Log,
			"{CasType} CAS - Chunk is larger then block size ({ChunkAddr}), chunk size {ChunkSize}, max block size {MaxBlockSize}",
			("CasType", LexToString(CacheState.Cas.GetType())),
			("ChunkAddr", LexToString(Chunks.ChunkAddrs[ChunkIdx])),
			("ChunkSize", ChunkSize),
			("MaxBlockSize", CacheState.Cas.GetMaxBlockSize()));
	}

	FCasJournal::FTransaction Transaction = FCasJournal::Begin(CacheState.Cas.GetType(), GetJournalFilename());
	Transaction.EntryData.Reserve(2 * uint32(FCasJournal::FEntry::Size()) + uint32(FCasJournal::FFooter::Size()));

	const int64 Now = Chunks.TakeNewBlockUtcTicks();
	const FCasBlockId DedicatedBlockId = CacheState.Cas.CreateBlock(Now);
	if (DedicatedBlockId.IsValid() == false)
	{
		return MakeCasError<void>(
			CacheState.Cas.GetType(), ECasErrorCode::WriteBlockFailed, EIoErrorCode::Unknown, TEXT("Failed to create a dedicated CAS block"));
	}
	Transaction.BlockCreated(DedicatedBlockId, Now, FCasJournal::FEntry::EBlockFlags::None);

	UE_LOGF(LogIoStoreOnDemand, Log, "Writing %.2lf MiB to dedicated %ls CAS block %u",
		ToMiB(ChunkSize), LexToString(CacheState.Cas.GetType()), DedicatedBlockId.Id);

	{
#if UE_ONDEMANDINSTALLCACHE_EXCLUSIVE_WRITE
		TDynamicUniqueLock<FMutex> WriteLock(CacheState.CurrentBlockWriteMutex);
#endif

		TResult<FUniqueFileHandle> OpenWriteResult = CacheState.Cas.OpenWrite(DedicatedBlockId, /*bAppendToBlock*/ false);
		if (OpenWriteResult.HasError())
		{
			OpenWriteResult.GetError().PushErrorContext(FInstallCacheErrorContext{.State = MakeInstallCacheErrorState(CacheState)});
			return MakeError(OpenWriteResult.StealError());
		}

		FUniqueFileHandle CasFileHandle = OpenWriteResult.StealValue();

		// A failed write can still have left bytes in the file, and Tell() is the only honest measure of how many.
		// Record them against the block so GetTotalBlockSize, the quota check and the purge sizing stay accurate -
		// Size is otherwise only ever set by a successful UpdateBlock. No chunk location is published, so the block
		// is unreferenced and the ordinary purge path reclaims it, while the chunk stays pending to be retried.
		auto RecordBytesOnDisk = [&CacheState, &CasFileHandle, &OutWritten, DedicatedBlockId]()
		{
			OutWritten.CasBytes = uint64(FMath::Max(int64(0), CasFileHandle->Tell()));
			CacheState.Cas.UpdateBlock(DedicatedBlockId, IntCastChecked<uint32>(OutWritten.CasBytes),
				TConstArrayView<FCasAddr>(), TConstArrayView<int64>(), TConstArrayView<FCasMetadata>(),
				[](const FCasAddr&, const FCasLocation&, FCasMetadata) {});
		};

		if (CasFileHandle->Write(Chunk.GetData(), ChunkSize) == false)
		{
			RecordBytesOnDisk();
			return MakeCasError<void>(
				CacheState.Cas.GetType(), ECasErrorCode::WriteBlockFailed, EIoErrorCode::WriteError,
				FString::Printf(TEXT("Failed to write %" UINT64_FMT " bytes to dedicated CAS block %u"), ChunkSize, DedicatedBlockId.Id));
		}
		OutWritten.CasBytes = ChunkSize;
		OutWritten.OpCount++;

		if (CasFileHandle->Flush() == false)
		{
			RecordBytesOnDisk();
			return MakeCasError<void>(
				CacheState.Cas.GetType(), ECasErrorCode::WriteBlockFailed, EIoErrorCode::FileFlushFailed,
				FString::Printf(TEXT("Failed to flush %" UINT64_FMT " bytes to dedicated CAS block %u"), ChunkSize, DedicatedBlockId.Id));
		}
		OutWritten.OpCount++;

		// Close before UpdateBlock publishes the location. ResolveFromCas only waits on CurrentBlockWriteMutex for
		// chunks in CurrentBlock, and this block deliberately is not, so readers of it never take that lock. The
		// write handle being closed before the chunk is resolvable is what keeps them correct.
	}

	const FCasAddr&		ChunkAddr	= Chunks.ChunkAddrs[ChunkIdx];
	const int64			Offset		= 0;
	FCasMetadata		Metadata;

	if (Chunks.CreationUtcTicks.IsEmpty() == false && Chunks.CreationUtcTicks[ChunkIdx] > 0)
	{
		Metadata.RelativeCreationTime =
			EncodeChunkCreationDelta(Chunks.CreationUtcTicks[ChunkIdx], Now, CacheState.Cas.GetChunkCreationTimeTicksPerUnit());
	}

	CacheState.Cas.UpdateBlock(DedicatedBlockId, IntCastChecked<uint32>(ChunkSize),
		MakeArrayView(&ChunkAddr, 1), MakeArrayView(&Offset, 1), MakeArrayView(&Metadata, 1),
		[&Transaction](const FCasAddr& CasAddr, const FCasLocation& Loc, FCasMetadata ChunkMetadata)
		{
			Transaction.ChunkLocation(Loc, CasAddr, ChunkMetadata);
		}
	);

	// The block is complete and will never be appended to
	CacheState.Cas.EndWrite(DedicatedBlockId);

	// The chunk is on disk and the CAS is updated, so it counts as flushed. As on the main path, a journal failure
	// after this point only affects the app on the next run.
	OutWritten.FlushedChunkCount = 1;

	uint32 JournalOps = 0;
	FResult Result = FCasJournal::Commit(MoveTemp(Transaction), OutWritten.JournalBytes, JournalOps);
	OutWritten.OpCount += JournalOps;

	if (Result.HasError())
	{
		Result.GetError().PushErrorContext(FInstallCacheErrorContext{.State = MakeInstallCacheErrorState(CacheState)});
		return Result;
	}

#if UE_IAD_CACHE_LAYOUT_DEBUG
	// Set only on success, like the caller's LastWriteSize, so the two always describe the same write
	CacheState.LastWriteBlock.store(DedicatedBlockId, std::memory_order_relaxed);
#endif

	return MakeValue();
}

FResult FOnDemandInstallCache::FlushPendingChunksImpl(FCacheState& CacheState, const FPendingChunks& Chunks, int32& OutFlushedChunkCount)
{
	using namespace UE::IoStore::OnDemand;

	const bool bFromDefrag = (&CacheState.PendingChunks != &Chunks);

	uint64 TotalCasBytes		= 0;
	uint64 TotalJournalBytes	= 0;
	uint32 TotalOpCount			= 0;

	ON_SCOPE_EXIT 
	{ 
		Governor.OnInstallCacheFlushed(TotalCasBytes + TotalJournalBytes, TotalOpCount);
		// A failed write still records the bytes it left in the block
		ReportCacheSize(CacheState);
	};

	FLargeMemoryWriter Ar(FMath::Min(Chunks.TotalSize, static_cast<uint64>(CacheState.Cas.GetMaxBlockSize())));
	TArray<int64> Offsets;
	TArray<FCasMetadata> ChunkMetadata;

	// This should be the only thread writing to CurrentBlock. Compaction appends to a block of its own instead, so the
	// journal's current block never changes while it runs.
	std::atomic<FCasBlockId>& TargetBlock = Chunks.bCompactionOutput ? CacheState.CompactionBlock : CacheState.CurrentBlock;
	FCasBlockId CurrentBlockId = TargetBlock;

	// Track remaining bytes for demand reporting across governor cycles
	uint64 RemainingBytes = Chunks.TotalSize;
	int32 ChunkIdx = 0;
	bool bWriteDedicatedBlock = false;

	// Computed once so a multi-cycle flush (block rollover, throttling) keeps the urgency it started with, instead of decaying as RemainingBytes drains
	const uint32 IadDemand = bFromDefrag ? 100 : uint32(FMath::Min(RemainingBytes * 100 / Chunks.MaxSize, uint64(100)));

	OutFlushedChunkCount = 0;
	while (ChunkIdx < Chunks.Chunks.Num())
	{
		int32 Allowance;
		for (;;)
		{
			const uint32 NextChunkSize = uint32(Chunks.Chunks[ChunkIdx].GetSize());
			const uint32 MaxAllowanceBytes = uint32(FMath::Min(RemainingBytes, uint64(MAX_uint32)));
			Allowance = Governor.TryBeginWriteToInstallCache(IadDemand, NextChunkSize, MaxAllowanceBytes);
			if (Allowance >= 0)
			{
				break;
			}
			else
			{
				const double WaitSeconds = double(-Allowance) * FPlatformTime::GetSecondsPerCycle64();

				if (ShutdownEvent->Wait(FTimespan::FromSeconds(WaitSeconds)))
				{
					FResult Result = MakeCasError<void>(CacheState.Cas.GetType(), ECasErrorCode::WriteBlockFailed, EIoErrorCode::Cancelled, TEXT("Chunk flush aborted: shutdown requested"));
					FOnDemandInstallCacheStats::OnFlush(CacheState.Cas.GetType(), Result, TotalCasBytes, bFromDefrag);
					return Result;
				}
			}
		}

		if (bWriteDedicatedBlock)
		{
			bWriteDedicatedBlock = false;

			const uint64 ChunkSize = Chunks.Chunks[ChunkIdx].GetSize();

			FDedicatedBlockWrite Written;
			FResult Result = WriteDedicatedCasBlock(CacheState, Chunks, ChunkIdx, Written);

			TotalCasBytes		+= Written.CasBytes;
			TotalJournalBytes	+= Written.JournalBytes;
			TotalOpCount		+= Written.OpCount;
			OutFlushedChunkCount += Written.FlushedChunkCount;

			if (Result.HasError())
			{
				FOnDemandInstallCacheStats::OnFlush(CacheState.Cas.GetType(), Result, TotalCasBytes, bFromDefrag);
				return Result;
			}

#if UE_IAD_CACHE_LAYOUT_DEBUG
			CacheState.LastWriteSize.store(ChunkSize, std::memory_order_relaxed);
#endif

			// The dedicated block is newer than the compaction output block, so later chunks start a new one after it
			if (Chunks.bCompactionOutput && CurrentBlockId.IsValid())
			{
				CacheState.Cas.EndWrite(CurrentBlockId);
				CurrentBlockId = FCasBlockId::Invalid;
				TargetBlock = FCasBlockId::Invalid;
			}

			RemainingBytes -= ChunkSize;
			++ChunkIdx;

			const uint32 UnusedAllowance = uint32(FMath::Max(int64(0), int64(Allowance) - int64(ChunkSize)));
			Governor.EndWriteToInstallCache(UnusedAllowance, IadDemand, uint32(FMath::Min(Written.JournalBytes, uint64(MAX_uint32))));
			continue;
		}

		FCasJournal::FTransaction Transaction = FCasJournal::Begin(CacheState.Cas.GetType(), GetJournalFilename());
		
		// Upper bound: one ChunkLocation per remaining chunk, plus BlockCreated and BlockAccess.
        // Reserve before any entry is added so the transaction costs exactly one allocation.
		Transaction.EntryData.Reserve(((Chunks.Chunks.Num() - ChunkIdx) + 2) * uint32(FCasJournal::FEntry::Size()) + uint32(FCasJournal::FFooter::Size()));
		
		// Only open for append if continuing a block.
		const bool bAppendToBlock = CurrentBlockId.IsValid();

		if (CurrentBlockId.IsValid() == false)
		{
			const int64 Now = Chunks.TakeNewBlockUtcTicks();
			CurrentBlockId = CacheState.Cas.CreateBlock(Now);
			ensure(CurrentBlockId.IsValid());
			TargetBlock = CurrentBlockId;
			Transaction.BlockCreated(CurrentBlockId, Now,
				Chunks.bCompactionOutput ? FCasJournal::FEntry::EBlockFlags::None : FCasJournal::FEntry::EBlockFlags::CurrentBlock);
		}

#if UE_ONDEMANDINSTALLCACHE_EXCLUSIVE_WRITE
		// signal to ResolveFromCas that we are writing a block
		TDynamicUniqueLock<FMutex> WriteLock(CacheState.CurrentBlockWriteMutex);
#endif

		TResult<FUniqueFileHandle> OpenWriteResult = CacheState.Cas.OpenWrite(CurrentBlockId, bAppendToBlock);
		if (OpenWriteResult.HasError())
		{
			OpenWriteResult.GetError().PushErrorContext(FInstallCacheErrorContext{.State = MakeInstallCacheErrorState(CacheState)});
			FResult Result = MakeError(OpenWriteResult.StealError());
			FOnDemandInstallCacheStats::OnFlush(CacheState.Cas.GetType(), Result, TotalCasBytes, bFromDefrag);
			return Result;
		}
		
		FUniqueFileHandle CasFileHandle = OpenWriteResult.StealValue();
		const int64 CasBlockOffset = CasFileHandle->Tell();
		
		const FCasAddr*		ChunkAddrBegin = &Chunks.ChunkAddrs[ChunkIdx];
		const int64*		ChunkTimestampBegin = Chunks.CreationUtcTicks.IsEmpty() ? nullptr : &Chunks.CreationUtcTicks[ChunkIdx];
		uint64				CycleBytesWritten = 0;
		ECasPackStop		PackStop = ECasPackStop::ChunksDrained;

		Offsets.Reset();
		while (ChunkIdx < Chunks.Chunks.Num())
		{
			const uint64 ChunkSize = Chunks.Chunks[ChunkIdx].GetSize();

			const uint64 BlockBytes = uint64(CasBlockOffset) + uint64(Ar.Tell());

			if (ShouldStartNewCasBlock(BlockBytes, ChunkSize, CacheState.Cas.GetMaxBlockSize()))
			{
				PackStop = ShouldUseDedicatedCasBlock(ChunkSize, CacheState.Cas.GetMinBlockSize())
					? ECasPackStop::DedicatedBlockRequired
					: ECasPackStop::BlockFull;
				break;
			}

			// Honor governor allowance at chunk granularity; always write at least one chunk per cycle
			if (CycleBytesWritten > 0 && CycleBytesWritten + ChunkSize > uint64(Allowance))
			{
				PackStop = ECasPackStop::GovernorAllowanceReached;
				break;
			}

			if (ChunkSize > uint64(CacheState.Cas.GetMaxBlockSize()))
			{
				// The chunk will get an oversized block of its own rather than failing the install
				UE_LOGFMT(LogIoStoreOnDemand, Warning,
					"{CasType} CAS - Chunk is larger then block size ({ChunkAddr}), chunk size {ChunkSize}, max block size {MaxBlockSize}",
					("CasType", LexToString(CacheState.Cas.GetType())),
					("ChunkAddr", LexToString(Chunks.ChunkAddrs[ChunkIdx])),
					("ChunkSize", ChunkSize),
					("MaxBlockSize", CacheState.Cas.GetMaxBlockSize()));
			}

			const FIoBuffer& Chunk = Chunks.Chunks[ChunkIdx];
			Offsets.Add(CasBlockOffset + Ar.Tell());
			Ar.Serialize(const_cast<uint8*>(Chunk.GetData()), ChunkSize);
			CycleBytesWritten += ChunkSize;
			RemainingBytes -= ChunkSize;

			++ChunkIdx;
		}

		TConstArrayView<FCasAddr> ChunkAddrs = MakeArrayView(ChunkAddrBegin, Offsets.Num());
		const int64 BytesToWrite = Ar.Tell();

		if (BytesToWrite > 0)
		{
			UE_LOGF(LogIoStoreOnDemand, Log, "Writing %.2lf MiB to %ls CAS block %u",
				ToMiB(Ar.Tell()), LexToString(CacheState.Cas.GetType()), CurrentBlockId.Id);

			// A chunk larger than a whole block gets a block of its own rather than failing the install, so an
			// over-sized block is only valid as a single-chunk block. Anything else means the packing loop is wrong.
			checkf(uint64(CasBlockOffset) + uint64(BytesToWrite) <= uint64(CacheState.Cas.GetMaxBlockSize()) || (CasBlockOffset == 0 && Offsets.Num() == 1),
				TEXT("CAS block %u would reach %" UINT64_FMT " bytes from %d chunks, exceeding the max block size of %u"),
				CurrentBlockId.Id, uint64(CasBlockOffset) + uint64(BytesToWrite), Offsets.Num(), CacheState.Cas.GetMaxBlockSize());

			// A failed write can still have left bytes in the file, and Tell() is the only honest measure of how
			// many. Record them against the block so GetTotalBlockSize, the quota check and the purge sizing stay
			// accurate - Size is otherwise only ever advanced by a successful UpdateBlock, and nothing corrects it
			// until the next startup Verify. No chunk location is published, so the bytes are dead space that the
			// pending chunks are simply rewritten after, and defrag reclaims later.
			auto RecordBytesOnDisk = [&CacheState, &CasFileHandle, CasBlockOffset, CurrentBlockId]() -> uint64
			{
				const uint64 BytesOnDisk = uint64(FMath::Max(int64(0), CasFileHandle->Tell() - CasBlockOffset));
				CacheState.Cas.UpdateBlock(CurrentBlockId, IntCastChecked<uint32>(BytesOnDisk),
					TConstArrayView<FCasAddr>(), TConstArrayView<int64>(), TConstArrayView<FCasMetadata>(),
					[](const FCasAddr&, const FCasLocation&, FCasMetadata) {});

				return BytesOnDisk;
			};

			if (CasFileHandle->Write(Ar.GetData(), BytesToWrite) == false)
			{
				TotalCasBytes += RecordBytesOnDisk();

				FResult Result = MakeCasError<void>(
					CacheState.Cas.GetType(),
					ECasErrorCode::WriteBlockFailed, EIoErrorCode::WriteError, FString::Printf(TEXT("Failed to write %" INT64_FMT " bytes to CAS block %u"), BytesToWrite, CurrentBlockId.Id));
				Result.GetError().PushErrorContext(FInstallCacheErrorContext{.State = MakeInstallCacheErrorState(CacheState)});
				FOnDemandInstallCacheStats::OnFlush(CacheState.Cas.GetType(), Result, TotalCasBytes, bFromDefrag);
				return Result;
			}
			TotalOpCount++;
			TotalCasBytes += uint64(BytesToWrite);

			if (CasFileHandle->Flush() == false)
			{
				// The successful Write above is already counted in TotalCasBytes
				RecordBytesOnDisk();

				FResult Result = MakeCasError<void>(
					CacheState.Cas.GetType(),
					ECasErrorCode::WriteBlockFailed, EIoErrorCode::FileFlushFailed, FString::Printf(TEXT("Failed to flush %" INT64_FMT " bytes to CAS block %u"), BytesToWrite, CurrentBlockId.Id));
				Result.GetError().PushErrorContext(FInstallCacheErrorContext{.State = MakeInstallCacheErrorState(CacheState)});
				FOnDemandInstallCacheStats::OnFlush(CacheState.Cas.GetType(), Result, TotalCasBytes, bFromDefrag);
				return Result;
			}
			TotalOpCount++;

			if (ChunkTimestampBegin)
			{
				const int32 ChunkCount = ChunkAddrs.Num();
				const int64 BlockCreationTicks = CacheState.Cas.GetBlockCreationUtcTicks(CurrentBlockId);
				const int64 TicksPerUnit = CacheState.Cas.GetChunkCreationTimeTicksPerUnit();
				
				TConstArrayView<int64> ChunkTimestamps = MakeArrayView(ChunkTimestampBegin, ChunkCount);

				ChunkMetadata.Reset(ChunkCount);
				for (const int64 ChunkCreationTime : ChunkTimestamps)
				{
					FCasMetadata Metadata;
					if (ChunkCreationTime > 0)
					{
						Metadata.RelativeCreationTime = EncodeChunkCreationDelta(ChunkCreationTime, BlockCreationTicks, TicksPerUnit);
					}
					ChunkMetadata.Add(Metadata);
				}
			}
			else
			{
				const int32 ChunkCount = ChunkAddrs.Num();
				ChunkMetadata.Reset(ChunkCount);
				for (int32 i = 0; i < ChunkCount; ++i)
				{
					ChunkMetadata.Add(FCasMetadata{});
				}
			}

			CacheState.Cas.UpdateBlock(CurrentBlockId, IntCastChecked<uint32>(BytesToWrite), ChunkAddrs, Offsets, ChunkMetadata,
				[&Transaction](const FCasAddr& CasAddr, const FCasLocation& Loc, FCasMetadata Metadata)
				{
					Transaction.ChunkLocation(Loc, CasAddr, Metadata);
				}
			);

			Ar.Seek(0);
			// At this point the chunk are on disk and the CAS is updated so consider the chunks flushed.
			// Any failure to journal after this will only affect the app on the next run.
			OutFlushedChunkCount += ChunkAddrs.Num();
		}

#if UE_ONDEMANDINSTALLCACHE_EXCLUSIVE_WRITE
		// we have written the block - close the file now so ResolveFromCas can read it
		CasFileHandle.Reset();
		WriteLock.Unlock();
#endif

		uint64 JrnlBytesWritten	= 0;
		uint32 JrnlOps			= 0;
		if (FResult Result = FCasJournal::Commit(MoveTemp(Transaction), JrnlBytesWritten, JrnlOps); Result.HasError())
		{
			Result.GetError().PushErrorContext(FInstallCacheErrorContext{.State = MakeInstallCacheErrorState(CacheState)});
			FOnDemandInstallCacheStats::OnFlush(CacheState.Cas.GetType(), Result, TotalCasBytes, bFromDefrag);
			return Result;
		}

		TotalJournalBytes	+= JrnlBytesWritten;
		TotalOpCount		+= JrnlOps;

#if UE_IAD_CACHE_LAYOUT_DEBUG
		CacheState.LastWriteSize.store(CycleBytesWritten, std::memory_order_relaxed);
		if (BytesToWrite > 0)
		{
			CacheState.LastWriteBlock.store(CurrentBlockId, std::memory_order_relaxed);
		}
#endif

		const uint32 UnusedAllowance = uint32(FMath::Max(int64(0), int64(Allowance) - int64(CycleBytesWritten)));
		Governor.EndWriteToInstallCache(UnusedAllowance, IadDemand, uint32(FMath::Min(JrnlBytesWritten, uint64(MAX_uint32))));

		bWriteDedicatedBlock = (PackStop == ECasPackStop::DedicatedBlockRequired);

		// A block is only worth sealing once it is full. A cycle cut short by the governor allowance, or by a chunk
		// that is getting a block of its own, leaves this block current so the next cycle reopens it for append.
		if (PackStop == ECasPackStop::BlockFull)
		{
			// Mark the cache block as readonly
			CacheState.Cas.EndWrite(CurrentBlockId);
			CurrentBlockId = FCasBlockId::Invalid;
		}
	}

	FResult Result = MakeValue();
	FOnDemandInstallCacheStats::OnFlush(CacheState.Cas.GetType(), Result, TotalCasBytes, bFromDefrag);
	return Result;
}

FResult FOnDemandInstallCache::FlushCas(FCacheState& CacheState)
{
	using namespace UE::IoStore::OnDemand;

	FResult Result = MakeValue();

	FResult FlushResult = FlushPendingChunks(CacheState, CacheState.PendingChunks);
	if (FlushResult.HasError() && FlushResult.GetError() != InstallerCacheFullError)
	{
		Result = MoveTemp(FlushResult);
	}
	else if (FlushResult.HasError() && FlushResult.GetError() == InstallerCacheFullError)
	{
		Result = PurgeInternal(CacheState.Cas.GetType(), 0);
		if (!Result.HasError())
		{
			FlushResult = FlushPendingChunks(CacheState, CacheState.PendingChunks);
			if (FlushResult.HasError())
			{
				if (FlushResult.GetError() == InstallerCacheFullError)
				{
					UE_LOGF(LogIoStoreOnDemand, Error, "Insufficient cache space after FlushCas purge, this should never happen. CasType: %ls", LexToString(CacheState.Cas.GetType()));
					ensure(false);
				}

				Result = MoveTemp(FlushResult);
			}
		}
	}

	if (!Result.HasError())
	{
		check(CacheState.PendingChunks.IsEmpty());
		CacheState.Cas.Compact();
	}
	else
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, "FlushCas failed with result %ls", *Result.GetError().GetErrorMessage(true).ToString());
	}

	return Result;
}

void FOnDemandInstallCache::EnqueueCompletion(FIoRequestImpl* Request, EIoErrorCode Status)
{
	FChunkRequest::GetRef(*Request).CompletionStatus = Status;

	bool bLaunchWorker = false;
	bool bExecuteInline = false;
	{
		UE::TUniqueLock Lock(CompletionQueueMutex);
		if (bCompletionShuttingDown)
		{
			bExecuteInline = true;
		}
		else
		{
			CompletionQueue.AddTail(Request);
			TRACE_COUNTER_INCREMENT(InstallCacheCompletionQueueCount);

			const int32 MaxWorkerCount = FMath::Clamp(CVars::GIaxInstallCacheCompletionWorkerCount, 1, 16);
			if (bLaunchWorker = ActiveCompletionWorkerCount < MaxWorkerCount; bLaunchWorker)
			{
				++ActiveCompletionWorkerCount;
			}
		}
	}

	if (bExecuteInline)
	{
		CompleteRequest(Request, Status);
		return;
	}

	if (bLaunchWorker)
	{
		LaunchCompletionWorker();
	}

	// A worker task can't run while every task thread is blocked, possibly on this very request. The caller may be an I/O
	// thread, which must not decode, so the dispatcher thread drains the queue instead.
	if (CVars::GIaxInstallCacheInlineCompletionWhenOversubscribed && IsOversubscribed())
	{
		BackendContext->WakeUpDispatcherThreadDelegate.Execute();
	}
}

FIoRequestImpl* FOnDemandInstallCache::DequeueCompletion()
{
	FIoRequestImpl* Request = CompletionQueue.PopHead();
	if (Request)
	{
		TRACE_COUNTER_DECREMENT(InstallCacheCompletionQueueCount);
	}
	return Request;
}

void FOnDemandInstallCache::ExecuteCompletion(FIoRequestImpl* Request)
{
	CompleteRequest(Request, FChunkRequest::GetRef(*Request).CompletionStatus);
}

void FOnDemandInstallCache::ExecuteCompletionsWhileOversubscribed()
{
	while (IsOversubscribed())
	{
		FIoRequestImpl* Request = nullptr;
		{
			UE::TUniqueLock Lock(CompletionQueueMutex);
			Request = DequeueCompletion();
		}

		if (Request == nullptr)
		{
			break;
		}

		ExecuteCompletion(Request);
		TRACE_COUNTER_INCREMENT(InstallCacheCompletionsInlineOversubscribed);
		CSV_CUSTOM_STAT_DEFINED(InstallCacheCompletionsInlineOversubscribed, 1, ECsvCustomStatOp::Accumulate);
	}
}

void FOnDemandInstallCache::LaunchCompletionWorker()
{
	RunningCompletionTaskCount.fetch_add(1, std::memory_order_relaxed);
	UE::Tasks::Launch(UE_SOURCE_LOCATION, [this]
	{
		RunCompletionWorker();
		RunningCompletionTaskCount.fetch_sub(1, std::memory_order_release);
	}, InstallCacheCompletionTaskPriority);
}

void FOnDemandInstallCache::RunCompletionWorker()
{
	constexpr int32 MaxConsecutiveCompletions = 8;
	for (int32 CompletionCount = 0; CompletionCount < MaxConsecutiveCompletions; ++CompletionCount)
	{
		FIoRequestImpl* Request = nullptr;
		{
			UE::TUniqueLock Lock(CompletionQueueMutex);
			Request = DequeueCompletion();
			if (Request == nullptr)
			{
				ReleaseCompletionWorker();
				return;
			}
		}

		ExecuteCompletion(Request);
		TRACE_COUNTER_INCREMENT(InstallCacheCompletionsByWorker);
		CSV_CUSTOM_STAT_DEFINED(InstallCacheCompletionsByWorker, 1, ECsvCustomStatOp::Accumulate);
	}

	// Relaunch to yield the task thread while keeping the worker slot, unless the queue is empty or shutting down
	{
		UE::TUniqueLock Lock(CompletionQueueMutex);
		if (CompletionQueue.IsEmpty() || bCompletionShuttingDown)
		{
			ReleaseCompletionWorker();
			return;
		}
	}

	LaunchCompletionWorker();
}

void FOnDemandInstallCache::ReleaseCompletionWorker()
{
	check(ActiveCompletionWorkerCount > 0);
	--ActiveCompletionWorkerCount;
}

void FOnDemandInstallCache::WaitForCompletionsIdle()
{
	{
		UE::TUniqueLock Lock(CompletionQueueMutex);
		bCompletionShuttingDown = true;
	}

	for (;;)
	{
		FIoRequestImpl* Request = nullptr;
		bool bHasActiveWorkers = false;
		{
			UE::TUniqueLock Lock(CompletionQueueMutex);
			Request = DequeueCompletion();
			bHasActiveWorkers = ActiveCompletionWorkerCount > 0;
		}

		if (Request)
		{
			ExecuteCompletion(Request);
		}
		else if (!bHasActiveWorkers && RunningCompletionTaskCount.load(std::memory_order_acquire) == 0)
		{
			return;
		}
		else
		{
			FPlatformProcess::YieldThread();
		}
	}
}

bool FOnDemandInstallCache::IsOversubscribed()
{
	return LowLevelTasks::FScheduler::Get().IsOversubscriptionLimitReached(InstallCacheCompletionTaskPriority);
}

void FOnDemandInstallCache::CompleteRequest(FIoRequestImpl* Request, EIoErrorCode Status)
{
	uint64 EncodedSize = 0;
	// FIoRequest::Cancel can land after the read completed Ok; cancelled requests skip CreateBuffer, so they must not complete as Ok
	if (Request->IsCancelled())
	{
		Status = EIoErrorCode::Cancelled;
	}
	else if (Status == EIoErrorCode::Ok)
	{
		FChunkRequest& ChunkRequest = FChunkRequest::GetRef(*Request);
		const FOnDemandChunkInfo& ChunkInfo = ChunkRequest.ChunkInfo;
		FIoBuffer EncodedChunk = MoveTemp(ChunkRequest.Buffer);
		EncodedSize = EncodedChunk.GetSize();

		if (EncodedChunk.GetSize() > 0)
		{
			FIoChunkDecodingParams Params;
			Params.CompressionFormat = ChunkInfo.CompressionFormat();
			Params.EncryptionKey = ChunkInfo.EncryptionKey();
			Params.BlockSize = ChunkInfo.BlockSize();
			Params.TotalRawSize = ChunkInfo.RawSize();
			Params.RawOffset = Request->Options.GetOffset();
			Params.EncodedOffset = ChunkRequest.ChunkRange.GetOffset();
			Params.EncodedBlockSize = ChunkInfo.Blocks();
			Params.BlockHash = ChunkInfo.BlockHashes();

			Request->CreateBuffer(ChunkRequest.RawSize);
			FMutableMemoryView RawChunk = Request->GetBuffer().GetMutableView();

			if (FIoChunkEncoding::Decode(Params, EncodedChunk.GetView(), RawChunk) == false)
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Failed to decode chunk, ChunkId='%ls'", *LexToString(Request->ChunkId));
				Status = EIoErrorCode::CompressionError;
			}
		}
	}

	if (Status == EIoErrorCode::Ok)
	{
		const uint64 RequestStartTime = Request->GetStartTime();
		if (RequestStartTime > 0)
		{
			const uint64 DurationMs = (uint64)FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - RequestStartTime);
			FOnDemandIoBackendStats::Get()->OnCompleteRequest(EHttpRequestType::Installed, DurationMs);
		}
	}

	if (Status != EIoErrorCode::Ok)
	{
		Request->SetLastBackendError(Status);
		Request->SetResult(FIoBuffer());
		TRACE_IOSTORE_BACKEND_REQUEST_FAILED(Request);
	}
	else
	{
		// Ensure buffer is valid, otherwise Request->GetBuffer() will crash without information about the ChunkId
		checkf(Request->HasBuffer(), TEXT("Missing buffer when IoRequest status was reported as Ok, ChunkId=%s"), *LexToString(Request->ChunkId));
		TRACE_IOSTORE_BACKEND_REQUEST_COMPLETED(Request, Request->GetBuffer().GetSize());
	}


	EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;
	if (const FChunkRequest* ChunkRequest = FChunkRequest::Get(*Request))
	{
		CasType = ChunkRequest->CasType;
	}

	{
		UE::TUniqueLock Lock(Mutex);
		CompletedRequests.AddTail(Request);
	}

	FOnDemandInstallCacheStats::OnReadCompleted(CasType, Status, EncodedSize);

	BackendContext->WakeUpDispatcherThreadDelegate.Execute();
}

FOnDemandInstallCache::FCacheState* FOnDemandInstallCache::GetCacheState(EOnDemandInstallCasType CacheType)
{
	return Algo::FindBy(CacheStates, CacheType, Projection(&FCacheState::Cas, &FCas::GetType));
}

const FOnDemandInstallCache::FCacheState* FOnDemandInstallCache::GetCacheState(EOnDemandInstallCasType CacheType) const
{
	return Algo::FindBy(CacheStates, CacheType, Projection(&FCacheState::Cas, &FCas::GetType));
}

UE::IoStore::OnDemand::FInstallCacheErrorState FOnDemandInstallCache::MakeInstallCacheErrorState(FCacheState& CacheState, uint64 TotalCachedBytes, uint64 RequestedBytes, uint32 LineNo)
{
	UE::IoStore::OnDemand::FInstallCacheErrorState OutState;

	const FString CachRootDirectory = CacheState.Cas.GetRootDirectory();
	OutState.CasType				= LexToString(CacheState.Cas.GetType());
	OutState.bDiskQuerySucceeded	= FPlatformMisc::GetDiskTotalAndFreeSpace(CachRootDirectory, OutState.DiskTotalBytes, OutState.DiskFreeBytes);
	OutState.MaxCacheSize			= CacheState.GetMaxCacheSize();
	OutState.CacheSize				= TotalCachedBytes;
	OutState.RequestedSize			= RequestedBytes;
	OutState.LineNo					= LineNo;

	return OutState;
}

void FOnDemandInstallCache::HandleSignatureError(FCacheState& CacheState, FIoRequestImpl& DispatcherRequest, uint32 BlockId)
{
	FChunkRequest& ChunkRequest = FChunkRequest::GetRef(DispatcherRequest);
	const FString Filename		= CacheState.Cas.GetBlockFilename(ChunkRequest.BlockId);

	UE_LOGF(LogIoStoreOnDemand, Error, "Install cached signature error, CacheBlock='%ls', Offset=%u, ChunkId='%ls'",
		*Filename, BlockId, *LexToString(ChunkRequest.ChunkInfo.Id()));
}

///////////////////////////////////////////////////////////////////////////////
TSharedPtr<IOnDemandInstallCache> MakeOnDemandInstallCache(
	FOnDemandIoStore& IoStore,
	const FOnDemandInstallCacheConfig& Config,
	FString RootDirectory,
	IDiskCacheGovernor& Governor)
{
	IFileManager& Ifm = IFileManager::Get();
	if (Config.bDropCache)
	{
		UE_LOGF(LogIoStoreOnDemand, Log, "Deleting install cache directory '%ls'", *RootDirectory);
		Ifm.DeleteDirectory(*RootDirectory, false, true);
	}

	const bool bTree = true;
	if (!Ifm.MakeDirectory(*RootDirectory, bTree))
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to create directory '%ls'", *RootDirectory);
		return TSharedPtr<IOnDemandInstallCache>();
	}

	return MakeShared<FOnDemandInstallCache>(Config, MoveTemp(RootDirectory), IoStore, Governor);
}

///////////////////////////////////////////////////////////////////////////////
#if WITH_IOSTORE_ONDEMAND_TESTS

FCasAddr CreateCasTestAddr(uint64 Value)
{
	return FCasAddr::From(reinterpret_cast<const uint8*>(&Value), sizeof(uint64));
}

TEST_CASE("IoStore::OnDemand::InstallCache::Journal", "[IoStoreOnDemand][InstallCache]")
{
	const FString TestBaseDir = "TestTmpDir";

	SECTION("CreateJournalFile")
	{
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");
		FResult Result = FCasJournal::Create(JournalFile);
		CHECK(Result.HasValue());
	}

	SECTION("SimpleTransaction")
	{
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");
		FResult Result = FCasJournal::Create(JournalFile);
		CHECK(Result.HasValue());

		FCasJournal::FTransaction Transaction = FCasJournal::Begin(EOnDemandInstallCasType::General, JournalFile);
		Transaction.BlockCreated(FCasBlockId(1), FDateTime::UtcNow().GetTicks());
		Result = FCasJournal::Commit(MoveTemp(Transaction));
		CHECK(Result.HasValue());
	}

	SECTION("ReplayChunkLocations")
	{
		//Arrange
		TArray<FCasAddr>	ExpectedAddresses;
		TArray<uint32>		ExpectedBlockOffsets;
		const FCasBlockId	ExpectedBlockId(42);
		
		for (int32 Idx = 1; Idx < 33; ++Idx)
		{
			ExpectedAddresses.Add(FCasAddr::From(reinterpret_cast<const uint8*>(&Idx), sizeof(uint32)));
			ExpectedBlockOffsets.Add(Idx);
		}

		// Act
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");
		FResult Result = FCasJournal::Create(JournalFile);
		CHECK(Result.HasValue());

		FCasJournal::FTransaction Transaction = FCasJournal::Begin(EOnDemandInstallCasType::General, JournalFile);
		for (int32 Idx = 0; const FCasAddr& Addr : ExpectedAddresses)
		{
			Transaction.ChunkLocation(
				FCasLocation
				{
					.BlockId = ExpectedBlockId,
					.BlockOffset = ExpectedBlockOffsets[Idx]
				},
				Addr,
				FCasMetadata{});
		}

		Result = FCasJournal::Commit(MoveTemp(Transaction));
		CHECK(Result.HasValue());

		// Assert
		TArray<FCasJournal::FEntry::FChunkLocation> Locs;
		Result = FCasJournal::Replay(
			JournalFile,
			[&Locs](const FCasJournal::FEntry& JournalEntry)
			{
				switch(JournalEntry.Type())
				{
				case FCasJournal::FEntry::EType::ChunkLocation:
				{
					Locs.Add(JournalEntry.ChunkLocation);
					break;
				}
				default:
					CHECK(false);
					break;
				};

				return MakeValue();
			});
		CHECK(Result.HasValue());
		CHECK(Locs.Num() == ExpectedAddresses.Num());
		for (int32 Idx = 0; const FCasJournal::FEntry::FChunkLocation& Loc : Locs)
		{
			const FCasLocation ExpectedLoc = FCasLocation
			{
				.BlockId = ExpectedBlockId,
				.BlockOffset = uint32(Idx + 1)
			};
			CHECK(Loc.CasLocation.BlockId == ExpectedLoc.BlockId);
			CHECK(Loc.CasLocation.BlockOffset == ExpectedLoc.BlockOffset);
		}
	}

	SECTION("ReplayChunkLocationsWithMetadata")
	{
		// Arrange - mix of valid (counter encoded as the index) and default/invalid metadata
		// to verify both that non-default values survive the journal round-trip and that the
		// default sentinel does as well.
		TArray<FCasAddr>		ExpectedAddresses;
		TArray<int16>			ExpectedDeltas;
		const FCasBlockId		ExpectedBlockId(7);

		for (int32 Idx = 1; Idx <= 16; ++Idx)
		{
			ExpectedAddresses.Add(CreateCasTestAddr(uint64(Idx)));
			// Every fourth entry has invalid (default) metadata; the rest carry distinct counters.
			ExpectedDeltas.Add((Idx % 4) == 0 ? InvalidChunkCreationDelta : static_cast<int16>(Idx));
		}

		// Act
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");
		FResult Result = FCasJournal::Create(JournalFile);
		CHECK(Result.HasValue());

		FCasJournal::FTransaction Tx = FCasJournal::Begin(EOnDemandInstallCasType::General, JournalFile);
		for (int32 Idx = 0; Idx < ExpectedAddresses.Num(); ++Idx)
		{
			FCasMetadata Metadata;
			Metadata.RelativeCreationTime = ExpectedDeltas[Idx];
			Tx.ChunkLocation(
				FCasLocation{ .BlockId = ExpectedBlockId, .BlockOffset = uint32(Idx) * 256 },
				ExpectedAddresses[Idx],
				Metadata);
		}
		Result = FCasJournal::Commit(MoveTemp(Tx));
		CHECK(Result.HasValue());

		// Assert
		TArray<FCasJournal::FEntry::FChunkLocation> ReplayedLocs;
		Result = FCasJournal::Replay(
			JournalFile,
			[&ReplayedLocs](const FCasJournal::FEntry& JournalEntry)
			{
				if (JournalEntry.Type() == FCasJournal::FEntry::EType::ChunkLocation)
				{
					ReplayedLocs.Add(JournalEntry.ChunkLocation);
				}
				return MakeValue();
			});
		CHECK(Result.HasValue());
		REQUIRE(ReplayedLocs.Num() == ExpectedAddresses.Num());
		for (int32 Idx = 0; Idx < ReplayedLocs.Num(); ++Idx)
		{
			CHECK(ReplayedLocs[Idx].CasAddr == ExpectedAddresses[Idx]);
			CHECK(ReplayedLocs[Idx].CasMetadata.RelativeCreationTime == ExpectedDeltas[Idx]);
			CHECK(ReplayedLocs[Idx].CasMetadata.IsValid() == (ExpectedDeltas[Idx] != InvalidChunkCreationDelta));
		}
	}

	SECTION("ReplayBlockCreatedAndDeleted")
	{
		// Arrange
		const FCasBlockId ExpectedBlockId(42);

		// Act
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");

		FResult Result = FCasJournal::Create(JournalFile);
		CHECK(Result.HasValue());

		FCasJournal::FTransaction Tx = FCasJournal::Begin(EOnDemandInstallCasType::General, JournalFile);
		const int64 ExpectedTicks = FDateTime::UtcNow().GetTicks();
		Tx.BlockCreated(ExpectedBlockId, ExpectedTicks);
		Tx.BlockDeleted(ExpectedBlockId, ExpectedTicks);

		Result = FCasJournal::Commit(MoveTemp(Tx));
		CHECK(Result.HasValue());

		// Assert
		FCasBlockId CreatedBlockId;
		FCasBlockId DeletedBlockId;

		Result = FCasJournal::Replay(
			JournalFile,
			[&CreatedBlockId, &DeletedBlockId](const FCasJournal::FEntry& JournalEntry)
			{
				switch(JournalEntry.Type())
				{
				case FCasJournal::FEntry::EType::BlockCreated:
				{
					CreatedBlockId = JournalEntry.BlockOperation.BlockId;
					break;
				}
				case FCasJournal::FEntry::EType::BlockDeleted:
				{
					DeletedBlockId = JournalEntry.BlockOperation.BlockId;
					break;
				}
				default:
					CHECK(false);
					break;
				};

				return MakeValue();
			});

		CHECK(Result.HasValue());
		CHECK(CreatedBlockId == ExpectedBlockId);
		CHECK(DeletedBlockId == ExpectedBlockId);
	}

	SECTION("ReplayDedicatedBlockKeepsCurrentBlock")
	{
		// A dedicated block is written complete and must not displace the block still being appended to, otherwise a
		// crash mid-install would resume appending to the wrong block.
		const FCasBlockId CurrentBlockId(7);
		const FCasBlockId DedicatedBlockId(8);

		FScopedTemporaryDirectory _(TestBaseDir);
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");

		FResult Result = FCasJournal::Create(JournalFile);
		CHECK(Result.HasValue());

		const int64 Ticks = FDateTime::UtcNow().GetTicks();

		FCasJournal::FTransaction Tx = FCasJournal::Begin(EOnDemandInstallCasType::General, JournalFile);
		Tx.BlockCreated(CurrentBlockId, Ticks);
		Tx.BlockCreated(DedicatedBlockId, Ticks, FCasJournal::FEntry::EBlockFlags::None);
		Result = FCasJournal::Commit(MoveTemp(Tx));
		CHECK(Result.HasValue());

		// Assert - replay with the same shape the production handlers use
		FCasBlockId ReplayedCurrentBlockId;
		TArray<FCasBlockId> RegisteredBlockIds;

		Result = FCasJournal::Replay(
			JournalFile,
			[&ReplayedCurrentBlockId, &RegisteredBlockIds](const FCasJournal::FEntry& JournalEntry)
			{
				if (JournalEntry.Type() == FCasJournal::FEntry::EType::BlockCreated)
				{
					const FCasJournal::FEntry::FBlockOperation& Op = JournalEntry.BlockOperation;
					RegisteredBlockIds.Add(Op.BlockId);
					if (EnumHasAnyFlags(Op.Flags, FCasJournal::FEntry::EBlockFlags::CurrentBlock))
					{
						ReplayedCurrentBlockId = Op.BlockId;
					}
				}

				return MakeValue();
			});

		CHECK(Result.HasValue());
		CHECK(ReplayedCurrentBlockId == CurrentBlockId);

		// The dedicated block must still be registered, or Verify would delete it as an orphan
		CHECK(RegisteredBlockIds.Num() == 2);
		CHECK(RegisteredBlockIds.Contains(DedicatedBlockId));
	}

	SECTION("OutOfDateJournalIsDetected")
	{
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");

		// Missing journal is left to the replay error path rather than reported as out of date
		CHECK_FALSE(FCasJournal::IsOutOfDate(JournalFile));

		CHECK(FCasJournal::Create(JournalFile).HasValue());
		CHECK_FALSE(FCasJournal::IsOutOfDate(JournalFile));

		// Rewrite the header as the previous version, as an upgraded-over journal would have on disk
		{
			// Append keeps the existing contents, as Commit does, so only the header bytes are overwritten
			IPlatformFile& Ipf = FPlatformFileManager::Get().GetPlatformFile();
			FFileOpenResult OpenWriteResult(Ipf.OpenWrite(*JournalFile, IPhysicalPlatformFile::EOpenWriteFlags::Append));
			REQUIRE(OpenWriteResult.HasValue());

			TUniquePtr<IFileHandle> FileHandle = OpenWriteResult.StealValue();
			REQUIRE(FileHandle->Seek(0));

			FCasJournal::FHeader Header;
			FMemory::Memcpy(&Header.Magic, &FCasJournal::FHeader::MagicSequence, sizeof(FCasJournal::FHeader::MagicSequence));
			Header.Version = FCasJournal::EVersion::AddMetadata;
			CHECK(FileHandle->Write(reinterpret_cast<uint8*>(&Header), FCasJournal::FHeader::Size()));
		}

		CHECK(FCasJournal::IsOutOfDate(JournalFile));
	}

	SECTION("ReplayOfAnOlderJournalRestoresTheCurrentBlock")
	{
		// A journal written before EVersion::AddDedicatedBlock has a zero flag byte, which now reads as "not the
		// current block". Replay has to put CurrentBlock back or an upgraded build would come up with no block to
		// append to. This journal is still replayed on upgrade, by FromJournal inside AppendAndResetJournal.
		static_assert(sizeof(FCasJournal::FEntry) == 24, "Journal entries must stay 24 bytes");

		const FCasBlockId ExpectedBlockId(11);

		FScopedTemporaryDirectory _(TestBaseDir);
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");

		CHECK(FCasJournal::Create(JournalFile).HasValue());

		// An older build left a zero flag byte, so write the entry the same way rather than with today's default
		FCasJournal::FTransaction Tx = FCasJournal::Begin(EOnDemandInstallCasType::General, JournalFile);
		Tx.BlockCreated(ExpectedBlockId, FDateTime::UtcNow().GetTicks(), FCasJournal::FEntry::EBlockFlags::None);
		CHECK(FCasJournal::Commit(MoveTemp(Tx)).HasValue());

		// Age the header so replay applies the fixup
		{
			IPlatformFile& Ipf = FPlatformFileManager::Get().GetPlatformFile();
			FFileOpenResult OpenWriteResult(Ipf.OpenWrite(*JournalFile, IPhysicalPlatformFile::EOpenWriteFlags::Append));
			REQUIRE(OpenWriteResult.HasValue());

			TUniquePtr<IFileHandle> FileHandle = OpenWriteResult.StealValue();
			REQUIRE(FileHandle->Seek(0));

			FCasJournal::FHeader Header;
			FMemory::Memcpy(&Header.Magic, &FCasJournal::FHeader::MagicSequence, sizeof(FCasJournal::FHeader::MagicSequence));
			Header.Version = FCasJournal::EVersion::AddMetadata;
			CHECK(FileHandle->Write(reinterpret_cast<uint8*>(&Header), FCasJournal::FHeader::Size()));
		}

		FCasBlockId ReplayedCurrentBlockId;
		FResult Result = FCasJournal::Replay(
			JournalFile,
			[&ReplayedCurrentBlockId](const FCasJournal::FEntry& JournalEntry)
			{
				if (JournalEntry.Type() == FCasJournal::FEntry::EType::BlockCreated)
				{
					const FCasJournal::FEntry::FBlockOperation& Op = JournalEntry.BlockOperation;
					if (EnumHasAnyFlags(Op.Flags, FCasJournal::FEntry::EBlockFlags::CurrentBlock))
					{
						ReplayedCurrentBlockId = Op.BlockId;
					}
				}

				return MakeValue();
			});

		CHECK(Result.HasValue());
		CHECK(ReplayedCurrentBlockId == ExpectedBlockId);
	}
}

TEST_CASE("IoStore::OnDemand::InstallCache::Snapshot", "[IoStoreOnDemand][InstallCache]")
{
	const FString TestBaseDir = "TestTmpDir";

	SECTION("SaveLoadRoundtrip")
	{
		// Arrange
		FCasSnapshot ExpectedSnapshot;
		FCasSnapshot::FCasState& ExpectedCasState = ExpectedSnapshot.CasState.Emplace_GetRef();
		ExpectedCasState.CasType = EOnDemandInstallCasType::General;

		const int64 Now = FDateTime::UtcNow().GetTicks();

		for (uint32 Id = 1; Id <= 10; ++Id)
		{
			ExpectedCasState.Blocks.Add(FCasSnapshot::FBlock
			{
				.BlockId	= FCasBlockId(Id),
				.CreationTime = Now + 10 + Id
			});

			for (uint32 Idx = 1; Idx <= 10; ++Idx)
			{
				FCasAddr CasAddr = CreateCasTestAddr(Idx);
				FCasLocation Loc = FCasLocation
				{
					.BlockId		= FCasBlockId(Id),
					.BlockOffset	= Idx * 256
				};
				ExpectedCasState.ChunkLocations.Emplace(CasAddr, Loc);
			}
		}
		ExpectedCasState.CurrentBlockId = FCasBlockId(1);

		// Act
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString SnapshotFile = TestBaseDir / TEXT("test.snp");
		TResult<int64> Result = FCasSnapshot::Save(ExpectedSnapshot, SnapshotFile);
		CHECK(Result.HasValue());
		const FCasSnapshot Snapshot = FCasSnapshot::Load(SnapshotFile).StealValue();

		// Assert
		CHECK(Snapshot.CasState.Num() == ExpectedSnapshot.CasState.Num());

		const FCasSnapshot::FCasState& CasState = Snapshot.CasState[0];

		CHECK(CasState.CasType == ExpectedCasState.CasType);
		CHECK(CasState.Blocks.Num() == ExpectedCasState.Blocks.Num());
		for (int32 Idx = 0; Idx < CasState.Blocks.Num(); ++Idx)
		{
			CHECK(CasState.Blocks[Idx].BlockId == ExpectedCasState.Blocks[Idx].BlockId);
			CHECK(CasState.Blocks[Idx].CreationTime == ExpectedCasState.Blocks[Idx].CreationTime);
		}
		CHECK(CasState.ChunkLocations.Num() == ExpectedCasState.ChunkLocations.Num());
		for (int32 Idx = 0; Idx < CasState.ChunkLocations.Num(); ++Idx)
		{
			CHECK(CasState.ChunkLocations[Idx].Get<0>() == ExpectedCasState.ChunkLocations[Idx].Get<0>());
			CHECK(CasState.ChunkLocations[Idx].Get<1>() == ExpectedCasState.ChunkLocations[Idx].Get<1>());
		}
		CHECK(CasState.CurrentBlockId == ExpectedCasState.CurrentBlockId);
	}

	SECTION("SaveLoadMetadataRoundtrip")
	{
		// Arrange - populate the snapshot with chunk metadata for a subset of the chunks
		// to verify the metadata array is independent from ChunkLocations and survives
		// serialization untouched.
		FCasSnapshot ExpectedSnapshot;
		FCasSnapshot::FCasState& ExpectedCasState = ExpectedSnapshot.CasState.Emplace_GetRef();
		ExpectedCasState.CasType = EOnDemandInstallCasType::General;

		for (uint32 Idx = 1; Idx <= 16; ++Idx)
		{
			const FCasAddr CasAddr = CreateCasTestAddr(Idx);
			const FCasLocation Loc{ .BlockId = FCasBlockId(1), .BlockOffset = Idx * 256 };
			ExpectedCasState.ChunkLocations.Emplace(CasAddr, Loc);

			// Only every other chunk gets metadata to confirm partial coverage works.
			if ((Idx % 2) == 0)
			{
				FCasMetadata Metadata;
				Metadata.RelativeCreationTime = static_cast<int16>(Idx);
				ExpectedCasState.ChunkMetadata.Emplace(CasAddr, Metadata);
			}
		}
		ExpectedCasState.CurrentBlockId = FCasBlockId(1);

		// Act
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString SnapshotFile = TestBaseDir / TEXT("test.snp");
		TResult<int64> SaveResult = FCasSnapshot::Save(ExpectedSnapshot, SnapshotFile);
		CHECK(SaveResult.HasValue());
		const FCasSnapshot Snapshot = FCasSnapshot::Load(SnapshotFile).StealValue();

		// Assert
		REQUIRE(Snapshot.CasState.Num() == 1);
		const FCasSnapshot::FCasState& CasState = Snapshot.CasState[0];

		REQUIRE(CasState.ChunkMetadata.Num() == ExpectedCasState.ChunkMetadata.Num());
		for (int32 Idx = 0; Idx < CasState.ChunkMetadata.Num(); ++Idx)
		{
			CHECK(CasState.ChunkMetadata[Idx].Get<0>() == ExpectedCasState.ChunkMetadata[Idx].Get<0>());
			CHECK(CasState.ChunkMetadata[Idx].Get<1>().RelativeCreationTime
				== ExpectedCasState.ChunkMetadata[Idx].Get<1>().RelativeCreationTime);
			CHECK(CasState.ChunkMetadata[Idx].Get<1>().IsValid());
		}
	}

	SECTION("CreateFromJournal")
	{
		// Arrange
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");
		const FCasBlockId ExpectedCurrentBlockId(2);

		FResult Result = FCasJournal::Create(JournalFile);
		CHECK(Result.HasValue());

		FCasJournal::FTransaction Tx = FCasJournal::Begin(EOnDemandInstallCasType::General, JournalFile);

		const int64 Now = FDateTime::UtcNow().GetTicks();
		const int64 ExpectedCreationTicks = Now + 2;

		// Add a block and some chunk locations
		FCasBlockId Block1(1);
		Tx.BlockCreated(Block1, Now);
		for (int32 Idx = 1; Idx <= 10; ++Idx)
		{
			Tx.ChunkLocation(FCasLocation
			{
				.BlockId		= FCasBlockId(1),
				.BlockOffset	= 256
			},
			CreateCasTestAddr(uint64(Idx) << 32 | 1ull),
			FCasMetadata{});
		}

		// Remove the block and the corresponding chunk locations
		for (int32 Idx = 1; Idx <= 10; ++Idx)
		{
			Tx.ChunkLocation(FCasLocation::Invalid, CreateCasTestAddr(uint64(Idx) << 32 | 1ull), FCasMetadata{});
		}
		Tx.BlockDeleted(FCasBlockId(1), Now);

		// Add a second block and some chunk locations
		Tx.BlockCreated(ExpectedCurrentBlockId, ExpectedCreationTicks);
		for (int32 Idx = 1; Idx <= 10; ++Idx)
		{
			Tx.ChunkLocation(FCasLocation
			{
				.BlockId		= ExpectedCurrentBlockId,
				.BlockOffset	= uint32(Idx) * 256
			},
			CreateCasTestAddr(Idx),
			FCasMetadata{});
		}

		Result = FCasJournal::Commit(MoveTemp(Tx));
		CHECK(Result.HasValue());

		// Act
		TResult<FCasSnapshot> FromJournalResult = FCasSnapshot::FromJournal(JournalFile, FCasSnapshot());
		CHECK(FromJournalResult.HasValue());
		const FCasSnapshot Snapshot = FromJournalResult.StealValue();
		CHECK(Snapshot.CasState.Num() == 1);
		const FCasSnapshot::FCasState& CasState = Snapshot.CasState[0];
		CHECK(CasState.CasType == EOnDemandInstallCasType::General);

		// Assert
		CHECK(CasState.CurrentBlockId == ExpectedCurrentBlockId);
		CHECK(CasState.Blocks.Num() == 1);
		CHECK(CasState.Blocks[0].CreationTime == ExpectedCreationTicks);
		CHECK(CasState.ChunkLocations.Num() == 10);
		for (int32 Idx = 1; Idx < CasState.ChunkLocations.Num(); ++Idx)
		{
			const FCasAddr Addr = CreateCasTestAddr(Idx);
			const FCasSnapshot::FChunkLocation* Loc =
				Algo::FindByPredicate(
					CasState.ChunkLocations,
					[&Addr](const FCasSnapshot::FChunkLocation& L) { return L.Get<0>() == Addr; });
			CHECK(Loc != nullptr);
			if (Loc != nullptr)
			{
				CHECK(Loc->Get<1>().BlockId == ExpectedCurrentBlockId);
				CHECK(Loc->Get<1>().BlockOffset == uint32(Idx) * 256);
			}
		}
	}

	SECTION("CreateFromJournalWithAllCasTypes")
	{
		// Arrange
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");
		const FString SnapshotFile = TestBaseDir / TEXT("test.snp");
		const int64 Now = FDateTime::UtcNow().GetTicks();

		FResult Result = FCasJournal::Create(JournalFile);
		CHECK(Result.HasValue());

		for (EOnDemandInstallCasType CasType : TEnumRange<EOnDemandInstallCasType>())
		{
			const uint32 CasIndex = uint32(CasType);
			FCasJournal::FTransaction Tx = FCasJournal::Begin(CasType, JournalFile);
			Tx.BlockCreated(FCasBlockId(CasIndex + 1), Now + CasIndex);
			for (uint32 Idx = 1; Idx <= 4; ++Idx)
			{
				Tx.ChunkLocation(FCasLocation
				{
					.BlockId		= FCasBlockId(CasIndex + 1),
					.BlockOffset	= Idx * 256
				},
				CreateCasTestAddr(uint64(CasIndex) << 32 | Idx),
				FCasMetadata{});
			}
			Result = FCasJournal::Commit(MoveTemp(Tx));
			CHECK(Result.HasValue());
		}

		// Act
		TResult<FCasSnapshot> FromJournalResult = FCasSnapshot::FromJournal(JournalFile, FCasSnapshot());
		REQUIRE(FromJournalResult.HasValue());
		TResult<int64> SaveResult = FCasSnapshot::Save(FromJournalResult.GetValue(), SnapshotFile);
		CHECK(SaveResult.HasValue());
		const FCasSnapshot Snapshot = FCasSnapshot::Load(SnapshotFile).StealValue();

		// Assert
		REQUIRE(Snapshot.CasState.Num() == EOnDemandInstallCasType::Count);
		for (EOnDemandInstallCasType CasType : TEnumRange<EOnDemandInstallCasType>())
		{
			const uint32 CasIndex = uint32(CasType);
			const FCasSnapshot::FCasState* CasState = Algo::FindBy(Snapshot.CasState, CasType, &FCasSnapshot::FCasState::CasType);
			REQUIRE(CasState != nullptr);
			CHECK(CasState->CurrentBlockId == FCasBlockId(CasIndex + 1));
			REQUIRE(CasState->Blocks.Num() == 1);
			CHECK(CasState->Blocks[0].CreationTime == Now + CasIndex);
			REQUIRE(CasState->ChunkLocations.Num() == 4);
			for (const FCasSnapshot::FChunkLocation& ChunkLocation : CasState->ChunkLocations)
			{
				CHECK(ChunkLocation.Get<1>().BlockId == FCasBlockId(CasIndex + 1));
			}
		}
	}

	SECTION("InvalidCasTypeInJournalIsRejected")
	{
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");

		FResult Result = FCasJournal::Create(JournalFile);
		CHECK(Result.HasValue());

		FCasJournal::FTransaction Tx = FCasJournal::Begin(static_cast<EOnDemandInstallCasType>(EOnDemandInstallCasType::Count), JournalFile);
		Tx.BlockCreated(FCasBlockId(1), FDateTime::UtcNow().GetTicks());
		Result = FCasJournal::Commit(MoveTemp(Tx));
		CHECK(Result.HasValue());

		TResult<FCasSnapshot> FromJournalResult = FCasSnapshot::FromJournal(JournalFile, FCasSnapshot());
		CHECK(FromJournalResult.HasError());
	}

	SECTION("InvalidCasTypeInSnapshotIsRejected")
	{
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString SnapshotFile = TestBaseDir / TEXT("test.snp");

		FCasSnapshot InvalidSnapshot;
		FCasSnapshot::FCasState& InvalidCasState = InvalidSnapshot.CasState.Emplace_GetRef();
		InvalidCasState.CasType = EOnDemandInstallCasType::None;
		InvalidCasState.CurrentBlockId = FCasBlockId(1);

		TResult<int64> SaveResult = FCasSnapshot::Save(InvalidSnapshot, SnapshotFile);
		CHECK(SaveResult.HasValue());

		TResult<FCasSnapshot> LoadResult = FCasSnapshot::Load(SnapshotFile);
		CHECK(LoadResult.HasError());
	}

	SECTION("DiskQuotaRoundtrip")
	{
		// Arrange
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");
		const FString SnapshotFile = TestBaseDir / TEXT("test.snp");

		FResult Result = FCasJournal::Create(JournalFile);
		CHECK(Result.HasValue());

		{
			FCasJournal::FTransaction Tx = FCasJournal::Begin(EOnDemandInstallCasType::GfpSharedCache, JournalFile);
			Tx.BlockCreated(FCasBlockId(1), FDateTime::UtcNow().GetTicks());
			Tx.DiskQuota(2ull << 30);
			Tx.DiskQuota(3ull << 30);
			Result = FCasJournal::Commit(MoveTemp(Tx));
			CHECK(Result.HasValue());
		}
		{
			FCasJournal::FTransaction Tx = FCasJournal::Begin(EOnDemandInstallCasType::General, JournalFile);
			Tx.BlockCreated(FCasBlockId(1), FDateTime::UtcNow().GetTicks());
			Result = FCasJournal::Commit(MoveTemp(Tx));
			CHECK(Result.HasValue());
		}

		// Act
		TResult<FCasSnapshot> FromJournalResult = FCasSnapshot::FromJournal(JournalFile, FCasSnapshot());
		REQUIRE(FromJournalResult.HasValue());
		TResult<int64> SaveResult = FCasSnapshot::Save(FromJournalResult.GetValue(), SnapshotFile);
		CHECK(SaveResult.HasValue());
		FCasSnapshot Snapshot = FCasSnapshot::Load(SnapshotFile).StealValue();

		// Assert
		const FCasSnapshot::FCasState* SharedState = Algo::FindBy(Snapshot.CasState, EOnDemandInstallCasType::GfpSharedCache, &FCasSnapshot::FCasState::CasType);
		const FCasSnapshot::FCasState* GeneralState = Algo::FindBy(Snapshot.CasState, EOnDemandInstallCasType::General, &FCasSnapshot::FCasState::CasType);
		REQUIRE(SharedState != nullptr);
		REQUIRE(GeneralState != nullptr);
		CHECK(SharedState->DiskQuota == (3ull << 30));
		CHECK(GeneralState->DiskQuota == 0);

		// A journal without a quota entry keeps the quota from the base snapshot
		Result = FCasJournal::Create(JournalFile);
		CHECK(Result.HasValue());
		FromJournalResult = FCasSnapshot::FromJournal(JournalFile, MoveTemp(Snapshot));
		REQUIRE(FromJournalResult.HasValue());
		SharedState = Algo::FindBy(FromJournalResult.GetValue().CasState, EOnDemandInstallCasType::GfpSharedCache, &FCasSnapshot::FCasState::CasType);
		REQUIRE(SharedState != nullptr);
		CHECK(SharedState->DiskQuota == (3ull << 30));
	}

	SECTION("BuildVersionRoundtrip")
	{
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");
		const FString SnapshotFile = TestBaseDir / TEXT("test.snp");

		REQUIRE(FCasJournal::Create(JournalFile).HasValue());
		{
			FCasJournal::FTransaction Tx = FCasJournal::Begin(EOnDemandInstallCasType::GfpSharedCache, JournalFile);
			Tx.BlockCreated(FCasBlockId(1), FDateTime::UtcNow().GetTicks());
			Tx.BuildVersion(7);
			Tx.BuildVersion(8);
			REQUIRE(FCasJournal::Commit(MoveTemp(Tx)).HasValue());
		}
		{
			FCasJournal::FTransaction Tx = FCasJournal::Begin(EOnDemandInstallCasType::General, JournalFile);
			Tx.BlockCreated(FCasBlockId(1), FDateTime::UtcNow().GetTicks());
			REQUIRE(FCasJournal::Commit(MoveTemp(Tx)).HasValue());
		}

		TResult<FCasSnapshot> FromJournalResult = FCasSnapshot::FromJournal(JournalFile, FCasSnapshot());
		REQUIRE(FromJournalResult.HasValue());
		REQUIRE(FCasSnapshot::Save(FromJournalResult.GetValue(), SnapshotFile).HasValue());
		FCasSnapshot Snapshot = FCasSnapshot::Load(SnapshotFile).StealValue();

		const FCasSnapshot::FCasState* SharedState = Algo::FindBy(Snapshot.CasState, EOnDemandInstallCasType::GfpSharedCache, &FCasSnapshot::FCasState::CasType);
		const FCasSnapshot::FCasState* GeneralState = Algo::FindBy(Snapshot.CasState, EOnDemandInstallCasType::General, &FCasSnapshot::FCasState::CasType);
		REQUIRE(SharedState != nullptr);
		REQUIRE(GeneralState != nullptr);
		CHECK(SharedState->BuildVersion == 8);
		CHECK(GeneralState->BuildVersion == 0);

		// A journal without a build version keeps the one from the base snapshot
		REQUIRE(FCasJournal::Create(JournalFile).HasValue());
		FromJournalResult = FCasSnapshot::FromJournal(JournalFile, MoveTemp(Snapshot));
		REQUIRE(FromJournalResult.HasValue());
		SharedState = Algo::FindBy(FromJournalResult.GetValue().CasState, EOnDemandInstallCasType::GfpSharedCache, &FCasSnapshot::FCasState::CasType);
		REQUIRE(SharedState != nullptr);
		CHECK(SharedState->BuildVersion == 8);
	}

	SECTION("CreateFromJournalWithMetadata")
	{
		// Arrange - write chunks to two blocks where every other chunk has valid metadata,
		// then remove the first block entirely. The snapshot should:
		//   * Carry metadata only for the chunks that had valid metadata in the surviving block.
		//   * Drop metadata for any chunk that was removed by a subsequent Invalid ChunkLocation entry.
		FScopedTemporaryDirectory _(TestBaseDir);
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");
		FResult Result = FCasJournal::Create(JournalFile);
		CHECK(Result.HasValue());

		FCasJournal::FTransaction Tx = FCasJournal::Begin(EOnDemandInstallCasType::General, JournalFile);

		const int64 Now = FDateTime::UtcNow().GetTicks();
		const FCasBlockId RemovedBlockId(1);
		const FCasBlockId SurvivingBlockId(2);

		// Block 1: every chunk gets valid metadata, then the whole block is removed.
		Tx.BlockCreated(RemovedBlockId, Now);
		for (int32 Idx = 1; Idx <= 8; ++Idx)
		{
			FCasMetadata Metadata;
			Metadata.RelativeCreationTime = static_cast<int16>(100 + Idx);
			Tx.ChunkLocation(
				FCasLocation{ .BlockId = RemovedBlockId, .BlockOffset = uint32(Idx) * 256 },
				CreateCasTestAddr(uint64(Idx) << 32 | 1ull),
				Metadata);
		}
		// Tombstone each chunk with whatever metadata we last had - FromJournal drops the
		// metadata when the location becomes Invalid regardless of the metadata it carries.
		for (int32 Idx = 1; Idx <= 8; ++Idx)
		{
			FCasMetadata Metadata;
			Metadata.RelativeCreationTime = static_cast<int16>(100 + Idx);
			Tx.ChunkLocation(FCasLocation::Invalid, CreateCasTestAddr(uint64(Idx) << 32 | 1ull), Metadata);
		}
		Tx.BlockDeleted(RemovedBlockId, Now);

		// Block 2: every other chunk gets valid metadata.
		Tx.BlockCreated(SurvivingBlockId, Now + 1);
		TMap<FCasAddr, int16> ExpectedDeltaByAddr;
		for (int32 Idx = 1; Idx <= 10; ++Idx)
		{
			const FCasAddr CasAddr = CreateCasTestAddr(Idx);
			FCasMetadata Metadata;
			if ((Idx % 2) == 0)
			{
				Metadata.RelativeCreationTime = static_cast<int16>(Idx);
				ExpectedDeltaByAddr.Add(CasAddr, Metadata.RelativeCreationTime);
			}
			Tx.ChunkLocation(
				FCasLocation{ .BlockId = SurvivingBlockId, .BlockOffset = uint32(Idx) * 256 },
				CasAddr,
				Metadata);
		}

		Result = FCasJournal::Commit(MoveTemp(Tx));
		CHECK(Result.HasValue());

		// Act
		TResult<FCasSnapshot> FromJournalResult = FCasSnapshot::FromJournal(JournalFile, FCasSnapshot());
		CHECK(FromJournalResult.HasValue());
		const FCasSnapshot Snapshot = FromJournalResult.StealValue();

		// Assert
		REQUIRE(Snapshot.CasState.Num() == 1);
		const FCasSnapshot::FCasState& CasState = Snapshot.CasState[0];

		// Removed-block metadata must not have leaked through.
		REQUIRE(CasState.ChunkMetadata.Num() == ExpectedDeltaByAddr.Num());
		for (const FCasSnapshot::FChunkMetadata& Entry : CasState.ChunkMetadata)
		{
			const int16* ExpectedDelta = ExpectedDeltaByAddr.Find(Entry.Get<0>());
			REQUIRE(ExpectedDelta != nullptr);
			CHECK(Entry.Get<1>().RelativeCreationTime == *ExpectedDelta);
			CHECK(Entry.Get<1>().IsValid());
		}
	}

	SECTION("AppendJournal")
	{
		// Arrange
		FCasSnapshot ExpectedSnapshot;
		FCasSnapshot::FCasState& ExpectedCasState = ExpectedSnapshot.CasState.Emplace_GetRef();
		ExpectedCasState.CasType = EOnDemandInstallCasType::General;

		const int64 Now = FDateTime::UtcNow().GetTicks();

		for (uint32 Id = 1; Id <= 10; ++Id)
		{
			ExpectedCasState.Blocks.Add(FCasSnapshot::FBlock
			{
				.BlockId = FCasBlockId(Id),
				.CreationTime = Now + 10 + Id
			});

			for (uint32 Idx = 1; Idx <= 10; ++Idx)
			{
				FCasAddr CasAddr = CreateCasTestAddr(uint64(Id * 10 + Idx));
				FCasLocation Loc = FCasLocation
				{
					.BlockId = FCasBlockId(Id),
					.BlockOffset = Idx * 256
				};
				ExpectedCasState.ChunkLocations.Emplace(CasAddr, Loc);
			}
		}
		ExpectedCasState.CurrentBlockId = FCasBlockId(1);

		FScopedTemporaryDirectory _(TestBaseDir);
		const FString SnapshotFile = TestBaseDir / TEXT("test.snp");
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");

		TResult<int64> SaveSnapResult = FCasSnapshot::Save(ExpectedSnapshot, SnapshotFile);
		CHECK(SaveSnapResult.HasValue());

		FResult Result = FCasJournal::Create(JournalFile);
		CHECK(Result.HasValue());

		FCasJournal::FTransaction Tx = FCasJournal::Begin(EOnDemandInstallCasType::General, JournalFile);

		// Add a block and some chunk locations
		FCasBlockId Block11(11);
		const int64 ExpectedBlock11CreationTicks = Now + 100;
		Tx.BlockCreated(Block11, ExpectedBlock11CreationTicks);
		for (uint32 Idx = 1; Idx <= 10; ++Idx)
		{
			Tx.ChunkLocation(FCasLocation
			{
				.BlockId = Block11,
				.BlockOffset = Idx * 256
			},
			CreateCasTestAddr(uint64(110 + Idx)),
			FCasMetadata{});
		}

		Result = FCasJournal::Commit(MoveTemp(Tx));
		CHECK(Result.HasValue());

		// Act
		TResult<int64> AppendResult = FCasSnapshot::AppendAndResetJournal(SnapshotFile, JournalFile);
		CHECK(AppendResult.HasValue());

		TResult<FCasSnapshot> LoadSnapResult = FCasSnapshot::Load(SnapshotFile);
		CHECK(LoadSnapResult.HasValue());
		const FCasSnapshot Snapshot = LoadSnapResult.StealValue();
		CHECK(Snapshot.CasState.Num() == ExpectedSnapshot.CasState.Num());
		const FCasSnapshot::FCasState& CasState = Snapshot.CasState[0];
		CHECK(CasState.CasType == EOnDemandInstallCasType::General);

		// Assert
		CHECK(CasState.Blocks.Num() == ExpectedCasState.Blocks.Num() + 1);
		for (int32 Idx = 0; Idx < ExpectedCasState.Blocks.Num(); ++Idx)
		{
			CHECK(CasState.Blocks[Idx].BlockId == ExpectedCasState.Blocks[Idx].BlockId);
			CHECK(CasState.Blocks[Idx].CreationTime == ExpectedCasState.Blocks[Idx].CreationTime);
		}
		CHECK(CasState.ChunkLocations.Num() == ExpectedCasState.ChunkLocations.Num() + 10);
		for (int32 Idx = 0; Idx < ExpectedCasState.ChunkLocations.Num(); ++Idx)
		{
			CHECK(CasState.ChunkLocations[Idx].Get<0>() == ExpectedCasState.ChunkLocations[Idx].Get<0>());
			CHECK(CasState.ChunkLocations[Idx].Get<1>() == ExpectedCasState.ChunkLocations[Idx].Get<1>());
		}

		CHECK(CasState.CurrentBlockId == Block11);

		CHECK(CasState.Blocks[10].BlockId == Block11);
		// Block creation time is the explicit Tx.BlockCreated timestamp.
		CHECK(CasState.Blocks[10].CreationTime == ExpectedBlock11CreationTicks);

		for (int32 Idx = 0; Idx < 10; ++Idx)
		{
			const int32 ExpectIdx = ExpectedCasState.ChunkLocations.Num() + Idx;

			FCasAddr ExpectAddr = CreateCasTestAddr(111 + Idx);

			FCasLocation ExpectLoc
			{
				.BlockId = FCasBlockId(11),
				.BlockOffset = (Idx + 1) * 256u
			};

			CHECK(CasState.ChunkLocations[ExpectIdx].Get<0>() == ExpectAddr);
			CHECK(CasState.ChunkLocations[ExpectIdx].Get<1>() == ExpectLoc);
		}
	}

	SECTION("AppendJournalWithMetadata")
	{
		// Arrange - seed a snapshot with existing chunk metadata, then append a journal
		// whose chunks also carry metadata. The combined snapshot must hold both sets,
		// and chunks that the appended journal tombstones must lose their metadata.
		FCasSnapshot ExpectedSnapshot;
		FCasSnapshot::FCasState& ExpectedCasState = ExpectedSnapshot.CasState.Emplace_GetRef();
		ExpectedCasState.CasType = EOnDemandInstallCasType::General;

		const int64 Now = FDateTime::UtcNow().GetTicks();
		const FCasBlockId SeedBlockId(1);
		ExpectedCasState.Blocks.Add(FCasSnapshot::FBlock
		{
			.BlockId		= SeedBlockId,
			.CreationTime	= Now
		});
		ExpectedCasState.CurrentBlockId = SeedBlockId;

		// The chunk that the appended journal will tombstone - we expect its metadata to be dropped.
		const FCasAddr TombstonedAddr = CreateCasTestAddr(0xDEADBEEFull);
		ExpectedCasState.ChunkLocations.Emplace(
			TombstonedAddr,
			FCasLocation{ .BlockId = SeedBlockId, .BlockOffset = 0 });
		ExpectedCasState.ChunkMetadata.Emplace(TombstonedAddr, FCasMetadata{ .RelativeCreationTime = 7 });

		// Surviving seed chunks - these should keep their metadata.
		TMap<FCasAddr, int16> ExpectedDeltaByAddr;
		for (uint32 Idx = 1; Idx <= 4; ++Idx)
		{
			const FCasAddr CasAddr = CreateCasTestAddr(uint64(Idx));
			ExpectedCasState.ChunkLocations.Emplace(
				CasAddr,
				FCasLocation{ .BlockId = SeedBlockId, .BlockOffset = Idx * 256 });
			const int16 Delta = static_cast<int16>(Idx);
			ExpectedCasState.ChunkMetadata.Emplace(CasAddr, FCasMetadata{ .RelativeCreationTime = Delta });
			ExpectedDeltaByAddr.Add(CasAddr, Delta);
		}

		FScopedTemporaryDirectory _(TestBaseDir);
		const FString SnapshotFile = TestBaseDir / TEXT("test.snp");
		const FString JournalFile = TestBaseDir / TEXT("test.jrn");

		TResult<int64> SaveSnapResult = FCasSnapshot::Save(ExpectedSnapshot, SnapshotFile);
		CHECK(SaveSnapResult.HasValue());

		FResult Result = FCasJournal::Create(JournalFile);
		CHECK(Result.HasValue());

		FCasJournal::FTransaction Tx = FCasJournal::Begin(EOnDemandInstallCasType::General, JournalFile);

		// Append: tombstone the marked chunk, add a new block whose chunks have fresh metadata.
		Tx.ChunkLocation(FCasLocation::Invalid, TombstonedAddr, FCasMetadata{});

		const FCasBlockId AppendedBlockId(11);
		Tx.BlockCreated(AppendedBlockId, Now + 100);
		for (uint32 Idx = 1; Idx <= 4; ++Idx)
		{
			const FCasAddr CasAddr = CreateCasTestAddr(uint64(200 + Idx));
			const int16 Delta = static_cast<int16>(200 + Idx);
			Tx.ChunkLocation(
				FCasLocation{ .BlockId = AppendedBlockId, .BlockOffset = Idx * 256 },
				CasAddr,
				FCasMetadata{ .RelativeCreationTime = Delta });
			ExpectedDeltaByAddr.Add(CasAddr, Delta);
		}

		Result = FCasJournal::Commit(MoveTemp(Tx));
		CHECK(Result.HasValue());

		// Act
		TResult<int64> AppendResult = FCasSnapshot::AppendAndResetJournal(SnapshotFile, JournalFile);
		CHECK(AppendResult.HasValue());

		const FCasSnapshot Snapshot = FCasSnapshot::Load(SnapshotFile).StealValue();
		REQUIRE(Snapshot.CasState.Num() == 1);
		const FCasSnapshot::FCasState& CasState = Snapshot.CasState[0];

		// Assert - metadata for surviving + appended chunks is present, tombstoned entry is gone.
		REQUIRE(CasState.ChunkMetadata.Num() == ExpectedDeltaByAddr.Num());
		for (const FCasSnapshot::FChunkMetadata& Entry : CasState.ChunkMetadata)
		{
			const FCasAddr& Addr = Entry.Get<0>();
			CHECK(Addr != TombstonedAddr);
			const int16* ExpectedDelta = ExpectedDeltaByAddr.Find(Addr);
			REQUIRE(ExpectedDelta != nullptr);
			CHECK(Entry.Get<1>().RelativeCreationTime == *ExpectedDelta);
			CHECK(Entry.Get<1>().IsValid());
		}
	}
}

TEST_CASE("IoStore::OnDemand::InstallCache::CasBlockSizeConfig", "[IoStoreOnDemand][InstallCache]")
{
	constexpr uint64 MinSupportedBlockSize = 1ull << 20;
	constexpr uint64 MaxSupportedBlockSize = 256ull << 20;

	FCas Cas(EOnDemandInstallCasType::General);

	SECTION("DefaultsAreAccepted")
	{
		CHECK(Cas.Configure(FOnDemandInstallCasConfig{}).HasValue());
	}

	SECTION("GfpCacheBlockSizesAreAccepted")
	{
		FCas GfpCas(EOnDemandInstallCasType::GfpCache);
		FOnDemandInstallCasConfig Config;
		Config.Type = EOnDemandInstallCasType::GfpCache;
		Config.MinBlockSize = 32ull << 20;
		Config.MaxBlockSize = 64ull << 20;
		REQUIRE(GfpCas.Configure(Config).HasValue());
		CHECK(GfpCas.GetMinBlockSize() == Config.MinBlockSize);
		CHECK(GfpCas.GetMaxBlockSize() == Config.MaxBlockSize);
	}

	SECTION("SupportedRangeBoundsAreAccepted")
	{
		FOnDemandInstallCasConfig Config;
		Config.MinBlockSize = MinSupportedBlockSize;
		Config.MaxBlockSize = MinSupportedBlockSize;
		CHECK(Cas.Configure(Config).HasValue());

		Config.MaxBlockSize = MaxSupportedBlockSize;
		CHECK(Cas.Configure(Config).HasValue());
	}

	SECTION("BlockSizeBelowSupportedMinimumIsRejected")
	{
		// A unitless "64" parses as 64 bytes rather than 64 MB, which no chunk would fit in.
		FOnDemandInstallCasConfig Config;
		Config.MinBlockSize = 0;
		Config.MaxBlockSize = 64;
		CHECK(Cas.Configure(Config).HasError());

		Config.MaxBlockSize = MinSupportedBlockSize - 1;
		CHECK(Cas.Configure(Config).HasError());
	}

	SECTION("BlockSizeAboveSupportedMaximumIsRejected")
	{
		FOnDemandInstallCasConfig Config;
		Config.MaxBlockSize = MaxSupportedBlockSize + 1;
		CHECK(Cas.Configure(Config).HasError());
	}

	SECTION("MinBlockSizeGreaterThanMaxIsRejected")
	{
		FOnDemandInstallCasConfig Config;
		Config.MinBlockSize = 8ull << 20;
		Config.MaxBlockSize = 4ull << 20;
		CHECK(Cas.Configure(Config).HasError());
	}
}

TEST_CASE("IoStore::OnDemand::InstallCache::CasBlockPacking", "[IoStoreOnDemand][InstallCache]")
{
	constexpr uint64 MaxBlockSize = 32ull << 20;

	// Matches the FOnDemandInstallCasConfig::MinBlockSize default.
	constexpr uint64 MinBlockSize = 32ull << 19;

	// Candidate chunk sizes.
	constexpr uint64 TinyChunk = 2;
	constexpr uint64 SmallChunk = 64ull << 10;
	constexpr uint64 HalfBlockChunk = MaxBlockSize / 2;
	constexpr uint64 BlockSizedChunk = MaxBlockSize;
	constexpr uint64 OversizedChunk = MaxBlockSize + 1;

	// Bytes already committed to the destination block.
	constexpr uint64 EmptyBlock = 0;
	constexpr uint64 PartiallyFilledBlock = 4ull << 20;
	constexpr uint64 HalfFilledBlock = MaxBlockSize / 2;
	constexpr uint64 FullBlock = MaxBlockSize;
	constexpr uint64 BlockWithRoomForTinyChunk = MaxBlockSize - TinyChunk;
	constexpr uint64 BlockTooFullForTinyChunk = BlockWithRoomForTinyChunk + 1;

	SECTION("EmptyBlockAlwaysAcceptsChunk")
	{
		CHECK_FALSE(ShouldStartNewCasBlock(EmptyBlock, SmallChunk, MaxBlockSize));
		CHECK_FALSE(ShouldStartNewCasBlock(EmptyBlock, BlockSizedChunk, MaxBlockSize));

		// A chunk bigger than a whole block gets a block of its own instead of being unwritable.
		CHECK_FALSE(ShouldStartNewCasBlock(EmptyBlock, OversizedChunk, MaxBlockSize));
	}

	SECTION("StagedChunksCountTowardsTheBlock")
	{
		// Chunks staged by the current flush occupy the block exactly as bytes appended by an earlier one do,
		// so the cap holds even on a freshly created block and a large flush spills over into a new one.
		CHECK(ShouldStartNewCasBlock(PartiallyFilledBlock, BlockSizedChunk, MaxBlockSize));
		CHECK(ShouldStartNewCasBlock(FullBlock, SmallChunk, MaxBlockSize));
	}

	SECTION("AppendedBlockIsCapped")
	{
		CHECK(ShouldStartNewCasBlock(BlockTooFullForTinyChunk, TinyChunk, MaxBlockSize));
		CHECK_FALSE(ShouldStartNewCasBlock(BlockWithRoomForTinyChunk, TinyChunk, MaxBlockSize));
	}

	SECTION("ExactFitStaysInBlock")
	{
		CHECK_FALSE(ShouldStartNewCasBlock(HalfFilledBlock, HalfBlockChunk, MaxBlockSize));
	}

	SECTION("ChunkOfAtLeastAMinimumBlockGetsADedicatedBlock")
	{
		CHECK(ShouldUseDedicatedCasBlock(HalfBlockChunk, MinBlockSize));
		CHECK(ShouldUseDedicatedCasBlock(BlockSizedChunk, MinBlockSize));

		CHECK_FALSE(ShouldUseDedicatedCasBlock(SmallChunk, MinBlockSize));
		CHECK_FALSE(ShouldUseDedicatedCasBlock(TinyChunk, MinBlockSize));
	}

	SECTION("OversizedChunkAlwaysGetsADedicatedBlock")
	{
		CHECK(ShouldUseDedicatedCasBlock(OversizedChunk, MinBlockSize));
		CHECK(ShouldUseDedicatedCasBlock(OversizedChunk, MaxBlockSize));
	}

	SECTION("ZeroMinBlockSizeDisablesDedicatedBlocks")
	{
		// Zero also disables the small-block defrag rule, so neither behaviour fires
		CHECK_FALSE(ShouldUseDedicatedCasBlock(OversizedChunk, 0));
		CHECK_FALSE(ShouldUseDedicatedCasBlock(TinyChunk, 0));
	}

	SECTION("ThresholdBoundaryIsInclusive")
	{
		CHECK(ShouldUseDedicatedCasBlock(MinBlockSize, MinBlockSize));
		CHECK_FALSE(ShouldUseDedicatedCasBlock(MinBlockSize - 1, MinBlockSize));
	}

	SECTION("DedicatedBlockIsNeverASmallBlockDefragCandidate")
	{
		// A dedicated block holds exactly its chunk, so the block's FileSize is the chunk size. Keying the decision
		// off MinBlockSize is what guarantees defrag's FileSize < MinBlockSize rule can never pick it straight back
		// up and consolidate away the block we just chose to create.
		for (const uint64 ChunkSize : { MinBlockSize, HalfBlockChunk, BlockSizedChunk, OversizedChunk })
		{
			CHECK(ShouldUseDedicatedCasBlock(ChunkSize, MinBlockSize));
			CHECK_FALSE(ChunkSize < MinBlockSize);
		}
	}

	SECTION("PredicatesComposeAsThePackingLoopUsesThem")
	{
		// The packing loop only consults ShouldUseDedicatedCasBlock once the chunk has failed to fit, so a chunk that
		// still fits must never be diverted to a block of its own however large it is.
		CHECK_FALSE(ShouldStartNewCasBlock(EmptyBlock, BlockSizedChunk, MaxBlockSize));

		// A large chunk that does not fit takes a dedicated block, a small one seals the block instead.
		CHECK(ShouldStartNewCasBlock(PartiallyFilledBlock, BlockSizedChunk, MaxBlockSize));
		CHECK(ShouldUseDedicatedCasBlock(BlockSizedChunk, MinBlockSize));

		CHECK(ShouldStartNewCasBlock(FullBlock, SmallChunk, MaxBlockSize));
		CHECK_FALSE(ShouldUseDedicatedCasBlock(SmallChunk, MinBlockSize));
	}
}

TEST_CASE("IoStore::OnDemand::InstallCache::ErrorHandling", "[IoStoreOnDemand][InstallCache]")
{
	using namespace UE::UnifiedError;
	using namespace UE::IoStore::OnDemand;

	SECTION("YesWeNeedToTestSerializeErrorDetailsToCbToMakeSureTheGameDoesNotCrashAtRuntime")
	{
		FResult Result = MakeCasError<void>(
			EOnDemandInstallCasType::General, ECasErrorCode::InitializeFailed, EIoErrorCode::DeleteError, TEXT("Test Message"));
		UE_LOGFMT(LogIoStoreOnDemand, Display, "{Error}", Result.GetError());

		{
			FError Error = InstallCacheFlushError().PushErrorContext(FInstallCacheErrorContext{}, EDetailFilter::All);
			UE_LOGFMT(LogIoStoreOnDemand, Display, "{Short}", Error.GetModuleIdAndErrorCodeString());
			UE_LOGFMT(LogIoStoreOnDemand, Display, "{Error}", Error);
		}
		{
			FError Error = InstallCachePurgeError(FInstallCacheErrorState{}).PushErrorContext(FInstallCacheErrorContext{}, EDetailFilter::All);
			UE_LOGFMT(LogIoStoreOnDemand, Display, "{Error}", Error);
		}
	}
}


/** Reaches into a cache for tests that need more than the IOnDemandInstallCache interface */
struct FOnDemandInstallCacheTestAccess
{
	static FOnDemandInstallCache::FCacheState& GetCacheState(IOnDemandInstallCache& Cache, EOnDemandInstallCasType CasType)
	{
		FOnDemandInstallCache::FCacheState* CacheState = static_cast<FOnDemandInstallCache&>(Cache).GetCacheState(CasType);
		check(CacheState);
		return *CacheState;
	}

	/** Compact as a prune would if the chunks in Kept were the only ones in mounted containers */
	static FResult Compact(IOnDemandInstallCache& Cache, EOnDemandInstallCasType CasType, TConstArrayView<FCasAddr> Kept, uint64& OutFreedBytes, uint64& OutRewrittenBytes)
	{
		FOnDemandInstallCache::FCacheState& CacheState = GetCacheState(Cache, CasType);

		FOnDemandInstallCache::FLiveBlockMap LiveBlocks;
		for (const FCasAddr& ChunkAddr : Kept)
		{
			FCasMetadata ChunkMetadata;
			const FCasLocation Loc = CacheState.Cas.FindChunk(ChunkAddr, ChunkMetadata);
			check(Loc.IsValid());

			const uint32 DiskSize = IntCastChecked<uint32>(ReadChunk(Cache, CasType, ChunkAddr).GetSize());
			FOnDemandInstallCache::FLiveBlock& LiveBlock = LiveBlocks.FindOrAdd(Loc.BlockId);
			LiveBlock.Chunks.Add({ .Hash = ChunkAddr, .BlockOffset = Loc.BlockOffset, .DiskSize = DiskSize });
			if (CacheState.Cas.IsChunkCreationTimeEnabled())
			{
				LiveBlock.ChunkMetadata.Add(ChunkMetadata);
			}
			LiveBlock.LiveSize += DiskSize;
		}

		TUniqueLock Lock(CacheState.PurgeDefragMutex);
		const double MinStaleRatio = 0.0;
		return static_cast<FOnDemandInstallCache&>(Cache).Compact(CacheState, LiveBlocks, MinStaleRatio, OutFreedBytes, OutRewrittenBytes);
	}

	static FCasLocation FindChunk(IOnDemandInstallCache& Cache, EOnDemandInstallCasType CasType, const FCasAddr& ChunkAddr)
	{
		return GetCacheState(Cache, CasType).Cas.FindChunk(ChunkAddr);
	}

	static int64 GetBlockCreationTime(IOnDemandInstallCache& Cache, EOnDemandInstallCasType CasType, FCasBlockId BlockId)
	{
		return GetCacheState(Cache, CasType).Cas.GetBlockCreationUtcTicks(BlockId);
	}

	static FCasBlockId GetCurrentBlock(IOnDemandInstallCache& Cache, EOnDemandInstallCasType CasType)
	{
		return GetCacheState(Cache, CasType).CurrentBlock;
	}

	/** The chunk's bytes, up to the next chunk in its block. Tests write chunks of one size, so that is the chunk. */
	static FIoBuffer ReadChunk(IOnDemandInstallCache& Cache, EOnDemandInstallCasType CasType, const FCasAddr& ChunkAddr, uint64 ChunkSize = 0)
	{
		FCas& Cas = GetCacheState(Cache, CasType).Cas;
		const FCasLocation Loc = Cas.FindChunk(ChunkAddr);
		check(Loc.IsValid());

		if (ChunkSize == 0)
		{
			ChunkSize = TestChunkSize;
		}

		FIoBuffer Buffer(ChunkSize);
		TResult<FSharedFileHandle> FileHandle = Cas.OpenRead(Loc.BlockId);
		check(FileHandle.HasValue());
		verify(FileHandle.GetValue()->Seek(Loc.BlockOffset));
		verify(FileHandle.GetValue()->Read(Buffer.GetData(), Buffer.GetSize()));
		return Buffer;
	}

	enum class EContainerState
	{
		Mounted,
		// Waiting on an encryption key to finish mounting
		Pending,
		// Unmounted but still in use
		Unmounted,
	};

	/** A container in the I/O store, holding the arrays the container views */
	struct FTestContainer
	{
		TArray<FOnDemandChunkEntry>	ChunkEntries;
		TArray<FIoChunkId>			ChunkIds;
		FSharedOnDemandContainer	Container = MakeShared<FOnDemandContainer>();
		TBitArray<>					Referenced;
		EContainerState				State = EContainerState::Mounted;
	};

	static TSharedRef<FTestContainer> MakeContainer(const FString& MountId, TConstArrayView<FCasAddr> ChunkAddrs, uint32 ChunkSize, EContainerState State = EContainerState::Mounted)
	{
		TSharedRef<FTestContainer> TestContainer = MakeShared<FTestContainer>();
		for (const FCasAddr& ChunkAddr : ChunkAddrs)
		{
			FOnDemandChunkEntry& Entry = TestContainer->ChunkEntries.AddDefaulted_GetRef();
			Entry.Hash			= ChunkAddr;
			Entry.EncodedSize	= ChunkSize;
		}
		TestContainer->ChunkIds.SetNum(ChunkAddrs.Num());
		TestContainer->Referenced.Init(false, ChunkAddrs.Num());
		TestContainer->State = State;

		FOnDemandContainer& Container = *TestContainer->Container;
		Container.MountId		= MountId;
		Container.Flags			= EOnDemandContainerFlags::InstallOnDemand;
		if (State == EContainerState::Mounted)
		{
			Container.Flags |= EOnDemandContainerFlags::Mounted;
		}
		else if (State == EContainerState::Pending)
		{
			Container.Flags |= EOnDemandContainerFlags::Encrypted | EOnDemandContainerFlags::PendingEncryptionKey;
		}
		Container.ChunkEntries	= TestContainer->ChunkEntries;
		Container.ChunkIds		= TestContainer->ChunkIds;
		return TestContainer;
	}

	/** Prune as if TestContainers were the containers in the I/O store, the way FOnDemandInstallCache::Prune gathers them */
	static FResult Prune(
		IOnDemandInstallCache& Cache,
		EOnDemandInstallCasType CasType,
		TConstArrayView<TSharedRef<FTestContainer>> TestContainers,
		TConstArrayView<FString> MountIds,
		uint64& OutPrunedSize,
		uint64& OutRewrittenSize)
	{
		// GetReferencedContent: mounted containers and unmounted ones still in use, with their referenced chunks
		TArray<FSharedOnDemandContainer>	Containers;
		TArray<TBitArray<>>					ReferencedChunkEntries;
		// GetContainersWithMountIds: containers mounted or still mounting with one of the MountIds
		TArray<FSharedOnDemandContainer>	ListedContainers;
		for (const TSharedRef<FTestContainer>& TestContainer : TestContainers)
		{
			if (TestContainer->State != EContainerState::Pending)
			{
				Containers.Add(TestContainer->Container);
				ReferencedChunkEntries.Add(TestContainer->Referenced);
			}
			if (TestContainer->State != EContainerState::Unmounted && MountIds.Contains(TestContainer->Container->MountId))
			{
				ListedContainers.Add(TestContainer->Container);
			}
		}

		FOnDemandInstallCache& InstallCache = static_cast<FOnDemandInstallCache&>(Cache);
		FOnDemandInstallCache::FCacheState& CacheState = GetCacheState(Cache, CasType);
		if (FResult Result = InstallCache.FlushPendingChunksForPrune(CacheState); Result.HasError())
		{
			return Result;
		}

		TUniqueLock Lock(CacheState.PurgeDefragMutex);
		return InstallCache.PruneContainers(
			CacheState, MoveTemp(Containers), MoveTemp(ReferencedChunkEntries), ListedContainers, MountIds, OutPrunedSize, OutRewrittenSize);
	}

	static constexpr uint64 TestChunkSize = 256 << 10;
};

TEST_CASE("IoStore::OnDemand::InstallCache::ParseInstallCacheDiskQuotas", "[IoStoreOnDemand][InstallCache]")
{
	SECTION("Empty")
	{
		const TStaticArray<int64, EOnDemandInstallCasType::Count> DiskQuotas = CVars::ParseInstallCacheDiskQuotas(TEXTVIEW(""));
		for (int64 DiskQuota : DiskQuotas)
		{
			CHECK(DiskQuota == -1);
		}
	}

	SECTION("PerCasType")
	{
		const TStaticArray<int64, EOnDemandInstallCasType::Count> DiskQuotas = CVars::ParseInstallCacheDiskQuotas(TEXTVIEW(" General=3264MB ; MMap=1344MB ;"));
		CHECK(DiskQuotas[EOnDemandInstallCasType::General] == (3264ll << 20));
		CHECK(DiskQuotas[EOnDemandInstallCasType::MMap] == (1344ll << 20));
		CHECK(DiskQuotas[EOnDemandInstallCasType::GfpCache] == -1);
	}

	SECTION("InvalidTokensAreSkipped")
	{
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogIoStoreOnDemand, ELogVerbosity::Fatal);
		const TStaticArray<int64, EOnDemandInstallCasType::Count> DiskQuotas = CVars::ParseInstallCacheDiskQuotas(TEXTVIEW("General;Unknown=1GB;MMap=NotASize;GfpSharedCache=1.5GB;GfpCache=2GB"));
		CHECK(DiskQuotas[EOnDemandInstallCasType::General] == -1);
		CHECK(DiskQuotas[EOnDemandInstallCasType::MMap] == -1);
		CHECK(DiskQuotas[EOnDemandInstallCasType::GfpSharedCache] == -1);
		CHECK(DiskQuotas[EOnDemandInstallCasType::GfpCache] == (2ll << 30));
	}
}

TEST_CASE("IoStore::OnDemand::InstallCache::DiskQuota", "[IoStoreOnDemand][InstallCache]")
{
	// Never throttles, so chunks are written as soon as the pending buffer fills
	class FUnthrottledDiskCacheGovernor final
		: public IDiskCacheGovernor
	{
	public:
		virtual void	ConfigureStreamingCache(const FConfig& Config) override { }
		virtual int32	TryBeginWriteToStreamingCache(uint32 DemandPercent, uint32 MinAllowanceBytes, uint32 MaxAllowanceBytes) override { return MAX_int32; }
		virtual int32	EndWriteToStreamingCache(uint32 UnusedAllowance, uint32 PostFlushDemand, uint32 FlushJournalBytes) override { return 0; }
		virtual void	OnInstallCacheFlushed(uint64 ByteCount, uint32 OpCount) override { }
		virtual int32	TryBeginWriteToInstallCache(uint32 DemandPercent, uint32 MinAllowanceBytes, uint32 MaxAllowanceBytes) override { return MAX_int32; }
		virtual int32	EndWriteToInstallCache(uint32 UnusedAllowance, uint32 PostFlushDemand, uint32 FlushJournalBytes) override { return 0; }
	};

	constexpr EOnDemandInstallCasType CasType	= EOnDemandInstallCasType::General;
	constexpr uint64 MaxBlockSize				= 1ull << 20;
	// Also the smallest quota that can be set, so tests grow the cache before shrinking it
	constexpr uint64 ConfiguredDiskQuota		= 4 * MaxBlockSize;
	constexpr uint64 ChunkSize					= MaxBlockSize / 2;

	const FString TestBaseDir	= TEXT("TestTmpDir");
	const FString CacheDir		= TestBaseDir / TEXT("InstallCache");
	FScopedTemporaryDirectory _(TestBaseDir);

	TSharedRef<FOnDemandIoStore>	IoStore = MakeShared<FOnDemandIoStore>();
	FUnthrottledDiskCacheGovernor	Governor;

	FOnDemandInstallCacheConfig Config;
	Config.MemoryQuota = MaxBlockSize;
	FOnDemandInstallCasConfig& CasConfig = Config.CasConfig.AddDefaulted_GetRef();
	CasConfig.Type				= CasType;
	CasConfig.CasSubdirectory	= TEXT("cas");
	CasConfig.DiskQuota			= ConfiguredDiskQuota;
	CasConfig.MinBlockSize		= 0;
	CasConfig.MaxBlockSize		= MaxBlockSize;

	// Shuts the cache down when it goes out of scope, which flushes and closes it and unregisters its console commands
	struct FScopedInstallCache
	{
		TSharedPtr<IOnDemandInstallCache> Cache;

		explicit FScopedInstallCache(TSharedPtr<IOnDemandInstallCache> InCache) : Cache(MoveTemp(InCache)) { }
		FScopedInstallCache(FScopedInstallCache&&) = default;
		FScopedInstallCache(const FScopedInstallCache&) = delete;

		~FScopedInstallCache()
		{
			if (Cache.IsValid())
			{
				Cache->Shutdown();
			}
		}

		IOnDemandInstallCache* operator->() const	{ return Cache.Get(); }
		IOnDemandInstallCache& operator*() const	{ return *Cache; }
	};

	auto OpenCache = [&]()
	{
		FScopedInstallCache ScopedCache(MakeOnDemandInstallCache(*IoStore, Config, CacheDir, Governor));
		REQUIRE(ScopedCache.Cache.IsValid());
		return ScopedCache;
	};

	auto GetUsage = [](IOnDemandInstallCache& Cache)
	{
		return Cache.GetCacheUsage(EOnDemandGetCacheUsageOptions::None).CasUsage[CasType];
	};

	// Leaves the last chunks in the pending buffer, so check the size on disk with GetUsage
	auto PutChunks = [](IOnDemandInstallCache& Cache, uint32 ChunkCount, uint32 FirstChunk = 0)
	{
		for (uint32 Idx = FirstChunk; Idx < FirstChunk + ChunkCount; ++Idx)
		{
			FIoBuffer Chunk(ChunkSize);
			FMemory::Memset(Chunk.GetData(), uint8(Idx), ChunkSize);
			REQUIRE(Cache.PutChunk(CasType, MoveTemp(Chunk), CreateCasTestAddr(Idx + 1)).HasValue());
		}
	};

	auto SetDiskQuota = [](IOnDemandInstallCache& Cache, TOptional<uint64> DiskQuota)
	{
		uint64 OldDiskQuota = 0, NewDiskQuota = 0;
		REQUIRE(Cache.SetDiskQuota(CasType, DiskQuota, OldDiskQuota, NewDiskQuota).HasValue());
		return NewDiskQuota;
	};

	SECTION("ConfiguredQuotaApplies")
	{
		FScopedInstallCache Cache = OpenCache();
		const FOnDemandInstallCacheUsage::FCasUsage Usage = GetUsage(*Cache);
		CHECK(Usage.DiskQuota == ConfiguredDiskQuota);
		CHECK(Usage.MaxSize == ConfiguredDiskQuota - MaxBlockSize);
		CHECK(Usage.MinDiskQuota == ConfiguredDiskQuota);
	}

	SECTION("GrowKeepsCachedData")
	{
		FScopedInstallCache Cache = OpenCache();
		PutChunks(*Cache, 4);
		const uint64 TotalSize = GetUsage(*Cache).TotalSize;
		REQUIRE(TotalSize > 0);

		uint64 OldDiskQuota = 0, NewDiskQuota = 0;
		CHECK(Cache->SetDiskQuota(CasType, 2 * ConfiguredDiskQuota, OldDiskQuota, NewDiskQuota).HasValue());
		CHECK(OldDiskQuota == ConfiguredDiskQuota);
		CHECK(NewDiskQuota == 2 * ConfiguredDiskQuota);

		const FOnDemandInstallCacheUsage::FCasUsage Usage = GetUsage(*Cache);
		CHECK(Usage.DiskQuota == 2 * ConfiguredDiskQuota);
		CHECK(Usage.MaxSize == 2 * ConfiguredDiskQuota - MaxBlockSize);
		CHECK(Usage.TotalSize == TotalSize);
	}

	SECTION("ShrinkPurgesDownToTheNewQuota")
	{
		FScopedInstallCache Cache = OpenCache();
		REQUIRE(SetDiskQuota(*Cache, 4 * ConfiguredDiskQuota) == 4 * ConfiguredDiskQuota);
		PutChunks(*Cache, 24);
		REQUIRE(GetUsage(*Cache).TotalSize > 2 * ConfiguredDiskQuota);

		CHECK(SetDiskQuota(*Cache, 2 * ConfiguredDiskQuota) == 2 * ConfiguredDiskQuota);

		const FOnDemandInstallCacheUsage::FCasUsage Usage = GetUsage(*Cache);
		CHECK(Usage.DiskQuota == 2 * ConfiguredDiskQuota);
		CHECK(Usage.TotalSize <= Usage.MaxSize);
	}

	SECTION("UnsetQuotaRestoresTheConfiguredQuota")
	{
		FScopedInstallCache Cache = OpenCache();
		REQUIRE(SetDiskQuota(*Cache, 4 * ConfiguredDiskQuota) == 4 * ConfiguredDiskQuota);
		PutChunks(*Cache, 16);
		REQUIRE(GetUsage(*Cache).TotalSize > ConfiguredDiskQuota);

		CHECK(SetDiskQuota(*Cache, TOptional<uint64>()) == ConfiguredDiskQuota);

		const FOnDemandInstallCacheUsage::FCasUsage Usage = GetUsage(*Cache);
		CHECK(Usage.DiskQuota == ConfiguredDiskQuota);
		CHECK(Usage.TotalSize <= Usage.MaxSize);
	}

	SECTION("ShrinkLeavesRoomForPendingChunks")
	{
		FScopedInstallCache Cache = OpenCache();
		REQUIRE(SetDiskQuota(*Cache, 4 * ConfiguredDiskQuota) == 4 * ConfiguredDiskQuota);
		// An even count leaves a full MemoryQuota of chunks in the pending buffer
		PutChunks(*Cache, 24);
		REQUIRE(GetUsage(*Cache).TotalSize > ConfiguredDiskQuota);

		CHECK(SetDiskQuota(*Cache, TOptional<uint64>()) == ConfiguredDiskQuota);

		// The next chunk flushes the pending buffer, which fails with a full cache if the shrink didn't leave room for it
		PutChunks(*Cache, 1, 24);
		CHECK(GetUsage(*Cache).TotalSize <= GetUsage(*Cache).MaxSize);
	}

	SECTION("QuotaBelowTheConfiguredQuotaIsRaised")
	{
		FScopedInstallCache Cache = OpenCache();
		REQUIRE(SetDiskQuota(*Cache, 2 * ConfiguredDiskQuota) == 2 * ConfiguredDiskQuota);

		CHECK(SetDiskQuota(*Cache, 1) == ConfiguredDiskQuota);
		CHECK(GetUsage(*Cache).DiskQuota == ConfiguredDiskQuota);
	}

	SECTION("QuotaAboveTheMaximumIsLowered")
	{
		FScopedInstallCache Cache = OpenCache();

		uint64 OldDiskQuota = 0, NewDiskQuota = 0;
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogIoStoreOnDemand, ELogVerbosity::Fatal);
		CHECK(Cache->SetDiskQuota(CasType, MAX_uint64, OldDiskQuota, NewDiskQuota).HasValue());
		CHECK(NewDiskQuota == MaxRuntimeDiskQuota);
		CHECK(GetUsage(*Cache).DiskQuota == MaxRuntimeDiskQuota);
	}

	SECTION("QuotaPersistsAcrossRestarts")
	{
		// Any journal is over this, so every start folds the journal into the snapshot
		Config.JournalMaxSize = 1;
		{
			FScopedInstallCache Cache = OpenCache();
			uint64 OldDiskQuota = 0, NewDiskQuota = 0;
			REQUIRE(Cache->SetDiskQuota(CasType, 3 * ConfiguredDiskQuota, OldDiskQuota, NewDiskQuota).HasValue());
		}

		// The first restart folds the journal entry into the snapshot, the second reads the quota back from it
		const FString SnapshotFile = CacheDir / TEXT("cas.snp");
		REQUIRE_FALSE(IFileManager::Get().FileExists(*SnapshotFile));
		for (int32 Restart = 0; Restart < 2; ++Restart)
		{
			FScopedInstallCache Cache = OpenCache();
			CHECK(IFileManager::Get().FileExists(*SnapshotFile));
			CHECK(GetUsage(*Cache).DiskQuota == 3 * ConfiguredDiskQuota);
		}
	}

	SECTION("ResizedQuotaReplacesALowerConfiguredQuota")
	{
		{
			FScopedInstallCache Cache = OpenCache();
			REQUIRE(SetDiskQuota(*Cache, 3 * ConfiguredDiskQuota) == 3 * ConfiguredDiskQuota);
		}

		CasConfig.DiskQuota = ConfiguredDiskQuota / 2;
		FScopedInstallCache Cache = OpenCache();
		CHECK(GetUsage(*Cache).DiskQuota == 3 * ConfiguredDiskQuota);
	}

	SECTION("UnsetQuotaFollowsTheConfiguredQuotaOnLaterStarts")
	{
		{
			FScopedInstallCache Cache = OpenCache();
			REQUIRE(SetDiskQuota(*Cache, 3 * ConfiguredDiskQuota) == 3 * ConfiguredDiskQuota);
			REQUIRE(SetDiskQuota(*Cache, TOptional<uint64>()) == ConfiguredDiskQuota);
		}

		// Through the journal, then through the snapshot the first restart folds it into
		CasConfig.DiskQuota = ConfiguredDiskQuota / 2;
		Config.JournalMaxSize = 1;
		for (int32 Restart = 0; Restart < 2; ++Restart)
		{
			FScopedInstallCache Cache = OpenCache();
			CHECK(GetUsage(*Cache).DiskQuota == ConfiguredDiskQuota / 2);
		}
	}

	SECTION("ResetRestoresTheConfiguredQuota")
	{
		{
			FScopedInstallCache Cache = OpenCache();
			uint64 OldDiskQuota = 0, NewDiskQuota = 0;
			REQUIRE(Cache->SetDiskQuota(CasType, 3 * ConfiguredDiskQuota, OldDiskQuota, NewDiskQuota).HasValue());
		}

		// A critical error makes the next start reset the cache
		FCasJournal::FTransaction Transaction = FCasJournal::Begin(CasType, CacheDir / TEXT("cas.jrn"));
		Transaction.CriticalError(FCasJournal::EErrorCode::Simulated);
		REQUIRE(FCasJournal::Commit(MoveTemp(Transaction)).HasValue());

		LOG_SCOPE_VERBOSITY_OVERRIDE(LogIoStoreOnDemand, ELogVerbosity::Fatal);
		FScopedInstallCache Cache = OpenCache();
		CHECK(GetUsage(*Cache).DiskQuota == ConfiguredDiskQuota);
	}

	// Pretends the cache was last pruned for another build
	auto RecordOtherBuildVersion = [&CacheDir]()
	{
		FCasJournal::FTransaction Transaction = FCasJournal::Begin(CasType, CacheDir / TEXT("cas.jrn"));
		Transaction.BuildVersion(GetInstallCacheBuildVersion() + 1);
		REQUIRE(FCasJournal::Commit(MoveTemp(Transaction)).HasValue());
	};

	SECTION("EmptyCacheIsNotPendingAPrune")
	{
		{
			FScopedInstallCache Cache = OpenCache();
			CHECK_FALSE(Cache->IsPrunePending(CasType));
		}

		// An empty cache has nothing to prune, whatever build it was pruned for
		RecordOtherBuildVersion();
		FScopedInstallCache Cache = OpenCache();
		CHECK_FALSE(Cache->IsPrunePending(CasType));
	}

	// A mounted container holding none of the cached chunks, so a prune keeps nothing
	using FAccess = FOnDemandInstallCacheTestAccess;
	const FString MountId = TEXT("Base");
	const TSharedRef<FAccess::FTestContainer> EmptyContainer = FAccess::MakeContainer(MountId, {}, 0);

	SECTION("PruneNeedsMountedMountIds")
	{
		{
			FScopedInstallCache Cache = OpenCache();
			PutChunks(*Cache, 6);
		}

		RecordOtherBuildVersion();
		FScopedInstallCache Cache = OpenCache();
		const uint64 TotalSize = GetUsage(*Cache).TotalSize;
		REQUIRE(TotalSize > 0);

		// Nothing is pruned without MountIds, or with one that isn't mounted, and the prune stays pending
		uint64 PrunedSize = 0, RewrittenSize = 0;
		CHECK(Cache->Prune(CasType, {}, PrunedSize, RewrittenSize).HasError());
		CHECK(Cache->Prune(CasType, { FString(TEXT("NotMounted")) }, PrunedSize, RewrittenSize).HasError());
		// No container has an empty MountId, alone or listed with one that is mounted
		CHECK(Cache->Prune(CasType, { FString() }, PrunedSize, RewrittenSize).HasError());
		CHECK(FAccess::Prune(*Cache, CasType, { EmptyContainer }, { MountId, FString() }, PrunedSize, RewrittenSize).HasError());
		const TSharedRef<FAccess::FTestContainer> UnmountedContainer = FAccess::MakeContainer(TEXT("Unmounted"), {}, 0, FAccess::EContainerState::Unmounted);
		CHECK(FAccess::Prune(*Cache, CasType, { EmptyContainer, UnmountedContainer }, { MountId, FString(TEXT("Unmounted")) }, PrunedSize, RewrittenSize).HasError());
		CHECK(PrunedSize == 0);
		CHECK(GetUsage(*Cache).TotalSize == TotalSize);
		CHECK(Cache->IsPrunePending(CasType));
	}

	SECTION("PruneDropsChunksOfUnlistedContainers")
	{
		{
			FScopedInstallCache Cache = OpenCache();
			PutChunks(*Cache, 6);
		}

		RecordOtherBuildVersion();
		FScopedInstallCache Cache = OpenCache();
		const uint64 TotalSize = GetUsage(*Cache).TotalSize;
		REQUIRE(TotalSize > 0);
		CHECK(Cache->IsPrunePending(CasType));

		uint64 PrunedSize = 0, RewrittenSize = 0;
		REQUIRE(FAccess::Prune(*Cache, CasType, { EmptyContainer }, { MountId }, PrunedSize, RewrittenSize).HasValue());
		CHECK(PrunedSize == TotalSize);
		CHECK(RewrittenSize == 0);
		CHECK(GetUsage(*Cache).TotalSize == 0);
		CHECK_FALSE(Cache->IsPrunePending(CasType));

		// The cache keeps working with no current block
		PutChunks(*Cache, 4, 100);
		CHECK(GetUsage(*Cache).TotalSize > 0);
	}

	SECTION("PruneDropsPendingChunks")
	{
		FScopedInstallCache Cache = OpenCache();
		// Smaller than the pending buffer, so it isn't written to a block yet
		PutChunks(*Cache, 1);
		REQUIRE(GetUsage(*Cache).TotalSize == 0);

		uint64 PrunedSize = 0, RewrittenSize = 0;
		REQUIRE(FAccess::Prune(*Cache, CasType, { EmptyContainer }, { MountId }, PrunedSize, RewrittenSize).HasValue());
		CHECK(PrunedSize == ChunkSize);
		CHECK(GetUsage(*Cache).TotalSize == 0);

		// Nothing is left to flush later
		Cache->Shutdown();
		Cache.Cache.Reset();
		FScopedInstallCache Reopened = OpenCache();
		CHECK(GetUsage(*Reopened).TotalSize == 0);
	}

	SECTION("PruneIsRecordedAcrossRestarts")
	{
		{
			FScopedInstallCache Cache = OpenCache();
			PutChunks(*Cache, 4);
		}
		RecordOtherBuildVersion();
		{
			FScopedInstallCache Cache = OpenCache();
			REQUIRE(Cache->IsPrunePending(CasType));
			uint64 PrunedSize = 0, RewrittenSize = 0;
			REQUIRE(FAccess::Prune(*Cache, CasType, { EmptyContainer }, { MountId }, PrunedSize, RewrittenSize).HasValue());
			PutChunks(*Cache, 4, 100);
		}

		// Through the journal, then through the snapshot the first restart folds it into
		Config.JournalMaxSize = 1;
		for (int32 Restart = 0; Restart < 3; ++Restart)
		{
			FScopedInstallCache Cache = OpenCache();
			CHECK(GetUsage(*Cache).TotalSize > 0);
			CHECK_FALSE(Cache->IsPrunePending(CasType));
		}
	}

	SECTION("PrunePendingAcrossRestarts")
	{
		{
			FScopedInstallCache Cache = OpenCache();
			PutChunks(*Cache, 4);
		}
		RecordOtherBuildVersion();

		Config.JournalMaxSize = 1;
		for (int32 Restart = 0; Restart < 2; ++Restart)
		{
			FScopedInstallCache Cache = OpenCache();
			CHECK(GetUsage(*Cache).TotalSize > 0);
			CHECK(Cache->IsPrunePending(CasType));
		}
	}

	SECTION("PruneRejectsAnUnconfiguredCas")
	{
		FScopedInstallCache Cache = OpenCache();
		uint64 PrunedSize = 0, RewrittenSize = 0;
		CHECK(Cache->Prune(EOnDemandInstallCasType::GfpSharedCache, { MountId }, PrunedSize, RewrittenSize).HasError());
		CHECK_FALSE(Cache->IsPrunePending(EOnDemandInstallCasType::GfpSharedCache));
	}

	SECTION("EstimateInstallMeasuresOnlyCachesWithADownload")
	{
		FScopedInstallCache Cache = OpenCache();
		PutChunks(*Cache, 6);

		const TStaticArray<uint64, EOnDemandInstallCasType::Count> NoDownload(InPlace, 0);
		const TStaticArray<FOnDemandInstallCacheEstimate, EOnDemandInstallCasType::Count> Estimates = Cache->EstimateInstall(NoDownload, NoDownload);
		for (EOnDemandInstallCasType EstimateCasType : TEnumRange<EOnDemandInstallCasType>())
		{
			const FOnDemandInstallCacheEstimate& Estimate = Estimates[EstimateCasType];
			CHECK(Estimate.CasType == (EstimateCasType == CasType ? CasType : EOnDemandInstallCasType::None));
			CHECK(Estimate.DownloadSize == 0);
			CHECK(Estimate.EvictSize == 0);
			CHECK_FALSE(Estimate.bWouldFail);
		}

		TStaticArray<uint64, EOnDemandInstallCasType::Count> Download(InPlace, 0);
		Download[CasType] = 2 * ConfiguredDiskQuota;
		const FOnDemandInstallCacheEstimate Estimate = Cache->EstimateInstall(Download, NoDownload)[CasType];
		CHECK(Estimate.CasType == CasType);
		CHECK(Estimate.DownloadSize == Download[CasType]);
		CHECK(Estimate.bWouldFail);
	}
}

TEST_CASE("IoStore::OnDemand::InstallCache::Compact", "[IoStoreOnDemand][InstallCache]")
{
	class FUnthrottledDiskCacheGovernor final
		: public IDiskCacheGovernor
	{
	public:
		virtual void	ConfigureStreamingCache(const FConfig& Config) override { }
		virtual int32	TryBeginWriteToStreamingCache(uint32 DemandPercent, uint32 MinAllowanceBytes, uint32 MaxAllowanceBytes) override { return MAX_int32; }
		virtual int32	EndWriteToStreamingCache(uint32 UnusedAllowance, uint32 PostFlushDemand, uint32 FlushJournalBytes) override { return 0; }
		virtual void	OnInstallCacheFlushed(uint64 ByteCount, uint32 OpCount) override { }
		virtual int32	TryBeginWriteToInstallCache(uint32 DemandPercent, uint32 MinAllowanceBytes, uint32 MaxAllowanceBytes) override { return MAX_int32; }
		virtual int32	EndWriteToInstallCache(uint32 UnusedAllowance, uint32 PostFlushDemand, uint32 FlushJournalBytes) override { return 0; }
	};

	using FAccess = FOnDemandInstallCacheTestAccess;

	constexpr EOnDemandInstallCasType CasType	= EOnDemandInstallCasType::General;
	constexpr uint64 MaxBlockSize				= 1ull << 20;
	constexpr uint64 ChunkSize					= FAccess::TestChunkSize;
	constexpr uint32 ChunksPerBlock				= uint32(MaxBlockSize / ChunkSize);
	constexpr uint32 BlockCount					= 4;
	constexpr uint32 ChunkCount					= ChunksPerBlock * BlockCount;

	const FString TestBaseDir	= TEXT("TestTmpDir");
	const FString CacheDir		= TestBaseDir / TEXT("InstallCache");
	FScopedTemporaryDirectory _(TestBaseDir);

	TSharedRef<FOnDemandIoStore>	IoStore = MakeShared<FOnDemandIoStore>();
	FUnthrottledDiskCacheGovernor	Governor;

	FOnDemandInstallCacheConfig Config;
	Config.MemoryQuota = MaxBlockSize;
	FOnDemandInstallCasConfig& CasConfig = Config.CasConfig.AddDefaulted_GetRef();
	CasConfig.Type				= CasType;
	CasConfig.CasSubdirectory	= TEXT("cas");
	CasConfig.DiskQuota			= 2 * (BlockCount + 1) * MaxBlockSize;
	CasConfig.MinBlockSize		= 0;
	CasConfig.MaxBlockSize		= MaxBlockSize;
	CasConfig.PruneMinStaleRatio	= 0.0f;

	struct FScopedInstallCache
	{
		TSharedPtr<IOnDemandInstallCache> Cache;

		explicit FScopedInstallCache(TSharedPtr<IOnDemandInstallCache> InCache) : Cache(MoveTemp(InCache)) { }
		FScopedInstallCache(FScopedInstallCache&&) = default;
		FScopedInstallCache(const FScopedInstallCache&) = delete;

		~FScopedInstallCache()
		{
			if (Cache.IsValid())
			{
				Cache->Shutdown();
			}
		}

		IOnDemandInstallCache* operator->() const	{ return Cache.Get(); }
		IOnDemandInstallCache& operator*() const	{ return *Cache; }
	};

	auto OpenCache = [&IoStore, &Config, &CacheDir, &Governor]()
	{
		FScopedInstallCache ScopedCache(MakeOnDemandInstallCache(*IoStore, Config, CacheDir, Governor));
		REQUIRE(ScopedCache.Cache.IsValid());
		return ScopedCache;
	};

	auto MakeChunk = [](uint32 Idx)
	{
		FIoBuffer Chunk(ChunkSize);
		FMemory::Memset(Chunk.GetData(), uint8(Idx + 1), ChunkSize);
		return Chunk;
	};

	// Chunks are addressed by their hash, which compaction checks when it moves them
	TArray<FCasAddr> ChunkAddrs;
	for (uint32 Idx = 0; Idx < ChunkCount; ++Idx)
	{
		ChunkAddrs.Add(FOnDemandChunkHash::HashBuffer(MakeChunk(Idx).GetView()));
	}

	// Fills BlockCount blocks in order, the last one the current block. Restarting flushes the pending chunks. Waiting
	// between chunks gives every block its own creation time, which the clock may otherwise only tell apart by ms.
	{
		FScopedInstallCache Cache = OpenCache();
		for (uint32 Idx = 0; Idx < ChunkCount; ++Idx)
		{
			REQUIRE(Cache->PutChunk(CasType, MakeChunk(Idx), ChunkAddrs[Idx]).HasValue());
			FPlatformProcess::Sleep(0.002f);
		}
	}

	auto CheckKeptChunks = [&ChunkAddrs, &MakeChunk](IOnDemandInstallCache& Cache, TConstArrayView<uint32> Kept)
	{
		int64 PreviousCreationTime = 0;
		for (uint32 Idx = 0; Idx < ChunkCount; ++Idx)
		{
			const FCasLocation Loc = FAccess::FindChunk(Cache, CasType, ChunkAddrs[Idx]);
			if (Kept.Contains(Idx) == false)
			{
				CHECK_FALSE(Loc.IsValid());
				continue;
			}

			REQUIRE(Loc.IsValid());
			const FIoBuffer Chunk = FAccess::ReadChunk(Cache, CasType, ChunkAddrs[Idx]);
			CHECK(Chunk.GetView().EqualBytes(MakeChunk(Idx).GetView()));

			// Older chunks are never in a younger block than newer ones
			const int64 CreationTime = FAccess::GetBlockCreationTime(Cache, CasType, Loc.BlockId);
			CHECK(CreationTime >= PreviousCreationTime);
			PreviousCreationTime = CreationTime;
		}
	};

	SECTION("RewrittenChunksKeepTheirOrder")
	{
		// Half of block 0, one chunk of block 1, all of block 2 and one chunk of the current block 3
		const uint32 Kept[] = { 0, 1, 5, 8, 9, 10, 11, 13 };
		TArray<FCasAddr> KeptAddrs;
		for (uint32 Idx : Kept)
		{
			KeptAddrs.Add(ChunkAddrs[Idx]);
		}

		FCasBlockId FullBlock;
		int64 FirstBlockCreationTime = 0;
		{
			FScopedInstallCache Cache = OpenCache();
			FullBlock = FAccess::FindChunk(*Cache, CasType, ChunkAddrs[8]).BlockId;
			FirstBlockCreationTime = FAccess::GetBlockCreationTime(*Cache, CasType, FAccess::FindChunk(*Cache, CasType, ChunkAddrs[0]).BlockId);
			const uint64 TotalSize = Cache->GetCacheUsage(EOnDemandGetCacheUsageOptions::None).CasUsage[CasType].TotalSize;
			REQUIRE(TotalSize == ChunkCount * ChunkSize);

			uint64 FreedBytes = 0, RewrittenBytes = 0;
			REQUIRE(FAccess::Compact(*Cache, CasType, KeptAddrs, FreedBytes, RewrittenBytes).HasValue());
			CHECK(FreedBytes == (ChunkCount - UE_ARRAY_COUNT(Kept)) * ChunkSize);
			// The full block is left as it is
			CHECK(RewrittenBytes == 4 * ChunkSize);
			CHECK(Cache->GetCacheUsage(EOnDemandGetCacheUsageOptions::None).CasUsage[CasType].TotalSize == UE_ARRAY_COUNT(Kept) * ChunkSize);

			CHECK(FAccess::FindChunk(*Cache, CasType, ChunkAddrs[8]).BlockId == FullBlock);
			// The chunks from block 0 and 1 share a block dated by block 0
			const FCasBlockId FirstOutput = FAccess::FindChunk(*Cache, CasType, ChunkAddrs[0]).BlockId;
			CHECK(FAccess::FindChunk(*Cache, CasType, ChunkAddrs[5]).BlockId == FirstOutput);
			CHECK(FAccess::GetBlockCreationTime(*Cache, CasType, FirstOutput) == FirstBlockCreationTime);
			// The chunk from the current block is in a block of its own behind the full block. The current block was
			// rewritten, so the next flush starts a new one.
			const FCasBlockId LastOutput = FAccess::FindChunk(*Cache, CasType, ChunkAddrs[13]).BlockId;
			CHECK(LastOutput != FirstOutput);
			CHECK(LastOutput != FullBlock);
			CHECK(FAccess::GetBlockCreationTime(*Cache, CasType, LastOutput) > FAccess::GetBlockCreationTime(*Cache, CasType, FullBlock));
			CHECK_FALSE(FAccess::GetCurrentBlock(*Cache, CasType).IsValid());
			CheckKeptChunks(*Cache, Kept);
		}

		// The journal agrees, and new chunks go to a new block after everything kept
		{
			FScopedInstallCache Cache = OpenCache();
			CHECK_FALSE(FAccess::GetCurrentBlock(*Cache, CasType).IsValid());
			CheckKeptChunks(*Cache, Kept);
			REQUIRE(Cache->PutChunk(CasType, MakeChunk(2), ChunkAddrs[2]).HasValue());
		}

		FScopedInstallCache Cache = OpenCache();
		const FCasBlockId NewBlock = FAccess::FindChunk(*Cache, CasType, ChunkAddrs[2]).BlockId;
		CHECK(FAccess::GetCurrentBlock(*Cache, CasType) == NewBlock);
		CHECK(FAccess::GetBlockCreationTime(*Cache, CasType, NewBlock) > FAccess::GetBlockCreationTime(*Cache, CasType, FAccess::FindChunk(*Cache, CasType, ChunkAddrs[13]).BlockId));
	}

	SECTION("KeptCurrentBlockStaysCurrent")
	{
		// One chunk of block 0 and all of the current block 3
		const uint32 Kept[] = { 2, 12, 13, 14, 15 };
		TArray<FCasAddr> KeptAddrs;
		for (uint32 Idx : Kept)
		{
			KeptAddrs.Add(ChunkAddrs[Idx]);
		}

		FCasBlockId CurrentBlock;
		{
			FScopedInstallCache Cache = OpenCache();
			CurrentBlock = FAccess::GetCurrentBlock(*Cache, CasType);
			REQUIRE(CurrentBlock == FAccess::FindChunk(*Cache, CasType, ChunkAddrs[12]).BlockId);

			uint64 FreedBytes = 0, RewrittenBytes = 0;
			REQUIRE(FAccess::Compact(*Cache, CasType, KeptAddrs, FreedBytes, RewrittenBytes).HasValue());
			CHECK(RewrittenBytes == ChunkSize);
			CHECK(FAccess::GetCurrentBlock(*Cache, CasType) == CurrentBlock);
			CheckKeptChunks(*Cache, Kept);
		}

		// Compaction never journals its own blocks as current
		{
			FScopedInstallCache Cache = OpenCache();
			CHECK(FAccess::GetCurrentBlock(*Cache, CasType) == CurrentBlock);
			CheckKeptChunks(*Cache, Kept);
		}

		// And through the snapshot
		Config.JournalMaxSize = 1;
		for (int32 Restart = 0; Restart < 2; ++Restart)
		{
			FScopedInstallCache Cache = OpenCache();
			CHECK(FAccess::GetCurrentBlock(*Cache, CasType) == CurrentBlock);
		}
	}

	SECTION("PruneKeepsListedContainersAndPinnedChunks")
	{
		auto Addrs = [&ChunkAddrs](TConstArrayView<uint32> Indices)
		{
			TArray<FCasAddr> Result;
			for (uint32 Idx : Indices)
			{
				Result.Add(ChunkAddrs[Idx]);
			}
			return Result;
		};

		// Chunks 2 and 3 are only in a container that isn't listed, and chunk 2 is pinned
		const TSharedRef<FAccess::FTestContainer> Base		= FAccess::MakeContainer(TEXT("Base"), Addrs({ 0, 1, 5, 8, 9, 10, 11 }), ChunkSize);
		const TSharedRef<FAccess::FTestContainer> Extra		= FAccess::MakeContainer(TEXT("Extra"), Addrs({ 13, 0 }), ChunkSize);
		const TSharedRef<FAccess::FTestContainer> Unlisted	= FAccess::MakeContainer(TEXT("Unlisted"), Addrs({ 2, 3 }), ChunkSize);
		Unlisted->Referenced[0] = true;
		const TArray<TSharedRef<FAccess::FTestContainer>> Containers = { Base, Extra, Unlisted };
		const TArray<FString> MountIds = { TEXT("Base"), TEXT("Extra") };
		const uint32 Kept[] = { 0, 1, 2, 5, 8, 9, 10, 11, 13 };

		{
			FScopedInstallCache Cache = OpenCache();
			uint64 PrunedSize = 0, RewrittenSize = 0;
			REQUIRE(FAccess::Prune(*Cache, CasType, Containers, MountIds, PrunedSize, RewrittenSize).HasValue());
			CHECK(PrunedSize == (ChunkCount - UE_ARRAY_COUNT(Kept)) * ChunkSize);
			CHECK_FALSE(Cache->IsPrunePending(CasType));
			CheckKeptChunks(*Cache, Kept);
		}

		FScopedInstallCache Cache = OpenCache();
		CheckKeptChunks(*Cache, Kept);
		CHECK_FALSE(Cache->IsPrunePending(CasType));
	}

	SECTION("PruneLeavesBlocksBelowTheStaleRatio")
	{
		CasConfig.PruneMinStaleRatio = 0.5f;

		// Block 0 is a quarter stale and is kept whole, block 1 three quarters stale and rewritten, blocks 2 and 3 are deleted
		TArray<FCasAddr> KeptAddrs = { ChunkAddrs[0], ChunkAddrs[1], ChunkAddrs[2], ChunkAddrs[5] };
		const TSharedRef<FAccess::FTestContainer> Base = FAccess::MakeContainer(TEXT("Base"), KeptAddrs, ChunkSize);

		FScopedInstallCache Cache = OpenCache();
		const FCasBlockId FirstBlock = FAccess::FindChunk(*Cache, CasType, ChunkAddrs[0]).BlockId;
		uint64 PrunedSize = 0, RewrittenSize = 0;
		REQUIRE(FAccess::Prune(*Cache, CasType, { Base }, { FString(TEXT("Base")) }, PrunedSize, RewrittenSize).HasValue());
		CHECK(PrunedSize == 11 * ChunkSize);
		CHECK(RewrittenSize == ChunkSize);
		CHECK_FALSE(Cache->IsPrunePending(CasType));

		// The stale chunk in the kept block stays until the block is evicted
		CHECK(FAccess::FindChunk(*Cache, CasType, ChunkAddrs[0]).BlockId == FirstBlock);
		CHECK(FAccess::FindChunk(*Cache, CasType, ChunkAddrs[3]).BlockId == FirstBlock);
		CheckKeptChunks(*Cache, MakeArrayView<const uint32>({ 0u, 1u, 2u, 3u, 5u }));
	}

	SECTION("PruneKeepsPendingContainersOfListedMountIds")
	{
		auto Addrs = [&ChunkAddrs](TConstArrayView<uint32> Indices)
		{
			TArray<FCasAddr> Result;
			for (uint32 Idx : Indices)
			{
				Result.Add(ChunkAddrs[Idx]);
			}
			return Result;
		};

		// Base has one container mounted and one waiting on its encryption key, listed twice in different case
		const TSharedRef<FAccess::FTestContainer> Mounted	= FAccess::MakeContainer(TEXT("Base"), Addrs({ 0, 1 }), ChunkSize);
		const TSharedRef<FAccess::FTestContainer> Pending	= FAccess::MakeContainer(TEXT("Base"), Addrs({ 4, 5, 6 }), ChunkSize, FAccess::EContainerState::Pending);
		const TArray<TSharedRef<FAccess::FTestContainer>> Containers = { Mounted, Pending };
		const uint32 Kept[] = { 0, 1, 4, 5, 6 };

		FScopedInstallCache Cache = OpenCache();
		uint64 PrunedSize = 0, RewrittenSize = 0;
		REQUIRE(FAccess::Prune(*Cache, CasType, Containers, { FString(TEXT("Base")), FString(TEXT("base")) }, PrunedSize, RewrittenSize).HasValue());
		CHECK(PrunedSize == (ChunkCount - UE_ARRAY_COUNT(Kept)) * ChunkSize);
		CheckKeptChunks(*Cache, Kept);

		// A MountId with only a pending container counts as mounted
		const TSharedRef<FAccess::FTestContainer> OnlyPending = FAccess::MakeContainer(TEXT("Later"), Addrs({ 0 }), ChunkSize, FAccess::EContainerState::Pending);
		CHECK(FAccess::Prune(*Cache, CasType, { OnlyPending }, { FString(TEXT("Later")) }, PrunedSize, RewrittenSize).HasValue());
		CheckKeptChunks(*Cache, MakeArrayView<const uint32>({ 0u }));
	}

	SECTION("ReadsFindChunksThatMovedAfterTheLookup")
	{
		FScopedInstallCache Cache = OpenCache();
		FCas& Cas = FAccess::GetCacheState(*Cache, CasType).Cas;

		// Chunk 5 is kept and moves out of block 1, which is deleted. Chunk 6 is dropped with it.
		const FCasLocation MovedFrom = FAccess::FindChunk(*Cache, CasType, ChunkAddrs[5]);
		const FCasLocation DroppedFrom = FAccess::FindChunk(*Cache, CasType, ChunkAddrs[6]);
		const FCasAddr KeptAddrs[] = { ChunkAddrs[5] };
		uint64 FreedBytes = 0, RewrittenBytes = 0;
		REQUIRE(FAccess::Compact(*Cache, CasType, KeptAddrs, FreedBytes, RewrittenBytes).HasValue());
		REQUIRE(Cas.ContainsBlock(MovedFrom.BlockId) == false);

		// The kept chunk is found where it moved to, and its new block opens
		FCasLocation Loc = MovedFrom;
		CHECK(Cas.OpenRead(Loc.BlockId).HasError());
		CHECK(FindMovedChunk(Cas, ChunkAddrs[5], Loc));
		CHECK(Loc == FAccess::FindChunk(*Cache, CasType, ChunkAddrs[5]));
		CHECK(Cas.OpenRead(Loc.BlockId).HasValue());
		// It doesn't move again
		CHECK_FALSE(FindMovedChunk(Cas, ChunkAddrs[5], Loc));

		// The dropped chunk is gone
		Loc = DroppedFrom;
		CHECK_FALSE(FindMovedChunk(Cas, ChunkAddrs[6], Loc));
		CHECK(Loc == DroppedFrom);
	}

	SECTION("NothingToDropChangesNothing")
	{
		FScopedInstallCache Cache = OpenCache();
		const FCasBlockId CurrentBlock = FAccess::GetCurrentBlock(*Cache, CasType);

		uint64 FreedBytes = 0, RewrittenBytes = 0;
		REQUIRE(FAccess::Compact(*Cache, CasType, ChunkAddrs, FreedBytes, RewrittenBytes).HasValue());
		CHECK(FreedBytes == 0);
		CHECK(RewrittenBytes == 0);
		CHECK(FAccess::GetCurrentBlock(*Cache, CasType) == CurrentBlock);
	}
}

TEST_CASE("IoStore::OnDemand::InstallCache::CompactBlocksInOrder", "[IoStoreOnDemand][InstallCache]")
{
	constexpr uint64 MinBlockSize = 50;
	constexpr uint64 MaxBlockSize = 100;

	struct FWalk
	{
		TArray<ECompactStep> Steps;
		uint64 FreedBytes = 0;
	};

	// Rewritten bytes fill the open output block, a new one once it is full
	auto Walk = [](TConstArrayView<FCompactBlock> Blocks, double MinStaleRatio = 0.0) -> FWalk
	{
		FWalk Result;
		uint64 OutputSize = 0;
		FResult WalkResult = CompactBlocksInOrder(Blocks, MinBlockSize, MaxBlockSize, MinStaleRatio,
			[&Result, &OutputSize](const FCompactBlock& Block, ECompactStep Step, uint64& OutOutputSize) -> FResult
			{
				Result.Steps.Add(Step);
				if (Step == ECompactStep::Rewrite)
				{
					OutputSize += Block.LiveSize;
					if (OutputSize > MaxBlockSize)
					{
						OutputSize -= MaxBlockSize;
					}
				}
				else if (Step == ECompactStep::Keep)
				{
					OutputSize = 0;
				}
				OutOutputSize = OutputSize;
				return MakeValue();
			},
			Result.FreedBytes);
		CHECK(WalkResult.HasValue());
		return Result;
	};

	auto MakeBlock = [](uint32 Id, uint64 FileSize, uint64 LiveSize)
	{
		return FCompactBlock{ .BlockId = FCasBlockId(Id), .FileSize = FileSize, .LiveSize = LiveSize };
	};

	SECTION("StaleBlocksAreRewrittenAndDeleted")
	{
		const FCompactBlock Blocks[] = { MakeBlock(1, 100, 30), MakeBlock(2, 100, 0), MakeBlock(3, 100, 40) };
		const FWalk Result = Walk(Blocks);
		CHECK(Result.Steps == TArray<ECompactStep>{ ECompactStep::Rewrite, ECompactStep::Delete, ECompactStep::Rewrite });
		CHECK(Result.FreedBytes == 230);
	}

	SECTION("LiveBlockSealsTheOutputSoNothingMovesPastIt")
	{
		// The output holds 30 bytes, too few to keep, but the live block does not fit with them
		const FCompactBlock Blocks[] = { MakeBlock(1, 100, 30), MakeBlock(2, 100, 100), MakeBlock(3, 100, 40) };
		const FWalk Result = Walk(Blocks);
		CHECK(Result.Steps == TArray<ECompactStep>{ ECompactStep::Rewrite, ECompactStep::Keep, ECompactStep::Rewrite });
		CHECK(Result.FreedBytes == 130);
	}

	SECTION("LiveBlockThatFitsIsMergedIntoASmallOutput")
	{
		const FCompactBlock Blocks[] = { MakeBlock(1, 100, 30), MakeBlock(2, 60, 60), MakeBlock(3, 20, 20) };
		const FWalk Result = Walk(Blocks);
		// 30 + 60 reaches MinBlockSize, so the next live block is kept
		CHECK(Result.Steps == TArray<ECompactStep>{ ECompactStep::Rewrite, ECompactStep::Rewrite, ECompactStep::Keep });
		CHECK(Result.FreedBytes == 70);
	}

	SECTION("BlocksBelowTheStaleRatioAreKept")
	{
		// 10% and 30% stale with a 25% threshold, then a fully stale block
		const FCompactBlock Blocks[] = { MakeBlock(1, 100, 90), MakeBlock(2, 100, 70), MakeBlock(3, 100, 0) };
		const FWalk Result = Walk(Blocks, /*MinStaleRatio*/ 0.25);
		CHECK(Result.Steps == TArray<ECompactStep>{ ECompactStep::Keep, ECompactStep::Rewrite, ECompactStep::Delete });
		CHECK(Result.FreedBytes == 130);
	}

	SECTION("TheCurrentBlockIsNeverMerged")
	{
		FCompactBlock Current = MakeBlock(2, 60, 60);
		Current.bCanMerge = false;
		const FCompactBlock Blocks[] = { MakeBlock(1, 100, 30), Current };
		const FWalk Result = Walk(Blocks);
		CHECK(Result.Steps == TArray<ECompactStep>{ ECompactStep::Rewrite, ECompactStep::Keep });
	}

	SECTION("LiveBlocksWithoutAnOutputAreKept")
	{
		const FCompactBlock Blocks[] = { MakeBlock(1, 10, 10), MakeBlock(2, 100, 100), MakeBlock(3, 10, 0) };
		const FWalk Result = Walk(Blocks);
		CHECK(Result.Steps == TArray<ECompactStep>{ ECompactStep::Keep, ECompactStep::Keep, ECompactStep::Delete });
		CHECK(Result.FreedBytes == 10);
	}

	SECTION("DeletingABlockLeavesTheOutputOpen")
	{
		const FCompactBlock Blocks[] = { MakeBlock(1, 100, 30), MakeBlock(2, 100, 0), MakeBlock(3, 20, 20) };
		const FWalk Result = Walk(Blocks);
		CHECK(Result.Steps == TArray<ECompactStep>{ ECompactStep::Rewrite, ECompactStep::Delete, ECompactStep::Rewrite });
	}

	SECTION("StepErrorStopsTheWalk")
	{
		const FCompactBlock Blocks[] = { MakeBlock(1, 100, 0), MakeBlock(2, 100, 0) };
		uint64 FreedBytes = 0;
		int32 StepCount = 0;
		FResult Result = CompactBlocksInOrder(Blocks, MinBlockSize, MaxBlockSize, 0.0,
			[&StepCount](const FCompactBlock&, ECompactStep, uint64&) -> FResult
			{
				++StepCount;
				return MakeCasError<void>(EOnDemandInstallCasType::General, UE::IoStore::OnDemand::ECasErrorCode::DeleteBlockFailed, EIoErrorCode::DeleteError, TEXT("Test"));
			},
			FreedBytes);
		CHECK(Result.HasError());
		CHECK(StepCount == 1);
		CHECK(FreedBytes == 0);
	}
}

TEST_CASE("IoStore::OnDemand::InstallCache::EstimateInstall", "[IoStoreOnDemand][InstallCache]")
{
	constexpr uint64 MaxCacheSize	= 100;
	constexpr uint64 CacheSize		= 40;
	constexpr uint64 PendingSize	= 10;
	constexpr uint64 ReferencedSize	= 20;

	SECTION("FitsInFreeSpace")
	{
		const FOnDemandInstallCacheEstimate Estimate = EstimateCacheInstall(MaxCacheSize, CacheSize, PendingSize, ReferencedSize, 50);
		CHECK(Estimate.DownloadSize == 50);
		CHECK(Estimate.EvictSize == 0);
		CHECK_FALSE(Estimate.bWouldFail);
	}

	SECTION("EvictsWhatDoesNotFit")
	{
		// Everything but the referenced and pending bytes can be evicted
		const FOnDemandInstallCacheEstimate Estimate = EstimateCacheInstall(MaxCacheSize, CacheSize, PendingSize, ReferencedSize, 70);
		CHECK(Estimate.EvictSize == 20);
		CHECK_FALSE(Estimate.bWouldFail);
	}

	SECTION("FailsWhenKeptContentLeavesTooLittleRoom")
	{
		const FOnDemandInstallCacheEstimate Estimate = EstimateCacheInstall(MaxCacheSize, CacheSize, PendingSize, ReferencedSize, 71);
		CHECK(Estimate.EvictSize == 21);
		CHECK(Estimate.bWouldFail);
	}

	SECTION("CacheAlreadyFull")
	{
		const FOnDemandInstallCacheEstimate Estimate = EstimateCacheInstall(MaxCacheSize, MaxCacheSize, PendingSize, ReferencedSize, 10);
		CHECK(Estimate.EvictSize == 20);
		CHECK_FALSE(Estimate.bWouldFail);
	}

	SECTION("NothingToDownloadNeverFails")
	{
		// EstimateInstall skips measuring a cache it downloads nothing into, which relies on this estimate being empty
		const FOnDemandInstallCacheEstimate Estimate = EstimateCacheInstall(MaxCacheSize, MaxCacheSize * 2, PendingSize, 95, 0);
		CHECK(Estimate.DownloadSize == 0);
		CHECK(Estimate.EvictSize == 0);
		CHECK_FALSE(Estimate.bWouldFail);
		CHECK_FALSE(EstimateCacheInstall(MaxCacheSize, MaxCacheSize, PendingSize, 95, 0).bWouldFail);
		CHECK(EstimateCacheInstall(MaxCacheSize, MaxCacheSize, PendingSize, 95, 1).bWouldFail);
	}
}

#endif // WITH_IOSTORE_ONDEMAND_TESTS

} // namespace UE::IoStore
