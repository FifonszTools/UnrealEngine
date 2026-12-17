// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnDemandIoStore.h"

#include "Algo/Accumulate.h"
#include "Async/AsyncFileHandle.h"
#include "AnalyticsEventAttribute.h"
#include "Algo/AnyOf.h"
#include "Algo/Find.h"
#include "Algo/RemoveIf.h"
#include "Algo/Sort.h"
#include "Algo/Transform.h"
#include "Algo/Unique.h"
#include "Algo/IsSorted.h"
#include "Async/UniqueLock.h"
#include "Containers/BitArray.h"
#include "Containers/Map.h"
#include "Containers/StringConv.h"
#include "Containers/Ticker.h"
#include "DebugCommands.h"
#include "Experimental/IO/IoStatusError.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/LowLevelMemTracker.h"
#include "HAL/PlatformFile.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "IndexedCacheStorageManager.h"
#include "IO/IoChunkEncoding.h"
#include "IO/IoContainerHeader.h"
#include "IO/IoDispatcher.h"
#include "IO/IoDispatcherInternal.h"
#include "IO/IoStatus.h"
#include "IO/IoStoreOnDemand.h"
#include "IO/OnDemandDevelopmentExtension.h"
#include "IO/OnDemandError.h"
#include "IO/PackageId.h"
#include "Features/IModularFeatures.h"
#include "Misc/PathTypes.h"
#include "Serialization/PackageStore.h"
#include "IasCache.h"
#include "Logging/StructuredLog.h"
#include "Misc/ByteSwap.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"
#include "Misc/CoreDelegatesInternal.h"
#include "Misc/EncryptionKeyManager.h"
#include "Misc/Guid.h"
#include "Misc/PackagePath.h"
#include "Misc/PathViews.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "OnDemandConfig.h"
#include "OnDemandContentInstallReplay.h"
#include "OnDemandHttpClient.h"
#include "OnDemandHttpIoDispatcher.h"
#include "OnDemandHttpIoDispatcherBackend.h"
#include "OnDemandInstallCache.h"
#include "OnDemandContentInstaller.h"
#include "OnDemandMisc.h"
#include "OnDemandPackageStoreBackend.h"
#include "ProfilingDebugging/AssetMetadataTrace.h"
#include "Serialization/MemoryReader.h"
#include "Statistics.h"
#include "Templates/AlignmentTemplates.h"

#include <atomic>

#if !(UE_BUILD_SHIPPING|UE_BUILD_TEST)
#include "String/LexFromString.h"
#endif

#if WITH_IOSTORE_ONDEMAND_TESTS
#include "Math/RandomStream.h"
#include "Serialization/LargeMemoryWriter.h"
#include "TestHarness.h"
#endif // WITH_IOSTORE_ONDEMAND_TESTS

#ifndef UE_IOSTORE_ONDEMAND_DEVMODE_ENABLED
#define UE_IOSTORE_ONDEMAND_DEVMODE_ENABLED 0
#endif

///////////////////////////////////////////////////////////////////////////////
namespace UE::IoStore
{

bool GIaxPackageStreamingEnabled = false;
static FAutoConsoleVariableRef CVar_PackageStreamingEnabled(
	TEXT("iax.PackageStreamingEnabled"),
	GIaxPackageStreamingEnabled,
	TEXT("Enables streaming packages without pre-installing into the install cache.")
);

bool GIaxMemoryMapTocEnabled = true;
static FAutoConsoleVariableRef CVar_IaxMemoryMappedTocEnabled(
	TEXT("iax.MemoryMappedTocEnabled"),
	GIaxMemoryMapTocEnabled,
	TEXT("Whether container TOC memory-mapping is enabled.")
);

static TAutoConsoleVariable<bool> CVarIaxCompactPackageStoreEnabled(
	TEXT("iax.CompactPackageStoreEnabled"),
	PLATFORM_IOS || PLATFORM_ANDROID,
	TEXT("Whether install-on-demand container headers are read in place from the memory-mapped TOC instead of building package lookup maps.")
);

bool GIaxDevModeEnabled = UE_IOSTORE_ONDEMAND_DEVMODE_ENABLED;
static FAutoConsoleVariableRef CVar_IaxDevModeEnabled (
	TEXT("iax.DevModeEnabled"),
	GIaxDevModeEnabled,
	TEXT("Whether IAX development mode is enabled or not.")
);

bool GIaxRetryInstallCacheStorageCreationForever = true;
static FAutoConsoleVariableRef CVar_IaxRetryInstallCacheStorageCreationForever(
	TEXT("iax.RetryInstallCacheStorageCreationForever"),
	GIaxRetryInstallCacheStorageCreationForever,
	TEXT("Whether a failed indexed cache storage creation is retried until it succeeds.")
);

bool GIaxReportAnalyticsEnabled = true;
static FAutoConsoleVariableRef CVar_IaxReportAnalytics(
	TEXT("iax.ReportAnalytics"),
	GIaxReportAnalyticsEnabled,
	TEXT("Whether IAX statistics are reported to the analytics system.")
);

static std::atomic<bool> GReportInstallCacheStorageCreationFailed{ false };

// Utility function to complete a request that can't run with Error, on the game thread
template <typename FResultType, typename FCompletedType>
static void CompleteOnGameThread(FCompletedType&& OnCompleted, UE::UnifiedError::FError&& Error)
{
	if (!OnCompleted)
	{
		return;
	}

	FResultType Result;
	Result.Error = MoveTemp(Error);
	ExecuteOnGameThread(
		UE_SOURCE_LOCATION,
		[OnCompleted = MoveTemp(OnCompleted), Result = MoveTemp(Result)]() mutable
		{
			OnCompleted(MoveTemp(Result));
		});
}

extern int32 GIasHttpCacheJournalMagic;

///////////////////////////////////////////////////////////////////////////////
bool IsDevModeEnabled()
{
#if UE_BUILD_SHIPPING
	return false;
#else
	static bool bDevModeEnabled = FParse::Param(FCommandLine::Get(), TEXT("iax.DevMode"));
	static bool bDevModeDisabled = FParse::Param(FCommandLine::Get(), TEXT("iax.DisableDevMode"));

	return !bDevModeDisabled && (GIaxDevModeEnabled || bDevModeEnabled);
#endif
}

///////////////////////////////////////////////////////////////////////////////
bool IsPackageStreamingEnabled()
{
#if UE_BUILD_SHIPPING
	return false;
#else
	static bool bPackageStreamingEnabled = FParse::Param(FCommandLine::Get(), TEXT("iax.PackageStreamingEnabled"));
	return bPackageStreamingEnabled || GIaxPackageStreamingEnabled;
#endif
}

///////////////////////////////////////////////////////////////////////////////
bool IsIasEnabled()
{
#if UE_BUILD_SHIPPING
	return true;
#else
	bool bEnabled = true;
#if WITH_EDITOR
	static const bool bEnabledInEditor = []
	{
		bool bConfigValue = false;
		if (GConfig)
		{
			GConfig->GetBool(TEXT("Ias"), TEXT("EnableInEditor"), bConfigValue, GEngineIni);
		}
		return bConfigValue;
	}();
	bEnabled = bEnabledInEditor;
#endif // WITH_EDITOR
	static bool bNoIas = FParse::Param(FCommandLine::Get(), TEXT("NoIas"));
	return bEnabled && !bNoIas;
#endif
}

///////////////////////////////////////////////////////////////////////////////
namespace Private
{

///////////////////////////////////////////////////////////////////////////////
static TIoStatusOr<FIoBuffer> DecodeChunk(const FOnDemandChunkInfo& ChunkInfo, FMemoryView EncodedChunk)
{
	FIoChunkDecodingParams Params;
	Params.CompressionFormat = ChunkInfo.CompressionFormat();
	Params.EncryptionKey = ChunkInfo.EncryptionKey();
	Params.BlockSize = ChunkInfo.BlockSize();
	Params.TotalRawSize = ChunkInfo.RawSize();
	Params.RawOffset = 0;
	Params.EncodedOffset = 0;
	Params.EncodedBlockSize = ChunkInfo.Blocks();
	Params.BlockHash = ChunkInfo.BlockHashes();

	FIoBuffer OutRawChunk = FIoBuffer(ChunkInfo.RawSize());
	if (FIoChunkEncoding::Decode(Params, EncodedChunk, OutRawChunk.GetMutableView()) == false)
	{
		FIoStatus Status = FIoStatusBuilder(EIoErrorCode::ReadError)
			<< TEXT("Failed to decode container chunk");
		return Status;
	}

	return OutRawChunk;
}

///////////////////////////////////////////////////////////////////////////////
static TIoStatusOr<FIoContainerHeader> DeserializeContainerHeader(const FOnDemandChunkInfo& ChunkInfo, FMemoryView EncodedHeaderChunk, bool bReadSoftRefs)
{
	TIoStatusOr<FIoBuffer> Chunk = DecodeChunk(ChunkInfo, EncodedHeaderChunk);
	if (Chunk.IsOk() == false)
	{
		return Chunk.Status();
	}

	FIoContainerHeader OutHeader;
	FMemoryReaderView Ar(Chunk.ValueOrDie().GetView());
	Ar << OutHeader;
	if (bReadSoftRefs && OutHeader.SoftPackageReferencesSerialInfo.Size > 0)
	{
		if (OutHeader.SoftPackageReferencesSerialInfo.Offset < 0)
		{
			FIoStatus Status = FIoStatusBuilder(EIoErrorCode::ReadError)
				<< FString::Printf(TEXT("Invalid soft package reference offset '%" INT64_FMT "'"), OutHeader.SoftPackageReferencesSerialInfo.Offset);
			return Status;
		}
		if ((OutHeader.SoftPackageReferencesSerialInfo.Offset + OutHeader.SoftPackageReferencesSerialInfo.Size) > Ar.TotalSize())
		{
			FIoStatus Status = FIoStatusBuilder(EIoErrorCode::ReadError)
				<< FString::Printf(TEXT("Soft package reference offset '%" INT64_FMT "' and size '%" INT64_FMT "' will seek past the end of archive size '%" INT64_FMT "'"),
					OutHeader.SoftPackageReferencesSerialInfo.Offset,
					OutHeader.SoftPackageReferencesSerialInfo.Size,
					Ar.TotalSize());
			return Status;
		}
		Ar.Seek(OutHeader.SoftPackageReferencesSerialInfo.Offset);
		OutHeader.SerializeSoftPackageReferences(Ar);
	}
	Ar.Close();

	if (Ar.IsError() || Ar.IsCriticalError())
	{
		FIoStatus Status = FIoStatusBuilder(EIoErrorCode::FileNotOpen) << TEXT("Failed to serialize container header");
		return Status;
	}

	return OutHeader; 
}

///////////////////////////////////////////////////////////////////////////////
// EIoContainerHeaderInPlaceFallback reasons since the last analytics report
static std::atomic<uint32> GHeaderInPlaceFallbacks{ 0 };

static void ReportHeaderInPlaceFallback(const FOnDemandContainer& Container, EIoContainerHeaderInPlaceFallback Fallback, FStringView Reason)
{
	GHeaderInPlaceFallbacks.fetch_or(uint32(Fallback), std::memory_order_relaxed);
	UE_LOGF(LogIoStoreOnDemand, Log, "Container header of '%ls' is not read in place (%.*ls)", *Container.Name(), Reason.Len(), Reason.GetData());
}

///////////////////////////////////////////////////////////////////////////////
// Leaves the container's header members unchanged on a fallback
static FIoStatus ReadHeaderInPlace(
	FOnDemandContainer& Container,
	const FOnDemandChunkInfo& ChunkInfo,
	const FIoBuffer& EncodedHeaderChunk,
	bool bReadSoftRefs,
	const FOnDemandPackageLookup& TocLookup)
{
	const FMemoryView EncodedHeader = EncodedHeaderChunk.GetView();
	if (Container.HasAnyFlags(EOnDemandContainerFlags::Encrypted))
	{
		ReportHeaderInPlaceFallback(Container, EIoContainerHeaderInPlaceFallback::Encrypted, TEXTVIEW("encrypted"));
		return FIoStatus::Ok;
	}

	const Serialization::V2::FOnDemandChunkBlockInfo& BlockInfo = ChunkInfo.ChunkEntry().BlockInfo;
	if (BlockInfo.Count() > 1 && uint64(BlockInfo.Offset()) + BlockInfo.Count() > uint64(Container.BlockSizes.Num()))
	{
		return FIoStatusBuilder(EIoErrorCode::CorruptToc) << TEXT("Container header block info of '") << Container.Name() << TEXT("' is out of bounds");
	}

	const TConstArrayView<uint32> EncodedBlockSizes = ChunkInfo.Blocks();
	const uint64 RawSize = ChunkInfo.RawSize();
	const uint64 BlockSize = ChunkInfo.BlockSize();
	if (BlockSize == 0
		|| IsAligned(BlockSize, FAES::AESBlockSize) == false
		|| RawSize == 0
		|| uint64(EncodedBlockSizes.Num()) != (RawSize + BlockSize - 1) / BlockSize
		|| EncodedHeader.GetSize() != ChunkInfo.EncodedSize())
	{
		ReportHeaderInPlaceFallback(Container, EIoContainerHeaderInPlaceFallback::EncodedBlocks, TEXTVIEW("unexpected block layout"));
		return FIoStatus::Ok;
	}
	for (int32 BlockIndex = 0; BlockIndex < EncodedBlockSizes.Num(); ++BlockIndex)
	{
		const uint64 RawBlockSize = FMath::Min(BlockSize, RawSize - uint64(BlockIndex) * BlockSize);
		if (EncodedBlockSizes[BlockIndex] != RawBlockSize)
		{
			ReportHeaderInPlaceFallback(Container, EIoContainerHeaderInPlaceFallback::EncodedBlocks, TEXTVIEW("compressed block"));
			return FIoStatus::Ok;
		}
	}

	// Checked before hashing to skip the hash for older versions
	const FMemoryView RawHeader = EncodedHeader.Left(RawSize);
	if (IsAligned(RawHeader.GetData(), alignof(uint64)) == false
		|| RawHeader.GetSize() < sizeof(uint32) * 2
		|| static_cast<const uint32*>(RawHeader.GetData())[1] < uint32(EIoContainerHeaderVersion::AlignedArrays))
	{
		ReportHeaderInPlaceFallback(Container, EIoContainerHeaderInPlaceFallback::Format, TEXTVIEW("older version or misaligned"));
		return FIoStatus::Ok;
	}

	if (FOnDemandChunkHash::HashBuffer(EncodedHeader) != ChunkInfo.ChunkEntry().Hash)
	{
		GHeaderInPlaceFallbacks.fetch_or(uint32(EIoContainerHeaderInPlaceFallback::HashMismatch), std::memory_order_relaxed);
		return FIoStatusBuilder(EIoErrorCode::CorruptToc) << TEXT("Container header of '") << Container.Name() << TEXT("' does not match its hash");
	}

	// EncodedHeaderChunk wraps Container.Storage's mapping, which outlives ContainerHeaderStorage in the same container
	FIoContainerHeaderView ContainerHeader;
	FIoContainerHeaderStorage HeaderStorage;
	const EIoContainerHeaderReadOptions ReadOptions = bReadSoftRefs ? EIoContainerHeaderReadOptions::ReadSoftPackageReferences : EIoContainerHeaderReadOptions::None;
	if (const FIoStatus Status = FIoContainerHeaderView::Read(FIoBuffer(RawHeader, EncodedHeaderChunk), ReadOptions, ContainerHeader, HeaderStorage); Status.IsOk() == false)
	{
		if (Status.GetErrorCode() == EIoErrorCode::CorruptToc)
		{
			GHeaderInPlaceFallbacks.fetch_or(uint32(EIoContainerHeaderInPlaceFallback::Corrupt), std::memory_order_relaxed);
			return FIoStatusBuilder(EIoErrorCode::CorruptToc) << TEXT("Container header of '") << Container.Name() << TEXT("' is corrupt: ") << Status.ToString();
		}
		ReportHeaderInPlaceFallback(Container, EIoContainerHeaderInPlaceFallback::Format, Status.ToString());
		return FIoStatus::Ok;
	}

	FOnDemandPackageLookup PackageLookup = TocLookup;
	if (PackageLookup.Validate(ContainerHeader) == false)
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, "Ignoring package lookup tables of '%ls' that do not match its container header", *Container.Name());
	}
	Container.ContainerHeaderStorage = MoveTemp(HeaderStorage);
	Container.ContainerHeader = ContainerHeader;
	Container.PackageLookup = PackageLookup;
	UE_LOGF(LogIoStoreOnDemand, Log, "Read container header of '%ls' in place, Packages=%d, SoftPackageIds=%d, LookupTables=%d",
		*Container.Name(), ContainerHeader.PackageIds.Num(), ContainerHeader.SoftPackageIds.Num(), int32(PackageLookup.HasTables()));
	return FIoStatus::Ok;
}

///////////////////////////////////////////////////////////////////////////////
static FIoStatus DeserializeContainerHeader(FSharedOnDemandContainer Container, const FIoBuffer& EncodedHeaderChunk)
{
	const FOnDemandPackageLookup TocLookup = MoveTemp(Container->PackageLookup);
	Container->PackageLookup = FOnDemandPackageLookup();

	// Only serialize package dependencies for containers used for installing content or when stream-all-the-things is enabled
	const bool bShouldSerializeHeader = EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::InstallOnDemand) || IsPackageStreamingEnabled();
	if (bShouldSerializeHeader == false || EncodedHeaderChunk.GetView().IsEmpty())
	{
		Container->ContainerHeaderStorage = FIoContainerHeaderStorage(FIoContainerHeader());
		return FIoStatus::Ok;
	}

	const FIoChunkId ChunkId			= CreateContainerHeaderChunkId(Container->ContainerId());
	const FOnDemandChunkInfo ChunkInfo	= FOnDemandChunkInfo::Find(Container, ChunkId);

	// Create an empty header if the container does not have package dependencies
	if (ChunkInfo.IsValid() == false)
	{
		Container->ContainerHeaderStorage = FIoContainerHeaderStorage(FIoContainerHeader());
		return FIoStatus::Ok;
	}

	const bool bReadSoftRefs = EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::WithSoftReferences);
	// Patched containers mark deleted packages in their deserialized header, and their TOCs have no lookup tables
	const bool bTryInPlace = Container->bCompactPackageStore
		&& EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::InstallOnDemand)
		&& EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::Patch) == false
		&& FPlatformProperties::SupportsMemoryMappedFiles();
	if (bTryInPlace)
	{
		if (Container->Storage.StorageType() == Serialization::FOnDemandTocStorageType::MemoryMapped
			&& Container->Storage.GetView().Contains(EncodedHeaderChunk.GetView()))
		{
			if (const FIoStatus Status = ReadHeaderInPlace(*Container, ChunkInfo, EncodedHeaderChunk, bReadSoftRefs, TocLookup); Status.IsOk() == false)
			{
				return Status;
			}
			if (Container->ContainerHeaderStorage.GetStorageType() == EIoContainerHeaderStorageType::InPlace)
			{
				return FIoStatus::Ok;
			}
		}
		else
		{
			ReportHeaderInPlaceFallback(*Container, EIoContainerHeaderInPlaceFallback::NotMapped, TEXTVIEW("not memory-mapped"));
		}
	}

	TIoStatusOr<FIoContainerHeader> Result = Private::DeserializeContainerHeader(ChunkInfo, EncodedHeaderChunk.GetView(), bReadSoftRefs);
	if (Result.IsOk() == false)
	{
		if (bTryInPlace)
		{
			GHeaderInPlaceFallbacks.fetch_or(uint32(EIoContainerHeaderInPlaceFallback::LoadFailed), std::memory_order_relaxed);
		}
		return Result.Status();
	}

	// The header's array allocations survive the move into the storage
	FIoContainerHeader Header = Result.ConsumeValueOrDie();
	if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::Patch))
	{
		Header.PatchFlags.SetNumZeroed(Header.PackageIds.Num());

		int32 DeletedPackageCount = 0;
		for (int32 Idx = 0; Idx < Header.PackageIds.Num(); ++Idx)
		{
			if (Algo::BinarySearch(Container->ChunkIds, CreatePackageDataChunkId(Header.PackageIds[Idx])) == INDEX_NONE)
			{
				Header.PatchFlags[Idx] = EIoContainerHeaderPatchFlags::Deleted;
				++DeletedPackageCount;
			}
		}

		UE_LOGF(LogIoStoreOnDemand, Display, "Patched container '%ls' marked %d of %d package(s) as deleted in its container header",
			*Container->Name(), DeletedPackageCount, Header.PackageIds.Num());
		Container->PackagePatchFlags = MoveTemp(Header.PatchFlags);
	}
	Container->ContainerHeader = Header.AsView();
	Container->ContainerHeaderStorage = FIoContainerHeaderStorage(MoveTemp(Header));
	return FIoStatus::Ok;
}

///////////////////////////////////////////////////////////////////////////////
static void LogMounted(FSharedOnDemandContainer Container)
{
	using namespace UE::IoStore::Serialization;

	TStringBuilder<128> Sb;
	Sb << Container->Flags;
	UE_LOGF(LogIoStoreOnDemand, Log, "Mounting container '%ls', MountId='%ls', Order=%d, Entries=%d, Flags='%ls', InstallCas='%ls', HostGroup='%ls', TocSize=%.2lf KiB, Storage='%ls'",
		*Container->Name(), *Container->MountId, Container->MountOrder, Container->ChunkEntries.Num(), Sb.ToString(), LexToString(Container->InstallCasType), *Container->HostGroupName.ToString(),
		double(Container->Storage.GetView().GetSize()) / 1024.0,
		Container->Storage.StorageType() == FOnDemandTocStorageType::MemoryMapped ? TEXT("MemoryMapped") : TEXT("Memory"));
}

/**
 * Uses the attached chunks of an install on-demand container in place from its TOC storage, or from its TOC file when
 * the view left them on disk. Installs resolve shader chunks through the shader libraries in a single pass, so every
 * shader library must be attached and every attached chunk must match its chunk entry, otherwise the container fails to
 * mount. Chunks left on disk are only checked by size here, their block hashes are checked when they are read.
 */
static FIoStatus LoadAttachedChunks(
	FOnDemandContainer& Container,
	TConstArrayView<FOnDemandAttachedChunkEntry> AttachedChunkEntries,
	FMemoryView AttachedChunks,
	int64 AttachedChunksFileOffset)
{
	Container.AttachedChunkEntries	= TConstArrayView<FOnDemandAttachedChunkEntry>();
	Container.AttachedChunks		= FMemoryView();
	Container.AttachedChunkFile.Reset();

	const bool bOnDisk = AttachedChunks.IsEmpty() && !AttachedChunkEntries.IsEmpty();

	for (const FIoChunkId& ChunkId : Container.ChunkIds)
	{
		if (ChunkId.GetChunkType() == EIoChunkType::ShaderCodeLibrary
			&& Algo::BinarySearchBy(AttachedChunkEntries, ChunkId, &FOnDemandAttachedChunkEntry::ChunkId) == INDEX_NONE)
		{
			return FIoStatusBuilder(EIoErrorCode::CorruptToc)
				<< TEXT("Shader library chunk '") << LexToString(ChunkId) << TEXT("' of container '") << Container.UniqueName()
				<< TEXT("' is not attached to the TOC");
		}
	}

	for (const FOnDemandAttachedChunkEntry& AttachedChunk : AttachedChunkEntries)
	{
		const FOnDemandChunkEntry* ChunkEntry = Container.FindChunkEntry(AttachedChunk.ChunkId);
		if (ChunkEntry == nullptr)
		{
			return FIoStatusBuilder(EIoErrorCode::CorruptToc)
				<< TEXT("Attached chunk '") << LexToString(AttachedChunk.ChunkId) << TEXT("' of container '") << Container.UniqueName()
				<< TEXT("' has no chunk entry");
		}

		const FMemoryView EncodedChunk = AttachedChunks.Mid(AttachedChunk.Offset, AttachedChunk.Size);
		const bool bMatches = AttachedChunk.Size == ChunkEntry->EncodedSize
			&& (bOnDisk || (EncodedChunk.GetSize() == ChunkEntry->EncodedSize && FOnDemandChunkHash::HashBuffer(EncodedChunk) == ChunkEntry->Hash));
		if (!bMatches)
		{
			return FIoStatusBuilder(EIoErrorCode::CorruptToc)
				<< TEXT("Attached chunk '") << LexToString(AttachedChunk.ChunkId) << TEXT("' of container '") << Container.UniqueName()
				<< TEXT("' doesn't match its chunk entry");
		}
	}

	Container.AttachedChunkEntries	= AttachedChunkEntries;
	Container.AttachedChunks		= AttachedChunks;
	if (bOnDisk)
	{
		Container.AttachedChunkFile = MakeUnique<FOnDemandAttachedChunkFile>(Container.TocPath, AttachedChunksFileOffset);
	}

	UE_CLOGF(!AttachedChunkEntries.IsEmpty(), LogIoStoreOnDemand, Log, "Loaded %d attached chunk(s) from the TOC of container '%ls' (%ls)",
		AttachedChunkEntries.Num(), *Container.UniqueName(),
		bOnDisk ? TEXT("OnDisk")
			: Container.Storage.StorageType() == UE::IoStore::Serialization::FOnDemandTocStorageType::MemoryMapped ? TEXT("MemoryMapped") : TEXT("Memory"));

	return FIoStatus::Ok;
}

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
/** Copy of the container fields the install replay records, taken while the container can't change. */
struct FReplayMountedContainer
{
	FString					MountId;
	FString					ContainerName;
	EOnDemandContainerFlags	Flags = EOnDemandContainerFlags::None;
	int32					EntryCount = 0;
};

static void AddReplayMountedContainer(TArray<FReplayMountedContainer>& Out, const FOnDemandContainer& Container)
{
	if (FOnDemandContentInstallReplayRecorder::Get() == nullptr)
	{
		return;
	}

	Out.Add(FReplayMountedContainer
	{
		.MountId		= Container.MountId,
		.ContainerName	= Container.Name(),
		.Flags			= Container.Flags,
		.EntryCount		= Container.ChunkEntries.Num()
	});
}

static void RecordReplayMountedContainers(TArray<FReplayMountedContainer>& Containers)
{
	if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get())
	{
		for (FReplayMountedContainer& Container : Containers)
		{
			Recorder->RecordContainerMounted(Container.MountId, MoveTemp(Container.ContainerName), Container.Flags, Container.EntryCount);
		}
	}
}
#endif // UE_ONDEMAND_INSTALL_REPLAY_ENABLED

} // namespace UE::IoStore::Private

///////////////////////////////////////////////////////////////////////////////
FOnDemandAttachedChunkFile::~FOnDemandAttachedChunkFile()
{
	// The chunk requests reading the file keep its container alive, so none are in flight. The platform I/O dispatcher
	// can already be shut down when the last container is destroyed.
	if (PlatformHandle.IsValid())
	{
		if (IPlatformIoDispatcher* PlatformIoDispatcher = FPlatformIoDispatcher::TryGet())
		{
			if (FIoStatus Status = PlatformIoDispatcher->CloseFile(PlatformHandle); !Status.IsOk())
			{
				UE_LOGF(LogIoStoreOnDemand, Warning, "Failed to close the TOC file '%ls', reason '%ls'", *Path, *Status.ToString());
			}
		}
	}
}

///////////////////////////////////////////////////////////////////////////////
const FOnDemandChunkEntry FOnDemandChunkInfo::NullEntry = {};

///////////////////////////////////////////////////////////////////////////////
static FString OnDemandContainerUniqueName(FStringView MountId, FStringView Name)
{
	return FString::Printf(TEXT("%.*s-%.*s"), MountId.Len(), MountId.GetData(), Name.Len(), Name.GetData());
}

FString FOnDemandContainer::UniqueName() const
{
	return OnDemandContainerUniqueName(MountId, Name());
}

FPackageIdsInChunkIdOrder::FPackageIdsInChunkIdOrder(TArray<FPackageId>&& InPackageIds)
	: PackageIds(MoveTemp(InPackageIds))
{
	// A chunk ID holds the package ID in native byte order. memcmp compares it from the lowest address, which orders it by
	// the value in network byte order on any host.
	Algo::SortBy(PackageIds, [](FPackageId PackageId)
	{
		return NETWORK_ORDER64(PackageId.Value());
	});
	PackageIds.SetNum(Algo::Unique(PackageIds));
}

void FOnDemandContainer::ForEachPackageChunk(
	const FPackageIdsInChunkIdOrder& PackageIds,
	TFunctionRef<void(int32 PackageIndex, const FIoChunkId& ChunkId, int32 EntryIndex)> Visitor) const
{
	using namespace UE::IoChunkId::Private;

	const TConstArrayView<FPackageId> SortedPackageIds = PackageIds.GetPackageIds();
	const int32 NumChunks = ChunkIds.Num();
	int32 Index = 0;
	for (int32 PackageIndex = 0; PackageIndex < SortedPackageIds.Num(); ++PackageIndex)
	{
		// ChunkIds is memcmp sorted and the package id is the leading 8 bytes, so a package's chunks are contiguous and
		// start at or after this id
		const FIoChunkId FirstPossibleChunkId = CreateIoChunkId(SortedPackageIds[PackageIndex].Value(), 0, EIoChunkType::Invalid);

		// The packages are sorted, so the search starts where the previous package ended. Doubling steps bound the lower
		// bound, so the search reads ChunkIds in order instead of from all over it as a search per package does.
		int32 Begin = Index;
		int32 End = Index;
		int32 Step = 1;
		while (End < NumChunks && ChunkIds[End] < FirstPossibleChunkId)
		{
			Begin = End + 1;
			End = FMath::Min(Begin + Step, NumChunks);
			Step *= 2;
		}

		Index = Begin + Algo::LowerBound(ChunkIds.Mid(Begin, End - Begin), FirstPossibleChunkId);
		for (; Index < NumChunks; ++Index)
		{
			const FIoChunkId& ChunkId = ChunkIds[Index];
			if (FMemory::Memcmp(ChunkId.GetData() + ChunkIdOffset, FirstPossibleChunkId.GetData() + ChunkIdOffset, sizeof(uint64)) != 0)
			{
				break;
			}

			Visitor(PackageIndex, ChunkId, Index);
		}
	}
}

///////////////////////////////////////////////////////////////////////////////
static Private::EResolveChunksToInstallOptions GetResolveOptionsForInstallSize(EOnDemandGetInstallSizeOptions Options)
{
	// Sizes measure the one shader map copy the content downloads; installs pin every copy.
	Private::EResolveChunksToInstallOptions ResolveOptions = Private::EResolveChunksToInstallOptions::ResolveOneShaderMapCopy;
	if (EnumHasAnyFlags(Options, EOnDemandGetInstallSizeOptions::IncludeSoftReferences))
	{
		ResolveOptions |= Private::EResolveChunksToInstallOptions::IncludeSoftReferences;
	}
	if (EnumHasAnyFlags(Options, EOnDemandGetInstallSizeOptions::PreferOnDemandPackageStore))
	{
		ResolveOptions |= Private::EResolveChunksToInstallOptions::PreferOnDemandPackageStore;
	}
	return ResolveOptions;
}

///////////////////////////////////////////////////////////////////////////////
FOnDemandIoStore::FOnDemandIoStore()
{
#if !UE_BUILD_SHIPPING
	DebugCommands = MakeUnique<FOnDemandDebugCommands>(this);
#endif // !UE_BUILD_SHIPPING

#if UE_WITH_IODISPATCHER_DEBUG_INFO
	IModularFeatures::Get().RegisterModularFeature(UE::IoDispatcherDebug::IIoDispatcherDebugInfoProvider::FeatureName, this);
#endif // UE_WITH_IODISPATCHER_DEBUG_INFO

	DiskCacheGovernor = IDiskCacheGovernor::MakeDiskCacheGovernor();

	FEncryptionKeyManager::Get().OnKeyAdded().AddRaw(this, &FOnDemandIoStore::OnEncryptionKeyAdded);
}

FOnDemandIoStore::~FOnDemandIoStore()
{
#if UE_WITH_IODISPATCHER_DEBUG_INFO
	// Unregisters from the modular features, which waits for any gather in progress.
	IModularFeatures::Get().UnregisterModularFeature(UE::IoDispatcherDebug::IIoDispatcherDebugInfoProvider::FeatureName, this);
#endif // UE_WITH_IODISPATCHER_DEBUG_INFO

#if UE_WITH_IODISPATCHER_REQUEST_OBSERVER
	// clear so the dispatcher can't call back after we're destroyed. Tested against this instance
	// because we may never have registered, or Set() rejected us.
	if (IIoDispatcherRequestObserver::Get() == this)
	{
		IIoDispatcherRequestObserver::Set(nullptr);
	}
#endif
#if UE_WITH_ASYNC_PACKAGE_IMPORT_OBSERVER
	if (IAsyncPackageImportObserver::Get() == this)
	{
		IAsyncPackageImportObserver::Set(nullptr);
	}
#endif

	FEncryptionKeyManager::Get().OnKeyAdded().RemoveAll(this);

	if (OnMountPakHandle.IsValid())
	{
		FCoreInternalDelegates::GetOnPakMountOperation().Remove(OnMountPakHandle);
	}

	if (OnServerPostForkHandle.IsValid())
	{
		FCoreDelegates::OnChildEndFramePostFork.Remove(OnServerPostForkHandle);
	}

#if !UE_BUILD_SHIPPING
	IModularFeatures::Get().OnModularFeatureRegistered().Remove(DevExtRegisteredHandle);
	IModularFeatures::Get().OnModularFeatureUnregistered().Remove(DevExtUnregisteredHandle);
#endif

	if (TickFuture.IsValid())
	{
		TickFuture.Wait();
	}

	Installer.Reset();
#if UE_IAS_CACHE_LAYOUT_DEBUG
	{
		// Waits for any layout query, so none keeps the dispatcher alive past the shutdown below.
		TUniqueLock Lock(DebugHttpDispatcherMutex);
		DebugHttpDispatcher.Reset();
	}
#endif
	if (FHttpIoDispatcher::IsInitialized())
	{
		FOnDemandHostGroupRegistry::Get().OnHostGroupRegistered().RemoveAll(this);
		if (FIoStatus Status = FHttpIoDispatcher::Shutdown(); Status.IsOk() == false)
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "Failed to shutdown HTTP I/O dispatcher, reason: %ls",
				*Status.ToString());
		}
	}

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	if (bSaveReplayOnExit)
	{
		FOnDemandContentInstallReplayRecorder::StopAndSave(ReplayOnExitFilename);
	}
#endif
}

FIoStatus FOnDemandIoStore::Initialize()
{
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore"));

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	if (FParse::Param(FCommandLine::Get(), TEXT("Iad.RecordReplay")))
	{
		// Start before the installer exists and before anything can be mounted, otherwise early content handles
		// and mounts are missed (e.g. containers mounted between Initialize and InitializePostHotfix).
		// Recording should only be started via command line; however, it should be possible to stop recording at any time.
		static FOnDemandContentInstallReplayRecorder Recorder;
		FOnDemandContentInstallReplayRecorder::StartRecording(&Recorder);
	}

	if (FParse::Param(FCommandLine::Get(), TEXT("Iad.SaveReplayOnExit")) ||
		FParse::Value(FCommandLine::Get(), TEXT("-Iad.SaveReplayOnExit="), ReplayOnExitFilename))
	{
		if (FOnDemandContentInstallReplayRecorder::Get() == nullptr)
		{
			UE_LOGF(LogIoStoreOnDemand, Warning, "Command line param Iad.SaveReplayOnExit ignored because Iad.RecordReplay is false");
		}
		else
		{
			bSaveReplayOnExit = true;
		}
	}
#endif // UE_ONDEMAND_INSTALL_REPLAY_ENABLED

#if !UE_BUILD_SHIPPING
	// pull the game-registered dev extension; handle either registration order
	{
		IModularFeatures& ModularFeatures = IModularFeatures::Get();
		const FName DevExtFeature = IOnDemandDevelopmentExtension::GetModularFeatureName();
		if (ModularFeatures.IsModularFeatureAvailable(DevExtFeature))
		{
			DevExt = &ModularFeatures.GetModularFeature<IOnDemandDevelopmentExtension>(DevExtFeature);
		}
		DevExtRegisteredHandle = ModularFeatures.OnModularFeatureRegistered().AddLambda(
			[this, DevExtFeature](const FName& Type, IModularFeature* Feature)
			{
				if (Type == DevExtFeature)
				{
					DevExt = static_cast<IOnDemandDevelopmentExtension*>(Feature);
				}
			});
		DevExtUnregisteredHandle = ModularFeatures.OnModularFeatureUnregistered().AddLambda(
			[this, DevExtFeature](const FName& Type, IModularFeature* Feature)
			{
				if (Type == DevExtFeature && DevExt == static_cast<IOnDemandDevelopmentExtension*>(Feature))
				{
					DevExt = nullptr;
				}
			});
	}
#endif // !UE_BUILD_SHIPPING

	TIoStatusOr<FOnDemandInstallCacheConfig> InstallCacheConfig = Config::TryParseInstallCacheConfig(FCommandLine::Get());

	FIoStatus InstallCacheStatus = InstallCacheConfig.IsOk() ?
		InitializeInstallCache(InstallCacheConfig.ValueOrDie()) : InstallCacheConfig.Status();
	if (InstallCacheStatus.IsOk() == false)
	{
		bInstallCacheDisabled = true;
		if (InstallCacheStatus.GetErrorCode() == EIoErrorCode::Disabled)
		{
			UE_LOGF(LogIoStoreOnDemand, Log, "Install cache disabled");
			if (InstallCacheConfig.IsOk())
			{
				InstallCacheStatus = FIoStatus::Ok;
			}
		}
		else
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "Failed to initialize install cache, reason '%ls'", *InstallCacheStatus.ToString());
		}
	}

	if (bInstallCacheDisabled == false)
	{
		const FOnDemandInstallCacheConfig& Config = InstallCacheConfig.ValueOrDie();
		for (const FOnDemandInstallCasConfig& CasConfig : Config.CasConfig)
		{
			if (CasConfig.Type != EOnDemandInstallCasType::None)
			{
				ConfiguredCasTypes[CasConfig.Type] = true;
			}
		}
		DefaultMountCasType = Config.DefaultMountCasType;
	}

	Installer = MakeUnique<FOnDemandContentInstaller>(*this);

	if (bInstallCacheDisabled == false && FForkProcessHelper::IsForkRequested() && !FForkProcessHelper::IsForkedChildProcess())
	{
		UE_LOGF(LogIoStoreOnDemand, Log, "Deferring initialization of child process install cache until post server fork")
		OnServerPostForkHandle = FCoreDelegates::OnChildEndFramePostFork.AddLambda(
			[this, InstallCacheConfig = MoveTemp(InstallCacheConfig)]() mutable
			{
				// Make a new install cache for the child process
				FIoStatus InstallCacheStatus = InstallCacheConfig.IsOk() ?
					InitializeInstallCache(InstallCacheConfig.ValueOrDie()) : InstallCacheConfig.Status();
				if (!InstallCacheStatus.IsOk())
				{
					bInstallCacheDisabled = true;
					if (InstallCacheStatus.GetErrorCode() == EIoErrorCode::Disabled)
					{
						UE_LOGF(LogIoStoreOnDemand, Log, "Child process Install cache disabled");
					}
					else
					{
						UE_LOGF(LogIoStoreOnDemand, Error, "Failed to initialize child process install cache, reason '%ls'", *InstallCacheStatus.ToString());
					}
				}
			}
		);
	}

	{
		TUniquePtr<IIasCache> HttpCache;
		FIasCacheConfig CacheConfig = Config::GetStreamingCacheConfig(FCommandLine::Get());
		
		if (CacheConfig.DiskQuota > 0)
		{
			if (FPaths::HasProjectPersistentDownloadDir())
			{
				CacheConfig.JournalMagic = GIasHttpCacheJournalMagic;

				FString CacheDir = FPaths::ProjectPersistentDownloadDir();
				HttpCache = MakeIasCache(*CacheDir, CacheConfig, *DiskCacheGovernor);

				UE_CLOGF(!HttpCache.IsValid(), LogIoStoreOnDemand, Warning, "HTTP cache disabled");
			}
			else
			{
				UE_LOGF(LogIoStoreOnDemand, Warning, "HTTP cache disabled - streaming only (project has no persistent download dir enabled for this platform)");
			}
		}
		else
		{
			UE_LOGF(LogIoStoreOnDemand, Log, "HTTP cache disabled - streaming only (zero-quota)");
		}

		TSharedPtr<IOnDemandHttpIoDispatcher> HttpDispatcher = MakeOnDemanHttpIoDispatcher(MoveTemp(HttpCache));
#if UE_IAS_CACHE_LAYOUT_DEBUG
		{
			TUniqueLock Lock(DebugHttpDispatcherMutex);
			DebugHttpDispatcher = HttpDispatcher;
		}
#endif
		if (FIoStatus Status = FHttpIoDispatcher::Initialize(HttpDispatcher); !Status.IsOk())
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "Failed to initialize HTTP I/O dispatcher");
		}
		
		int32 HttpBackendPriority = -10;
#if !UE_BUILD_SHIPPING
		if (FParse::Param(FCommandLine::Get(), TEXT("Ias")))
		{
			UE_LOGF(LogIoStoreOnDemand, Log, "Setting HTTP backend priority higher than file system backend");
			HttpBackendPriority = 10;
		}
#endif
		HttpIoBackend = MakeOnDemandHttpIoDispatcherBackend(*this);
		FIoDispatcher::Get().Mount(HttpIoBackend.ToSharedRef(), HttpBackendPriority);
		FOnDemandHostGroupRegistry::Get().OnHostGroupRegistered().AddSP(this, &FOnDemandIoStore::OnHostGroupRegistered);
	}

#if !UE_BUILD_SHIPPING
#if UE_WITH_IODISPATCHER_REQUEST_OBSERVER || UE_WITH_ASYNC_PACKAGE_IMPORT_OBSERVER
	// Only on success: the caller destroys this instance when Initialize fails, and the dispatcher
	// and loading threads are already live. Dev mode off leaves the slots null, so enabling the
	// cvar later does not start attribution; -iax.DevMode does.
	if (InstallCacheStatus.IsOk() && IsDevModeEnabled())
	{
#if UE_WITH_IODISPATCHER_REQUEST_OBSERVER
		IIoDispatcherRequestObserver::Set(this);
#endif
#if UE_WITH_ASYNC_PACKAGE_IMPORT_OBSERVER
		IAsyncPackageImportObserver::Set(this);
#endif
	}
#endif
#endif // !UE_BUILD_SHIPPING

	return InstallCacheStatus;
}

FIoStatus FOnDemandIoStore::InitializePostHotfix()
{
	FOnDemandIoStoreConfig Config;
	if (TIoStatusOr<FOnDemandIoStoreConfig> Status = Config::TryParseConfig(FCommandLine::Get()); Status.IsOk())
	{
		Config = Status.ConsumeValueOrDie();
	}
	else
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to parse config, reason '%ls'", *Status.Status().ToString());
	}

	{
		LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore/ContentFilters"));
		TUniqueLock Lock(ContentFiltersMutex);
		ContentFilters = MakeShared<TArray<FOnDemandContentFilter>, ESPMode::ThreadSafe>(MoveTemp(Config.ContentFilters));
	}

	bool bFirstAttempt = false;
	if (FIoStatus Status = LoadDefaultHttpCertificates(bFirstAttempt); !Status.IsOk())
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to load certificates, reason '%ls'", *Status.ToString());
	}

	for (const FOnDemandHostGroupConfig& HostConfig : Config.HostConfigs)
	{
		if (FIoStatus Status = FOnDemandHostGroupRegistry::Get().Register(HostConfig.HostGroupName, HostConfig.Urls, FAnsiStringView()); !Status.IsOk())
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "Failed to register host group, reason '%ls'", *Status.ToString());
		}
	}

	UE_LOGF(LogIoStoreOnDemand, Log, "Using per container TOCs=%ls", Config.bUsePerContainerTocs ? TEXT("True") : TEXT("False"));
	if (Config.bUsePerContainerTocs)
	{
		OnMountPakHandle = FCoreInternalDelegates::GetOnPakMountOperation().AddLambda(
			[this](EMountOperation Operation, const TCHAR* ContainerPath, int32 Order) -> void
			{
				IPlatformFile& Ipf = IPlatformFile::GetPlatformPhysical();
				const FString OnDemandTocPath = FPathViews::ChangeExtension(ContainerPath, Serialization::FOnDemandFileExt::Toc);

				if (Ipf.FileExists(*OnDemandTocPath) == false)
				{
					return;
				}

				switch (Operation)
				{
				case EMountOperation::Mount:
				{
					UE::FManualResetEvent DoneEvent;
					Mount(FOnDemandMountArgs
					{
						.MountId = OnDemandTocPath,
						.FilePath = OnDemandTocPath
					},
					[&DoneEvent](TIoStatusOr<FOnDemandMountResult> Result)
					{
						UE_CLOGF(!Result.IsOk(), LogIoStoreOnDemand, Error,
							"Failed to mount container, reason '%ls'", *Result.Status().ToString());
						DoneEvent.Notify();
					});
					DoneEvent.Wait();
					break;
				}
				case EMountOperation::Unmount:
				{
					const FIoStatus Status = Unmount(OnDemandTocPath);
					UE_CLOGF(!Status.IsOk(), LogIoStoreOnDemand, Error,
						"Failed to unmount container, reason '%ls'", *Status.ToString());
					break;
				}
				default:
					checkNoEntry();
				}
			}
		);

		{
			FCurrentlyMountedPaksDelegate& Delegate = FCoreInternalDelegates::GetCurrentlyMountedPaksDelegate();
			if (Delegate.IsBound())
			{
				IPlatformFile& Ipf = IPlatformFile::GetPlatformPhysical();
				TArray<FMountedPakInfo> PakInfo = Delegate.Execute();
				for (const FMountedPakInfo& Info : PakInfo)
				{
					check(Info.PakFile != nullptr);
					const FString FilePath = FPathViews::ChangeExtension(Info.PakFile->PakGetPakFilename(), Serialization::FOnDemandFileExt::Toc);
					if (Ipf.FileExists(*FilePath))
					{
						Config.StartupMountArgs.Add(FOnDemandMountArgs
						{
							.MountId	= FilePath,
							.FilePath	= FilePath,
							.Options	= EOnDemandMountOptions::WithSoftReferences
						});
					}
				}
			}
		}
	}

	for (FOnDemandMountArgs& MountArgs : Config.StartupMountArgs)
	{
		EnqueueMountRequest(MoveTemp(MountArgs), [](FOnDemandMountResult MountResult)
		{
			MountResult.LogResult();
		});
	}

	return FIoStatus::Ok;
}

void FOnDemandIoStore::Mount(FOnDemandMountArgs&& Args, FOnDemandMountCompleted&& OnCompleted)
{
	// The global.uondemandtoc is currently a special TOC but will go away once we start with per container TOCs
	if (FPathViews::GetBaseFilename(Args.FilePath) == TEXTVIEW("global"))
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, "Trying to mount the global container, please update install bundle configuration");
		return OnCompleted(FOnDemandMountResult
		{
			.MountId	= MoveTemp(Args.MountId),
			.Status		= FIoStatus::Ok
		});
	}

	EnqueueMountRequest(MoveTemp(Args), MoveTemp(OnCompleted));
}

FOnDemandInstallRequest FOnDemandIoStore::Install(
	FOnDemandInstallArgs&& Args,
	FOnDemandInstallCompleted&& OnCompleted,
	FOnDemandInstallProgressed&& OnProgress)
{
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore"));

	// The installer is null if the cache failed to initialize. On forking servers the child creates its install cache
	// after it forks, so until then there is an installer but no cache to install to.
	if (!Installer.IsValid() || (IsInstallCacheEnabled() && HasInstallCacheForWrite() == false))
	{
		UE_LOGF(LogIoStoreOnDemand, Warning,
			"FOnDemandIoStore::Install called before the install cache was initialized; returning invalid request. "
			"This may happens on forking servers before the child process creates its install cache, or when the install cache failed to initialize.");
		return FOnDemandInstallRequest();
	}

	FSharedInternalInstallRequest InstallRequest = Installer->EnqueueInstallRequest(
		MoveTemp(Args),
		MoveTemp(OnCompleted),
		MoveTemp(OnProgress));

	return FOnDemandInstallRequest(InstallRequest);
}

template <typename FResultType, typename FCompletedType>
bool FOnDemandIoStore::CompleteIfInstallCacheUnavailable(const TCHAR* RequestName, FCompletedType& OnCompleted)
{
	// On forking servers the child creates its install cache after it forks, so there is an installer but no cache yet
	if (!Installer.IsValid() || (IsInstallCacheEnabled() && HasInstallCacheForWrite() == false))
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, "FOnDemandIoStore::%ls called before the install cache was initialized; ignoring.", RequestName);
		CompleteOnGameThread<FResultType>(MoveTemp(OnCompleted), OnDemand::InstallCacheNotInitializedError());
		return true;
	}

	if (IsInstallCacheEnabled() == false)
	{
		CompleteOnGameThread<FResultType>(MoveTemp(OnCompleted), UE::IoStore::Disabled());
		return true;
	}

	return false;
}

void FOnDemandIoStore::Purge(FOnDemandPurgeArgs&& Args, FOnDemandPurgeCompleted&& OnCompleted)
{
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore"));
	if (CompleteIfInstallCacheUnavailable<FOnDemandPurgeResult>(TEXT("Purge"), OnCompleted))
	{
		return;
	}

	Installer->EnqueuePurgeRequest(MoveTemp(Args), MoveTemp(OnCompleted));
}

void FOnDemandIoStore::Defrag(FOnDemandDefragArgs&& Args, FOnDemandDefragCompleted&& OnCompleted)
{
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore"));
	if (CompleteIfInstallCacheUnavailable<FOnDemandDefragResult>(TEXT("Defrag"), OnCompleted))
	{
		return;
	}

	Installer->EnqueueDefragRequest(MoveTemp(Args), MoveTemp(OnCompleted));
}

void FOnDemandIoStore::Resize(FOnDemandResizeArgs&& Args, FOnDemandResizeCompleted&& OnCompleted)
{
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore"));
	if (CompleteIfInstallCacheUnavailable<FOnDemandResizeResult>(TEXT("Resize"), OnCompleted))
	{
		return;
	}

	Installer->EnqueueResizeRequest(MoveTemp(Args), MoveTemp(OnCompleted));
}

void FOnDemandIoStore::Prune(FOnDemandPruneArgs&& Args, FOnDemandPruneCompleted&& OnCompleted)
{
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore"));
	if (CompleteIfInstallCacheUnavailable<FOnDemandPruneResult>(TEXT("Prune"), OnCompleted))
	{
		return;
	}

	Installer->EnqueuePruneRequest(MoveTemp(Args), MoveTemp(OnCompleted));
}

bool FOnDemandIoStore::IsInstallCachePrunePending(EOnDemandInstallCasType CasType) const
{
	return HasInstallCacheForWrite() && GetInstallCacheForWrite()->IsPrunePending(CasType);
}

void FOnDemandIoStore::DryRunInstall(FOnDemandInstallArgs&& Args, FOnDemandDryRunCompleted&& OnCompleted)
{
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore"));
	// The result is all a dry run produces, so there is nothing to do without a callback
	if (!OnCompleted)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "FOnDemandIoStore::DryRunInstall called without a completion callback; ignoring.");
		return;
	}

	if (CompleteIfInstallCacheUnavailable<FOnDemandDryRunResult>(TEXT("DryRunInstall"), OnCompleted))
	{
		return;
	}

	// Without a handle from the caller the cached content stays pinned only until the request completes
	if (Args.ContentHandle.IsValid() == false)
	{
		Args.ContentHandle = FOnDemandContentHandle::Create(UE::FSharedString(TEXT("DryRun")));
	}

	Installer->EnqueueDryRunRequest(MoveTemp(Args), MoveTemp(OnCompleted));
}

void FOnDemandIoStore::Verify(FOnDemandVerifyCacheCompleted&& OnCompleted)
{
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore"));
	if (CompleteIfInstallCacheUnavailable<FOnDemandVerifyCacheResult>(TEXT("Verify"), OnCompleted))
	{
		return;
	}

	Installer->EnqueueVerifyRequest(MoveTemp(OnCompleted));
}

FIoStatus FOnDemandIoStore::Unmount(FStringView MountId)
{
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore"));
	UE_LOGF(LogIoStoreOnDemand, Log, "Unmounting '%ls'", *WriteToString<256>(MountId));

	bool bPendingMount = false;

	{
		UE::TUniqueLock Lock(RequestMutex);
		bPendingMount = Algo::AnyOf(MountRequests, 
			[MountId](const FSharedMountRequest& Request) { return Request->Args.MountId == MountId; });
	}

	if (bPendingMount)
	{
		FIoStatus Status = FIoStatusBuilder(EIoErrorCode::InvalidParameter) << TEXT("Mount requests pending for MountId");
#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
		if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get())
		{
			Recorder->RecordUnmount(MountId, Status, 0);
		}
#endif
		return Status;
	}

	int32 UnmountedContainerCount = 0;
	{
		TUniqueLock Lock(ContainerMutex);

		bool bRemoved = false;
		Containers.SetNum(Algo::StableRemoveIf(Containers, [this, &MountId, &bRemoved, &UnmountedContainerCount](const FSharedOnDemandContainer& Container)
		{
			if (Container->MountId == MountId)
			{
				// Shader refs are expected here.
				int32 NumReferencedNonShaderChunks = 0;
				if (Container->IsReferenced())
				{
					for (int32 Idx = 0, Num = Container->ChunkIds.Num(); Idx < Num; ++Idx)
					{
						const EIoChunkType ChunkType = Container->ChunkIds[Idx].GetChunkType();
						if (ChunkType != EIoChunkType::ShaderCode && ChunkType != EIoChunkType::ShaderCodeLibrary && Container->IsReferenced(Idx))
						{
							++NumReferencedNonShaderChunks;
						}
					}
				}

				UE_LOGF(LogIoStoreOnDemand, Log, "Unmounting container, ContainerName='%ls', MountId='%ls', ReferencedNonShaderChunks=%d",
					*Container->Name(), *Container->MountId, NumReferencedNonShaderChunks);

				// Content and pin handles may still reference its chunks
				UnmountedContainers.Emplace(Container);
				bRemoved = true;
				++UnmountedContainerCount;
				return true;
			}

			return false;
		}));

		UnmountedContainers.RemoveAllSwap([](const FWeakOnDemandContainer& Container) { return !Container.IsValid(); });

		if (bRemoved && bInstallCacheDisabled == false && ensureMsgf(PackageStoreBackend, TEXT("PackageStoreBackend is null, is this a prefork server?")))
		{
			PackageStoreBackend->NeedsUpdate();
		}
	}

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get())
	{
		Recorder->RecordUnmount(MountId, FIoStatus::Ok, UnmountedContainerCount);
	}
#endif

	return EIoErrorCode::Ok;
}

/**
 * Disk size of the chunks in ContainerChunks that aren't in CountedChunks yet, which adds them. Chunks with identical
 * content, e.g. assets duplicated between packages, are downloaded once, so visiting the resolved containers in order
 * counts each against the first container holding it. Resolve order is mount order, the same fallback
 * ResolveOneShaderMapCopy uses to pick between copies of a shader map cooked into several modules.
 */
static uint64 GetUncountedDiskSize(const FOnDemandChunkInfoList& ContainerChunks, TSet<FOnDemandChunkHash>& CountedChunks)
{
	uint64 DiskSize = 0;
	for (const FOnDemandChunkInfoIndex& Idx : ContainerChunks)
	{
		bool bAlreadyCounted = false;
		CountedChunks.Add(ContainerChunks.Hash(Idx.ChunkIndex()), &bAlreadyCounted);
		if (bAlreadyCounted == false)
		{
			DiskSize += ContainerChunks.DiskSize(Idx.ChunkIndex());
		}
	}
	return DiskSize;
}

TIoStatusOr<FOnDemandInstallSizeResult> FOnDemandIoStore::GetInstallSize(const FOnDemandGetInstallSizeArgs& Args) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandIoStore::GetInstallSize);

	using namespace UE::IoStore::Private;

	TSet<FSharedOnDemandContainer> ContainersForInstallation;
	TSet<FPackageId> PackageIdsToInstall;
	FOnDemandContentFilterSet ContentFilterSet;

	if (FIoStatus Status = GetContainersAndPackagesForInstall(
		Args.MountId,
		Args.TagSets,
		Args.PackageIds,
		Args.ExcludedPackageIds,
		Args.EnabledContentFilters,
		Args.DisabledContentFilters,
		ContainersForInstallation,
		PackageIdsToInstall,
		ContentFilterSet); !Status.IsOk())
	{
		return Status;
	}

	const EResolveChunksToInstallOptions ResolveOptions = GetResolveOptionsForInstallSize(Args.Options);

	FOnDemandResolvedChunkEntries ResolvedChunks;
	TSet<FIoChunkId> Missing;

	ResolveChunksToInstall(
		PackageStoreBackend,
		ContainersForInstallation,
		Args.MountId,
		PackageIdsToInstall,
		Args.ExcludedPackageIds,
		ContentFilterSet,
		ResolveOptions,
		ResolvedChunks,
		Missing);

	FOnDemandInstallSizeResult Result;

	if (EnumHasAnyFlags(Args.Options, EOnDemandGetInstallSizeOptions::CountIdenticalChunksOnce))
	{
		TSet<FOnDemandChunkHash> CountedChunks;
		CountedChunks.Reserve(ResolvedChunks.ChunkCount());
		for (const FOnDemandChunkInfoList& R : ResolvedChunks)
		{
			Result.InstallSize += GetUncountedDiskSize(R, CountedChunks);
		}
	}
	else
	{
		Result.InstallSize = Algo::TransformAccumulate(
			ResolvedChunks.Entries,
			[](const FOnDemandChunkInfoList& R) { return R.TotalDiskSize(); },
			uint64(0));
	}

	return Result;
}

FIoStatus FOnDemandIoStore::GetInstallSizesByMountId(const FOnDemandGetInstallSizeArgs& Args, TMap<FString, uint64>& OutSizesByMountId) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandIoStore::GetInstallSizesByMountId);

	using namespace UE::IoStore::Private;

	TSet<FSharedOnDemandContainer> ContainersForInstallation;
	TSet<FPackageId> PackageIdsToInstall;
	FOnDemandContentFilterSet ContentFilterSet;

	if (FIoStatus Status = GetContainersAndPackagesForInstall(
		Args.MountId,
		Args.TagSets,
		Args.PackageIds,
		Args.ExcludedPackageIds,
		Args.EnabledContentFilters,
		Args.DisabledContentFilters,
		ContainersForInstallation,
		PackageIdsToInstall,
		ContentFilterSet); !Status.IsOk())
	{
		return Status;
	}

	const EResolveChunksToInstallOptions ResolveOptions = GetResolveOptionsForInstallSize(Args.Options);

	FOnDemandResolvedChunkEntries ResolvedChunks;
	TSet<FIoChunkId> Missing;

	ResolveChunksToInstall(
		PackageStoreBackend,
		ContainersForInstallation,
		Args.MountId,
		PackageIdsToInstall,
		Args.ExcludedPackageIds,
		ContentFilterSet,
		ResolveOptions,
		ResolvedChunks,
		Missing);

	// Every resolved container gets an entry, even when all of its chunks were counted against another mount
	const bool bCountIdenticalChunksOnce = EnumHasAnyFlags(Args.Options, EOnDemandGetInstallSizeOptions::CountIdenticalChunksOnce);
	TSet<FOnDemandChunkHash> CountedChunks;
	if (bCountIdenticalChunksOnce)
	{
		CountedChunks.Reserve(ResolvedChunks.ChunkCount());
	}

	for (const FOnDemandChunkInfoList& R : ResolvedChunks)
	{
		OutSizesByMountId.FindOrAdd(R.SharedContainer->MountId, 0) += bCountIdenticalChunksOnce ? GetUncountedDiskSize(R, CountedChunks) : R.TotalDiskSize();
	}

	return EIoErrorCode::Ok;
}

FIoStatus FOnDemandIoStore::GetIsOnDemand(TConstArrayView<FOnDemandIsOnDemandArgs> InArgs, TArrayView<FOnDemandIsOnDemandResult> OutResults) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandIoStore::GetIsOnDemand);

	using namespace UE::IoStore::Private;

	if (InArgs.Num() != OutResults.Num())
	{
		FIoStatus Status = FIoStatusBuilder(EIoErrorCode::InvalidParameter)
			<< TEXT("Result count must match arg count");
		return Status;
	}

	if (InArgs.Num() == 0)
	{
		// trivial success
		return EIoErrorCode::Ok;
	}

	TSet<FSharedOnDemandContainer> ContainersForInstallation;
	if (FIoStatus Status = GetContainersForInstall({}, ContainersForInstallation);
		Status.IsOk() == false)
	{
		return Status;
	}

	FPackageStoreReadScope ReadScope(FPackageStore::Get());

	// TODO: Parallel for here? Is that safe?
	for (int32 Index = 0; const FOnDemandIsOnDemandArgs& Args : InArgs)
	{
		FOnDemandIsOnDemandResult& Result = OutResults[Index++];
		Result.bIsOnDemand = false;

		auto FilterSoftRefs = [&Args](FPackageId SoftRef, FPackageId /*Referencer*/)
		{
			// This might need to be a set but right now the expectation is that its a small list
			return !Args.ExcludedPackageIds.Contains(SoftRef);
		};

		TOptional<FFPackageDependencySoftRefFilter> SoftRefFilter;
		if (Args.ExcludedPackageIds.IsEmpty() == false)
		{
			SoftRefFilter = FilterSoftRefs;
		}

		const bool bIncludeSoftReferences = EnumHasAnyFlags(Args.Options, EOnDemandIsOnDemandOptions::IncludeSoftReferences);
		VisitPackageDependencies(
			PackageStoreBackend,
			TSet<FPackageId>(Args.PackageIds),
			bIncludeSoftReferences,
			[&Result](
				FPackageId PackageId,
				EPackageStoreEntryStatus EntryStatus,
				const FPackageStoreEntry& PackageStoreEntry,
				bool bIsOnDemand) 
			{
				if (bIsOnDemand && (EntryStatus == EPackageStoreEntryStatus::Ok || EntryStatus == EPackageStoreEntryStatus::NotInstalled))
				{
					Result.bIsOnDemand = true;
					return false;
				}
				return true;
			},
			SoftRefFilter,
			&ReadScope
		);
	}

	return EIoErrorCode::Ok;
}

FOnDemandChunkInfo FOnDemandIoStore::GetStreamingChunkInfo(const FIoChunkId& ChunkId)
{
	const EOnDemandContainerFlags ContainerFlags = IsPackageStreamingEnabled()
		? EOnDemandContainerFlags::Mounted
		: EOnDemandContainerFlags::Mounted | EOnDemandContainerFlags::StreamOnDemand;

	TSharedLock Lock(ContainerMutex);

	for (FSharedOnDemandContainer& Container : Containers)
	{
		if (!EnumHasAllFlags(Container->Flags, ContainerFlags))
		{
			continue;
		}

		if (const FOnDemandChunkEntry* Entry = Container->FindChunkEntry(ChunkId))
		{
			return FOnDemandChunkInfo(Container, *Entry);
		}
	}

	return FOnDemandChunkInfo();
}

static bool CanReadAttachedChunks(const FOnDemandContainer& Container)
{
	return Container.HasAnyFlags(EOnDemandContainerFlags::InstallOnDemand)
		&& !Container.HasAnyFlags(EOnDemandContainerFlags::PendingEncryptionKey)
		&& !Container.AttachedChunkEntries.IsEmpty();
}

FOnDemandChunkInfo FOnDemandIoStore::GetInstalledChunkInfo(const FIoChunkId& ChunkId, EIoErrorCode& OutErrorCode)
{
	FSharedOnDemandContainer Container;
	int32 EntryIndex = INDEX_NONE;
	ForEachInstalledChunkEntry(MakeArrayView(&ChunkId, 1),
		[&Container, &EntryIndex, &OutErrorCode](const FIoChunkId&, EIoErrorCode ErrorCode, const FSharedOnDemandContainer& FoundContainer, int32 FoundEntryIndex)
		{
			OutErrorCode = ErrorCode;
			Container = FoundContainer;
			EntryIndex = FoundEntryIndex;
			return true;
		});

	if (OutErrorCode == EIoErrorCode::Ok)
	{
		return FOnDemandChunkInfo(Container, Container->ChunkEntries[EntryIndex]);
	}

	return FOnDemandChunkInfo();
}

/**
 * Finds the entry of an installed chunk, a referenced entry. With OutAttachedChunk, an entry with its chunk attached to the
 * TOC counts as installed too and OutAttachedChunk is set to it, so the first container with either one wins.
 */
static EIoErrorCode FindInstalledChunkEntry(
	TConstArrayView<FSharedOnDemandContainer> Containers,
	TConstArrayView<FWeakOnDemandContainer> UnmountedContainers,
	const FIoChunkId& ChunkId,
	FSharedOnDemandContainer& OutContainer,
	int32& OutEntryIndex,
	TOptional<FOnDemandAttachedChunkEntry>* OutAttachedChunk = nullptr)
{
	const EOnDemandContainerFlags ContainerFlags = EOnDemandContainerFlags::Mounted | EOnDemandContainerFlags::InstallOnDemand;

	auto FindAttachedChunk = [&ChunkId, OutAttachedChunk](const FOnDemandContainer& Container) -> bool
	{
		if (OutAttachedChunk != nullptr && CanReadAttachedChunks(Container))
		{
			if (const FOnDemandAttachedChunkEntry* Entry = Container.FindAttachedChunkEntry(ChunkId))
			{
				OutAttachedChunk->Emplace(*Entry);
				return true;
			}
		}
		return false;
	};

	bool bMountedEntry = false;
	for (const FSharedOnDemandContainer& Container : Containers)
	{
		if (!EnumHasAllFlags(Container->Flags, ContainerFlags))
		{
			continue;
		}

		const int32 EntryIndex = Container->FindChunkEntryIndex(ChunkId);
		if (EntryIndex == INDEX_NONE)
		{
			continue;
		}

		bMountedEntry = true;
		if (Container->IsReferenced(EntryIndex) || FindAttachedChunk(*Container))
		{
			OutContainer = Container;
			OutEntryIndex = EntryIndex;
			return EIoErrorCode::Ok;
		}
	}

	// Fall back to referenced entries in unmounted containers. Their attached chunks are not used: a newer version of the
	// container can have chunks with the same IDs, and the shader libraries they hold are closed on unmount
	for (const FWeakOnDemandContainer& WeakContainer : UnmountedContainers)
	{
		FSharedOnDemandContainer Container = WeakContainer.Pin();
		if (!Container.IsValid() || !Container->HasAnyFlags(EOnDemandContainerFlags::InstallOnDemand))
		{
			continue;
		}

		const int32 EntryIndex = Container->FindChunkEntryIndex(ChunkId);
		if (EntryIndex != INDEX_NONE && Container->IsReferenced(EntryIndex))
		{
			OutContainer = MoveTemp(Container);
			OutEntryIndex = EntryIndex;
			return EIoErrorCode::Ok;
		}
	}

	return bMountedEntry ? EIoErrorCode::NotInstalled : EIoErrorCode::UnknownChunkID;
}

FOnDemandChunkInfo FOnDemandIoStore::GetReadableChunkInfo(const FIoChunkId& ChunkId, EIoErrorCode& OutErrorCode, TOptional<FOnDemandAttachedChunkEntry>& OutAttachedChunk)
{
	OutAttachedChunk.Reset();

	FSharedOnDemandContainer Container;
	int32 EntryIndex = INDEX_NONE;
	{
		TSharedLock Lock(ContainerMutex);
		OutErrorCode = FindInstalledChunkEntry(Containers, UnmountedContainers, ChunkId, Container, EntryIndex, &OutAttachedChunk);
	}

	if (OutErrorCode == EIoErrorCode::Ok)
	{
		return FOnDemandChunkInfo(Container, Container->ChunkEntries[EntryIndex]);
	}

	return FOnDemandChunkInfo();
}

void FOnDemandIoStore::ForEachInstalledChunkEntry(
	TConstArrayView<FIoChunkId> ChunkIds,
	TFunctionRef<bool(const FIoChunkId&, EIoErrorCode, const FSharedOnDemandContainer&, int32)> Visit) const
{

	TSharedLock Lock(ContainerMutex);
	for (const FIoChunkId& ChunkId : ChunkIds)
	{
		FSharedOnDemandContainer Container;
		int32 EntryIndex = INDEX_NONE;
		const EIoErrorCode ErrorCode = FindInstalledChunkEntry(Containers, UnmountedContainers, ChunkId, Container, EntryIndex);
		if (Visit(ChunkId, ErrorCode, Container, EntryIndex) == false)
		{
			break;
		}
	}
}

bool FOnDemandIoStore::TryAddInstalledChunkRefs(TConstArrayView<FIoChunkId> ChunkIds, FOnDemandResolvedChunkEntries& OutChunks)
{
	// Not installed chunks are checked outside the lock, as FOnDemandInstallCache::Resolve does
	TArray<FIoChunkId, TInlineAllocator<4>> NotInstalledChunkIds;

	bool bFailed = false;
	ForEachInstalledChunkEntry(ChunkIds,
		[&bFailed, &NotInstalledChunkIds, &OutChunks](const FIoChunkId& ChunkId, EIoErrorCode ErrorCode, const FSharedOnDemandContainer& Container, int32 EntryIndex)
		{
			if (ErrorCode == EIoErrorCode::Ok)
			{
				// Under the lock, atomic with Mount/Unmount
				FOnDemandChunkInfoList& Entries = OutChunks.AddContainer(Container);
				Entries.Add(EntryIndex);
				if (Entries.TryAddRefs() == false)
				{
					// Released after lookup, roll back
					bFailed = true;
					return false;
				}
			}
			else if (ErrorCode == EIoErrorCode::NotInstalled)
			{
				NotInstalledChunkIds.Add(ChunkId);
			}
			return true;
		});

	if (bFailed)
	{
		OutChunks.ReleaseRefsAndEmpty();
		return false;
	}

	// Reads try backends in priority order, so a chunk that a backend above the install cache has (e.g. the same chunk in a container
	// mounted from disk) never reaches the install cache and has nothing to pin. Backends below it don't count: the install cache
	// claims the read first and fails it.
	NotInstalledChunkIds.RemoveAllSwap([this](const FIoChunkId& ChunkId)
	{
		return FIoDispatcherInternal::DoesChunkExistAbovePriority(ChunkId, InstallCacheBackendPriority);
	});

	if (NotInstalledChunkIds.IsEmpty())
	{
		return true;
	}

#if !UE_BUILD_SHIPPING
	// Chunks the extension defers to other backends are left unpinned
	if (IOnDemandDevelopmentExtension* Ext = TryGetDevelopmentExtension())
	{
		bool bNotInstalled = false;
		for (const FIoChunkId& ChunkId : NotInstalledChunkIds)
		{
			TUtf8StringBuilder<128> Filename;
			TStringBuilder<128> Sb;
			FStringView PackageName = TryConvertChunkIdToPackageName(ChunkId, Filename, Sb);

			if (Ext->GetUnreferencedIoChunkStatus(
				ChunkId,
				Filename.ToView(),
				PackageName,
				IsDevModeEnabled()) == EIoErrorCode::NotInstalled)
			{
				bNotInstalled = true;
			}
		}

		if (!bNotInstalled)
		{
			return true;
		}
	}

#endif // !UE_BUILD_SHIPPING

	OutChunks.ReleaseRefsAndEmpty();
	return false;
}

#if !UE_BUILD_SHIPPING
TArray<FIoChunkId> FOnDemandIoStore::DebugFindStreamingChunkIds(int32 NumToFind)
{
	TArray<FIoChunkId> IdsContainer;
	IdsContainer.Reserve(NumToFind);

	TUniqueLock Lock(ContainerMutex);

	for (FSharedOnDemandContainer& Container : Containers)
	{
		if (EnumHasAllFlags(Container->Flags, EOnDemandContainerFlags::Mounted | EOnDemandContainerFlags::StreamOnDemand))
		{
			for(const FIoChunkId& Id : Container->ChunkIds)
			{
				if (EnumHasAllFlags(StreamingOptions, EOnDemandStreamingOptions::OptionalBulkDataDisabled) && Id.GetChunkType() == EIoChunkType::OptionalBulkData)
				{
					continue;
				}

				IdsContainer.Add(Id);

				if (IdsContainer.Num() == NumToFind)
				{
					return IdsContainer;
				}
			}
		}
	}

	return IdsContainer;
}
#endif

FIoStatus FOnDemandIoStore::InitializeInstallCache(const FOnDemandInstallCacheConfig& OnDemandInstallCacheConfig)
{
	FString RootDirectory = Config::GetInstallCacheDirectory(FCommandLine::Get());

	// Check if we use ICS for IAD and update the RootDirectory accordingly
	int32 SelectedCacheIndex = 0;
#if !UE_SERVER
	if (OnDemandInstallCacheConfig.IndexedCacheStorageName.IsEmpty() == false)
	{
		// OnDemandInstallCacheConfig.DiskQuota is the quota to store the data, but we also need some room for metadata, see GetJournalFilename/GetSnapshotFilename
		const uint64 MetaDataSize = 2 * OnDemandInstallCacheConfig.JournalMaxSize + (2 << 20);
		uint64 OnDemandInstallRequestedSize = 
			MetaDataSize + 
			Algo::TransformAccumulate(OnDemandInstallCacheConfig.CasConfig, &FOnDemandInstallCasConfig::DiskQuota, uint64(0));

		FModuleManager::Get().LoadModule(TEXT("IndexedCacheStorage"));

		SelectedCacheIndex = Experimental::FIndexedCacheStorageManager::Get().GetStorageIndex(OnDemandInstallCacheConfig.IndexedCacheStorageName);
		if (SelectedCacheIndex > 0)
		{
			// ICS will allocate space for all early indices in one combined operation.
			// In this case, it should be configured to read the early size from the IAD config, for example Engine:[OnDemandInstall]:FileCache.DiskQuota
			// See Engine:[IndexedCacheStorage]:Storage
			const uint64 EarlyStartupSize = Experimental::FIndexedCacheStorageManager::Get().GetCacheEarlyStartupSize(SelectedCacheIndex);
			if (EarlyStartupSize > 0)
			{
				UE_CLOGF(EarlyStartupSize < OnDemandInstallRequestedSize, LogIoStoreOnDemand, Fatal, "EarlyStartupSize must be >= %" UINT64_FMT, OnDemandInstallRequestedSize);
				OnDemandInstallRequestedSize = EarlyStartupSize;
			}

			while (true)
			{
				if (!Experimental::FIndexedCacheStorageManager::Get().CreateCacheStorage(OnDemandInstallRequestedSize, SelectedCacheIndex))
				{
					// Can be opted out via iax.RetryInstallCacheStorageCreationForever
					if (GIaxRetryInstallCacheStorageCreationForever)
					{
						continue;
					}

					// Flag for analytics
					constexpr bool bReportFailureToAnalytics = true;
					GReportInstallCacheStorageCreationFailed.store(bReportFailureToAnalytics, std::memory_order_relaxed);

					UE_LOGF(LogIoStoreOnDemand, Warning, "Failed to create indexed cache storage %d (%ls), continuing without install cache", SelectedCacheIndex, *OnDemandInstallCacheConfig.IndexedCacheStorageName);
					return FIoStatusBuilder(EIoErrorCode::Disabled) << TEXT("Failed to create indexed cache storage");
				}

				FString MountPath = Experimental::FIndexedCacheStorageManager::Get().MountCacheStorage(SelectedCacheIndex);
				if (MountPath.IsEmpty())
				{
					UE_LOGF(LogIoStoreOnDemand, Error, "Failed to mount indexed cache storage %d (%ls) even though it was created", SelectedCacheIndex, *OnDemandInstallCacheConfig.IndexedCacheStorageName);
					Experimental::FIndexedCacheStorageManager::Get().DestroyCacheStorage(SelectedCacheIndex);
					continue;
				}

				FString RelativeDir(MountPath / RootDirectory.Replace(*FPaths::ProjectPersistentDownloadDir(), TEXT("")));
				RootDirectory = RelativeDir;
				break;
			}
		}
	}
#endif // #if !UE_SERVER

#if UE_SERVER
	const bool bIsForked = (FForkProcessHelper::IsForkRequested() && FForkProcessHelper::IsForkedChildProcess());
	const int32 InstallCacheIndex = bIsForked ? 1 : 0;
	if (!bIsForked || InstallCaches[0]) // If forked, only create the child cache if the parent cache was successfully created
	{
		check(InstallCaches[InstallCacheIndex] == nullptr);
		InstallCaches[InstallCacheIndex] = MakeOnDemandInstallCache(*this, OnDemandInstallCacheConfig, MoveTemp(RootDirectory), *DiskCacheGovernor);
	}
	const FSharedInstallCache& InstallCache = InstallCaches[InstallCacheIndex];
#else
	InstallCache = MakeOnDemandInstallCache(*this, OnDemandInstallCacheConfig, MoveTemp(RootDirectory), *DiskCacheGovernor);
#endif // UE_SERVER
	
	if (InstallCache.IsValid())
	{
		InstallCacheBackendPriority = -5; // Lower than file (zero) but higher than streaming backend (-10)
#if !UE_BUILD_SHIPPING
		if (IsDevModeEnabled() || FParse::Param(FCommandLine::Get(), TEXT("Iad")))
		{
			// Bump the priority to be higher then the file system backend
			InstallCacheBackendPriority = 5;
		}
#endif
		FIoDispatcher::Get().Mount(InstallCache.ToSharedRef(), InstallCacheBackendPriority);

		if (!PackageStoreBackend)
		{
			PackageStoreBackend = MakeOnDemandPackageStoreBackend(AsShared().ToWeakPtr());
			FPackageStore::Get().Mount(PackageStoreBackend.ToSharedRef(), InstallCacheBackendPriority);
		}
	}
	else
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to initialize install cache");

#if !UE_SERVER
		if (SelectedCacheIndex > 0)
		{
			Experimental::FIndexedCacheStorageManager::Get().DestroyCacheStorage(SelectedCacheIndex);
		}
#endif // UE_SERVER

		return FIoStatusBuilder(EIoErrorCode::InvalidParameter) << TEXT("Failed to initialize install cache");
	}

#if !(UE_BUILD_SHIPPING|UE_BUILD_TEST)
	FString ParamValue;
	if (FParse::Value(FCommandLine::Get(), TEXT("-Iad.Fill="), ParamValue))
	{
		ParamValue.TrimStartAndEndInline();
		int64 FillSize = -1;
		LexFromString(FillSize, ParamValue);

		if (FillSize > 0)
		{
			if (ParamValue.EndsWith(TEXT("GB")))
			{
				FillSize = FillSize << 30;
			}
			if (ParamValue.EndsWith(TEXT("MB")))
			{
				FillSize = FillSize << 20;
			}

			UE_LOGF(LogIoStoreOnDemand, Log, "Filling install cache with %.2lf MiB of dummy data", double(FillSize) / 1024.0 / 1024.0);

			TUniquePtr<FInstallCacheHandle> CacheHandle = InstallCache->BeginInstall();

			FResult		Result = MakeValue();
			uint64		Seed = 1;
			while (FillSize >= 0 && Result.HasError() == false)
			{
				const uint64		ChunkSize = 256 << 10;
				FIoBuffer			Chunk(ChunkSize);
				TArrayView<uint64>	Values(reinterpret_cast<uint64*>(Chunk.GetData()), ChunkSize / sizeof(uint64));

				for (uint64& Value : Values)
				{
					Value = Seed;
				}

				const FOnDemandChunkHash ChunkAddr = FOnDemandChunkHash::HashBuffer(Chunk.GetView());
				FResult PutResult = InstallCache->PutChunk(EOnDemandInstallCasType::General, MoveTemp(Chunk), ChunkAddr);
				if (PutResult.HasError())
				{
					Result = MoveTemp(PutResult);
				}

				InstallCache->PostPutChunk(*CacheHandle, EOnDemandInstallCasType::General);

				Seed++;
				FillSize -= ChunkSize;
			}

			if (Result.HasError() == false)
			{
				Result = InstallCache->ConditionallyFlushInstall(*CacheHandle);
			}

			UE_CLOGF(Result.HasError(), LogIoStoreOnDemand, Warning, "Failed to fill install cache with dummy data, reason '%ls'", *LexToString(Result.GetError()));
		}
	}
#endif

	return EIoErrorCode::Ok;
}

void FOnDemandIoStore::TryEnterTickLoop()
{
	bool bEnterTickLoop = false;
	{
		UE::TUniqueLock Lock(RequestMutex);
		bTickRequested = true;
		if (bTicking == false)
		{
			bTicking = bEnterTickLoop = true;
		}
	}

	if (bEnterTickLoop == false)
	{
		UE_LOGF(LogIoStoreOnDemand, Verbose, "I/O store already ticking");
		return;
	}

	if (FPlatformProcess::SupportsMultithreading() && GIOThreadPool != nullptr)
	{
		TickFuture = AsyncPool(*GIOThreadPool, [this] { TickLoop(); }, nullptr, EQueuedWorkPriority::Low);
	}
	else
	{
		TickLoop();
	}
}

void FOnDemandIoStore::TickLoop()
{
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore"));
	ON_SCOPE_EXIT { UE_LOGF(LogIoStoreOnDemand, Verbose, "Exiting I/O store tick loop"); };

	UE_LOGF(LogIoStoreOnDemand, Verbose, "Entering I/O store tick loop");
	for (;;)
	{
		const bool bTicked = Tick();
		if (bTicked == false)
		{
			UE::TUniqueLock Lock(RequestMutex);
			if (bTickRequested == false)
			{
				bTicking = false;
				break;
			}
			bTickRequested = false;
		}
	}
}

bool FOnDemandIoStore::Tick()
{
	TArray<FSharedMountRequest> LocalMountRequests;
	{
		UE::TUniqueLock Lock(RequestMutex);
		LocalMountRequests = MountRequests;
	}

	bool bTicked = LocalMountRequests.IsEmpty() == false;

	// Process mount request(s)
	for (FSharedMountRequest& Request : LocalMountRequests)
	{
		FIoStatus MountStatus = ProcessMountRequest(*Request);

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
		if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get())
		{
			Recorder->RecordMountRequest(Request->Args, MountStatus, Request->DurationInSeconds);
		}
#endif

		{
			UE::TUniqueLock Lock(RequestMutex);
			MountRequests.Remove(Request);
		}

		CompleteMountRequest(*Request, 
			FOnDemandMountResult
			{
				.MountId = MoveTemp(Request->Args.MountId),
				.Status = MoveTemp(MountStatus),
				.DurationInSeconds = Request->DurationInSeconds,
				.ContainerTypes = Request->ContainerTypes
			});
	}

	return bTicked;
}

void FOnDemandIoStore::EnqueueMountRequest(FOnDemandMountArgs&& Args, FOnDemandMountCompleted&& OnCompleted)
{
	// Settle the mount ID before the request is visible, so checks for pending requests by MountId see the ID it mounts
	// with and never read it while it changes
	if (Args.MountId.IsEmpty())
	{
		Args.MountId = Args.FilePath;
	}

	if (Args.Order < 0)
	{
		Args.Order = FPakFileExt::GetDefaultOrder(Args.FilePath) + FPakFileExt::GetPatchOrderOffset(Args.FilePath);
	}

	FSharedMountRequest MountRequest = MakeShared<FMountRequest>();
	MountRequest->Args = MoveTemp(Args);
	MountRequest->OnCompleted = MoveTemp(OnCompleted);

	{
		UE::TUniqueLock Lock(RequestMutex);
		MountRequests.Add(MoveTemp(MountRequest));
	}

	TryEnterTickLoop();
}

bool IsOptionalSegmentContainer(const FOnDemandContainer& Container)
{
	return Container.Name().EndsWith(FPackagePath::GetOptionalSegmentExtensionModifier());
}
FIoStatus FOnDemandIoStore::ProcessMountRequest(FMountRequest& MountRequest)
{
	UE_LOGF(LogIoStoreOnDemand, Verbose, "Processing mount request, MountId='%ls'", *MountRequest.Args.MountId);

	bool bWasLoaded = false;
	if (FIoStatus CertStatus = LoadDefaultHttpCertificates(bWasLoaded); CertStatus.IsOk() == false) 
	{
		if (bWasLoaded)
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "Failed to load certificates, reason '%ls'", *CertStatus.ToString());
		}
	}

	const double StartTime = FPlatformTime::Seconds();
	ON_SCOPE_EXIT
	{
		MountRequest.DurationInSeconds = FPlatformTime::Seconds() - StartTime;
	};

	FOnDemandMountArgs& Args = MountRequest.Args;

	if (Args.MountId.IsEmpty())
	{
		Args.MountId = Args.FilePath;
		if (Args.MountId.IsEmpty())
		{
			return FIoStatus(EIoErrorCode::InvalidParameter, TEXT("Invalid mount ID"));
		}
	}

	if (Args.FilePath.IsEmpty())
	{
		return FIoStatus(EIoErrorCode::InvalidParameter, TEXT("Invalid TOC file path"));
	}

	EIoErrorCode MountResult = EIoErrorCode::Ok;
	TMap<FIoContainerId, EOnDemandContainerFlags> ExistingContainers;

	// Find containers matching the mount ID
	{
		TSharedLock Lock(ContainerMutex);
		for (const FSharedOnDemandContainer& Container : Containers)
		{
			if (Container->MountId != Args.MountId)
			{
				continue;
			}
			
			ExistingContainers.Add(Container->ContainerId(), Container->Flags);
			
			if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::PendingEncryptionKey))
			{
				MountResult = EIoErrorCode::PendingEncryptionKey;
			}

			if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::PendingHostGroup))
			{
				MountResult = EIoErrorCode::PendingHostGroup;
			}
		}
	}

	TArray<FSharedOnDemandContainer> RequestedContainers;
	if (FIoStatus Status = CreateContainersFromToc(Args, ExistingContainers, RequestedContainers, MountRequest.ContainerTypes); !Status.IsOk())
	{
		return Status;
	}

	if (MountRequest.ContainerTypes == EOnDemandTocContainerTypes::None)
	{
		UE_LOGF(LogIoStoreOnDemand, Log, "TOC '%ls' has no install-on-demand or stream-on-demand containers, MountId='%ls'", *Args.FilePath, *Args.MountId);
	}

	for (FSharedOnDemandContainer& Container : RequestedContainers)
	{
		Container->MountOrder	= Args.Order;
		Container->MountSeqNo	= NextMountSeqNo.fetch_add(1, std::memory_order_relaxed);
	}

	{
		RequestedContainers.SetNum(Algo::StableRemoveIf(
			RequestedContainers, [](const FSharedOnDemandContainer& Container)
			{
				if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::StreamOnDemand) && !IsIasEnabled())
				{
					UE_LOGF(LogIoStoreOnDemand, Log, "Skipping container '%ls', streaming containers disabled", *Container->Name());
					return true;
				}
				return false;
			}));
	}

#if WITH_EDITOR
	// The file package store mounts an optional segment container (.o) with its own base container at a higher priority,
	// so the editor reads the auto-optional copy of a package, which keeps its editor-only data, in place of the runtime
	// copy. Package lookups return the first container that holds the package, so put each optional container directly
	// ahead of its base instead of depending on the order the TOC happens to list them in.
	{
		const FStringView OptionalSegmentModifier = FPackagePath::GetOptionalSegmentExtensionModifier();

		// All containers of one request share its mount ID, so a base name is enough to pair them
		TArray<FString> ContainerNames;
		ContainerNames.Reserve(RequestedContainers.Num());
		TMap<FString, int32> OptionalIndexByBaseName;
		for (int32 Index = 0; Index < RequestedContainers.Num(); ++Index)
		{
			FString& ContainerName = ContainerNames.Add_GetRef(RequestedContainers[Index]->Name());
			if (ContainerName.EndsWith(OptionalSegmentModifier))
			{
				OptionalIndexByBaseName.Add(ContainerName.LeftChop(OptionalSegmentModifier.Len()), Index);
			}
		}

		if (OptionalIndexByBaseName.IsEmpty() == false)
		{
			TArray<FSharedOnDemandContainer> OrderedContainers;
			OrderedContainers.Reserve(RequestedContainers.Num());
			TBitArray<> bPlaced(false, RequestedContainers.Num());
			for (int32 BaseIndex = 0; BaseIndex < RequestedContainers.Num(); ++BaseIndex)
			{
				if (ContainerNames[BaseIndex].EndsWith(OptionalSegmentModifier))
				{
					continue;
				}

				if (const int32* OptionalIndex = OptionalIndexByBaseName.Find(ContainerNames[BaseIndex]))
				{
					OrderedContainers.Add(RequestedContainers[*OptionalIndex]);
					bPlaced[*OptionalIndex] = true;
				}
				OrderedContainers.Add(RequestedContainers[BaseIndex]);
				bPlaced[BaseIndex] = true;
			}

			for (int32 Index = 0; Index < RequestedContainers.Num(); ++Index)
			{
				if (!bPlaced[Index])
				{
					OrderedContainers.Add(RequestedContainers[Index]);
				}
			}
			RequestedContainers = MoveTemp(OrderedContainers);
		}
	}
#else
	// Like the file package store, only editor builds mount optional segment (.o) containers
	RequestedContainers.SetNum(Algo::StableRemoveIf(RequestedContainers, [](const FSharedOnDemandContainer& Container)
		{
			return IsOptionalSegmentContainer(*Container);
		}));
#endif // WITH_EDITOR

	for (FSharedOnDemandContainer& Container : RequestedContainers)
	{
		if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::StreamOnDemand | EOnDemandContainerFlags::InstallOnDemand) == false)
		{
			return FIoStatusBuilder(EIoErrorCode::InvalidParameter) << TEXT("Does not have either a 'StreamOnDemand' or 'InstallOnDemand' EOnDemandContainerFlags flag");
		}

		if (EnumHasAnyFlags(Args.Options, EOnDemandMountOptions::WithSoftReferences))
		{
			EnumAddFlags(Container->Flags, EOnDemandContainerFlags::WithSoftReferences);
		}

		const EOnDemandInstallCasType MountCasType = GetMountCasType(Args.Options);
		if (ConfiguredCasTypes[MountCasType])
		{
			Container->InstallCasType = MountCasType;
		}

		if (const FIoStatus Status = SetupHostGroup(Container, Args); !Status.IsOk())
		{
			if (Status.GetErrorCode() == EIoErrorCode::PendingHostGroup)
			{
				EnumAddFlags(Container->Flags, EOnDemandContainerFlags::PendingHostGroup);
				MountResult = EIoErrorCode::PendingHostGroup;
				UE_LOGF(LogIoStoreOnDemand, Log, "Deferring container '%ls' until host group '%ls' becomes available",
					*Container->Name(), *Container->HostGroupName.ToString());
			}
			else
			{
				return Status;
			}
		}

		if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::Encrypted) &&
			Container->EncryptionKey.IsValid() == false)
		{
			if (FEncryptionKeyManager::Get().TryGetKey(Container->EncryptionKeyGuid(), Container->EncryptionKey) == false)
			{
				EnumAddFlags(Container->Flags, EOnDemandContainerFlags::PendingEncryptionKey);
				MountResult = EIoErrorCode::PendingEncryptionKey;
				UE_LOGF(LogIoStoreOnDemand, Log, "Deferring container '%ls' until encryption key '%ls' becomes available",
					*Container->Name(), *LexToString(Container->EncryptionKeyGuid()));
			}
		}

		// Serialize the container header with package dependencies if the encryption key is available
		if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::PendingEncryptionKey) == false)
		{
			FIoBuffer ContainerHeaderChunk = MoveTemp(Container->ContainerHeaderChunk);
			if (const FIoStatus Status = Private::DeserializeContainerHeader(Container, ContainerHeaderChunk); Status.IsOk() == false)
			{
				return Status;
			}
		}

		if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::PendingEncryptionKey | EOnDemandContainerFlags::PendingHostGroup))
		{
			continue;
		}

		Private::LogMounted(Container);
		EnumAddFlags(Container->Flags, EOnDemandContainerFlags::Mounted);

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
		// Not yet visible to other threads, so it's safe to record without holding ContainerMutex
		if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get())
		{
			Recorder->RecordContainerMounted(Container->MountId, Container->Name(), Container->Flags, Container->ChunkEntries.Num());
		}
#endif
	}

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	TArray<Private::FReplayMountedContainer> ReplayMountedContainers;
#endif

	{
		UE::TUniqueLock Lock(ContainerMutex);
		for (const FSharedOnDemandContainer& Container : RequestedContainers)
		{
			const int32 MountIndex = Algo::UpperBound(
				Containers,
				Container,
				[](const FSharedOnDemandContainer& A, const FSharedOnDemandContainer& B)
				{
					if (A->MountOrder != B->MountOrder)
					{
						return A->MountOrder > B->MountOrder;
					}
					return A->MountSeqNo > B->MountSeqNo;
				});

			UE_LOGF(LogIoStoreOnDemand, Log, "Inserted container '%ls', MountId='%ls', Order=%d, Slot=%d",
				*Container->Name(), *Container->MountId, Container->MountOrder, MountIndex);
			Containers.Insert(Container, MountIndex);
		}

		// A host group registered after SetupHostGroup but before the insert would have missed these containers
		for (const FSharedOnDemandContainer& Container : RequestedContainers)
		{
			if (TryResolvePendingHostGroup(Container))
			{
#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
				Private::AddReplayMountedContainer(ReplayMountedContainers, *Container);
#endif
			}
		}

		// The re-check may have mounted every container this mount was waiting on
		if (MountResult == EIoErrorCode::PendingHostGroup)
		{
			bool bPendingHostGroup = false;
			bool bPendingEncryptionKey = false;
			for (const FSharedOnDemandContainer& Container : Containers)
			{
				if (Container->MountId == Args.MountId)
				{
					bPendingHostGroup |= EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::PendingHostGroup);
					bPendingEncryptionKey |= EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::PendingEncryptionKey);
				}
			}

			if (!bPendingHostGroup)
			{
				MountResult = bPendingEncryptionKey ? EIoErrorCode::PendingEncryptionKey : EIoErrorCode::Ok;
			}
		}
	}

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	Private::RecordReplayMountedContainers(ReplayMountedContainers);
#endif

	if (bInstallCacheDisabled == false && ensureMsgf(PackageStoreBackend, TEXT("PackageStoreBackend is null, is this a prefork server?")))
	{
		PackageStoreBackend->NeedsUpdate();
	}

	return MountResult;
}

void FOnDemandIoStore::CompleteMountRequest(FMountRequest& Request, FOnDemandMountResult&& MountResult)
{
	if (!Request.OnCompleted)
	{
		return;
	}

	if (EnumHasAnyFlags(Request.Args.Options, EOnDemandMountOptions::CallbackOnGameThread))
	{
		ExecuteOnGameThread(
			UE_SOURCE_LOCATION,
			[OnCompleted = MoveTemp(Request.OnCompleted), MountResult = MoveTemp(MountResult)]() mutable
			{
				OnCompleted(MoveTemp(MountResult));
			});
	}
	else
	{
		FOnDemandMountCompleted OnCompleted = MoveTemp(Request.OnCompleted);
		OnCompleted(MoveTemp(MountResult));
	}
}

void FOnDemandIoStore::OnEncryptionKeyAdded(const FGuid& Id, const FAES::FAESKey& Key)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandIoStore::OnEncryptionKeyAdded);

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	TArray<Private::FReplayMountedContainer> ReplayMountedContainers;
#endif

	{
		TUniqueLock Lock(ContainerMutex);

		bool bAddedContainerHeaders = false;

		for (FSharedOnDemandContainer& Container : Containers)
		{
			if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::PendingEncryptionKey) == false)
			{
				continue;
			}

			if (FEncryptionKeyManager::Get().TryGetKey(Container->EncryptionKeyGuid(), Container->EncryptionKey) == false)
			{
				continue;
			}

			EnumRemoveFlags(Container->Flags, EOnDemandContainerFlags::PendingEncryptionKey);

			FIoBuffer ContainerHeaderChunk = MoveTemp(Container->ContainerHeaderChunk);
			if (const FIoStatus Status = Private::DeserializeContainerHeader(Container, ContainerHeaderChunk); Status.IsOk() == false)
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Failed to deserialize header when mounting container '%ls', Entries=%d, Flags='%ls'",
					*Container->Name(), Container->ChunkEntries.Num(), *LexToString(Container->Flags));
				continue;
			}

			bAddedContainerHeaders = true;

			/** TryResolvePendingHostGroup mounts the container once its host group is registered */
			if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::PendingHostGroup))
			{
				continue;
			}

			Private::LogMounted(Container);
			EnumAddFlags(Container->Flags, EOnDemandContainerFlags::Mounted);
#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
			Private::AddReplayMountedContainer(ReplayMountedContainers, *Container);
#endif
		}

		if (bAddedContainerHeaders && bInstallCacheDisabled == false && ensureMsgf(PackageStoreBackend, TEXT("PackageStoreBackend is null, is this a prefork server?")))
		{
			PackageStoreBackend->NeedsUpdate();
		}
	}

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	Private::RecordReplayMountedContainers(ReplayMountedContainers);
#endif
}


FOnDemandRegisterHostGroupResult FOnDemandIoStore::RegisterHostGroup(FOnDemandRegisterHostGroupArgs&& Args)
{
	if (const FIoStatus Status = FOnDemandHostGroupRegistry::Get().Register(Args); Status.IsOk() == false)
	{
		return FOnDemandRegisterHostGroupResult
		{
			.Error = UE::IoStore::ConvertError(Status)
		};
	}

	return FOnDemandRegisterHostGroupResult();
}

bool FOnDemandIoStore::IsHostGroupRegistered(FName HostGroupName) const
{
	return FOnDemandHostGroupRegistry::Get().IsRegistered(HostGroupName);
}

void FOnDemandIoStore::OnHostGroupRegistered(const FName& HostGroup)
{
#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	TArray<Private::FReplayMountedContainer> ReplayMountedContainers;
#endif

	{
		TUniqueLock Lock(ContainerMutex);

		bool bMountedContainers = false;

		for (FSharedOnDemandContainer& Container : Containers)
		{
			if (Container->HostGroupName == HostGroup && TryResolvePendingHostGroup(Container))
			{
				bMountedContainers = true;
#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
				Private::AddReplayMountedContainer(ReplayMountedContainers, *Container);
#endif
			}
		}

		// The package store only picks up newly mounted containers when told to update
		if (bMountedContainers && bInstallCacheDisabled == false && ensureMsgf(PackageStoreBackend, TEXT("PackageStoreBackend is null, is this a prefork server?")))
		{
			PackageStoreBackend->NeedsUpdate();
		}
	}

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	Private::RecordReplayMountedContainers(ReplayMountedContainers);
#endif
}


bool FOnDemandIoStore::TryResolvePendingHostGroup(const FSharedOnDemandContainer& Container)
{
	if (!EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::PendingHostGroup))
	{
		return false;
	}

	if (!FOnDemandHostGroupRegistry::Get().TryApplyTestPath(Container->HostGroupName, Container->GetTestUrl()))
	{
		return false;
	}

	EnumRemoveFlags(Container->Flags, EOnDemandContainerFlags::PendingHostGroup);

	/** OnEncryptionKeyAdded mounts the container once its key is added */
	if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::PendingEncryptionKey))
	{
		return false;
	}

	Private::LogMounted(Container);
	EnumAddFlags(Container->Flags, EOnDemandContainerFlags::Mounted);

	return true;
}

FIoStatus FOnDemandIoStore::CreateContainersFromToc(
	FOnDemandMountArgs& MountArgs,
	const TMap<FIoContainerId, EOnDemandContainerFlags>& Existing,
	TArray<FSharedOnDemandContainer>& Out,
	EOnDemandTocContainerTypes& OutContainerTypes)
{
	using namespace UE::IoStore::Serialization;
	using namespace UE::IoStore::Serialization::V2;

	check(!MountArgs.MountId.IsEmpty());
	check(!MountArgs.FilePath.IsEmpty());

	const static FName AssetClassName("OnDemandIoStore");
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore"));
	LLM_TAGSET_SCOPE(FName(MountArgs.MountId), ELLMTagSet::Assets);
	LLM_TAGSET_SCOPE(AssetClassName, ELLMTagSet::AssetClasses);
	UE_TRACE_METADATA_SCOPE_ASSET_FNAME(FName(MountArgs.MountId), AssetClassName, FName(MountArgs.FilePath));

	UE_LOGF(LogIoStoreOnDemand, Log, "Loading TOC from file '%ls'", *MountArgs.FilePath);
	TIoStatusOr<FOnDemandTocReader> MaybeReader = FOnDemandTocReader::Read(*MountArgs.FilePath);
	if (MaybeReader.IsOk() == false)
	{
		return MaybeReader.Status();
	}

	FOnDemandTocReader Reader = MaybeReader.ConsumeValueOrDie();

	const FStringView TocPath = FPathViews::GetExtension(MountArgs.TocRelativeUrl).IsEmpty()
		? MountArgs.TocRelativeUrl
		: FPathViews::GetPath(MountArgs.TocRelativeUrl);

	TStringBuilder<128> Sb;
	FStringView ChunksDirectory;
	{
		if (TocPath.IsEmpty() == false)
		{
			FPathViews::Append(Sb, TocPath);
		}
		else
		{
			FPathViews::Append(Sb, FString(Reader.ChunksDirectory()));
		}
		FPathViews::Append(Sb, TEXT("chunks"));

		ChunksDirectory = Sb;
		if (ChunksDirectory.StartsWith('/'))
		{
			ChunksDirectory.RemovePrefix(1);
		}
		if (ChunksDirectory.EndsWith('/'))
		{
			ChunksDirectory.RemoveSuffix(1);
		}
	}

	for (const FOnDemandContainerEntry& ContainerEntry : Reader.Containers())
	{
		// Already mounted under this mount ID, so it still belongs to this mount: report the type it was mounted with, not this entry's.
		if (const EOnDemandContainerFlags* MountedFlags = Existing.Find(ContainerEntry.ContainerId))
		{
			if (EnumHasAnyFlags(*MountedFlags, EOnDemandContainerFlags::InstallOnDemand))
			{
				OutContainerTypes |= EOnDemandTocContainerTypes::InstallOnDemand;
			}
			else if (EnumHasAnyFlags(*MountedFlags, EOnDemandContainerFlags::StreamOnDemand))
			{
				OutContainerTypes |= EOnDemandTocContainerTypes::StreamOnDemand;
			}
			continue;
		}

		const EOnDemandContainerEntryFlags EntryFlags = static_cast<EOnDemandContainerEntryFlags>(ContainerEntry.ContainerFlags);
		if (EnumHasAnyFlags(EntryFlags, EOnDemandContainerEntryFlags::InstallOnDemand))
		{
			OutContainerTypes |= EOnDemandTocContainerTypes::InstallOnDemand;
		}
		else if (EnumHasAnyFlags(EntryFlags, EOnDemandContainerEntryFlags::StreamOnDemand))
		{
			OutContainerTypes |= EOnDemandTocContainerTypes::StreamOnDemand;
		}

		FSharedOnDemandContainer				Container = MakeShared<FOnDemandContainer>();
		EOnDemandTocReaderOptions				Options = GIaxMemoryMapTocEnabled ? EOnDemandTocReaderOptions::MemoryMap : EOnDemandTocReaderOptions::None;
		// Only the install cache reads attached chunks
		if (EnumHasAnyFlags(static_cast<EOnDemandContainerEntryFlags>(ContainerEntry.ContainerFlags), EOnDemandContainerEntryFlags::InstallOnDemand))
		{
			EnumAddFlags(Options, EOnDemandTocReaderOptions::ReadAttachedChunks | EOnDemandTocReaderOptions::LeaveAttachedChunksOnDisk);
		}
		Container->bCompactPackageStore = CVarIaxCompactPackageStoreEnabled.GetValueOnAnyThread();
		if (GIaxMemoryMapTocEnabled
			&& Container->bCompactPackageStore
			&& EnumHasAnyFlags(static_cast<EOnDemandContainerEntryFlags>(ContainerEntry.ContainerFlags), EOnDemandContainerEntryFlags::InstallOnDemand))
		{
			Options |= EOnDemandTocReaderOptions::MapContainerHeader;
		}
		TIoStatusOr<FOnDemandContainerTocView>	MaybeView = Reader.ReadContainer(ContainerEntry, Container->Storage, Options);

		if (MaybeView.IsOk() == false)
		{
			return MaybeView.Status();
		}

		Container->MountId				= MountArgs.MountId;
		Container->TocPath				= MountArgs.FilePath;
		FOnDemandContainerTocView View	= MaybeView.ConsumeValueOrDie();
		Container->HeaderView			= View.Header;
		Container->ContainerHeaderChunk	= MoveTemp(View.ContainerHeaderChunk);
		Container->PartitionEntries		= View.PartitionEntries;
		Container->ChunkIds				= View.ChunkIds;
		Container->ChunkEntries			= View.ChunkEntries;
		Container->BlockSizes			= View.BlockSizes;
		Container->BlockHashes			= View.BlockHashes;
		Container->TagSets				= View.TagSets;
		Container->TagSetIndices		= View.TagSetIndices;
		Container->PackageLookup		= FOnDemandPackageLookup::FromToc(View.PackageBucketStart, View.PackageChunkIndex, View.PackageBucketBits);
		Container->RelativeUrl			= UE::FIoRelativeUrl::From(FAnsiString(ChunksDirectory));
		Container->CompressionFormat	= FName(FString(Reader.CompressionFormat()));
		Container->HostGroupName		= FName(Reader.HostGroupName());

		// Only setup reference tracking for installed content to save memory
		if (EnumHasAnyFlags(View.Header.ContainerFlags(), EOnDemandContainerEntryFlags::InstallOnDemand) || IsPackageStreamingEnabled())
		{
			Container->ChunkReferences.Init(View.ChunkIds.Num());
		}

		if (EnumHasAnyFlags(View.Header.FileContainerFlags(), EIoContainerFlags::Encrypted))
		{
			EnumAddFlags(Container->Flags, EOnDemandContainerFlags::Encrypted);
		}
		if (EnumHasAnyFlags(View.Header.ContainerFlags(), EOnDemandContainerEntryFlags::InstallOnDemand))
		{
			EnumAddFlags(Container->Flags, EOnDemandContainerFlags::InstallOnDemand);
		}
		else if (EnumHasAnyFlags(View.Header.ContainerFlags(), EOnDemandContainerEntryFlags::StreamOnDemand))
		{
			EnumAddFlags(Container->Flags, EOnDemandContainerFlags::StreamOnDemand);
		}
		if (EnumHasAnyFlags(View.Header.ContainerFlags(), EOnDemandContainerEntryFlags::Patch))
		{
			EnumAddFlags(Container->Flags, EOnDemandContainerFlags::Patch);
		}

		check(Algo::IsSorted(Container->ChunkIds));

		if (Container->HasAnyFlags(EOnDemandContainerFlags::InstallOnDemand))
		{
			if (FIoStatus Status = UE::IoStore::Private::LoadAttachedChunks(*Container, View.AttachedChunkEntries, View.AttachedChunks, View.AttachedChunksFileOffset); !Status.IsOk())
			{
				return Status;
			}
		}

		// Do not count output container memory as being allocated for utocs
		LLM_TAGSET_SCOPE_CLEAR(ELLMTagSet::Assets);
		LLM_TAGSET_SCOPE_CLEAR(ELLMTagSet::AssetClasses);
		UE_TRACE_METADATA_CLEAR_SCOPE();
		Out.Add(MoveTemp(Container));
	}

	return FIoStatus::Ok;
}

EOnDemandInstallCasType FOnDemandIoStore::GetMountCasType(EOnDemandMountOptions Options) const
{
	ensureMsgf(!EnumHasAllFlags(Options, EOnDemandMountOptions::GeneralCache | EOnDemandMountOptions::GfpCache),
		TEXT("Only one of EOnDemandMountOptions::GeneralCache and EOnDemandMountOptions::GfpCache should be specified"));

	if (EnumHasAnyFlags(Options, EOnDemandMountOptions::GeneralCache))
	{
		return EOnDemandInstallCasType::General;
	}
	else if (EnumHasAnyFlags(Options, EOnDemandMountOptions::GfpCache))
	{
		return EOnDemandInstallCasType::GfpCache;
	}
	return DefaultMountCasType;
}

FIoStatus FOnDemandIoStore::SetupHostGroup(const FSharedOnDemandContainer& Container, const FOnDemandMountArgs& MountArgs)
{
	if (Container->HostGroupName.IsNone())
	{
		Container->HostGroupName = MountArgs.HostGroupName.IsNone()
			? FOnDemandHostGroupRegistry::DefaultHostGroupName
			: MountArgs.HostGroupName;
	}
	else if (!MountArgs.HostGroupName.IsNone() && MountArgs.HostGroupName != Container->HostGroupName)
	{
		UE_LOGF(LogIoStoreOnDemand, Log, "Overriding container host group '%ls' with '%ls' from mount option",
			*Container->HostGroupName.ToString(), *MountArgs.HostGroupName.ToString());
		Container->HostGroupName = MountArgs.HostGroupName;
	}

	return FOnDemandHostGroupRegistry::Get().TryApplyTestPath(Container->HostGroupName, Container->GetTestUrl())
		? FIoStatus::Ok
		: FIoStatus(EIoErrorCode::PendingHostGroup);
}

bool FOnDemandIoStore::HasInstallCacheForWrite() const
{
#if UE_SERVER
	// A forked child has no install cache until it creates its own after the fork
	if (InstallCaches[1])
	{
		return true;
	}

	if (FForkProcessHelper::IsForkRequested() && FForkProcessHelper::IsForkedChildProcess())
	{
		return false;
	}

	return InstallCaches[0].IsValid();
#else
	return InstallCache.IsValid();
#endif
}

const FSharedInstallCache& FOnDemandIoStore::GetInstallCacheForWrite() const
{
#if UE_SERVER
	// If we forked, InstallCaches[1] should exist
	if (InstallCaches[1])
	{
		return InstallCaches[1];
	}
	
	if (FForkProcessHelper::IsForkRequested() && FForkProcessHelper::IsForkedChildProcess())
	{
		ensureMsgf(InstallCaches[1] != nullptr, TEXT("Forked child cache was not created before it was needed! This will likely crash."));
		UE_LOGF(LogIoStoreOnDemand, Error, "Forked child cache was not created before it was needed! This will likely crash.");
		return InstallCaches[1];
	}

	return InstallCaches[0];
#else
	return InstallCache;
#endif
}

TConstArrayView<FSharedInstallCache> FOnDemandIoStore::GetInstallCachesForRead() const
{
#if UE_SERVER
	// If we forked, InstallCaches[1] should exist
	return InstallCaches[1] ? MakeArrayView(InstallCaches) : MakeArrayView(&InstallCaches[0], 1);
#else
	return MakeArrayView(&InstallCache, 1);
#endif
}

TArray<FSharedOnDemandContainer> FOnDemandIoStore::GetMountedContainers(EOnDemandContainerFlags ContainerFlags) const
{
	TArray<FSharedOnDemandContainer> Out;
	Out.Reserve(Containers.Num());
	{
		TSharedLock Lock(ContainerMutex);
		for (const FSharedOnDemandContainer& Container : Containers)
		{
			if (Container->HasAnyFlags(EOnDemandContainerFlags::Mounted))
			{
				if (ContainerFlags == EOnDemandContainerFlags::None || Container->HasAnyFlags(ContainerFlags))
				{
					Out.Add(Container);
				}
			}
		}
	}

	return Out;
}

#if UE_WITH_IODISPATCHER_DEBUG_INFO

FName FOnDemandIoStore::GetProviderName() const
{
	return FName("IoStoreOnDemand");
}

void FOnDemandIoStore::GatherMountInfo(UE::IoDispatcherDebug::FMountInfoBuilder& Builder) const
{
	using namespace UE::IoDispatcherDebug;

	/**
	 * A .uondemandtoc can hold several containers, and the file is what the inspector shows. A pending container
	 * makes the whole file pending, because it still needs something before all of its content is available.
	 */
	TArray<FMountFileRecord> Records;
	TMap<FString, int32> RecordIndexByTocPath;
	{
		TSharedLock Lock(ContainerMutex);

		for (const FSharedOnDemandContainer& Container : Containers)
		{
			int32& RecordIndex = RecordIndexByTocPath.FindOrAdd(Container->TocPath, INDEX_NONE);
			if (RecordIndex == INDEX_NONE)
			{
				RecordIndex = Records.Num();
				FMountFileRecord& NewRecord = Records.AddDefaulted_GetRef();
				NewRecord.Path = Container->TocPath;
				NewRecord.Type = EMountFileType::OnDemandToc;
				NewRecord.MountId = Container->MountId;
				NewRecord.Details.Emplace(TEXT("HostGroup"), Container->HostGroupName.ToString());
			}

			FMountFileRecord& Record = Records[RecordIndex];
			Record.Details.Emplace(TEXT("Container"), Container->Name());

			if (Container->HasAnyFlags(EOnDemandContainerFlags::StreamOnDemand))
			{
				Record.OnDemandFlags |= EMountOnDemandFlags::StreamOnDemand;
			}

			if (Container->HasAnyFlags(EOnDemandContainerFlags::InstallOnDemand))
			{
				Record.OnDemandFlags |= EMountOnDemandFlags::InstallOnDemand;
			}

			if (Container->HasAnyFlags(EOnDemandContainerFlags::PendingEncryptionKey))
			{
				Record.State = EMountState::Pending;
				Record.Reason = EMountStateReason::EncryptionKey;
			}
			else if (Container->HasAnyFlags(EOnDemandContainerFlags::PendingHostGroup))
			{
				if (Record.State != EMountState::Pending)
				{
					Record.State = EMountState::Pending;
					Record.Reason = EMountStateReason::HostGroup;
				}
			}
			else if (Container->HasAnyFlags(EOnDemandContainerFlags::Mounted) && Record.State == EMountState::Unmounted)
			{
				Record.State = EMountState::Mounted;
			}
		}
	}

	for (FMountFileRecord& Record : Records)
	{
		Builder.AddFile(MoveTemp(Record));
	}
}

void FOnDemandIoStore::GetActions(const FString& TargetId, TArray<UE::IoDispatcherDebug::FActionInfo>& OutActions) const
{
}

void FOnDemandIoStore::ExecuteAction(
	FName ActionName,
	const FString& TargetId,
	TConstArrayView<TPair<FString, FString>> Params,
	TUniqueFunction<void(UE::IoDispatcherDebug::FActionResult&&)>&& OnComplete)
{
	UE::IoDispatcherDebug::FActionResult Result;
	Result.Message = FString::Printf(TEXT("IoStoreOnDemand does not support action '%s'"), *ActionName.ToString());
	OnComplete(MoveTemp(Result));
}

#endif // UE_WITH_IODISPATCHER_DEBUG_INFO

FIoStatus FOnDemandIoStore::GetContainersForInstall(
	FStringView MountId, 
	TSet<FSharedOnDemandContainer>& OutContainersForInstallation) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandIoStore::GetContainersForInstall);

	TSharedLock Lock(ContainerMutex);

	OutContainersForInstallation.Reserve(Containers.Num());
	for (const FSharedOnDemandContainer& Container : Containers)
	{
		if (Container->HasAnyFlags(EOnDemandContainerFlags::InstallOnDemand) == false)
		{
			continue;
		}

		if (Container->HasAnyFlags(EOnDemandContainerFlags::PendingEncryptionKey))
		{
			check(Container->HasAnyFlags(EOnDemandContainerFlags::Mounted) == false);
			if (MountId == Container->MountId)
			{
				check(EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::Mounted) == false);
				FIoStatus Status = FIoStatusBuilder(EIoErrorCode::PendingEncryptionKey)
					<< TEXT("Trying to install content from encrypted container '")
					<< Container->Name()
					<< TEXT("'");
				return Status;
			}

			continue;
		}

		// A container waiting on its host group is not mounted yet either.
		if (Container->HasAnyFlags(EOnDemandContainerFlags::PendingHostGroup))
		{
			if (MountId == Container->MountId)
			{
				FIoStatus Status = FIoStatusBuilder(EIoErrorCode::PendingHostGroup)
					<< TEXT("Trying to install content from container '")
					<< Container->Name()
					<< TEXT("' that is waiting on host group '")
					<< Container->HostGroupName.ToString()
					<< TEXT("'");
				return Status;
			}

			continue;
		}

		check(Container->HasAnyFlags(EOnDemandContainerFlags::Mounted));
		OutContainersForInstallation.Add(Container);
	}

	return FIoStatus::Ok;
}

/**
 * Adds every package Header declares, apart from ExcludedPackageIds: its real packages and its reference-only packages.
 */
static void AddAllPackagesOfContainer(
	const FIoContainerHeaderView& Header,
	TConstArrayView<FPackageId> ExcludedPackageIds,
	TSet<FPackageId>& OutPackageIds)
{
	for (const TConstArrayView<FPackageId> PackageIds : { Header.PackageIds, Header.RefOnlyPackages.PackageIds })
	{
		if (ExcludedPackageIds.IsEmpty())
		{
			OutPackageIds.Append(PackageIds);
			continue;
		}

		for (const FPackageId PackageId : PackageIds)
		{
			if (ExcludedPackageIds.Contains(PackageId) == false)
			{
				OutPackageIds.Add(PackageId);
			}
		}
	}
}

FIoStatus FOnDemandIoStore::GetContainersAndPackagesForInstall(
	FStringView MountId,
	const TArray<FString>& TagSets,
	const TArray<FPackageId>& PackageIds,
	const TArray<FPackageId>& ExcludedPackageIds,
	TConstArrayView<FName> EnabledContentFilters,
	TConstArrayView<FName> DisabledContentFilters,
	TSet<FSharedOnDemandContainer>& OutContainersForInstallation, 
	TSet<FPackageId>& OutPackageIdsToInstall,
	FOnDemandContentFilterSet& OutContentFilters) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandIoStore::GetContainersAndPackagesForInstall);

	// If ExcludedPackageIds is large it may need to be converted to a set.
	// For now assume it will be small.

	OutContainersForInstallation.Reset();
	if (FIoStatus Status = GetContainersForInstall(MountId, OutContainersForInstallation);
		Status.IsOk() == false)
	{
		return Status;
	}

	// It's not allowed to install all content
	if (MountId.IsEmpty() && TagSets.IsEmpty() && PackageIds.IsEmpty())
	{
		OutContainersForInstallation.Reset();
		FIoStatus Status = FIoStatusBuilder(EIoErrorCode::InvalidCode)
			<< TEXT("Trying to install content from all mounted containers");
		return Status;
	}

	OutContentFilters = MakeContentFilterSet(MountId, EnabledContentFilters, DisabledContentFilters, OutContainersForInstallation);
	ON_SCOPE_EXIT
	{
		RemoveFilteredPackages(MountId, OutContentFilters, OutPackageIdsToInstall);
	};

	const bool bInstallAllPackages = TagSets.IsEmpty() && PackageIds.IsEmpty();
	if (bInstallAllPackages)
	{
		check(MountId.IsEmpty() == false);
		for (const FSharedOnDemandContainer& Container : OutContainersForInstallation)
		{
			if (Container->IsContainerHeaderMounted() == false || MountId != Container->MountId)
			{
				continue;
			}
			UE_LOGF(LogIoStoreOnDemand, Log,
				"Installing all %d package(s) and %d reference-only package(s) from container '%ls'",
				Container->ContainerHeader.PackageIds.Num(), Container->ContainerHeader.RefOnlyPackages.PackageIds.Num(),
				*Container->UniqueName());

			AddAllPackagesOfContainer(Container->ContainerHeader, ExcludedPackageIds, OutPackageIdsToInstall);
		}

		return FIoStatus::Ok;
	}

	// Add packages from matching tags
	for (const FSharedOnDemandContainer& Container : OutContainersForInstallation)
	{
		if (Container->IsContainerHeaderMounted() == false || (!MountId.IsEmpty() && MountId != Container->MountId))
		{
			continue;
		}

		for (const FString& Tag : TagSets)
		{
			//TODO: Use UTF8 strings in the public API
			const FUtf8String Utf8Tag(Tag);

			const int32 NumBeforeTag = OutPackageIdsToInstall.Num();
			for (const FOnDemandTagSet& TagSet : Container->TagSets)
			{				
				const FUtf8StringView TagSetTag = Container->HeaderView.GetString(TagSet.Tag);
				if (TagSetTag == Utf8Tag)
				{
					UE_LOGF(LogIoStoreOnDemand, Verbose, "Installing %u package(s) with tag '%s' from container '%ls'",
						TagSet.Count, *Utf8Tag, *Container->UniqueName());

					TConstArrayView<uint32> PackageIndicies = Container->TagSetIndices.Mid(TagSet.Offset, TagSet.Count);
					for (const uint32 PackageIndex : PackageIndicies)
					{
						const FPackageId PackageId = Container->ContainerHeader.PackageIds[IntCastChecked<int32>(PackageIndex)];
						if (ExcludedPackageIds.Contains(PackageId) == false)
						{
							OutPackageIdsToInstall.Add(PackageId);
						}
					}
				}
			}

			// TODO: Temporary solution. Unchanged packages in a patched container are served by the built-in container and are not
			// installed, so changed packages only reachable through them would never be installed. Install every package remaining
			// in the patched container until the dependency walk handles patched containers.
			if (FUtf8StringView(Utf8Tag).Equals(UTF8TEXTVIEW("required")) && Container->HasAnyFlags(EOnDemandContainerFlags::Patch))
			{
				const TConstArrayView<FPackageId> HeaderPackageIds	= Container->ContainerHeader.PackageIds;
				const TConstArrayView<EIoContainerHeaderPatchFlags> PatchFlags = Container->PackagePatchFlags;
				const bool bHasPatchFlags			= PatchFlags.Num() == HeaderPackageIds.Num();
				int32 NumPatchedPackages			= 0;
				for (int32 Idx = 0; Idx < HeaderPackageIds.Num(); ++Idx)
				{
					const FPackageId PackageId = HeaderPackageIds[Idx];
					if ((bHasPatchFlags && EnumHasAnyFlags(PatchFlags[Idx], EIoContainerHeaderPatchFlags::Deleted)) || ExcludedPackageIds.Contains(PackageId))
					{
						continue;
					}

					OutPackageIdsToInstall.Add(PackageId);
					++NumPatchedPackages;
				}

				UE_LOGF(LogIoStoreOnDemand, Log, "Installing all %d patched package(s) with tag '%s' from patched container '%ls'",
					NumPatchedPackages, *Utf8Tag, *Container->UniqueName());
			}
			UE_LOGF(LogIoStoreOnDemand, Verbose, "Installing total %d package(s) with tag '%ls'", OutPackageIdsToInstall.Num() - NumBeforeTag, *Tag)
		}
	}

	// Finally add any specified package ID(s) 
	// Do not filter by ExcludedPackageIds. These IDs have been explicitly specified.
	OutPackageIdsToInstall.Append(PackageIds);

	return FIoStatus::Ok;
}

void FOnDemandIoStore::RemoveFilteredPackages(FStringView MountId, const FOnDemandContentFilterSet& ContentFilters, TSet<FPackageId>& InOutPackageIds)
{
	if (ContentFilters.IsEmpty())
	{
		return;
	}

	FPackageStore& PackageStore = FPackageStore::Get();
	FPackageStoreReadScope ReadScope(PackageStore);

	// Also check the redirect target, like the soft reference filter, since that is the package the walk installs
	auto FindFilter = [&ContentFilters, &PackageStore](FPackageId PackageId) -> FName
	{
		if (const FName FilterName = ContentFilters.FindFilter(PackageId); FilterName.IsNone() == false)
		{
			return FilterName;
		}

		FName		SourcePackageName;
		FPackageId	RedirectedToPackageId;
		if (PackageStore.GetPackageRedirectInfo(PackageId, SourcePackageName, RedirectedToPackageId))
		{
			return ContentFilters.FindFilter(RedirectedToPackageId);
		}
		return NAME_None;
	};

	int32 FilteredCount = 0;
	FPackageId FilteredPackageId;
	FName FilteredFilterName;
	for (auto It = InOutPackageIds.CreateIterator(); It; ++It)
	{
		if (const FName FilterName = FindFilter(*It); FilterName.IsNone() == false)
		{
			UE_LOGF(LogIoStoreOnDemand, VeryVerbose, "Content filter '%ls' skipped requested package '%ls'",
				*FilterName.ToString(), *Private::GetPackageIdDebugString(*It));
			if (FilteredCount++ == 0)
			{
				FilteredPackageId = *It;
				FilteredFilterName = FilterName;
			}
			It.RemoveCurrent();
		}
	}

	// Requested packages are skipped rather than failing the request so that callers that unintentionally
	// reach filtered content keep working, but the warning makes the call site easy to find.
	UE_CLOGF(FilteredCount > 0, LogIoStoreOnDemand, Warning,
		"Skipped %d requested package(s) matching an enabled content filter, e.g. Package='%ls' Filter='%ls'. MountId='%ls'",
		FilteredCount, *Private::GetPackageIdDebugString(FilteredPackageId), *FilteredFilterName.ToString(), *FString(MountId));
}

FOnDemandContentFilterSet FOnDemandIoStore::MakeContentFilterSet(
	FStringView MountId,
	TConstArrayView<FName> EnabledContentFilters,
	TConstArrayView<FName> DisabledContentFilters,
	const TSet<FSharedOnDemandContainer>& ContainersForInstallation) const
{
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore/ContentFilters"));

	FSharedOnDemandContentFilters Filters;
	{
		TUniqueLock Lock(ContentFiltersMutex);
		Filters = ContentFilters;
	}

	if (Filters.IsValid() == false)
	{
		if (EnabledContentFilters.IsEmpty() == false || DisabledContentFilters.IsEmpty() == false)
		{
			TUniqueLock Lock(ContentFiltersMutex);
			UE_CLOGF(!bWarnedContentFiltersNotInitialized, LogIoStoreOnDemand, Warning,
				"Install request references content filters before they are initialized by InitializePostHotfix, content filters are ignored");
			bWarnedContentFiltersNotInitialized = true;
		}
		return FOnDemandContentFilterSet();
	}

	TArray<FName> UnknownNames;
	TArray<const FOnDemandContentFilter*> ActiveFilters = GetActiveContentFilters(*Filters, EnabledContentFilters, DisabledContentFilters, &UnknownNames);

	if (UnknownNames.IsEmpty() == false)
	{
		TUniqueLock Lock(ContentFiltersMutex);
		for (FName Name : UnknownNames)
		{
			bool bAlreadyWarned = false;
			WarnedUnknownContentFilters.Add(Name, &bAlreadyWarned);
			UE_CLOGF(!bAlreadyWarned, LogIoStoreOnDemand, Warning, "Install request references unknown content filter '%ls'", *Name.ToString());
		}
	}

	return FOnDemandContentFilterSet(MoveTemp(Filters), MoveTemp(ActiveFilters), ContainersForInstallation, MountId, PackageStoreBackend);
}

void FOnDemandIoStore::ReleaseContent(FOnDemandInternalContentHandle& ContentHandle)
{
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore"));
	UE_LOGF(LogIoStoreOnDemand, Verbose, "Releasing content handle, %ls", *LexToString(ContentHandle));

#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	if (FOnDemandContentInstallReplayRecorder* Recorder = FOnDemandContentInstallReplayRecorder::Get())
	{
		Recorder->RecordContentHandleDestroyed(ContentHandle.HandleId());
	}
#endif

	if (Installer.IsValid())
	{
		Installer->ReleaseContent(ContentHandle);
	}
}

void FOnDemandIoStore::GetReferencedContent(TArray<FSharedOnDemandContainer>& OutContainers, TArray<TBitArray<>>& OutChunkEntryIndices)
{
	// TODO: this seems wrong, shouldn't we include StreamOnDemand for pinning streamed content?
	// Why do we need to do this for package streaming? Doesn't package streaming not care about what's pinned?
	const EOnDemandContainerFlags Flags = IsPackageStreamingEnabled()
		? EOnDemandContainerFlags::StreamOnDemand | EOnDemandContainerFlags::InstallOnDemand
		: EOnDemandContainerFlags::InstallOnDemand;

	{
		TSharedLock Lock(ContainerMutex);
		for (FSharedOnDemandContainer& Container : Containers)
		{
			if (Container->HasAnyFlags(EOnDemandContainerFlags::Mounted) == false)
			{
				continue;
			}

			if (EnumHasAnyFlags(Container->Flags, Flags))
			{
				OutContainers.Add(Container);
			}
		}

		// Also protect referenced chunks of unmounted containers
		for (const FWeakOnDemandContainer& WeakContainer : UnmountedContainers)
		{
			if (FSharedOnDemandContainer Container = WeakContainer.Pin(); Container.IsValid() && EnumHasAnyFlags(Container->Flags, Flags))
			{
				OutContainers.Add(MoveTemp(Container));
			}
		}
	}

	for (FSharedOnDemandContainer& Container : OutContainers)
	{
		OutChunkEntryIndices.Add(Container->GetReferencedChunkEntries());
	}
}

FIoStatus FOnDemandIoStore::GetContainersWithMountIds(TConstArrayView<FString> MountIds, TArray<FSharedOnDemandContainer>& OutContainers)
{
	{
		UE::TUniqueLock Lock(RequestMutex);
		if (const FSharedMountRequest* Request = Algo::FindByPredicate(MountRequests,
			[MountIds](const FSharedMountRequest& Request) { return MountIds.Contains(Request->Args.MountId); }))
		{
			return FIoStatusBuilder(EIoErrorCode::InvalidParameter) << TEXT("Mount requests pending for MountId '") << (*Request)->Args.MountId << TEXT("'");
		}
	}

	// A mounted container is in Containers until it is unmounted, including one still waiting on an encryption key or
	// host group to finish mounting
	TSharedLock Lock(ContainerMutex);
	for (const FSharedOnDemandContainer& Container : Containers)
	{
		if (MountIds.Contains(Container->MountId))
		{
			OutContainers.Add(Container);
		}
	}

	return FIoStatus::Ok;
}

void FOnDemandIoStore::CancelInstallRequest(FSharedInternalInstallRequest InstallRequest)
{
	check(InstallRequest.IsValid());
	Installer->CancelInstallRequest(InstallRequest);
}

void FOnDemandIoStore::UpdateInstallRequestPriority(FSharedInternalInstallRequest InstallRequest, int32 NewPriority)
{
	// a valid request implies a valid Installer
	check(InstallRequest.IsValid());
	Installer->UpdateInstallRequestPriority(InstallRequest, NewPriority);
}

EOnDemandInstallPressure FOnDemandIoStore::GetInstallPressure() const
{
	return Installer.IsValid() ? Installer->GetInstallPressure() : EOnDemandInstallPressure::Normal;
}

FOnDemandInstallPressureChanged* FOnDemandIoStore::TryGetOnInstallPressureChangedDelegate()
{
	return Installer.IsValid() ? &Installer->GetOnInstallPressureChangedDelegate() : nullptr;
}

FOnDemandCacheUsage FOnDemandIoStore::GetCacheUsage(const FOnDemandGetCacheUsageArgs& Args) const
{
	FOnDemandCacheUsage CacheUsage;

	if (FSharedInstallCache Cache = GetInstallCacheForWrite())
	{
		CacheUsage.InstallCache = Cache->GetCacheUsage(Args.Options);

		// InstallCache can be valid while Installer is still null -- gate on Installer
		if (Installer.IsValid() && EnumHasAnyFlags(Args.Options, EOnDemandGetCacheUsageOptions::DumpHandlesToLog | EOnDemandGetCacheUsageOptions::DumpHandlesToResults))
		{
			TArray<FOnDemandInstallHandleCacheUsage>& UsageByHandle = CacheUsage.InstallCache.ReferencedBytesByHandle;
			Installer->GetCacheUsageByHandle(UsageByHandle);

			if (EnumHasAnyFlags(Args.Options, EOnDemandGetCacheUsageOptions::DumpHandlesToLog))
			{
				for (const FOnDemandInstallHandleCacheUsage& Usage : UsageByHandle)
				{
					UE_LOGF(LogIoStoreOnDemand, Display, "HandleId=0x%llX, DebugName='%ls', ReferencedBytes=%.2lf KiB",
						Usage.HandleId, *Usage.DebugName, double(Usage.ReferencedBytes) / 1024.0);
				}
			}
		}
	}

	FOnDemandIoBackendStats::Get()->GetIasCacheStats(CacheUsage.StreamingCache.TotalSize, CacheUsage.StreamingCache.MaxSize);

#if UE_IAS_CACHE_LAYOUT_DEBUG
	if (EnumHasAnyFlags(Args.Options, EOnDemandGetCacheUsageOptions::IncludeLayout))
	{
		TSharedLock Lock(DebugHttpDispatcherMutex);
		if (TSharedPtr<IOnDemandHttpIoDispatcher> HttpDispatcher = DebugHttpDispatcher.Pin())
		{
			HttpDispatcher->GetCacheDebugLayout(CacheUsage.StreamingCache.Layout, Args.NumStreamingCacheRegions);
		}
	}
#endif

	return CacheUsage;
}

void FOnDemandIoStore::DumpMountedContainersToLog() const
{
	TStringBuilder<128> FlagsSb;

	TSharedLock Lock(ContainerMutex);

	auto Dump = [&FlagsSb](const FSharedOnDemandContainer& Container)
		{
			FlagsSb.Reset();
			bool bFirst = true;

			if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::StreamOnDemand))
			{
				FlagsSb << TEXT("StreamOnDemand");
				bFirst = false;
			}
			if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::InstallOnDemand))
			{
				if (!bFirst)
				{
					FlagsSb << TEXT(", ");
				}

				FlagsSb << TEXT("InstallOnDemand");
				bFirst = false;
			}
			if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::Mounted))
			{
				if (!bFirst)
				{
					FlagsSb << TEXT(", ");
				}

				FlagsSb << TEXT("Mounted");
				bFirst = false;
			}
			if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::PendingEncryptionKey))
			{
				if (!bFirst)
				{
					FlagsSb << TEXT(", ");
				}

				FlagsSb << TEXT("PendingEncryptionKey");
				bFirst = false;
			}
			if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::PendingHostGroup))
			{
				if (!bFirst)
				{
					FlagsSb << TEXT(", ");
				}

				FlagsSb << TEXT("PendingHostGroup");
				bFirst = false;
			}

			if (EnumHasAnyFlags(Container->Flags, EOnDemandContainerFlags::Patch))
			{
				if (!bFirst)
				{
					FlagsSb << TEXT(", ");
				}

				FlagsSb << TEXT("Patch");
				bFirst = false;
			}

			UE_LOGFMT(LogIoStoreOnDemand, Display, "\t Container: {Name}, Flags: {Flags}", *Container->UniqueName(), FlagsSb);
		};

	UE_LOGF(LogIoStoreOnDemand, Display, "Containers:");
	for (const FSharedOnDemandContainer& Container : Containers)
	{
		Dump(Container);
	}
	UE_LOGF(LogIoStoreOnDemand, Display, "Unmounted containers:");
	for (const FWeakOnDemandContainer& WeakContainer : UnmountedContainers)
	{
		if (FSharedOnDemandContainer Container = WeakContainer.Pin())
		{
			Dump(Container);
		}
	}
}

bool FOnDemandIoStore::IsOnDemandStreamingEnabled() const
{
	return HttpIoBackend.IsValid();
}

bool FOnDemandIoStore::IsInstallCacheEnabled() const
{
	return bInstallCacheDisabled == false;
}

void FOnDemandIoStore::SetStreamingOptions(EOnDemandStreamingOptions Options) 
{
	StreamingOptions = Options;
	if (HttpIoBackend.IsValid())
	{
		HttpIoBackend->SetOptionalBulkDataEnabled(EnumHasAnyFlags(Options, EOnDemandStreamingOptions::OptionalBulkDataDisabled) == false);
	}
}

void FOnDemandIoStore::GetHttpStats(FOnDemandHttpStats& Out) const
{
	FHttpIoDispatcher::GetHttpStats(Out);
}

void FOnDemandIoStore::GetHttpDownloadedBytes(uint64& OutIasBytes, uint64& OutIadBytes) const
{
#if IAS_WITH_STATISTICS
	GetIaxHttpDownloadedBytes(OutIasBytes, OutIadBytes);
#else
	OutIasBytes = OutIadBytes = 0;
#endif
}

bool FOnDemandIoStore::GatherOnScreenStatLines(TArray<FIaxStatLine>& OutLines, const FIaxStatLineOptions& Options) const
{
#if IAS_WITH_STATISTICS
	return GatherIaxOnScreenStatLines(OutLines, Options);
#else
	OutLines.Reset();
	return false;
#endif
}

void FOnDemandIoStore::ReportAnalytics(TArray<FAnalyticsEventAttribute>& OutAnalyticsArray) const
{
	if (!GIaxReportAnalyticsEnabled)
	{
		return;
	}

	// When install cache creation fails, the installer does not exist. Reporting failure here. 
	if (GReportInstallCacheStorageCreationFailed.exchange(false, std::memory_order_relaxed))
	{
		OutAnalyticsArray.Emplace(TEXT("IadInstallCacheStorageCreationFailed"), true);
	}

	if (const uint32 Fallbacks = Private::GHeaderInPlaceFallbacks.exchange(0, std::memory_order_relaxed); Fallbacks != 0)
	{
		OutAnalyticsArray.Emplace(TEXT("IadHeaderInPlaceFallbacks"), Fallbacks);
	}

	if (Installer.IsValid())
	{
		Installer->ReportAnalytics(OutAnalyticsArray);
	}

	if (HttpIoBackend.IsValid())
	{
		HttpIoBackend->ReportAnalytics(OutAnalyticsArray);
	}
}

TUniquePtr<IAnalyticsRecording> FOnDemandIoStore::StartAnalyticsRecording() const
{
	return TUniquePtr<IAnalyticsRecording>();
}

void FOnDemandIoStore::OnImmediateAnalytic(FOnDemandImmediateAnalyticHandler EventHandler)
{
	OnDemandSetImmediateAnalyticHandler(MoveTemp(EventHandler));
}

void FOnDemandIoStore::OnInitialConnectionResult(FOnDemandHostGroupConnectionResultHandler Handler)
{
	FOnDemandHostGroupRegistry::Get().SetConnectionResultHandler(MoveTemp(Handler));
}

bool FOnDemandIoStore::IsDevelopmentModeEnabled() const
{
	return IsDevModeEnabled();
}

#if UE_WITH_IODISPATCHER_REQUEST_OBSERVER
void FOnDemandIoStore::OnRequestIssued(const FIoChunkId& ChunkId)
{
	// Live cvar: clearing iax.DevModeEnabled must stop capture in the running process.
	if (!IsDevModeEnabled())
	{
		return;
	}

	if (IOnDemandDevelopmentExtension* Ext = DevExt)
	{
		Ext->OnChunkRequestIssued(ChunkId);
	}
}

void FOnDemandIoStore::OnRequestCompleted(const FIoChunkId& ChunkId)
{
	if (!IsDevModeEnabled())
	{
		return;
	}

	if (IOnDemandDevelopmentExtension* Ext = DevExt)
	{
		Ext->OnChunkRequestCompleted(ChunkId);
	}
}
#endif // UE_WITH_IODISPATCHER_REQUEST_OBSERVER

#if UE_WITH_ASYNC_PACKAGE_IMPORT_OBSERVER
void FOnDemandIoStore::OnAsyncPackageImport(FName PackageName, FName ImportingPackageName)
{
	if (IOnDemandDevelopmentExtension* Ext = DevExt)
	{
		Ext->OnAsyncPackageImport(PackageName, ImportingPackageName);
	}
}
#endif // UE_WITH_ASYNC_PACKAGE_IMPORT_OBSERVER

#if WITH_IOSTORE_ONDEMAND_TESTS

TEST_CASE("IoStore::OnDemand::IoStore::InstallingAContainerIncludesItsReferenceOnlyPackages", "[IoStoreOnDemand]")
{
	const FPackageId RealA = FPackageId::FromValue(1);
	const FPackageId RealB = FPackageId::FromValue(2);
	const FPackageId RefOnly = FPackageId::FromValue(3);
	const TArray<FPackageId> RealPackageIds = { RealA, RealB };
	const TArray<FPackageId> RefOnlyPackageIds = { RefOnly };

	FIoContainerHeaderView Header;
	Header.PackageIds = RealPackageIds;
	Header.RefOnlyPackages.PackageIds = RefOnlyPackageIds;

	SECTION("BothTablesAreAdded")
	{
		TSet<FPackageId> PackageIds;
		AddAllPackagesOfContainer(Header, {}, PackageIds);
		CHECK(PackageIds.Num() == 3);
		CHECK(PackageIds.Contains(RealA));
		CHECK(PackageIds.Contains(RealB));
		CHECK(PackageIds.Contains(RefOnly));
	}

	SECTION("ExclusionsApplyToBothTables")
	{
		const TArray<FPackageId> Excluded = { RealB, RefOnly };
		TSet<FPackageId> PackageIds;
		AddAllPackagesOfContainer(Header, Excluded, PackageIds);
		CHECK(PackageIds.Num() == 1);
		CHECK(PackageIds.Contains(RealA));
	}
}

TEST_CASE("IoStore::OnDemand::IoStore::InstallSizeCountsEachChunkOnce", "[IoStoreOnDemand]")
{
	auto MakeHash = [](uint64 Value)
	{
		return FOnDemandChunkHash::From(reinterpret_cast<const uint8*>(&Value), sizeof(Value));
	};

	auto MakeEntry = [&MakeHash](uint64 HashValue, uint32 Size)
	{
		FOnDemandChunkEntry Entry;
		Entry.Hash			= MakeHash(HashValue);
		Entry.EncodedSize	= Size;
		return Entry;
	};

	// Chunk 2 appears twice in the first container and once in the second, chunk 4 only in the second
	const TArray<FOnDemandChunkEntry> FirstEntries	= { MakeEntry(1, 1024), MakeEntry(2, 2048), MakeEntry(2, 2048) };
	const TArray<FOnDemandChunkEntry> SecondEntries	= { MakeEntry(2, 2048), MakeEntry(4, 4096) };

	FSharedOnDemandContainer FirstContainer = MakeShared<FOnDemandContainer>();
	FirstContainer->ChunkEntries = FirstEntries;
	FSharedOnDemandContainer SecondContainer = MakeShared<FOnDemandContainer>();
	SecondContainer->ChunkEntries = SecondEntries;

	FOnDemandChunkInfoList FirstChunks(FirstContainer);
	FOnDemandChunkInfoList SecondChunks(SecondContainer);
	for (int32 Idx = 0; Idx < FirstEntries.Num(); ++Idx)
	{
		FirstChunks.Add(Idx);
	}
	for (int32 Idx = 0; Idx < SecondEntries.Num(); ++Idx)
	{
		SecondChunks.Add(Idx);
	}

	TSet<FOnDemandChunkHash> CountedChunks;
	CHECK(GetUncountedDiskSize(FirstChunks, CountedChunks) == 1024 + 2048);
	CHECK(GetUncountedDiskSize(SecondChunks, CountedChunks) == 4096);
	CHECK(GetUncountedDiskSize(FirstChunks, CountedChunks) == 0);
}

template<typename ChunkInfoListType>
static TArray<int32> GetChunkInfoListEntryIndices(const ChunkInfoListType& Chunks)
{
	TArray<int32> EntryIndices;
	for (const FOnDemandChunkInfoIndex& Idx : Chunks)
	{
		EntryIndices.Add(Idx.ChunkIndex());
	}
	return EntryIndices;
}

TEST_CASE("IoStore::OnDemand::IoStore::ChunkInfoListMerge", "[IoStoreOnDemand]")
{
	constexpr int32 NumEntries = 8;
	TArray<FOnDemandChunkEntry> ChunkEntries;
	ChunkEntries.SetNum(NumEntries);

	FSharedOnDemandContainer Container = MakeShared<FOnDemandContainer>();
	Container->ChunkEntries = ChunkEntries;
	Container->ChunkReferences.Init(NumEntries);

	SECTION("AddUnsortedSortsAndRemovesDuplicates")
	{
		FOnDemandChunkInfoList Chunks(Container);
		Chunks.Add(6);
		Chunks.AddUnsorted({ 5, 1, 5, 3 });
		Chunks.AddUnsorted({ 2, 3, 7, 6 });

		CHECK(GetChunkInfoListEntryIndices(Chunks) == TArray<int32>({ 1, 2, 3, 5, 6, 7 }));
		for (const FOnDemandChunkInfoIndex& Idx : Chunks)
		{
			CHECK(Idx.IsReferenced() == false);
		}
	}

	SECTION("AddUnsortedKeepsReferences")
	{
		FOnDemandChunkInfoList Chunks(Container);
		Chunks.Add(4);
		Chunks.AddRefs();
		Chunks.AddUnsorted({ 4, 0 });

		CHECK(GetChunkInfoListEntryIndices(Chunks) == TArray<int32>({ 0, 4 }));
		for (const FOnDemandChunkInfoIndex& Idx : Chunks)
		{
			CHECK(Idx.IsReferenced() == (Idx.ChunkIndex() == 4));
		}
		CHECK(Container->ChunkReferences.GetRefCount(4) == 1);

		Chunks.ReleaseRefs();
		CHECK(Container->ChunkReferences.GetRefCount(4) == 0);
	}

	SECTION("AddRefsFromMergesAndMovesReferences")
	{
		FOnDemandChunkInfoList Chunks(Container);
		Chunks.AddUnsorted({ 3, 1 });
		Chunks.AddRefs();

		FOnDemandChunkInfoList Other(Container);
		Other.AddUnsorted({ 4, 3 });
		Other.AddRefs();

		Chunks.AddRefsFrom(MoveTemp(Other));

		CHECK(GetChunkInfoListEntryIndices(Chunks) == TArray<int32>({ 1, 3, 4 }));
		for (const FOnDemandChunkInfoIndex& Idx : Chunks)
		{
			CHECK(Idx.IsReferenced());
		}
		CHECK(Container->ChunkReferences.GetRefCount(1) == 1);
		CHECK(Container->ChunkReferences.GetRefCount(3) == 1);
		CHECK(Container->ChunkReferences.GetRefCount(4) == 1);

		Chunks.ReleaseRefs();
		for (int32 EntryIndex = 0; EntryIndex < NumEntries; ++EntryIndex)
		{
			CHECK(Container->ChunkReferences.GetRefCount(EntryIndex) == 0);
		}
	}

	SECTION("AddRefsFromReferencesUnreferencedEntries")
	{
		FOnDemandChunkInfoList Chunks(Container);
		Chunks.AddUnsorted({ 2, 5 });

		FOnDemandChunkInfoList Other(Container);
		Other.AddUnsorted({ 5, 6 });

		Chunks.AddRefsFrom(MoveTemp(Other));

		CHECK(GetChunkInfoListEntryIndices(Chunks) == TArray<int32>({ 2, 5, 6 }));
		for (const FOnDemandChunkInfoIndex& Idx : Chunks)
		{
			CHECK(Idx.IsReferenced() == (Idx.ChunkIndex() != 2));
		}
		CHECK(Container->ChunkReferences.GetRefCount(5) == 1);
		CHECK(Container->ChunkReferences.GetRefCount(6) == 1);

		Chunks.ReleaseRefs();
	}

	SECTION("AddRefsFromEmptyLists")
	{
		FOnDemandChunkInfoList Chunks(Container);
		Chunks.AddRefsFrom(FOnDemandChunkInfoList(Container));
		CHECK(Chunks.Num() == 0);

		FOnDemandChunkInfoList Other(Container);
		Other.AddUnsorted({ 7, 0 });
		Other.AddRefs();
		Chunks.AddRefsFrom(MoveTemp(Other));
		CHECK(GetChunkInfoListEntryIndices(Chunks) == TArray<int32>({ 0, 7 }));
		CHECK(Container->ChunkReferences.GetRefCount(0) == 1);
		CHECK(Container->ChunkReferences.GetRefCount(7) == 1);

		Chunks.ReleaseRefs();
	}

	SECTION("RemoveUnreferenced")
	{
		FOnDemandChunkInfoList Chunks(Container);
		Chunks.AddUnsorted({ 0, 1, 2, 3, 4 });
		Chunks.AddRef(1);
		Chunks.AddRef(3);
		Chunks.RemoveUnreferenced();

		CHECK(GetChunkInfoListEntryIndices(Chunks) == TArray<int32>({ 1, 3 }));

		Chunks.ReleaseRefs();
	}
}

TEST_CASE("IoStore::OnDemand::IoStore::ChunkInfoListMergeMatchesAdd", "[IoStoreOnDemand]")
{
	// Checked against adding one entry at a time, for added counts on both sides of the insert threshold, lists in inline
	// and heap storage, and merges that leave existing entries before, after, among or around the added ones
	constexpr int32 NumEntries = 4096;
	TArray<FOnDemandChunkEntry> ChunkEntries;
	ChunkEntries.SetNum(NumEntries);

	FSharedOnDemandContainer Container = MakeShared<FOnDemandContainer>();
	Container->ChunkEntries = ChunkEntries;
	Container->ChunkReferences.Init(NumEntries);

	FRandomStream Random(0x5EED);
	auto MakeRandomEntryIndices = [&Random](int32 Count)
	{
		TArray<int32> EntryIndices;
		for (int32 Index = 0; Index < Count; ++Index)
		{
			EntryIndices.Add(Random.RandRange(0, NumEntries - 1));
		}
		return EntryIndices;
	};

	auto MakeEntryIndexRange = [](int32 FirstEntryIndex, int32 Count)
	{
		TArray<int32> EntryIndices;
		for (int32 Index = 0; Index < Count; ++Index)
		{
			EntryIndices.Add(FirstEntryIndex + Index);
		}
		return EntryIndices;
	};

	SECTION("MatchesAdd")
	{
		TArray<TPair<TArray<int32>, TArray<int32>>> Cases;
		for (int32 FirstCount : { 0, 10, 1000 })
		{
			for (int32 AddedCount : { 10, 32, 33, 50, 1000 })
			{
				Cases.Emplace(MakeRandomEntryIndices(FirstCount), MakeRandomEntryIndices(AddedCount));
			}
		}

		Cases.Emplace(MakeEntryIndexRange(2000, 1000), MakeEntryIndexRange(0, 40));
		Cases.Emplace(MakeEntryIndexRange(2000, 1000), MakeEntryIndexRange(3000, 40));
		Cases.Emplace(MakeEntryIndexRange(2000, 1000), MakeEntryIndexRange(2500, 40));
		Cases.Emplace(MakeEntryIndexRange(10, 20), MakeEntryIndexRange(0, 40));

		for (const TPair<TArray<int32>, TArray<int32>>& Case : Cases)
		{
			const TArray<int32>& FirstIndices = Case.Key;
			const TArray<int32>& SecondIndices = Case.Value;
			const TSet<int32> SecondIndexSet(SecondIndices);

			FOnDemandChunkInfoList Expected(Container);
			for (int32 EntryIndex : FirstIndices)
			{
				Expected.Add(EntryIndex);
			}

			for (int32 EntryIndex : SecondIndices)
			{
				Expected.Add(EntryIndex);
			}

			const TArray<int32> ExpectedIndices = GetChunkInfoListEntryIndices(Expected);

			FOnDemandChunkInfoList Chunks(Container);
			Chunks.AddUnsorted(TArray<int32>(FirstIndices));
			Chunks.AddUnsorted(TArray<int32>(SecondIndices));
			CHECK(GetChunkInfoListEntryIndices(Chunks) == ExpectedIndices);

			FEagerDefragChunkList InlineChunks(Container);
			InlineChunks.AddUnsorted(TArray<int32>(FirstIndices));
			InlineChunks.AddUnsorted(TArray<int32>(SecondIndices));
			CHECK(GetChunkInfoListEntryIndices(InlineChunks) == ExpectedIndices);

			for (bool bHandleReferenced : { false, true })
			{
				for (bool bInstallReferenced : { false, true })
				{
					FOnDemandChunkInfoList Handle(Container);
					Handle.AddUnsorted(TArray<int32>(FirstIndices));
					if (bHandleReferenced)
					{
						Handle.AddRefs();
					}

					FOnDemandChunkInfoList Install(Container);
					Install.AddUnsorted(TArray<int32>(SecondIndices));
					if (bInstallReferenced)
					{
						Install.AddRefs();
					}

					Handle.AddRefsFrom(MoveTemp(Install));
					CHECK(GetChunkInfoListEntryIndices(Handle) == ExpectedIndices);

					for (const FOnDemandChunkInfoIndex& Idx : Handle)
					{
						const bool bReferenced = bHandleReferenced || SecondIndexSet.Contains(Idx.ChunkIndex());
						CHECK(Idx.IsReferenced() == bReferenced);
						CHECK(Container->ChunkReferences.GetRefCount(Idx.ChunkIndex()) == (bReferenced ? 1 : 0));
					}

					Handle.ReleaseRefs();
					for (int32 EntryIndex : ExpectedIndices)
					{
						CHECK(Container->ChunkReferences.GetRefCount(EntryIndex) == 0);
					}
				}
			}
		}
	}

	SECTION("MergeOfPresentEntriesDoesNotAllocate")
	{
		FOnDemandChunkInfoList Handle(Container);
		Handle.AddUnsorted(MakeEntryIndexRange(0, 1000));
		Handle.AddRefs();
		const SIZE_T AllocatedSize = Handle.GetAllocatedSize();

		FOnDemandChunkInfoList Install(Container);
		Install.AddUnsorted(MakeEntryIndexRange(0, 1000));
		Install.AddRefs();
		Handle.AddRefsFrom(MoveTemp(Install));

		CHECK(Handle.GetAllocatedSize() == AllocatedSize);
		CHECK(Handle.Num() == 1000);
		for (int32 EntryIndex = 0; EntryIndex < 1000; ++EntryIndex)
		{
			CHECK(Container->ChunkReferences.GetRefCount(EntryIndex) == 1);
		}

		Handle.ReleaseRefs();
	}
}

TEST_CASE("IoStore::OnDemand::IoStore::ForEachPackageChunk", "[IoStoreOnDemand]")
{
	FRandomStream Random(0x5EED);
	auto RandomPackageId = [&Random]()
	{
		return FPackageId::FromValue((uint64(Random.GetUnsignedInt()) << 32) | Random.GetUnsignedInt());
	};

	// Packages with several chunks, including bulk data, and packages close together so their chunk runs are adjacent
	TArray<FPackageId> ContainerPackageIds;
	for (int32 Index = 0; Index < 200; ++Index)
	{
		ContainerPackageIds.Add(RandomPackageId());
	}
	// Adjacent in chunk ID order on a little endian host
	ContainerPackageIds.Add(FPackageId::FromValue(0));
	ContainerPackageIds.Add(FPackageId::FromValue(uint64(1) << 56));
	ContainerPackageIds.Add(FPackageId::FromValue(MAX_uint64));

	TArray<FIoChunkId> ChunkIdStorage;
	for (int32 Index = 0; const FPackageId PackageId : ContainerPackageIds)
	{
		ChunkIdStorage.Add(CreatePackageDataChunkId(PackageId));
		for (int32 BulkDataIndex = 0; BulkDataIndex < Index % 4; ++BulkDataIndex)
		{
			ChunkIdStorage.Add(CreateBulkDataIoChunkId(PackageId.Value(), 0, uint8(BulkDataIndex), EIoChunkType::BulkData));
		}
		++Index;
	}
	Algo::Sort(ChunkIdStorage);

	FOnDemandContainer Container;
	Container.ChunkIds = ChunkIdStorage;

	auto ExpectedChunks = [&ChunkIdStorage](FPackageId PackageId)
	{
		const uint64 PackageIdValue = PackageId.Value();
		TArray<int32> EntryIndices;
		for (int32 Index = 0; Index < ChunkIdStorage.Num(); ++Index)
		{
			if (FMemory::Memcmp(ChunkIdStorage[Index].GetData(), &PackageIdValue, sizeof(PackageIdValue)) == 0)
			{
				EntryIndices.Add(Index);
			}
		}
		return EntryIndices;
	};

	// Every other package of the container and packages that are not in it, so runs are skipped in both small and large steps
	TArray<FPackageId> PackageIds;
	for (int32 Index = 0; Index < ContainerPackageIds.Num(); Index += 2)
	{
		PackageIds.Add(ContainerPackageIds[Index]);
	}
	for (int32 Index = 0; Index < 50; ++Index)
	{
		PackageIds.Add(RandomPackageId());
	}
	PackageIds.Add(FPackageId::FromValue(MAX_uint64));
	PackageIds.Add(FPackageId::FromValue(0));
	PackageIds.Add(FPackageId::FromValue(uint64(1) << 56));
	PackageIds.Add(FPackageId::FromValue(2));
	// Duplicates, which the sort removes
	PackageIds.Add(FPackageId::FromValue(2));
	PackageIds.Add(ContainerPackageIds[0]);
	const FPackageIdsInChunkIdOrder SortedPackageIds(MoveTemp(PackageIds));
	const TConstArrayView<FPackageId> SortedPackageIdView = SortedPackageIds.GetPackageIds();
	for (int32 PackageIndex = 1; PackageIndex < SortedPackageIdView.Num(); ++PackageIndex)
	{
		CHECK(NETWORK_ORDER64(SortedPackageIdView[PackageIndex - 1].Value()) < NETWORK_ORDER64(SortedPackageIdView[PackageIndex].Value()));
	}

	TArray<TArray<int32>> VisitedChunks;
	VisitedChunks.SetNum(SortedPackageIdView.Num());
	Container.ForEachPackageChunk(SortedPackageIds, [&VisitedChunks, &ChunkIdStorage](int32 PackageIndex, const FIoChunkId& ChunkId, int32 EntryIndex)
	{
		CHECK(ChunkIdStorage[EntryIndex] == ChunkId);
		VisitedChunks[PackageIndex].Add(EntryIndex);
	});

	for (int32 PackageIndex = 0; PackageIndex < SortedPackageIdView.Num(); ++PackageIndex)
	{
		CHECK(VisitedChunks[PackageIndex] == ExpectedChunks(SortedPackageIdView[PackageIndex]));
	}
}

TEST_CASE("IoStore::OnDemand::IoStore::FindInstalledChunkEntry", "[IoStoreOnDemand]")
{
	const FIoChunkId					ChunkId			= CreateIoChunkId(1, 0, EIoChunkType::ExportBundleData);
	const TArray<FIoChunkId>			ChunkIds		= { ChunkId };
	const TArray<FOnDemandChunkEntry>	ChunkEntries	= { FOnDemandChunkEntry() };

	auto MakeContainer = [&ChunkIds, &ChunkEntries](bool bReferenced)
	{
		FSharedOnDemandContainer Container = MakeShared<FOnDemandContainer>();
		Container->ChunkIds		= ChunkIds;
		Container->ChunkEntries	= ChunkEntries;
		Container->Flags		= EOnDemandContainerFlags::Mounted | EOnDemandContainerFlags::InstallOnDemand;
		Container->ChunkReferences.Init(ChunkIds.Num());
		if (bReferenced)
		{
			Container->ChunkReferences.AddRef(0);
		}
		return Container;
	};

	FSharedOnDemandContainer	FoundContainer;
	int32						FoundEntryIndex = INDEX_NONE;

	SECTION("PrefersReferencedHigherContainer")
	{
		const TArray<FSharedOnDemandContainer> Containers = { MakeContainer(true), MakeContainer(true) };
		CHECK(FindInstalledChunkEntry(Containers, {}, ChunkId, FoundContainer, FoundEntryIndex) == EIoErrorCode::Ok);
		CHECK(FoundContainer == Containers[0]);
		CHECK(FoundEntryIndex == 0);
	}

	SECTION("FallsBackToReferencedLowerContainer")
	{
		const TArray<FSharedOnDemandContainer> Containers = { MakeContainer(false), MakeContainer(true) };
		CHECK(FindInstalledChunkEntry(Containers, {}, ChunkId, FoundContainer, FoundEntryIndex) == EIoErrorCode::Ok);
		CHECK(FoundContainer == Containers[1]);
	}

	SECTION("FallsBackToReferencedUnmountedContainer")
	{
		const TArray<FSharedOnDemandContainer>	Containers	= { MakeContainer(false) };
		const FSharedOnDemandContainer			Unmounted	= MakeContainer(true);
		const TArray<FWeakOnDemandContainer>	Weak		= { Unmounted };
		CHECK(FindInstalledChunkEntry(Containers, Weak, ChunkId, FoundContainer, FoundEntryIndex) == EIoErrorCode::Ok);
		CHECK(FoundContainer == Unmounted);
	}

	SECTION("NotInstalled")
	{
		const TArray<FSharedOnDemandContainer> Containers = { MakeContainer(false), MakeContainer(false) };
		CHECK(FindInstalledChunkEntry(Containers, {}, ChunkId, FoundContainer, FoundEntryIndex) == EIoErrorCode::NotInstalled);
		CHECK(FoundContainer.IsValid() == false);
	}

	SECTION("UnknownChunk")
	{
		CHECK(FindInstalledChunkEntry({}, {}, ChunkId, FoundContainer, FoundEntryIndex) == EIoErrorCode::UnknownChunkID);
	}

	const uint8 AttachedData[16] = {};
	const TArray<FOnDemandAttachedChunkEntry> AttachedChunkEntries = { FOnDemandAttachedChunkEntry{ .ChunkId = ChunkId, .Offset = 0, .Size = sizeof(AttachedData) } };
	auto AttachChunk = [&AttachedChunkEntries, &AttachedData](const FSharedOnDemandContainer& Container)
	{
		Container->AttachedChunkEntries	= AttachedChunkEntries;
		Container->AttachedChunks		= MakeMemoryView(AttachedData);
	};

	SECTION("PrefersAttachedOverReferencedUnmountedContainer")
	{
		const TArray<FSharedOnDemandContainer>	Containers	= { MakeContainer(false) };
		const FSharedOnDemandContainer			Unmounted	= MakeContainer(true);
		const TArray<FWeakOnDemandContainer>	Weak		= { Unmounted };
		AttachChunk(Containers[0]);

		TOptional<FOnDemandAttachedChunkEntry> AttachedChunk;
		CHECK(FindInstalledChunkEntry(Containers, Weak, ChunkId, FoundContainer, FoundEntryIndex, &AttachedChunk) == EIoErrorCode::Ok);
		CHECK(FoundContainer == Containers[0]);
		CHECK(AttachedChunk.IsSet());
	}

	SECTION("FallsBackToAttachedLowerContainer")
	{
		const TArray<FSharedOnDemandContainer> Containers = { MakeContainer(false), MakeContainer(false) };
		AttachChunk(Containers[1]);

		TOptional<FOnDemandAttachedChunkEntry> AttachedChunk;
		CHECK(FindInstalledChunkEntry(Containers, {}, ChunkId, FoundContainer, FoundEntryIndex, &AttachedChunk) == EIoErrorCode::Ok);
		CHECK(FoundContainer == Containers[1]);
		CHECK(AttachedChunk.IsSet());
	}

	SECTION("AttachedIsNotInstalled")
	{
		const TArray<FSharedOnDemandContainer> Containers = { MakeContainer(false) };
		AttachChunk(Containers[0]);
		CHECK(FindInstalledChunkEntry(Containers, {}, ChunkId, FoundContainer, FoundEntryIndex) == EIoErrorCode::NotInstalled);
	}

	SECTION("IgnoresAttachedPendingEncryptionKey")
	{
		const TArray<FSharedOnDemandContainer> Containers = { MakeContainer(false) };
		AttachChunk(Containers[0]);
		EnumAddFlags(Containers[0]->Flags, EOnDemandContainerFlags::PendingEncryptionKey);

		TOptional<FOnDemandAttachedChunkEntry> AttachedChunk;
		CHECK(FindInstalledChunkEntry(Containers, {}, ChunkId, FoundContainer, FoundEntryIndex, &AttachedChunk) == EIoErrorCode::NotInstalled);
		CHECK(AttachedChunk.IsSet() == false);
	}
}

// One package and one reference-only package, each with a soft reference to SoftRefId
static FIoContainerHeader MakeRefOnlyContainerHeader(const FIoContainerId& ContainerId, FPackageId PackageId, FPackageId RefOnlyId, FPackageId SoftRefId)
{
	// Self-relative {uint32 Num, uint32 Offset} view followed by its single index
	const uint32 SoftReferenceList[] = { 1, uint32(2 * sizeof(uint32)), 0 };
	const TArray<uint8> SoftPackageIndices(reinterpret_cast<const uint8*>(SoftReferenceList), sizeof(SoftReferenceList));

	FIoContainerHeader Header;
	Header.ContainerId = ContainerId;
	Header.PackageIds = { PackageId };
	Header.StoreEntries.SetNumZeroed(sizeof(FFilePackageStoreEntry));
	Header.SoftPackageReferences.bContainsSoftPackageReferences = true;
	Header.SoftPackageReferences.PackageIds = { SoftRefId };
	Header.SoftPackageReferences.PackageIndices = SoftPackageIndices;
	Header.RefOnlyPackages.PackageIds = { RefOnlyId };
	Header.RefOnlyPackages.SoftPackageReferences.PackageIds = { SoftRefId };
	Header.RefOnlyPackages.SoftPackageReferences.PackageIndices = SoftPackageIndices;
	return Header;
}

TEST_CASE("IoStore::OnDemand::IoStore::DeserializeRefOnlyContainerHeader", "[IoStoreOnDemand]")
{
	using namespace UE::IoStore::Private;

	const FIoContainerId	ContainerId	= FIoContainerId::FromName(FName("RefOnlyContainerHeaderTest"));
	const FPackageId		PackageId	= FPackageId::FromValue(10);
	const FPackageId		RefOnlyId	= FPackageId::FromValue(20);
	const FPackageId		SoftRefId	= FPackageId::FromValue(30);

	FIoContainerHeader SourceHeader = MakeRefOnlyContainerHeader(ContainerId, PackageId, RefOnlyId, SoftRefId);
	FLargeMemoryWriter Writer(0, true);
	Writer << SourceHeader;
	const FIoBuffer EncodedHeaderChunk(FIoBuffer::Clone, Writer.GetData(), uint64(Writer.TotalSize()));

	Serialization::V2::FOnDemandTocHeader		TocHeader;
	Serialization::V2::FOnDemandContainerEntry	ContainerEntry;
	ContainerEntry.ContainerId	= ContainerId;
	ContainerEntry.BlockSize	= 64 << 10;
	const UTF8CHAR StringTable[] = { UTF8CHAR(0) };

	const FIoChunkId HeaderChunkId = CreateContainerHeaderChunkId(ContainerId);

	// The container views OutChunkIds and OutChunkEntries
	auto MakeContainer = [&EncodedHeaderChunk, &TocHeader, &StringTable, &ContainerEntry, &HeaderChunkId, &PackageId](EOnDemandContainerFlags ExtraFlags, bool bWithPackageChunk, TArray<FIoChunkId>& OutChunkIds, TArray<FOnDemandChunkEntry>& OutChunkEntries)
	{
		OutChunkIds = { HeaderChunkId };
		if (bWithPackageChunk)
		{
			OutChunkIds.Add(CreatePackageDataChunkId(PackageId));
		}
		OutChunkIds.Sort();

		OutChunkEntries.SetNum(OutChunkIds.Num());
		FOnDemandChunkEntry& HeaderEntry = OutChunkEntries[OutChunkIds.IndexOfByKey(HeaderChunkId)];
		HeaderEntry.Hash		= FOnDemandChunkHash::HashBuffer(EncodedHeaderChunk.GetView());
		HeaderEntry.RawSize		= uint32(EncodedHeaderChunk.GetSize());
		HeaderEntry.EncodedSize	= uint32(EncodedHeaderChunk.GetSize());
		HeaderEntry.BlockInfo	= Serialization::V2::FOnDemandChunkBlockInfo::FromSizeAndHash(uint32(EncodedHeaderChunk.GetSize()), FIoChunkEncoding::HashBlock(EncodedHeaderChunk.GetView()));

		FSharedOnDemandContainer Container = MakeShared<FOnDemandContainer>();
		Container->HeaderView			= FOnDemandContainerTocHeaderView(&TocHeader, StringTable, &ContainerEntry);
		Container->Flags				= EOnDemandContainerFlags::Mounted | EOnDemandContainerFlags::InstallOnDemand | ExtraFlags;
		Container->bCompactPackageStore	= true;
		Container->ChunkIds				= OutChunkIds;
		Container->ChunkEntries			= OutChunkEntries;
		Container->ChunkReferences.Init(OutChunkIds.Num());
		return Container;
	};

	TArray<FIoChunkId>			ChunkIds;
	TArray<FOnDemandChunkEntry>	ChunkEntries;

	SECTION("In-place read falls back to the deserialized header")
	{
		FSharedOnDemandContainer Container = MakeContainer(EOnDemandContainerFlags::WithSoftReferences, true, ChunkIds, ChunkEntries);
		const FOnDemandChunkInfo ChunkInfo = FOnDemandChunkInfo::Find(Container, HeaderChunkId);
		REQUIRE(ChunkInfo.IsValid());

		GHeaderInPlaceFallbacks.store(0, std::memory_order_relaxed);
		CHECK(ReadHeaderInPlace(*Container, ChunkInfo, EncodedHeaderChunk, true, FOnDemandPackageLookup()).IsOk());
		CHECK(Container->ContainerHeaderStorage.GetStorageType() == EIoContainerHeaderStorageType::Empty);
		CHECK(GHeaderInPlaceFallbacks.load(std::memory_order_relaxed) == uint32(EIoContainerHeaderInPlaceFallback::Format));
	}

	SECTION("Both reference graphs are deserialized with soft references")
	{
		FSharedOnDemandContainer Container = MakeContainer(EOnDemandContainerFlags::WithSoftReferences, true, ChunkIds, ChunkEntries);
		REQUIRE(DeserializeContainerHeader(Container, EncodedHeaderChunk).IsOk());
		CHECK(Container->ContainerHeaderStorage.GetStorageType() == EIoContainerHeaderStorageType::Deserialized);

		const FIoContainerHeaderView& View = Container->ContainerHeader;
		REQUIRE(View.SoftReferences.Num() == 1);
		CHECK(View.SoftReferences[0].Indices.Num() == 1);
		REQUIRE(View.SoftPackageIds.Num() == 1);
		CHECK(View.SoftPackageIds[0] == SoftRefId);

		const FIoContainerHeaderRefOnlyView& RefOnly = View.RefOnlyPackages;
		REQUIRE(RefOnly.PackageIds.Num() == 1);
		CHECK(RefOnly.PackageIds[0] == RefOnlyId);
		REQUIRE(RefOnly.SoftReferences.Num() == 1);
		CHECK(RefOnly.SoftReferences[0].Indices.Num() == 1);
		REQUIRE(RefOnly.SoftPackageIds.Num() == 1);
		CHECK(RefOnly.SoftPackageIds[0] == SoftRefId);
	}

	SECTION("Reference-only packages are kept without soft references")
	{
		FSharedOnDemandContainer Container = MakeContainer(EOnDemandContainerFlags::None, true, ChunkIds, ChunkEntries);
		REQUIRE(DeserializeContainerHeader(Container, EncodedHeaderChunk).IsOk());

		const FIoContainerHeaderView& View = Container->ContainerHeader;
		CHECK(View.SoftReferences.IsEmpty());
		REQUIRE(View.RefOnlyPackages.PackageIds.Num() == 1);
		CHECK(View.RefOnlyPackages.PackageIds[0] == RefOnlyId);
		CHECK(View.RefOnlyPackages.SoftReferences.IsEmpty());
	}

	SECTION("Patched containers skip the in-place read and flag deleted packages")
	{
		FSharedOnDemandContainer Container = MakeContainer(EOnDemandContainerFlags::Patch, false, ChunkIds, ChunkEntries);
		GHeaderInPlaceFallbacks.store(0, std::memory_order_relaxed);
		REQUIRE(DeserializeContainerHeader(Container, EncodedHeaderChunk).IsOk());
		CHECK(GHeaderInPlaceFallbacks.load(std::memory_order_relaxed) == 0);
		CHECK(Container->ContainerHeaderStorage.GetStorageType() == EIoContainerHeaderStorageType::Deserialized);
		REQUIRE(Container->PackagePatchFlags.Num() == 1);
		CHECK(Container->PackagePatchFlags[0] == EIoContainerHeaderPatchFlags::Deleted);
	}
}

#endif // WITH_IOSTORE_ONDEMAND_TESTS

} // namespace UE::IoStore

////////////////////////////////////////////////////////////////////////////////
FStringBuilderBase& operator<<(FStringBuilderBase& Sb, UE::IoStore::EOnDemandContainerFlags Flags)
{
	using namespace UE::IoStore;

	static const TCHAR* Names[]
	{
		TEXT("None"),
		TEXT("PendingEncryptionKey"),
		TEXT("Mounted"),
		TEXT("StreamOnDemand"),
		TEXT("InstallOnDemand"),
		TEXT("Encrypted"),
		TEXT("WithSoftReferences"),
		TEXT("PendingHostGroup"),
		TEXT("Patch")
	};

	if (Flags == EOnDemandContainerFlags::None)
	{
		Sb << TEXT("None");
		return Sb;
	}

	constexpr uint32 BitCount = 1 + FMath::CountTrailingZeros(
		static_cast<std::underlying_type_t<EOnDemandContainerFlags>>(EOnDemandContainerFlags::Last));
	static_assert(UE_ARRAY_COUNT(Names) == BitCount + 1, "Please update names list");

	for (int32 Idx = 0; Idx < BitCount; ++Idx)
	{
		const EOnDemandContainerFlags FlagToTest = static_cast<EOnDemandContainerFlags>(1 << Idx);
		if (EnumHasAnyFlags(Flags, FlagToTest))
		{
			if (Sb.Len())
			{
				Sb << TEXT("|");
			}
			Sb << Names[Idx + 1];
		}
	}

	return Sb;
}

FString LexToString(UE::IoStore::EOnDemandContainerFlags Flags)
{
	TStringBuilder<128> Sb;
	Sb << Flags;
	return FString::ConstructFromPtrSize(Sb.ToString(), Sb.Len());
}
