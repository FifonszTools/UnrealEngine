// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BackgroundHandoff.h"

#include "Algo/Count.h"
#include "Algo/Sort.h"
#include "Algo/StableSort.h"
#include "BackgroundHttpMetrics.h"
#include "BackgroundHttpModule.h"
#include "Containers/Set.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IBackgroundHttpManager.h"
#include "Interfaces/IBackgroundHttpResponse.h"
#include "IoStoreBackgroundHandoffLog.h"
#include "LocalChunkStore.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace UE::IoStore::BackgroundHandoff
{

static bool GEnabled = true;
static FAutoConsoleVariableRef CVarEnabled(
	TEXT("iax.BackgroundHandoff.Enabled"),
	GEnabled,
	TEXT("Hand pending IoStore on-demand install downloads to the background downloader when the application leaves the foreground."),
	ECVF_Default);

#if PLATFORM_IOS
// Creating a background download task takes several milliseconds on iOS
static int32 GMaxRequests = 300;
#else
static int32 GMaxRequests = 1000;
#endif
static FAutoConsoleVariableRef CVarMaxRequests(
	TEXT("iax.BackgroundHandoff.MaxRequests"),
	GMaxRequests,
	TEXT("Maximum number of background downloads per hand-over. The highest priority ranges go first."),
	ECVF_Default);

static int32 GMaxRangeKiB = 16 * 1024;
static FAutoConsoleVariableRef CVarMaxRangeKiB(
	TEXT("iax.BackgroundHandoff.MaxRangeKiB"),
	GMaxRangeKiB,
	TEXT("Maximum size of one background download, in KiB. Install requests for the same remote file are merged up to this size."),
	ECVF_Default);

static int32 GMaxMergeGapKiB = 128;
static FAutoConsoleVariableRef CVarMaxMergeGapKiB(
	TEXT("iax.BackgroundHandoff.MaxMergeGapKiB"),
	GMaxMergeGapKiB,
	TEXT("Maximum gap, in KiB, between two install requests for the same remote file to merge them into one background download."),
	ECVF_Default);

static int32 GReturnDelayFrames = 2;
static FAutoConsoleVariableRef CVarReturnDelayFrames(
	TEXT("iax.BackgroundHandoff.ReturnDelayFrames"),
	GReturnDelayFrames,
	TEXT("Frames to wait after returning to the foreground before unfinished background downloads are cancelled, so completions queued meanwhile are delivered first."),
	ECVF_Default);

static float GClaimTimeoutSeconds = 10.0f;
static FAutoConsoleVariableRef CVarClaimTimeoutSeconds(
	TEXT("iax.BackgroundHandoff.ClaimTimeoutSeconds"),
	GClaimTimeoutSeconds,
	TEXT("Seconds after startup to wait for background downloads from the previous run to be claimed before the unclaimed ones are cancelled. A finished download can take several ticks to be reported."),
	ECVF_Default);

static int32 GRetriesPerUrl = 3;
static FAutoConsoleVariableRef CVarRetriesPerUrl(
	TEXT("iax.BackgroundHandoff.RetriesPerUrl"),
	GRetriesPerUrl,
	TEXT("Retries per CDN URL for each background download. The background downloader gets this times the number of URLs as its total retry count."),
	ECVF_Default);
/** Matches how long the background downloaders keep finished files that nobody claimed. */
static const FTimespan PartExpiry = FTimespan::FromDays(3.0);
static constexpr int32 ManifestVersion = 1;
static const TCHAR* const RequestIdPrefix = TEXT("IAD;");

static FString MakeRequestId(const FIoHash& ChunkHash, const FIoHttpRange& Range)
{
	return FString::Printf(TEXT("%s%s;%u-%u"), RequestIdPrefix, *LexToString(ChunkHash), Range.GetMin(), Range.GetMax());
}

static FString MakePartFilename(const FIoHash& ChunkHash, const FIoHttpRange& Range)
{
	return FString::Printf(TEXT("%s_%u_%u.part"), *LexToString(ChunkHash), Range.GetMin(), Range.GetMax());
}

static TArray<TSharedPtr<FJsonValue>> RangesToJson(TConstArrayView<FIoHttpRange> Ranges)
{
	TArray<TSharedPtr<FJsonValue>> Values;
	Values.Reserve(Ranges.Num() * 2);
	for (const FIoHttpRange& Range : Ranges)
	{
		Values.Add(MakeShared<FJsonValueNumber>(Range.GetMin()));
		Values.Add(MakeShared<FJsonValueNumber>(Range.GetMax()));
	}
	return Values;
}

static TArray<FIoHttpRange> RangesFromJson(const TArray<TSharedPtr<FJsonValue>>& Values)
{
	TArray<FIoHttpRange> Ranges;
	Ranges.Reserve(Values.Num() / 2);
	for (int32 Index = 0; Index + 1 < Values.Num(); Index += 2)
	{
		Ranges.Emplace(uint32(Values[Index]->AsNumber()), uint32(Values[Index + 1]->AsNumber()));
	}
	return Ranges;
}

static void LogPartMetrics(FBackgroundHttpRequestPtr Request, FBackgroundHttpRequestMetricsExtended Metrics)
{
	UE_LOGF(LogIoStoreBackgroundHandoff, Verbose, "Background download took %.2f s for %d bytes, RequestId=%ls",
		Metrics.DownloadDuration, Metrics.TotalBytesDownloaded, *Request->GetRequestID());
}

////////////////////////////////////////////////////////////////////////////////
FBackgroundHandoff::FBackgroundHandoff()
	: Store(MakeShared<FLocalChunkStore>())
	, Directory(FPaths::ProjectPersistentDownloadDir() / TEXT("IoStoreBackgroundHandoff"))
{
}

FBackgroundHandoff::~FBackgroundHandoff()
{
	Stop();
}

void FBackgroundHandoff::Start()
{
	check(IsInGameThread());
	Restore();
}

void FBackgroundHandoff::Stop()
{
	FTSTicker::RemoveTicker(ReturnTicker);
	FTSTicker::RemoveTicker(ClaimTicker);
	FTSTicker::RemoveTicker(SaveManifestTicker);
	ReturnTicker.Reset();
	ClaimTicker.Reset();
	SaveManifestTicker.Reset();

	if (ModulesChangedHandle.IsValid())
	{
		FModuleManager::Get().OnModulesChanged().Remove(ModulesChangedHandle);
		ModulesChangedHandle.Reset();
	}

	for (FPendingPart& Part : PendingParts)
	{
		if (Part.Request.IsValid())
		{
			Part.Request->OnProcessRequestComplete().Unbind();
		}
	}

	Suspension.Resume();
	FHttpIoDispatcher::SetPreviousRunChunkSource(nullptr);
	Store->Reset();
}

void FBackgroundHandoff::OnWillDeactivate()
{
	check(IsInGameThread());

	if (State == EState::Returning)
	{
		// Left again before the return was processed, the background downloads are still running
		FTSTicker::RemoveTicker(ReturnTicker);
		ReturnTicker.Reset();
		State = EState::Held;
		return;
	}

	if (State == EState::Held || !GEnabled)
	{
		return;
	}

	State = EState::Held;
	Suspension = FHttpIoDispatcher::Suspend();
	HandOver(Suspension.GetDownloads());
}

void FBackgroundHandoff::OnHasReactivated()
{
	check(IsInGameThread());

	if (State != EState::Held)
	{
		return;
	}

	const bool bHasHandedOver = PendingParts.ContainsByPredicate([](const FPendingPart& Part) { return !Part.bClaim; });
	if (!bHasHandedOver || GReturnDelayFrames <= 0)
	{
		FinishReturn();
		return;
	}

	State				= EState::Returning;
	FramesUntilReturn	= GReturnDelayFrames;
	ReturnTicker		= FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSP(this, &FBackgroundHandoff::TickReturn));
}

bool FBackgroundHandoff::TickReturn(float DeltaTime)
{
	if (--FramesUntilReturn > 0)
	{
		return true;
	}

	ReturnTicker.Reset();
	FinishReturn();
	return false;
}

void FBackgroundHandoff::FinishReturn()
{
	const int32 Unfinished = PendingParts.Num();
	CancelPendingParts(ECancelScope::All);
	State = EState::Idle;

	UE_LOGF(LogIoStoreBackgroundHandoff, Log, "Back in the foreground, cancelled %d unfinished background download(s), %d downloaded range(s) available",
		Unfinished, Store->GetParts().Num());

	Suspension.Resume(Store->IsEmpty() ? TSharedPtr<IIoHttpLocalChunkSource>() : TSharedPtr<IIoHttpLocalChunkSource>(Store));
	SaveManifest();
}

void FBackgroundHandoff::HandOver(const FIoHttpBackgroundDownloads& Downloads)
{
	const double StartTime = FPlatformTime::Seconds();

	const int32 RequestCount = Downloads.Requests.Num();
	if (RequestCount == 0)
	{
		UE_LOGF(LogIoStoreBackgroundHandoff, Log, "Leaving the foreground, no suspended install request allows a background download");
		return;
	}

	FBackgroundHttpManagerPtr Manager = FBackgroundHttpModule::Get().GetBackgroundHttpManager();
	if (!Manager.IsValid() || !Manager->IsRangeSupported())
	{
		UE_LOGF(LogIoStoreBackgroundHandoff, Log, "Leaving the foreground, %d install request(s) suspended, the background downloader does not support ranges", RequestCount);
		return;
	}

	TArray<FIoHttpBackgroundRequest> Requests = Downloads.Requests;
	Algo::Sort(Requests, [](const FIoHttpBackgroundRequest& Lhs, const FIoHttpBackgroundRequest& Rhs)
	{
		if (Lhs.FileIndex != Rhs.FileIndex)
		{
			return Lhs.FileIndex < Rhs.FileIndex;
		}
		return Lhs.Range.GetMin() < Rhs.Range.GetMin();
	});

	const uint64 MaxRangeSize	= uint64(FMath::Max(GMaxRangeKiB, 1)) << 10;
	const uint64 MaxGapSize		= uint64(FMath::Max(GMaxMergeGapKiB, 0)) << 10;

	struct FMergedRange
	{
		int32					FileIndex = INDEX_NONE;
		FIoHttpRange			Range;
		TArray<FIoHttpRange>	Members;
		int32					Priority = 0;
	};

	TArray<FMergedRange> MergedRanges;
	for (const FIoHttpBackgroundRequest& Request : Requests)
	{
		const FIoHttpBackgroundFile& File = Downloads.Files[Request.FileIndex];
		if (Downloads.HostSets[File.HostSetIndex].IsEmpty())
		{
			continue;
		}

		if (!MergedRanges.IsEmpty())
		{
			FMergedRange& Last = MergedRanges.Last();
			const bool bMerge = Last.FileIndex == Request.FileIndex
				&& uint64(Request.Range.GetMin()) <= uint64(Last.Range.GetMax()) + MaxGapSize
				&& uint64(FMath::Max(Request.Range.GetMax(), Last.Range.GetMax())) - Last.Range.GetMin() <= MaxRangeSize;
			if (bMerge)
			{
				Last.Range += Request.Range;
				Last.Members.Add(Request.Range);
				Last.Priority = FMath::Max(Last.Priority, Request.Priority);
				continue;
			}
		}

		FMergedRange& MergedRange	= MergedRanges.AddDefaulted_GetRef();
		MergedRange.FileIndex		= Request.FileIndex;
		MergedRange.Range			= Request.Range;
		MergedRange.Priority		= Request.Priority;
		MergedRange.Members.Add(Request.Range);
	}

	Algo::StableSort(MergedRanges, [](const FMergedRange& Lhs, const FMergedRange& Rhs) { return Lhs.Priority > Rhs.Priority; });

	const int32 PartCount = MergedRanges.Num();
	if (MergedRanges.Num() > GMaxRequests)
	{
		MergedRanges.SetNum(FMath::Max(GMaxRequests, 0));
	}

	// URLs are built only for the ranges that are submitted
	const FDateTime Now = FDateTime::UtcNow();
	uint64 TotalBytes = 0;
	TArray<FPendingPart> Parts;
	Parts.Reserve(MergedRanges.Num());
	for (FMergedRange& MergedRange : MergedRanges)
	{
		const FIoHttpBackgroundFile& File = Downloads.Files[MergedRange.FileIndex];
		const TArray<FAnsiString>& HostUrls = Downloads.HostSets[File.HostSetIndex];

		FPendingPart& Part	= Parts.AddDefaulted_GetRef();
		Part.ChunkHash		= File.ChunkHash;
		Part.Range			= MergedRange.Range;
		Part.Members		= MoveTemp(MergedRange.Members);
		Part.Priority		= MergedRange.Priority;
		Part.CreationTime	= Now;
		Part.RequestId		= MakeRequestId(Part.ChunkHash, Part.Range);
		Part.Urls.Reserve(HostUrls.Num());
		for (const FAnsiString& HostUrl : HostUrls)
		{
			FString& Url = Part.Urls.Emplace_GetRef(FString::ConstructFromPtrSize(*HostUrl, HostUrl.Len()));
			Url.Append(*File.RelativeUrl, File.RelativeUrl.Len());
		}
		TotalBytes += Part.Range.GetSize();
	}

	const int32 SubmitCount = Parts.Num();
	IFileManager::Get().MakeDirectory(*Directory, /*bTree*/ true);
	PendingParts.Append(MoveTemp(Parts));
	SubmitNewParts();
	SaveManifest();

	UE_LOGF(LogIoStoreBackgroundHandoff, Log, "Leaving the foreground, handed %d install request(s) to the background downloader as %d of %d range(s), %.2f MiB, in %.2f ms",
		RequestCount, SubmitCount, PartCount, double(TotalBytes) / (1024.0 * 1024.0), (FPlatformTime::Seconds() - StartTime) * 1000.0);
}

void FBackgroundHandoff::SubmitNewParts()
{
	TArray<FBackgroundHttpRequestPtr> Requests;
	for (FPendingPart& Part : PendingParts)
	{
		if (Part.Request.IsValid())
		{
			continue;
		}

		FBackgroundHttpRequestPtr Request = FBackgroundHttpModule::CreateBackgroundRequest();
		Request->SetRequestID(Part.RequestId);
		Request->SetURLAsList(Part.Urls, Part.Urls.Num() * FMath::Max(GRetriesPerUrl, 0));
		Request->SetExpectedResultSize(Part.Range.GetSize());
		Request->SetRange(FBackgroundHttpRange{ .Offset = Part.Range.GetMin(), .Size = Part.Range.GetSize() });
		Request->SetRequestFlags(EBackgroundHttpRequestFlags::StartImmediately);
		Request->OnProcessRequestComplete().BindSP(this, &FBackgroundHandoff::OnPartCompleted);
		Request->OnRequestMetricsExtended().BindStatic(&LogPartMetrics);

		Part.Request = Request;
		Requests.Add(MoveTemp(Request));
	}

	// Completions can run inside AddRequests, so PendingParts must not be iterated past this point
	if (!Requests.IsEmpty())
	{
		FBackgroundHttpModule::Get().GetBackgroundHttpManager()->AddRequests(Requests);
	}
}

void FBackgroundHandoff::OnPartCompleted(FBackgroundHttpRequestPtr Request, bool bWasSuccessful)
{
	check(IsInGameThread());

	const int32 PartIndex = PendingParts.IndexOfByPredicate([&Request](const FPendingPart& Part) { return Part.Request == Request; });
	if (PartIndex == INDEX_NONE)
	{
		return;
	}

	FPendingPart Part = MoveTemp(PendingParts[PartIndex]);
	PendingParts.RemoveAtSwap(PartIndex);

	const FBackgroundHttpResponsePtr Response = Request->GetResponse();
	const FString TempPath = Response.IsValid() ? Response->GetTempContentFilePath() : FString();
	const int64 FileSize = TempPath.IsEmpty() ? INDEX_NONE : IFileManager::Get().FileSize(*TempPath);

	if (bWasSuccessful && FileSize == int64(Part.Range.GetSize()))
	{
		const FString Path = Directory / MakePartFilename(Part.ChunkHash, Part.Range);
		if (IFileManager::Get().Move(*Path, *TempPath, /*bReplace*/ true, /*bEvenIfReadOnly*/ true))
		{
			UE_LOGF(LogIoStoreBackgroundHandoff, Verbose, "Background download finished, RequestId=%ls", *Part.RequestId);
			Store->Add(FStoredPart
			{
				.ChunkHash		= Part.ChunkHash,
				.Range			= Part.Range,
				.Members		= MoveTemp(Part.Members),
				.Path			= Path,
				.CreationTime	= Part.CreationTime
			});

			// Hand-over parts are registered when the requests are resumed
			if (Part.bClaim)
			{
				++ClaimedCount;
				FHttpIoDispatcher::SetPreviousRunChunkSource(Store);
			}
		}
		else
		{
			UE_LOGF(LogIoStoreBackgroundHandoff, Warning, "Failed to move background download '%ls' to '%ls'", *TempPath, *Path);
		}
	}
	else if (!Part.bClaim)
	{
		UE_LOGF(LogIoStoreBackgroundHandoff, Log, "Background download failed, RequestId=%ls, Size=%lld, Expected=%u",
			*Part.RequestId, FileSize, Part.Range.GetSize());
	}

	if (Part.bClaim)
	{
		LogClaimsIfDone();
	}
	SaveManifestNextTick();
}

void FBackgroundHandoff::CancelPendingParts(ECancelScope Scope)
{
	for (int32 Index = PendingParts.Num() - 1; Index >= 0; --Index)
	{
		FPendingPart& Part = PendingParts[Index];
		if (Scope == ECancelScope::ClaimsOnly && !Part.bClaim)
		{
			continue;
		}

		if (Part.Request.IsValid())
		{
			Part.Request->OnProcessRequestComplete().Unbind();
			Part.Request->CancelRequest();
		}
		PendingParts.RemoveAtSwap(Index);
	}

	LogClaimsIfDone();
}

void FBackgroundHandoff::LogClaimsIfDone()
{
	if (ClaimCount == 0 || PendingParts.ContainsByPredicate([](const FPendingPart& Part) { return Part.bClaim; }))
	{
		return;
	}

	UE_LOGF(LogIoStoreBackgroundHandoff, Log, "Claimed %d of %d background download(s) from the previous run", ClaimedCount, ClaimCount);
	ClaimCount		= 0;
	ClaimedCount	= 0;
}

void FBackgroundHandoff::Restore()
{
	const FString ManifestPath = GetManifestPath();

	FString Text;
	TSharedPtr<FJsonObject> Manifest;
	if (FFileHelper::LoadFileToString(Text, *ManifestPath))
	{
		TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
		FJsonSerializer::Deserialize(Reader, Manifest);
	}

	int32 Version = 0;
	FString BuildVersion;
	if (!Manifest.IsValid() || !Manifest->TryGetNumberField(TEXT("Version"), Version) || Version != ManifestVersion
		|| !Manifest->TryGetStringField(TEXT("BuildVersion"), BuildVersion) || BuildVersion != FApp::GetBuildVersion())
	{
		if (IFileManager::Get().DirectoryExists(*Directory))
		{
			UE_LOGF(LogIoStoreBackgroundHandoff, Log, "Deleting background downloads from another build or manifest version");
			IFileManager::Get().DeleteDirectory(*Directory, /*bRequireExists*/ false, /*bTree*/ true);
		}
		return;
	}

	const FDateTime Now = FDateTime::UtcNow();
	TSet<FString> KnownFiles;
	const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
	if (Manifest->TryGetArrayField(TEXT("Parts"), Entries))
	{
		for (const TSharedPtr<FJsonValue>& Value : *Entries)
		{
			const TSharedPtr<FJsonObject>* Entry = nullptr;
			if (!Value->TryGetObject(Entry))
			{
				continue;
			}

			FString ChunkHashString;
			FString TimeString;
			uint32 Min = 0;
			uint32 Max = 0;
			const TArray<TSharedPtr<FJsonValue>>* Members = nullptr;
			FIoHash ChunkHash;
			FDateTime CreationTime;
			if (!(*Entry)->TryGetStringField(TEXT("ChunkHash"), ChunkHashString)
				|| !TryLexFromString(ChunkHash, FStringView(ChunkHashString))
				|| !(*Entry)->TryGetNumberField(TEXT("Min"), Min)
				|| !(*Entry)->TryGetNumberField(TEXT("Max"), Max)
				|| Max <= Min
				|| !(*Entry)->TryGetArrayField(TEXT("Members"), Members)
				|| !(*Entry)->TryGetStringField(TEXT("Time"), TimeString)
				|| !FDateTime::ParseIso8601(*TimeString, CreationTime))
			{
				continue;
			}

			if (Now - CreationTime > PartExpiry)
			{
				continue;
			}

			const FIoHttpRange Range(Min, Max);
			bool bStored = false;
			if ((*Entry)->TryGetBoolField(TEXT("Stored"), bStored) && bStored)
			{
				const FString Path = Directory / MakePartFilename(ChunkHash, Range);
				if (IFileManager::Get().FileSize(*Path) == int64(Range.GetSize()))
				{
					KnownFiles.Add(FPaths::GetCleanFilename(Path));
					Store->Add(FStoredPart
					{
						.ChunkHash		= ChunkHash,
						.Range			= Range,
						.Members		= RangesFromJson(*Members),
						.Path			= Path,
						.CreationTime	= CreationTime
					});
				}
				continue;
			}

			TArray<FString> Urls;
			if (!(*Entry)->TryGetStringArrayField(TEXT("Urls"), Urls) || Urls.IsEmpty())
			{
				continue;
			}

			FPendingPart& Part	= PendingParts.AddDefaulted_GetRef();
			Part.RequestId		= MakeRequestId(ChunkHash, Range);
			Part.Urls			= MoveTemp(Urls);
			Part.ChunkHash		= ChunkHash;
			Part.Range			= Range;
			Part.Members		= RangesFromJson(*Members);
			Part.CreationTime	= CreationTime;
			Part.bClaim			= true;
		}
	}

	TArray<FString> Files;
	IFileManager::Get().FindFiles(Files, *(Directory / TEXT("*.part")), /*bFiles*/ true, /*bDirectories*/ false);
	for (const FString& File : Files)
	{
		if (!KnownFiles.Contains(File))
		{
			IFileManager::Get().Delete(*(Directory / File), /*bRequireExists*/ false, /*bEvenReadOnly*/ true, /*bQuiet*/ true);
		}
	}

	UE_LOGF(LogIoStoreBackgroundHandoff, Log, "Restored %d downloaded range(s), %d background download(s) to claim", KnownFiles.Num(), PendingParts.Num());

	if (!Store->IsEmpty())
	{
		FHttpIoDispatcher::SetPreviousRunChunkSource(Store);
	}

	if (!PendingParts.IsEmpty())
	{
		// Claiming before the background downloader's owners load it would change their startup order
		if (FModuleManager::Get().IsModuleLoaded(TEXT("BackgroundHTTP")))
		{
			ClaimPendingParts();
		}
		else
		{
			ModulesChangedHandle = FModuleManager::Get().OnModulesChanged().AddSP(this, &FBackgroundHandoff::OnModulesChanged);
		}
	}

	SaveManifest();
}

void FBackgroundHandoff::OnModulesChanged(FName ModuleName, EModuleChangeReason Reason)
{
	if (Reason == EModuleChangeReason::ModuleLoaded && ModuleName == TEXT("BackgroundHTTP"))
	{
		FModuleManager::Get().OnModulesChanged().Remove(ModulesChangedHandle);
		ModulesChangedHandle.Reset();
		ClaimPendingParts();
	}
}

void FBackgroundHandoff::ClaimPendingParts()
{
	check(IsInGameThread());

	const int32 NewClaimCount = IntCastChecked<int32>(Algo::CountIf(PendingParts, [](const FPendingPart& Part) { return Part.bClaim && !Part.Request.IsValid(); }));
	if (NewClaimCount == 0)
	{
		return;
	}
	ClaimCount += NewClaimCount;

	// A download that finished while the application was not running completes when requested again with the
	// same ID and URL. Requests not finished before the claim timeout are cancelled, the game downloads what it needs.
	IFileManager::Get().MakeDirectory(*Directory, /*bTree*/ true);
	SubmitNewParts();

	ClaimDeadline = FPlatformTime::Seconds() + FMath::Max(GClaimTimeoutSeconds, 0.0f);
	ClaimTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSPLambda(this, [this](float)
	{
		const bool bHasClaims = PendingParts.ContainsByPredicate([](const FPendingPart& Part) { return Part.bClaim; });
		if (bHasClaims && FPlatformTime::Seconds() < ClaimDeadline)
		{
			return true;
		}

		ClaimTicker.Reset();
		CancelPendingParts(ECancelScope::ClaimsOnly);
		SaveManifest();
		return false;
	}));
}

FString FBackgroundHandoff::GetManifestPath() const
{
	return Directory / TEXT("Manifest.json");
}

void FBackgroundHandoff::SaveManifestNextTick()
{
	if (SaveManifestTicker.IsValid())
	{
		return;
	}

	SaveManifestTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSPLambda(this, [this](float)
	{
		SaveManifestTicker.Reset();
		SaveManifest();
		return false;
	}));
}

void FBackgroundHandoff::SaveManifest()
{
	FTSTicker::RemoveTicker(SaveManifestTicker);
	SaveManifestTicker.Reset();

	const TArray<FStoredPart> StoredParts = Store->GetParts();
	if (PendingParts.IsEmpty() && StoredParts.IsEmpty())
	{
		IFileManager::Get().Delete(*GetManifestPath(), /*bRequireExists*/ false, /*bEvenReadOnly*/ true, /*bQuiet*/ true);
		return;
	}

	TArray<TSharedPtr<FJsonValue>> Entries;
	Entries.Reserve(PendingParts.Num() + StoredParts.Num());

	for (const FPendingPart& Part : PendingParts)
	{
		TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
		Entry->SetStringField(TEXT("ChunkHash"), LexToString(Part.ChunkHash));
		Entry->SetNumberField(TEXT("Min"), Part.Range.GetMin());
		Entry->SetNumberField(TEXT("Max"), Part.Range.GetMax());
		Entry->SetArrayField(TEXT("Members"), RangesToJson(Part.Members));
		Entry->SetStringField(TEXT("Time"), Part.CreationTime.ToIso8601());

		TArray<TSharedPtr<FJsonValue>> Urls;
		for (const FString& Url : Part.Urls)
		{
			Urls.Add(MakeShared<FJsonValueString>(Url));
		}
		Entry->SetArrayField(TEXT("Urls"), MoveTemp(Urls));
		Entries.Add(MakeShared<FJsonValueObject>(Entry));
	}

	for (const FStoredPart& Part : StoredParts)
	{
		TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
		Entry->SetStringField(TEXT("ChunkHash"), LexToString(Part.ChunkHash));
		Entry->SetNumberField(TEXT("Min"), Part.Range.GetMin());
		Entry->SetNumberField(TEXT("Max"), Part.Range.GetMax());
		Entry->SetArrayField(TEXT("Members"), RangesToJson(Part.Members));
		Entry->SetStringField(TEXT("Time"), Part.CreationTime.ToIso8601());
		Entry->SetBoolField(TEXT("Stored"), true);
		Entries.Add(MakeShared<FJsonValueObject>(Entry));
	}

	TSharedRef<FJsonObject> Manifest = MakeShared<FJsonObject>();
	Manifest->SetNumberField(TEXT("Version"), ManifestVersion);
	Manifest->SetStringField(TEXT("BuildVersion"), FApp::GetBuildVersion());
	Manifest->SetArrayField(TEXT("Parts"), MoveTemp(Entries));

	FString Text;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Text);
	if (!FJsonSerializer::Serialize(Manifest, Writer) || !FFileHelper::SaveStringToFile(Text, *GetManifestPath()))
	{
		UE_LOGF(LogIoStoreBackgroundHandoff, Warning, "Failed to write '%ls'", *GetManifestPath());
	}
}

} // namespace UE::IoStore::BackgroundHandoff
