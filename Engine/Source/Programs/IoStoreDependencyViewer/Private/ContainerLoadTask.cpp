// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ContainerLoadTask.h"

#include "AssetCollection.h"
#include "IoStoreDependencyViewer.h"
#include "IoStoreLoader.h"
#include "IoStoreReaderAdapter.h"
#include "IoStoreReaderZenBuild.h"

#include "GenericPlatform/GenericPlatformFile.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformProcess.h"
#include "IO/IoStore.h"
#include "IO/IoContainerHeader.h"
#include "Misc/Paths.h"
#include "Serialization/MemoryReader.h"
#include "Templates/UniquePtr.h"

namespace
{
	constexpr int32 DefaultInTaskHeaderRetries = 3;

	enum class EHeaderReadResult
	{
		Success,
		// Read or deserialize failed for a reason a later attempt might survive.
		Retryable,
		// Container header format postdates this build. Retrying cannot help; the remedy is a newer tool.
		UnsupportedNewer,
		// Container header predates the oldest format the engine can read. No remedy.
		UnsupportedOlder,
	};

	bool IsUnsupported(EHeaderReadResult Result)
	{
		return Result == EHeaderReadResult::UnsupportedNewer || Result == EHeaderReadResult::UnsupportedOlder;
	}

	// Shared message used by both adapter-init paths so the warning text stays
	// in one place.
	const FString DecryptionKeyWarning =
		TEXT("Container is encrypted but no decryption key is available.\n")
		TEXT("Supply it with -cryptokeys=<crypto.json>[+<file>...] or -cryptokey=<GUID>:<base64 key>[,...],\n")
		TEXT("or place a crypto.json in the load directory. For cloud builds, crypto.json search paths can be\n")
		TEXT("configured in Engine.ini:\n")
		TEXT("[IoStoreDependencyViewer]\n")
		TEXT("+CryptoJsonSearchPath=<path_template>\n")
		TEXT("See README.md (Encrypted containers) for details.");

	// Lists a keyless encrypted container's chunks from the TOC, whose chunk ids and sizes are not
	// encrypted (names and the container header are). Package ids come from the chunk ids.
	void RegisterKeylessContainer(FAssetCollection& Assets, const FString& ContainerPath, const FString& DisplayName)
	{
		FIoStoreTocResource Toc;
		const FIoStatus Status = FIoStoreTocResource::Read(*(ContainerPath + TEXT(".utoc")), EIoStoreTocReadOptions::Default, Toc);
		if (!Status.IsOk())
		{
			UE_LOGF(LogIoStoreDependencyViewer, Log, "%ls - cannot list chunks without the key: %ls", *DisplayName, *Status.ToString());
			return;
		}

		if (Toc.ChunkIds.IsEmpty() && !Toc.EncryptedChunkIds.IsEmpty())
		{
			UE_LOGF(LogIoStoreDependencyViewer, Display, "%ls - chunk ids are encrypted in this TOC, nothing to list without the key", *DisplayName);
			return;
		}

		const int32 NumChunks = FMath::Min(Toc.ChunkIds.Num(), Toc.ChunkOffsetLengths.Num());
		const uint64 BlockSize = Toc.Header.CompressionBlockSize;
		const uint64 PartitionSize = Toc.Header.PartitionSize;

		TArray<TSharedPtr<FIoStoreAssetInfo>> LocalAssets;
		TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>> LocalChunkMap;
		LocalAssets.Reserve(NumChunks);
		LocalChunkMap.Reserve(NumChunks);
		for (int32 Index = 0; Index < NumChunks; ++Index)
		{
			TSharedPtr<FIoStoreAssetInfo> Asset = MakeShared<FIoStoreAssetInfo>();
			Asset->ChunkId = Toc.ChunkIds[Index];
			Asset->ContainerName = DisplayName;
			const uint64 Offset = Toc.ChunkOffsetLengths[Index].GetOffset();
			Asset->Size = Toc.ChunkOffsetLengths[Index].GetLength();
			Asset->FileName = FString::Printf(TEXT("Chunk_%s"), *LexToString(Asset->ChunkId));

			if (BlockSize > 0 && Asset->Size > 0)
			{
				const uint64 FirstBlock = Offset / BlockSize;
				const uint64 LastBlock = (Offset + Asset->Size - 1) / BlockSize;
				if (LastBlock < static_cast<uint64>(Toc.CompressionBlocks.Num()))
				{
					for (uint64 Block = FirstBlock; Block <= LastBlock; ++Block)
					{
						const FIoStoreTocCompressedBlockEntry& Entry = Toc.CompressionBlocks[static_cast<int32>(Block)];
						Asset->CompressedSize += Entry.GetCompressedSize();
						Asset->bIsCompressed |= Entry.GetCompressionMethodIndex() != 0;
					}
					if (PartitionSize > 0)
					{
						Asset->PartitionIndex = static_cast<int32>(Toc.CompressionBlocks[static_cast<int32>(FirstBlock)].GetOffset() / PartitionSize);
					}
				}
			}

			LocalAssets.Add(Asset);
			LocalChunkMap.Add(Asset->ChunkId, Asset);
		}

		// Before publishing so concurrent readers never see PackageId change under them; Canonicalize fills the
		// package id lookup once every container is registered.
		const int32 NumPackages = Assets.AssignPackageIdsFromChunkIds(LocalChunkMap, /*bRegisterLookup=*/false);
		Assets.RegisterContainerAssets(DisplayName, MoveTemp(LocalAssets), LocalChunkMap);
		UE_LOGF(LogIoStoreDependencyViewer, Display, "%ls - listed %d chunks, %d package ids, names redacted without the key",
			*DisplayName, LocalChunkMap.Num(), NumPackages);
	}

	// Reads only FIoStoreTocHeader off the front of a .utoc.
	//
	// FIoStoreTocResource::Read rejects an out-of-range version itself, as EIoErrorCode::CorruptToc
	// (IoStore.cpp, "Too new TOC header version"), which reads as a damaged file and hides the real
	// cause. Peeking first lets a version gap be reported as one, and avoids materializing an entire
	// TOC per container just to look at one byte.
	FIoStatus PeekTocHeader(const FString& TocFilePath, FIoStoreTocHeader& OutHeader)
	{
		TUniquePtr<IFileHandle> FileHandle(FPlatformFileManager::Get().GetPlatformFile().OpenRead(*TocFilePath));
		if (!FileHandle.IsValid())
		{
			return FIoStatusBuilder(EIoErrorCode::FileOpenFailed) << TEXT("Failed to open '") << TocFilePath << TEXT("'");
		}

		if (!FileHandle->Read(reinterpret_cast<uint8*>(&OutHeader), sizeof(OutHeader)))
		{
			return FIoStatusBuilder(EIoErrorCode::CorruptToc) << TEXT("TOC is smaller than its header in '") << TocFilePath << TEXT("'");
		}

		if (!OutHeader.CheckMagic())
		{
			return FIoStatusBuilder(EIoErrorCode::CorruptToc) << TEXT("TOC header magic mismatch in '") << TocFilePath << TEXT("'");
		}

		return FIoStatus::Ok;
	}

	// Read the container header chunk, parse the body + soft-package-refs slot,
	// and feed the result through FAssetCollection::ProcessContainerHeader.
	// Retries up to MaxRetries times between attempts. The in-task path uses
	// a flat 1s sleep; the final-retry pass uses exponential backoff
	// (2s, 4s, 8s, 16s) so a flaky cloud has time to recover before each
	// successive retry burns. A version this build cannot parse returns
	// Unsupported immediately rather than consuming the remaining attempts.
	EHeaderReadResult ReadAndProcessHeader(
		FAssetCollection& Assets,
		const TSharedPtr<FIoStoreReaderAdapter>& Adapter,
		const TSharedPtr<FIoContainerMetaReader>& MetaReader,
		const FString& ContainerName,
		const FIoChunkId& ContainerHeaderChunkId,
		const TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>& LocalChunkMap,
		int32 MaxRetries,
		bool bRetryPass)
	{
		for (int32 Retry = 0; Retry < MaxRetries; ++Retry)
		{
			if (Retry > 0)
			{
				const float SleepSeconds = bRetryPass
					? 2.0f * static_cast<float>(1 << (Retry - 1))  // 2,4,8,16,...
					: 1.0f;
				UE_LOGF(LogIoStoreDependencyViewer, Warning,
					"    %ls container header read for %ls (attempt %d/%d) after %.1fs sleep",
					bRetryPass ? TEXT("Final retry of") : TEXT("Retrying"),
					*ContainerName, Retry + 1, MaxRetries, SleepSeconds);
				FPlatformProcess::Sleep(SleepSeconds);
			}

			TIoStatusOr<FIoBuffer> HeaderBuffer = Adapter->Read(ContainerHeaderChunkId, FIoReadOptions());
			if (!HeaderBuffer.IsOk())
			{
				UE_LOGF(LogIoStoreDependencyViewer, Warning,
					"    Failed to read container header for %ls (attempt %d/%d): %ls",
					*ContainerName, Retry + 1, MaxRetries, *HeaderBuffer.Status().ToString());
				continue;
			}

			FIoContainerHeader Header;
			FMemoryReaderView HeaderReader(HeaderBuffer.ValueOrDie().GetView());

			// operator<<(FArchive&, FIoContainerHeader&) consumes the version without storing it, so
			// take a copy from the front of the chunk. Needed for two decisions further down that the
			// deserialized header alone cannot answer: whether the store-entry stride below is a
			// layout this build knows, and whether an empty soft-dep result is structural.
			uint32 HeaderSignature = 0;
			uint32 HeaderVersion = 0;
			if (HeaderReader.TotalSize() >= static_cast<int64>(sizeof(HeaderSignature) + sizeof(HeaderVersion)))
			{
				HeaderReader << HeaderSignature;
				HeaderReader << HeaderVersion;
				HeaderReader.Seek(0);
			}

			if (HeaderSignature == FIoContainerHeader::Signature && HeaderVersion > static_cast<uint32>(EIoContainerHeaderVersion::Latest))
			{
				UE_LOGF(LogIoStoreDependencyViewer, Error,
					"    Container header version %u for %ls is newer than the maximum this build supports (%u). "
					"Refusing to parse it: FFilePackageStoreEntry is read at the compiled-in stride, so a newer layout "
					"yields wrong dependencies rather than none. Rebuild IoStoreDependencyViewer from the branch that produced this build.",
					HeaderVersion, *ContainerName, static_cast<uint32>(EIoContainerHeaderVersion::Latest));
				return EHeaderReadResult::UnsupportedNewer;
			}

			// operator<< sets the archive error for anything below NoExportInfo without naming a
			// version, which reads as a corrupt header. Say what it actually is.
			if (HeaderSignature == FIoContainerHeader::Signature && HeaderVersion < static_cast<uint32>(EIoContainerHeaderVersion::NoExportInfo))
			{
				UE_LOGF(LogIoStoreDependencyViewer, Error,
					"    Container header version %u for %ls is older than the minimum the engine can read (%u). "
					"Dependency data is unavailable for this container.",
					HeaderVersion, *ContainerName, static_cast<uint32>(EIoContainerHeaderVersion::NoExportInfo));
				return EHeaderReadResult::UnsupportedOlder;
			}

			HeaderReader << Header;

			if (!HeaderReader.IsError() && !HeaderReader.IsCriticalError() && Header.SoftPackageReferencesSerialInfo.Size > 0)
			{
				const int64 Offset64 = Header.SoftPackageReferencesSerialInfo.Offset;
				const int64 Size64 = Header.SoftPackageReferencesSerialInfo.Size;
				const int64 EndOffset = Offset64 + Size64;
				if (Offset64 >= 0 && Size64 > 0 && EndOffset >= Offset64 && EndOffset <= HeaderReader.TotalSize())
				{
					HeaderReader.Seek(Header.SoftPackageReferencesSerialInfo.Offset);
					HeaderReader << Header.SoftPackageReferences;

					if (!HeaderReader.IsError() && !HeaderReader.IsCriticalError())
					{
						UE_LOGF(LogIoStoreDependencyViewer, Display, "  Loaded soft package references: %d packages",
							Header.SoftPackageReferences.PackageIds.Num());
					}
				}
			}

			if (HeaderReader.IsError() || HeaderReader.IsCriticalError())
			{
				UE_LOGF(LogIoStoreDependencyViewer, Error, "    Failed to deserialize container header for %ls", *ContainerName);
				continue;
			}

			// Without this, a build predating soft package references reports zero soft deps
			// indistinguishably from a build that genuinely has none. Consumers that treat a soft
			// dep list as complete (the cook-completeness audit's soft_missing bucket) need to be
			// able to tell those apart.
			if (HeaderVersion < static_cast<uint32>(EIoContainerHeaderVersion::SoftPackageReferences))
			{
				UE_LOGF(LogIoStoreDependencyViewer, Warning,
					"    Container header version %u for %ls predates soft package references (%u); soft dependencies are unavailable for this container, not absent.",
					HeaderVersion, *ContainerName, static_cast<uint32>(EIoContainerHeaderVersion::SoftPackageReferences));
			}

			Assets.ProcessContainerHeader(Header, ContainerName, LocalChunkMap, MetaReader);
			if (bRetryPass)
			{
				UE_LOGF(LogIoStoreDependencyViewer, Display,
					"  Final retry succeeded for %ls: %d packages (container header version %u)",
					*ContainerName, Header.PackageIds.Num(), HeaderVersion);
			}
			else
			{
				UE_LOGF(LogIoStoreDependencyViewer, Display,
					"    Container header loaded: %d packages (container header version %u)",
					Header.PackageIds.Num(), HeaderVersion);
			}
			return EHeaderReadResult::Success;
		}
		return EHeaderReadResult::Retryable;
	}
} // namespace

FContainerLoadTask::FContainerLoadTask(
	FString InTocFile,
	FString InDirectoryPath,
	const TMap<FGuid, FAES::FAESKey>& InEncryptionKeys,
	const FContainerLoadCloudContext& InCloudContext)
	: TocFile(MoveTemp(InTocFile))
	, DirectoryPath(MoveTemp(InDirectoryPath))
	, EncryptionKeys(InEncryptionKeys)
	, CloudContext(InCloudContext)
{
	ContainerName = FPaths::GetBaseFilename(TocFile);
	DisplayContainerName = ContainerName + TEXT(".utoc");
}

bool FContainerLoadTask::Run(
	FAssetCollection& Assets,
	const TSharedPtr<FIoContainerMetaReader>& MetaReader,
	FString& OutErrorMessage,
	FString& OutWarningMessage)
{
	OutErrorMessage.Empty();
	OutWarningMessage.Empty();

	UE_LOGF(LogIoStoreDependencyViewer, Display, "Loading container: %ls", *TocFile);

	FIoStoreTocHeader TocHeader;
	FIoStatus TocStatus = PeekTocHeader(TocFile, TocHeader);
	if (!TocStatus.IsOk())
	{
		OutErrorMessage = FString::Printf(TEXT("Failed to read TOC header: %s"), *TocStatus.ToString());
		UE_LOGF(LogIoStoreDependencyViewer, Error, "%ls - %ls", *ContainerName, *OutErrorMessage);
		return false;
	}

	// The engine's floor, not EIoStoreTocVersion::Initial: FIoStoreTocResourceView::Read rejects
	// anything below DirectoryIndex regardless of what this tool would accept.
	const uint8 TocVersion = TocHeader.Version;
	const uint8 LatestVersion = static_cast<uint8>(EIoStoreTocVersion::Latest);
	const uint8 OldestVersion = static_cast<uint8>(EIoStoreTocVersion::DirectoryIndex);
	if (TocVersion > LatestVersion)
	{
		OutErrorMessage = FString::Printf(
			TEXT("Container was built by a newer engine than this tool: TOC version %d, highest supported %d. ")
			TEXT("Update IoStoreDependencyViewer (UnrealGameSync tool, or rebuild it from the branch that produced this build)."),
			TocVersion, LatestVersion);
		UE_LOGF(LogIoStoreDependencyViewer, Error, "%ls - %ls", *ContainerName, *OutErrorMessage);
		return false;
	}
	if (TocVersion < OldestVersion)
	{
		OutErrorMessage = FString::Printf(
			TEXT("Container is too old for this engine to read: TOC version %d, lowest supported %d."),
			TocVersion, OldestVersion);
		UE_LOGF(LogIoStoreDependencyViewer, Error, "%ls - %ls", *ContainerName, *OutErrorMessage);
		return false;
	}

	UE_LOGF(LogIoStoreDependencyViewer, Display, "  TOC Version: %d (supported: %d-%d)", TocVersion, OldestVersion, LatestVersion);

	const FString ContainerPath = FPaths::ChangeExtension(TocFile, TEXT(""));

	if (CloudContext.bUsePartialDownloads && !CloudContext.ZenExePath.IsEmpty())
	{
		const FString PartCacheDir = FPaths::Combine(DirectoryPath, TEXT("PartCache"), ContainerName);
		UE_LOGF(LogIoStoreDependencyViewer, Display, "  Using partial downloads (zen build reader)");
		UE_LOGF(LogIoStoreDependencyViewer, Display, "  PartCache: %ls", *PartCacheDir);

		TUniquePtr<FIoStoreReaderZenBuild> ZenReader = MakeUnique<FIoStoreReaderZenBuild>();
		FIoStatus Status = ZenReader->Initialize(
			ContainerPath,
			EncryptionKeys,
			CloudContext.ZenExePath,
			CloudContext.OidcExePath,
			CloudContext.CloudNamespace,
			CloudContext.CloudBucket,
			CloudContext.CloudBuildId,
			CloudContext.CloudProxyUrl,
			CloudContext.BaseDownloadDirectory,
			PartCacheDir);

		if (!Status.IsOk())
		{
			if (Status.ToString().Contains(TEXT("Missing decryption key")))
			{
				OutWarningMessage = DecryptionKeyWarning;
				UE_LOGF(LogIoStoreDependencyViewer, Warning, "%ls - %ls", *ContainerName, *OutWarningMessage);
			}
			else
			{
				OutErrorMessage = FString::Printf(TEXT("Failed to initialize zen build reader: %s"), *Status.ToString());
				UE_LOGF(LogIoStoreDependencyViewer, Warning, "%ls - %ls", *ContainerName, *OutErrorMessage);
			}
			return false;
		}

		Adapter = MakeShared<FIoStoreReaderAdapter>(MoveTemp(ZenReader));
	}
	else
	{
		TUniquePtr<FIoStoreReader> StandardReader = MakeUnique<FIoStoreReader>();
		FIoStatus Status = StandardReader->Initialize(*ContainerPath, EncryptionKeys);

		if (!Status.IsOk())
		{
			if (Status.ToString().Contains(TEXT("Missing decryption key")))
			{
				OutWarningMessage = DecryptionKeyWarning;
				UE_LOGF(LogIoStoreDependencyViewer, Warning, "%ls - %ls", *ContainerName, *OutWarningMessage);
				// Chunk ids and sizes are not encrypted; only names and the container header are.
				RegisterKeylessContainer(Assets, ContainerPath, DisplayContainerName);
			}
			else
			{
				OutErrorMessage = FString::Printf(TEXT("Failed to load container: %s"), *Status.ToString());
				UE_LOGF(LogIoStoreDependencyViewer, Warning, "%ls - %ls", *ContainerName, *OutErrorMessage);
			}
			return false;
		}

		Adapter = MakeShared<FIoStoreReaderAdapter>(MoveTemp(StandardReader));
	}

	const int32 ChunkCount = Adapter->GetChunkCount();
	UE_LOGF(LogIoStoreDependencyViewer, Display, "Container: %ls, Chunks: %d", *ContainerName, ChunkCount);

	// Build the per-container asset list off-lock, then publish in one batch.
	// Avoids ~ChunkCount global-lock round trips per container (a major cause
	// of long-tail stalls when a single huge container's enumerate is the only
	// remaining work — e.g. pakchunk11 / pakchunk30 with 300K+ chunks).
	TArray<TSharedPtr<FIoStoreAssetInfo>> LocalAssets;
	LocalAssets.Reserve(ChunkCount);

	FString CapturedDisplayName = DisplayContainerName;
	Adapter->EnumerateChunks([&LocalAssets, &CapturedDisplayName](FIoStoreTocChunkInfo&& ChunkInfo)
	{
		TSharedPtr<FIoStoreAssetInfo> Asset = MakeShared<FIoStoreAssetInfo>();
		Asset->ChunkId = ChunkInfo.Id;
		Asset->ContainerName = CapturedDisplayName;
		Asset->Size = ChunkInfo.Size;
		Asset->CompressedSize = ChunkInfo.CompressedSize;
		Asset->bIsCompressed = ChunkInfo.bIsCompressed;
		Asset->PartitionIndex = ChunkInfo.PartitionIndex;

		Asset->FileName = ChunkInfo.FileName;
		if (Asset->FileName.IsEmpty())
		{
			Asset->FileName = FString::Printf(TEXT("Chunk_%s"), *LexToString(ChunkInfo.Id));
		}

		LocalAssets.Add(MoveTemp(Asset));
		return true;
	});

	// Per-container chunkId map. Built before publish so ProcessContainerHeader
	// (below) attributes deps to this container's assets and is also stashed on
	// the collection for the inclusive-size walk.
	LocalChunkMap.Reserve(LocalAssets.Num());
	for (const TSharedPtr<FIoStoreAssetInfo>& Asset : LocalAssets)
	{
		LocalChunkMap.Add(Asset->ChunkId, Asset);
	}

	Assets.RegisterContainerAssets(DisplayContainerName, MoveTemp(LocalAssets), LocalChunkMap);

	// global.utoc holds script objects rather than packages and is written with an invalid container
	// id, so it has no ContainerHeader chunk to find. Asking anyway costs the whole retry ladder
	// (3 in-task attempts, then 5 more with backoff in the sequential pass) and reports a load error
	// against a healthy build.
	if (!Adapter->GetContainerId().IsValid())
	{
		UE_LOGF(LogIoStoreDependencyViewer, Display,
			"  No container header: %ls has no container id, so it carries no packages", *ContainerName);
		return true;
	}

	ContainerHeaderChunkId = CreateIoChunkId(Adapter->GetContainerId().Value(), 0, EIoChunkType::ContainerHeader);

	const EHeaderReadResult HeaderResult = ReadAndProcessHeader(
		Assets, Adapter, MetaReader, ContainerName, ContainerHeaderChunkId, LocalChunkMap, DefaultInTaskHeaderRetries, /*bRetryPass=*/false);

	if (IsUnsupported(HeaderResult))
	{
		// Reported as loaded so the caller does not queue a retry pass that cannot succeed.
		OutWarningMessage = FString::Printf(
			TEXT("Container header format is %s; dependency data is unavailable for %s."),
			HeaderResult == EHeaderReadResult::UnsupportedNewer
				? TEXT("newer than this tool supports")
				: TEXT("older than the engine can read"),
			*ContainerName);
		return true;
	}

	return HeaderResult == EHeaderReadResult::Success;
}

bool FContainerLoadTask::RetryHeaderRead(
	FAssetCollection& Assets,
	const TSharedPtr<FIoContainerMetaReader>& MetaReader,
	int32 MaxRetries)
{
	if (!Adapter.IsValid())
	{
		return false;
	}

	// Unsupported reports true for the same reason Run does: retrying cannot change a version
	// mismatch, and returning false here would have the caller announce exhausted retries for a
	// container whose real problem was already logged.
	const EHeaderReadResult Result = ReadAndProcessHeader(
		Assets, Adapter, MetaReader, ContainerName, ContainerHeaderChunkId, LocalChunkMap, MaxRetries, /*bRetryPass=*/true);

	return Result == EHeaderReadResult::Success || IsUnsupported(Result);
}
