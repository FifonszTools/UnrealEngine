// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SemanticSearchModule.h"

#include "SemanticSearchIndexing.h"

#include "AssetProcessorManager.h"
#include "AssetVisibilityFilter.h"
#include "AssetProcessors/AssetProcessorUtils.h"
#include "HybridSearchIndex.h"
#include "ShippedSearchIndex.h"
#include "TextIndex/BM25Index.h"
#include "Interfaces/IQuantizedVectorIndex.h"
#include "VectorIndex/VectorIndexFactory.h"
#include "VectorIndex/PQVectorIndex.h"

#include "Modules/ModuleManager.h"
#include "EmbeddingProviders/FabEmbeddingProvider.h"
#include "EmbeddingProviders/LociEmbeddingProvider.h"
#include "EmbeddingProviders/OpenAIEmbeddingProvider.h"
#include "Async/Async.h"
#include "Async/ParallelFor.h"
#include "Async/TaskGraphInterfaces.h"
#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "HAL/PlatformTime.h"
#include "Hash/Blake3.h"
#include "Internationalization/Text.h"
#include "Math/UnrealMathUtility.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Stats/Stats.h"
#include "UObject/NameTypes.h"
#include "Widgets/Notifications/SNotificationList.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "ContentBrowserDataSubsystem.h"
#include "Editor.h"
#include "IAssetTools.h"
#include "IContentBrowserDataModule.h"
#include "IContentBrowserSingleton.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeLock.h"
#include "Misc/ScopeRWLock.h"
#include "Settings/SemanticSearchSettings.h"
#include "HAL/ConsoleManager.h"
#include "HttpModule.h"
#include "Misc/Paths.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"

#include <atomic>

DEFINE_LOG_CATEGORY(LogSemanticSearch);

static TAutoConsoleVariable<bool> CVarSemanticSearchEnabled(
	TEXT("SemanticSearch.Enabled"),
	true,
	TEXT("Enable semantic search, indexing, remote provider requests, tool APIs and editor UI. Changes take effect live; disabling cancels outstanding work and unloads the index."));

static TAutoConsoleVariable<bool> CVarSemanticSearchReferencedContent(
	TEXT("SemanticSearch.ReferencedContent"),
	true,
	TEXT("Index and search the cooked content that projects reference, such as UEFN Fab content. Checked when a project attaches that content and before indexing it: disabling stops indexing it, and projects opened afterwards leave it out of search."));

static std::atomic<uint32> GSemanticSearchEnabledStateRevision{0};
static std::atomic<bool> GSemanticSearchShuttingDown{false};
/** Rooted scans that have not handed their assets to a batch yet. Static, since a query callback the index drops at exit
 *  can release one after the module. */
static std::atomic<int32> GPreparingRootScans{0};
/** Indexing batches a worker is filtering, which haven't started yet. */
static std::atomic<int32> GFilteringIndexingBatches{0};

/** Version hash of each root passed to MountReferencedContent, keyed by root without the trailing slash. */
static FRWLock GReferencedContentLock;
static TMap<FString, FIoHash> GReferencedContentVersions;

bool UE::SemanticSearch::ISemanticSearchModule::IsEnabled()
{
	return !GSemanticSearchShuttingDown.load(std::memory_order_acquire) && CVarSemanticSearchEnabled.GetValueOnAnyThread();
}

FSimpleMulticastDelegate& UE::SemanticSearch::ISemanticSearchModule::OnEnabledChanged()
{
	static FSimpleMulticastDelegate Delegate;
	return Delegate;
}

uint32 UE::SemanticSearch::Private::FSemanticSearchModule::GetEnabledStateRevision()
{
	return GSemanticSearchEnabledStateRevision.load(std::memory_order_acquire);
}

static TAutoConsoleVariable<float> CVarSemanticSearchSimulateRateLimitSeconds(
	TEXT("SemanticSearch.Debug.SimulateRateLimitSeconds"),
	0.0f,
	TEXT("When > 0, embedding service requests complete without being sent, as if the service rejected them for exceeding its rate limit with this Retry-After in seconds. For testing rate-limit handling."));

/** FPlatformTime::Seconds() when the embedding service's rate limit lifts. */
static std::atomic<double> GRateLimitedUntilSeconds{0.0};

double UE::SemanticSearch::ISemanticSearchModule::GetRateLimitRemainingSeconds()
{
	return FMath::Max(0.0, GRateLimitedUntilSeconds.load(std::memory_order_acquire) - FPlatformTime::Seconds());
}

FString UE::SemanticSearch::ISemanticSearchModule::GetRateLimitMessage()
{
	const int32 RetryInSeconds = FMath::Max(1, FMath::CeilToInt(GetRateLimitRemainingSeconds()));
	return FString::Printf(TEXT("The semantic search service is rate limiting requests. Try again in %d s."), RetryInSeconds);
}

FSimpleMulticastDelegate& UE::SemanticSearch::ISemanticSearchModule::OnRateLimited()
{
	static FSimpleMulticastDelegate Delegate;
	return Delegate;
}

void UE::SemanticSearch::Private::FSemanticSearchModule::NoteRateLimited(double RetryAfterSeconds)
{
	const double Now = FPlatformTime::Seconds();
	const double Until = Now + FMath::Max(RetryAfterSeconds, 1.0);
	double Previous = GRateLimitedUntilSeconds.load(std::memory_order_acquire);
	while (Previous < Until && !GRateLimitedUntilSeconds.compare_exchange_weak(Previous, Until, std::memory_order_acq_rel))
	{
	}
	// Only the request that starts a rate limit announces it; later ones only extend it.
	if (Previous <= Now)
	{
		UE_LOGF(LogSemanticSearch, Warning, "The embedding service is rate limiting requests for %.0f s.", Until - Now);
		AsyncTask(ENamedThreads::GameThread, []()
		{
			// A short limit can lift before a busy game thread gets here.
			if (ISemanticSearchModule::GetRateLimitRemainingSeconds() > 0.0)
			{
				ISemanticSearchModule::OnRateLimited().Broadcast();
			}
		});
	}
}

double UE::SemanticSearch::Private::FSemanticSearchModule::GetSimulatedRateLimitSeconds()
{
	return FMath::Max(0.0f, CVarSemanticSearchSimulateRateLimitSeconds.GetValueOnAnyThread());
}

void UE::SemanticSearch::Private::FSemanticSearchModule::ResetRateLimitForTesting()
{
	GRateLimitedUntilSeconds.store(0.0, std::memory_order_release);
}

bool UE::SemanticSearch::Private::FSemanticSearchModule::ExpirePendingOpTimeoutForTesting()
{
	check(IsInGameThread());
	if (!GEditor || !GEditor->GetTimerManager()->IsTimerActive(PendingOpTimeoutHandle))
	{
		return false;
	}
	ClearIndexingPending();
	return true;
}

bool UE::SemanticSearch::Private::IsReferencedContentEnabled()
{
	return CVarSemanticSearchReferencedContent.GetValueOnAnyThread();
}

TOptional<FIoHash> UE::SemanticSearch::Private::FindReferencedPackageHash(FName PackageName)
{
	FReadScopeLock Lock(GReferencedContentLock);
	if (GReferencedContentVersions.IsEmpty())
	{
		return {};
	}

	const FNameBuilder PackageNameBuilder(PackageName);
	const FStringView PackagePath = PackageNameBuilder.ToView();
	int32 RootEnd = INDEX_NONE;
	if (PackagePath.Len() < 2 || PackagePath[0] != TEXT('/') || !PackagePath.RightChop(1).FindChar(TEXT('/'), RootEnd))
	{
		return {};
	}
	const FStringView Root = PackagePath.Left(RootEnd + 1);
	const FIoHash* VersionHash = GReferencedContentVersions.FindByHash(GetTypeHash(Root), Root);
	if (!VersionHash)
	{
		return {};
	}

	FBlake3 Hasher;
	Hasher.Update(VersionHash, sizeof(*VersionHash));
	Hasher.Update(PackagePath.GetData(), PackagePath.Len() * sizeof(TCHAR));
	return FIoHash(Hasher.Finalize());
}

FIoHash UE::SemanticSearch::Private::GetPackageSavedHash(FName PackageName)
{
	if (const TOptional<FIoHash> ReferencedHash = FindReferencedPackageHash(PackageName))
	{
		return *ReferencedHash;
	}
	const TOptional<FAssetPackageData> PackageData = IAssetRegistry::GetChecked().GetAssetPackageDataCopy(PackageName);
	return PackageData ? PackageData->GetPackageSavedHash() : FIoHash();
}

struct FHttpSettingsSnapshot
{
	int32 MaxHostConnections    = -1;
	int32 MaxConcurrentRequests = -1;
};

static FHttpSettingsSnapshot GOriginalHttpSettings;
static bool GHttpSettingsOverridden = false;

static int32 GetCVarInt(const TCHAR* Name)
{
	IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
	return CVar ? CVar->GetInt() : -1;
}

static void SetCVarInt(const TCHAR* Name, int32 Value)
{
	if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name))
	{
		CVar->Set(Value, ECVF_SetByCode);
		UE_LOGF(LogSemanticSearch, Log, "  %ls = %d", Name, Value);
	}
	else
	{
		UE_LOGF(LogSemanticSearch, Log, "  CVar %ls not found", Name);
	}
}

static void ResetHttpOverrides()
{
	if (!GHttpSettingsOverridden)
	{
		return;
	}

	SetCVarInt(TEXT("HTTP.Curl.MaxHostConnections"), GOriginalHttpSettings.MaxHostConnections);
	SetCVarInt(TEXT("http.MaxConcurrentRequests"),   GOriginalHttpSettings.MaxConcurrentRequests);

	GHttpSettingsOverridden = false;
}

static void ApplyHttpOverrides()
{
	if (GHttpSettingsOverridden)
	{
		return;
	}

	GOriginalHttpSettings.MaxHostConnections    = GetCVarInt(TEXT("HTTP.Curl.MaxHostConnections"));
	GOriginalHttpSettings.MaxConcurrentRequests = GetCVarInt(TEXT("http.MaxConcurrentRequests"));

	SetCVarInt(TEXT("HTTP.Curl.MaxHostConnections"), 0);
	SetCVarInt(TEXT("http.MaxConcurrentRequests"),   9999);

	GHttpSettingsOverridden = true;
}

/** Construct the embedding provider that matches the current settings. */
static TUniquePtr<UE::SemanticSearch::IEmbeddingProvider> CreateConfiguredEmbeddingProvider()
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private;

	const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
	const ESemanticSearchEmbeddingProvider ProviderType = Settings
		? Settings->GetEffectiveProvider()
		: ESemanticSearchEmbeddingProvider::Loci;
	switch (ProviderType)
	{
		case ESemanticSearchEmbeddingProvider::OpenAI:
			return MakeUnique<FOpenAIEmbeddingProvider>();
		case ESemanticSearchEmbeddingProvider::Fab:
			return MakeUnique<FFabEmbeddingProvider>();
		case ESemanticSearchEmbeddingProvider::Loci:
		default:
			return MakeUnique<FLociEmbeddingProvider>();
	}
}

bool USemanticSearchSettings::IsLociAvailable()
{
	return FPaths::FileExists(UE::SemanticSearch::Private::GetLociConfigPath());
}

bool USemanticSearchSettings::IsFabAvailable()
{
	return UE::SemanticSearch::Private::IsFabConfigured();
}

ESemanticSearchEmbeddingProvider UE::SemanticSearch::Private::ResolveEmbeddingProvider(
	ESemanticSearchEmbeddingProvider Configured, bool bLociAvailable, bool bFabAvailable)
{
	if ((Configured == ESemanticSearchEmbeddingProvider::Loci && bLociAvailable)
		|| (Configured == ESemanticSearchEmbeddingProvider::Fab && bFabAvailable)
		|| Configured == ESemanticSearchEmbeddingProvider::OpenAI)
	{
		return Configured;
	}

	// Fallback order: Loci, then Fab, then OpenAI, which works anywhere given an API key.
	if (bLociAvailable)
	{
		return ESemanticSearchEmbeddingProvider::Loci;
	}
	if (bFabAvailable)
	{
		return ESemanticSearchEmbeddingProvider::Fab;
	}
	return ESemanticSearchEmbeddingProvider::OpenAI;
}

ESemanticSearchEmbeddingProvider USemanticSearchSettings::GetEffectiveProvider() const
{
	return UE::SemanticSearch::Private::ResolveEmbeddingProvider(Provider, IsLociAvailable(), IsFabAvailable());
}

void USemanticSearchSettings::PostInitProperties()
{
	Super::PostInitProperties();

	if (!HasAnyFlags(RF_ClassDefaultObject))
	{
		return;
	}

#if WITH_EDITORONLY_DATA
	TArray<FString, TInlineAllocator<2>> UnavailableProviders;
	if (!IsLociAvailable())
	{
		UnavailableProviders.Add(TEXT("Loci"));
	}
	if (!IsFabAvailable())
	{
		UnavailableProviders.Add(TEXT("Fab"));
	}
	if (UnavailableProviders.Num() > 0)
	{
		if (FProperty* ProviderProperty = GetClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, Provider)))
		{
			ProviderProperty->SetMetaData(TEXT("InvalidEnumValues"), *FString::Join(UnavailableProviders, TEXT(",")));
		}
	}
#endif
	Provider = GetEffectiveProvider();

	if (!IsLociAvailable())
	{
#if WITH_EDITORONLY_DATA
		for (const FName PropertyName : { GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, MaxConcurrentCaptionRequests),
										  GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, MaxConcurrentEmbedRequests) })
		{
			if (FProperty* Property = GetClass()->FindPropertyByName(PropertyName))
			{
				Property->SetMetaData(TEXT("ClampMax"), *LexToString(PublicMaxConcurrentRequests));
			}
		}
#endif
		MaxConcurrentCaptionRequests = FMath::Min(MaxConcurrentCaptionRequests, PublicMaxConcurrentRequests);
		MaxConcurrentEmbedRequests = FMath::Min(MaxConcurrentEmbedRequests, PublicMaxConcurrentRequests);
	}
}

FString USemanticSearchSettings::GetDefaultAudioExclusionRegex()
{
	return
	TEXT("(?i)")
	TEXT("Music|")
	TEXT("Lobby_(Mix|Loop|Theme|Track)|")
	TEXT("[/._]MUS_|")
	TEXT("[/._]MX_|")
	TEXT("Stinger|")
	TEXT("Jingle|")
	TEXT("/MX|")
	TEXT("DiegeticMus|")
	TEXT("VO_|")
	TEXT("/Fort_Human_Barks/(?!SFX/)|")
	TEXT("^(?=.*/CharIntros/)(?!.*_SFX)|")
	TEXT("/(CharIntro_|IP_CharIntro_|Char_Intro_|BP_Char_Intro_)[^/]*$|")
	TEXT("(KillReaction|LaughsChuckles)|")
	TEXT("/VO/|")
	TEXT("_VO|")
	TEXT("L10N|")
	TEXT("laugh|")
	TEXT("voice(?!mail)");
}

void USemanticSearchSettings::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	UE::SemanticSearch::ISemanticSearchModule& Module = UE::SemanticSearch::ISemanticSearchModule::Get();
	if (!PropertyChangedEvent.MemberProperty)
	{
		Module.RegisterEmbeddingProvider(CreateConfiguredEmbeddingProvider(), true);
		return;
	}

	const FName PropertyName = PropertyChangedEvent.MemberProperty->GetFName();
	if (PropertyName == GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, Provider)
		|| PropertyName == GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, EmbeddingModel)
		|| PropertyName == GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, EmbeddingDimension))
	{
		// Re-register provider and invalidate index
		Module.RegisterEmbeddingProvider(CreateConfiguredEmbeddingProvider(), true);
		UE_LOGF(LogSemanticSearch, Log, "Re-registered embedding provider after settings change (%ls).",
			PropertyName == GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, Provider)
				? TEXT("provider switched")
				: TEXT("config field edited"));
	}
	else if (PropertyName == GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, IndexedPaths))
	{
		UE::SemanticSearch::Private::FSemanticSearchModule::Get().MarkRetryScopeStale();
	}
	else if (PropertyChangedEvent.MemberProperty->GetMetaData(TEXT("Category")) == TEXT("Provider")
		|| PropertyChangedEvent.MemberProperty->GetMetaData(TEXT("Category")) == TEXT("HTTP"))
	{
		// Re-register provider but keep current index
		Module.RegisterEmbeddingProvider(CreateConfiguredEmbeddingProvider(), false);
		UE_LOGF(LogSemanticSearch, Log, "Re-registered embedding provider after settings change (%ls).",
			PropertyName == GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, Provider)
				? TEXT("provider switched")
				: TEXT("config field edited"));
	}
}


namespace UE::SemanticSearch::Private
{
/** Folder contains PackagePath. A folder only holds what is below it: /Game/Props doesn't hold /Game/PropsOld. */
static bool IsUnderFolder(FStringView PackagePath, FStringView Folder)
{
	// A blank settings row is a folder nobody picked, not the whole project.
	if (Folder.IsEmpty())
	{
		return false;
	}
	return PackagePath.StartsWith(Folder)
		&& (Folder.EndsWith(TEXT('/')) || PackagePath.Len() == Folder.Len() || PackagePath[Folder.Len()] == TEXT('/'));
}
}

bool UE::SemanticSearch::ISemanticSearchModule::IsInIndexedFolder(FStringView PackagePath)
{
	const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
	if (!Settings) { return false; }
	for (const FDirectoryPath& Dir : Settings->IndexedPaths)
	{
		if (Private::IsUnderFolder(PackagePath, Dir.Path))
		{
			return true;
		}
	}
	return false;
}

bool UE::SemanticSearch::ISemanticSearchModule::IsInIndexedFolder(const FAssetData& AssetData)
{
	FNameBuilder PackageName(AssetData.PackageName);
	return IsInIndexedFolder(PackageName.ToView());
}

bool UE::SemanticSearch::ISemanticSearchModule::IsInIndexedFolder(FStringView PackagePath, TConstArrayView<FString> IndexedPaths)
{
	for (const FString& Path : IndexedPaths)
	{
		if (Private::IsUnderFolder(PackagePath, Path))
		{
			return true;
		}
	}
	return false;
}

TArray<FString> UE::SemanticSearch::ISemanticSearchModule::GetIndexedPaths()
{
	check(IsInGameThread());

	TArray<FString> Paths;
	if (const USemanticSearchSettings* Settings = USemanticSearchSettings::Get())
	{
		for (const FDirectoryPath& Dir : Settings->IndexedPaths)
		{
			Paths.Add(Dir.Path);
		}
	}
	return Paths;
}

TSharedRef<const UE::SemanticSearch::FAssetVisibilityFilter> UE::SemanticSearch::ISemanticSearchModule::GetAssetVisibilityFilter()
{
	return Private::FSemanticSearchModule::Get().GetVisibilityFilter();
}

bool UE::SemanticSearch::ISemanticSearchModule::IsAssetVisible(const FAssetData& AssetData)
{
	return GetAssetVisibilityFilter()->IsVisible(AssetData);
}

namespace UE::SemanticSearch::Private
{
/** Rules shared by indexing preparation and the retryable-failed count, so the two always agree. Any thread. */
static bool IsInIndexingScope(const FAssetData& Asset, TConstArrayView<FString> IndexedPaths, const FAssetVisibilityFilter& Visibility)
{
	const FNameBuilder PackageName(Asset.PackageName);
	return !Asset.IsRedirector() && ISemanticSearchModule::IsInIndexedFolder(PackageName.ToView(), IndexedPaths)
		&& Visibility.IsVisible(Asset);
}

bool FIndexingRequest::CanSubmit(uint32 CurrentIndexId) const
{
	return !bCancelled.load(std::memory_order_relaxed) && IndexId == CurrentIndexId;
}

void FIndexingRequest::CompleteQueries()
{
	FScopeLock Lock(&QueryLock);
	if (!bQueriesComplete)
	{
		bQueriesComplete = true;
		QueriesComplete->DispatchSubsequents();
	}
}

void FIndexingRequest::Cancel()
{
	bCancelled.store(true, std::memory_order_relaxed);
	// The index queue can discard callbacks during exit. Do not depend on them to release preparation.
	CompleteQueries();
}

void FIndexingRequest::OnQueryComplete(TSet<int64>&& IDs, bool bIndexed)
{
	check(IsInGameThread());
	FScopeLock Lock(&QueryLock);
	if (bQueriesComplete || bCancelled.load(std::memory_order_relaxed))
	{
		return;
	}
	(bIndexed ? IndexedIDs : FailedIDs) = MoveTemp(IDs);
	if (--RemainingQueries == 0)
	{
		bQueriesComplete = true;
		QueriesComplete->DispatchSubsequents();
	}
}

void FIndexingRequest::FilterSupportedCandidates(TConstArrayView<FString> IndexedPaths, const FAssetVisibilityFilter& Visibility)
{
	check(!IsInGameThread());
	TRACE_CPUPROFILER_EVENT_SCOPE(SemanticSearch_FilterSupportedIndexingAssets);
	CandidateIDs.SetNumUninitialized(Candidates.Num());
	TArray<uint8> Selected;
	Selected.SetNumZeroed(Candidates.Num());
	// Parallel workers own separate slots; the asset and permission snapshots stay immutable.
	ParallelFor(TEXT("SemanticSearch.FilterSupportedIndexingAssets"), Candidates.Num(), 8192,
		[this, IndexedPaths, &Visibility, &Selected](int32 CandidateIndex)
		{
			if (bCancelled.load(std::memory_order_relaxed))
			{
				return;
			}
			const FAssetData& Asset = Candidates[CandidateIndex];
			// StartPreparation enumerates with AllowUnmountedPaths, so the mount check is done here.
			if (FPackageName::IsValidPath(FNameBuilder(Asset.PackageName).ToView())
				&& IsInIndexingScope(Asset, IndexedPaths, Visibility))
			{
				CandidateIDs[CandidateIndex] = GetAssetIndexID(Asset);
				Selected[CandidateIndex] = 1;
			}
		}, EParallelForFlags::BackgroundPriority);

	int32 WriteIndex = 0;
	for (int32 ReadIndex = 0; ReadIndex < Candidates.Num() && !bCancelled.load(std::memory_order_relaxed); ++ReadIndex)
	{
		if (Selected[ReadIndex])
		{
			if (WriteIndex != ReadIndex)
			{
				Candidates[WriteIndex] = MoveTemp(Candidates[ReadIndex]);
				CandidateIDs[WriteIndex] = CandidateIDs[ReadIndex];
			}
			++WriteIndex;
		}
	}
	Candidates.SetNum(WriteIndex, EAllowShrinking::No);
	CandidateIDs.SetNum(WriteIndex, EAllowShrinking::No);
}

void FIndexingRequest::FilterCandidates()
{
	check(!IsInGameThread());
	TRACE_CPUPROFILER_EVENT_SCOPE(SemanticSearch_FilterIndexingCandidates);
	TArray<uint8> Selected;
	Selected.SetNumZeroed(Candidates.Num());
	ParallelFor(TEXT("SemanticSearch.FilterIndexingCandidates"), Candidates.Num(), 8192,
		[this, &Selected](int32 CandidateIndex)
		{
			if (!bCancelled.load(std::memory_order_relaxed))
			{
				const int64 ID = CandidateIDs[CandidateIndex];
				Selected[CandidateIndex] = Mode == EIndexingMode::RetryFailed
					? FailedIDs.Contains(ID)
					: !FailedIDs.Contains(ID) && (Mode == EIndexingMode::All || !IndexedIDs.Contains(ID));
			}
		}, EParallelForFlags::BackgroundPriority);

	int32 WriteIndex = 0;
	for (int32 ReadIndex = 0; ReadIndex < Candidates.Num() && !bCancelled.load(std::memory_order_relaxed); ++ReadIndex)
	{
		if (Selected[ReadIndex])
		{
			if (WriteIndex != ReadIndex)
			{
				Candidates[WriteIndex] = MoveTemp(Candidates[ReadIndex]);
			}
			++WriteIndex;
		}
	}
	if (bCancelled.load(std::memory_order_relaxed))
	{
		Candidates.Empty();
	}
	else
	{
		Candidates.SetNum(WriteIndex, EAllowShrinking::No);
		Assets = MoveTemp(Candidates);
	}
	CandidateIDs.Empty();
	IndexedIDs.Empty();
	FailedIDs.Empty();
}

void StartPreparation(
	const TSharedRef<FIndexingRequest, ESPMode::ThreadSafe>& Request,
	FARFilter SupportedFilter,
	TArray<FString> IndexedPaths,
	TSharedRef<const FAssetVisibilityFilter> Visibility)
{
	check(SupportedFilter.bIncludeOnlyOnDiskAssets);
	Request->RemainingQueries = Request->Mode == EIndexingMode::Unindexed ? 2 : 1;
	Request->EnumerationComplete = FFunctionGraphTask::CreateAndDispatchWhenReady(
		[Request, SupportedFilter = MoveTemp(SupportedFilter), IndexedPaths = MoveTemp(IndexedPaths), Visibility]()
		{
			check(!IsInGameThread());
			TRACE_CPUPROFILER_EVENT_SCOPE(SemanticSearch_EnumerateIndexingAssets);
			if (!IndexedPaths.IsEmpty() && !Request->bCancelled.load(std::memory_order_relaxed))
			{
				// Not GetAssets, which has no way to skip the asset registry's mount check. That check runs on every
				// asset while holding the read lock that the game thread's asset registry tick waits on, so
				// FilterSupportedCandidates does it instead, at the cost of copying the matches twice.
				IAssetRegistry::GetChecked().EnumerateAssets(SupportedFilter, [&Candidates = Request->Candidates](const FAssetData& Asset)
				{
					Candidates.Add(Asset);
					return true;
				}, UE::AssetRegistry::EEnumerateAssetsFlags::AllowUnmountedPaths);
				Request->FilterSupportedCandidates(IndexedPaths, *Visibility);
			}
			if (Request->bCancelled.load(std::memory_order_relaxed) || Request->Candidates.IsEmpty()
				|| (Request->Mode == EIndexingMode::All && !Request->bSkipFailed))
			{
				Request->CompleteQueries();
				return;
			}

			FHybridSearchIndex& Index = FHybridSearchIndex::Get();
			if (Request->Mode == EIndexingMode::RetryFailed)
			{
				Index.IsRetryableFailedAsync(Request->CandidateIDs, [Request](TSet<int64>&& FailedIDs)
				{
					Request->OnQueryComplete(MoveTemp(FailedIDs), /*bIndexed=*/false);
				});
			}
			else
			{
				if (Request->Mode == EIndexingMode::Unindexed)
				{
					Index.ContainsAsync(Request->CandidateIDs, [Request](TSet<int64>&& IndexedIDs)
					{
						Request->OnQueryComplete(MoveTemp(IndexedIDs), /*bIndexed=*/true);
					});
				}
				Index.IsFailedAsync(Request->CandidateIDs, [Request](TSet<int64>&& FailedIDs)
				{
					Request->OnQueryComplete(MoveTemp(FailedIDs), /*bIndexed=*/false);
				});
			}
		}, TStatId(), nullptr, ENamedThreads::AnyBackgroundThreadNormalTask);

	// Query callbacks publish only the sets on the GT; prerequisites publish them to this worker.
	FGraphEventArray Prerequisites{Request->EnumerationComplete, Request->QueriesComplete};
	Request->PreparationComplete = FFunctionGraphTask::CreateAndDispatchWhenReady(
		[Request]()
		{
			Request->FilterCandidates();
		}, TStatId(), &Prerequisites, ENamedThreads::AnyBackgroundThreadNormalTask);
}

static void ShowIndexingToast(const FText& Message, SNotificationItem::ECompletionState State)
{
	FNotificationInfo Info(Message);
	Info.ExpireDuration = 4.0f;
	Info.bFireAndForget = true;
	if (TSharedPtr<SNotificationItem> Item = FSlateNotificationManager::Get().AddNotification(Info))
	{
		Item->SetCompletionState(State);
	}
}

void FSemanticSearchModule::IndexUnindexedAssets()
{
	StartIndexingPreparation(EIndexingMode::Unindexed);
}

void FSemanticSearchModule::IndexUnindexedAssets(TConstArrayView<FString> PackageRoots)
{
	TArray<FString> Roots;
	Roots.Reserve(PackageRoots.Num());
	for (FString Root : PackageRoots)
	{
		Root.RemoveFromEnd(TEXT("/"));
		if (Root.StartsWith(TEXT("/")) && Root.Len() > 1)
		{
			Roots.Add(MoveTemp(Root));
		}
	}
	IndexReferencedContent(Roots);
}

void FSemanticSearchModule::RetryFailedAssets()
{
	StartIndexingPreparation(EIndexingMode::RetryFailed);
}

int32 FSemanticSearchModule::GetRetryableFailedCount()
{
	check(IsInGameThread());
	// Indexed folders change without a notification, so poll them at a low rate. A recaptured visibility filter applies at once.
	const double Now = FPlatformTime::Seconds();
	if (Now >= NextRetryScopeUpdateTime || VisibilityFilter != RetryScopeVisibility)
	{
		NextRetryScopeUpdateTime = Now + RetryScopeUpdateIntervalSeconds;
		UpdateRetryScope();
	}
	return FHybridSearchIndex::Get().GetCachedIndexStats().FailedInRetryScopeCount;
}

void FSemanticSearchModule::UpdateRetryScope()
{
	check(IsInGameThread());
	if (!IsEnabled() || !bIsInitialized)
	{
		return;
	}
	TArray<FString> IndexedPaths = GetIndexedPaths();
	TSharedRef<const FAssetVisibilityFilter> Visibility = GetVisibilityFilter();
	// The index recounts every failure on a new scope, so only push real changes.
	if (RetryScopeVisibility.Get() == &Visibility.Get() && RetryScopeIndexedPaths == IndexedPaths)
	{
		return;
	}
	RetryScopeVisibility = Visibility;
	RetryScopeIndexedPaths = IndexedPaths;
	FHybridSearchIndex::Get().SetRetryScope(
		[IndexedPaths = MoveTemp(IndexedPaths), Visibility](const FAssetData& Asset)
		{
			return IsInIndexingScope(Asset, IndexedPaths, *Visibility);
		});
}

void FSemanticSearchModule::StartIndexingPreparation(EIndexingMode Mode, bool bBuildOnMiss, bool bSkipFailed)
{
	check(IsInGameThread());
	if (!IsEnabled() || !bIsInitialized)
	{
		return;
	}
	CancelIndexingPreparation();
	FARFilter SupportedFilter = FAssetProcessorManager::Get().MakeSupportedAssetFilter();
	if (SupportedFilter.ClassPaths.IsEmpty())
	{
		ClearIndexingPending();
		if (Mode != EIndexingMode::All)
		{
			ShowIndexingToast(Mode == EIndexingMode::RetryFailed
				? NSLOCTEXT("SemanticSearch", "NoProcessorsRetryToast",
					"No asset processors are registered, so nothing can be retried.")
				: NSLOCTEXT("SemanticSearch", "NoProcessorsToast",
					"No asset processors are registered, so nothing can be indexed."), SNotificationItem::CS_Fail);
		}
		return;
	}

	TSharedRef<FIndexingRequest, ESPMode::ThreadSafe> Request = MakeShared<FIndexingRequest, ESPMode::ThreadSafe>();
	Request->ProjectSessions = CaptureProjectSessions();
	Request->Mode = Mode;
	Request->IndexId = FHybridSearchIndex::Get().GetIndexId();
	Request->bBuildOnMiss = bBuildOnMiss;
	Request->bSkipFailed = bSkipFailed;
	IndexingRequest = Request;
	bPreparingIndexing.store(true, std::memory_order_release);
	IndexingPreparationTasks.RemoveAll([](const FGraphEventRef& Task)
	{
		return Task->IsComplete();
	});
	StartPreparation(Request, MoveTemp(SupportedFilter), GetIndexedPaths(), GetVisibilityFilter());
	IndexingPreparationTasks.Add(Request->EnumerationComplete);
	IndexingPreparationTasks.Add(Request->PreparationComplete);
	// Track the continuation through shutdown without retaining canceled asset data on the GT.
	IndexingPreparationTasks.Add(FFunctionGraphTask::CreateAndDispatchWhenReady(
		[PreparationComplete = Request->PreparationComplete]()
		{
			FSemanticSearchModule& Module = FSemanticSearchModule::Get();
			if (Module.IndexingRequest && Module.IndexingRequest->PreparationComplete == PreparationComplete)
			{
				Module.SubmitPreparedIndexing();
			}
		}, TStatId(), Request->PreparationComplete, ENamedThreads::GameThread));
	FHybridSearchIndex::Get().OnIndexChanged().Broadcast(true);
}

void FSemanticSearchModule::ReleaseIndexingRequest()
{
	bPreparingIndexing.store(false, std::memory_order_release);
	// Cancelled scans can retain many asset tags; hand the GT reference to a worker. Pending query
	// callbacks also hold the request, so the last release can still land on the GT.
	IndexingPreparationTasks.Add(FFunctionGraphTask::CreateAndDispatchWhenReady(
		[Request = MoveTemp(IndexingRequest)]() mutable
		{
			Request.Reset();
		}, TStatId(), nullptr, ENamedThreads::AnyBackgroundThreadNormalTask));
	FHybridSearchIndex::Get().OnIndexChanged().Broadcast(true);
}

void FSemanticSearchModule::CancelIndexingPreparation()
{
	check(IsInGameThread());
	if (IndexingRequest)
	{
		IndexingRequest->Cancel();
		ReleaseIndexingRequest();
	}
}

void FSemanticSearchModule::SubmitPreparedIndexing()
{
	check(IsInGameThread());
	IndexingPreparationTasks.RemoveAll([](const FGraphEventRef& Task)
	{
		return Task->IsComplete();
	});
	FIndexingRequest& Request = *IndexingRequest;
	if (!IsEnabled() || !Request.CanSubmit(FHybridSearchIndex::Get().GetIndexId()))
	{
		Request.Cancel();
		ClearIndexingPending();
		ReleaseIndexingRequest();
		return;
	}
	if (Request.Assets.IsEmpty())
	{
		ClearIndexingPending();
		if (Request.Mode != EIndexingMode::All)
		{
			ShowIndexingToast(Request.Mode == EIndexingMode::RetryFailed
				? NSLOCTEXT("SemanticSearch", "NothingToRetryToast",
					"No retryable failures. The remaining failed assets are permanently ineligible (for example, they have no thumbnail).")
				: NSLOCTEXT("SemanticSearch", "NothingToIndexToast",
					"Semantic search index is up to date - no unindexed assets found."), SNotificationItem::CS_Success);
		}
		ReleaseIndexingRequest();
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(SemanticSearch_SubmitIndexingBatch);
	IndexAssetsBatch(MoveTemp(Request.Assets), Request.bBuildOnMiss, MoveTemp(Request.ProjectSessions));
	ClearIndexingPending();
	ReleaseIndexingRequest();
}

IMPLEMENT_MODULE(FSemanticSearchModule, SemanticSearch)

static bool GForceShippedCodebookPolicyForTesting = false;

static bool ShouldUseShippedCodebook()
{
	if (GForceShippedCodebookPolicyForTesting)
	{
		return true;
	}
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
	return GIsEditor && !IsRunningCommandlet();
#else
	return false;
#endif
}

void FSemanticSearchModule::ForceShippedCodebookPolicyForTesting(bool bForce)
{
	check(IsInGameThread());
	GForceShippedCodebookPolicyForTesting = bForce;
}

FString FSemanticSearchModule::GetSavedIndexPath()
{
	if (!SavedIndexPathForTesting.IsEmpty())
	{
		return SavedIndexPathForTesting;
	}
	return FPaths::ProjectSavedDir() / TEXT("SemanticSearch") / TEXT("SearchIndex.bin");
}

bool FSemanticSearchModule::IsIndexingInProgress() const
{
	return IsEnabled() && (bIndexingInProgress.load(std::memory_order_acquire)
		|| bPreparingIndexing.load(std::memory_order_acquire) || GPreparingRootScans.load(std::memory_order_acquire) > 0
		|| GFilteringIndexingBatches.load(std::memory_order_acquire) > 0);
}

FSemanticSearchModule& FSemanticSearchModule::Get()
{
	static const FName ModuleName(TEXT("SemanticSearch"));
	return FModuleManager::Get().GetModuleChecked<FSemanticSearchModule>(ModuleName);
}

FSemanticSearchModule* FSemanticSearchModule::GetIfLoaded()
{
	static const FName ModuleName(TEXT("SemanticSearch"));
	return FModuleManager::GetModulePtr<FSemanticSearchModule>(ModuleName);
}

TSharedRef<const FAssetVisibilityFilter> FSemanticSearchModule::GetVisibilityFilter()
{
	check(IsInGameThread());

	bTrackVisibilityChanges = true;
	StartTrackingEvents();

	// Aliases change without a notification, so compare revisions instead.
	uint32 AliasesRevision = 0;
	if (const UContentBrowserDataSubsystem* ContentBrowserData = IContentBrowserDataModule::Get().GetSubsystem())
	{
		PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
		AliasesRevision = ContentBrowserData->GetAliasesRevision();
		PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS
	}

	const bool bFilterStale = bVisibilityFilterStale.exchange(false, std::memory_order_acq_rel);
	if (!VisibilityFilter || bFilterStale || AliasesRevision != VisibilityFilterAliasesRevision)
	{
		VisibilityFilter = FAssetVisibilityFilter::Capture();
		VisibilityFilterAliasesRevision = AliasesRevision;
		FHybridSearchIndex::Get().SetAssetVisibilityFilter(VisibilityFilter.ToSharedRef());
	}
	return VisibilityFilter.ToSharedRef();
}

/**
 * When true, FSemanticSearchModule::StartupModule() skips loading the index, starting the
 * consumer queue, and binding asset-registry delegates. The owning module (or a plugin that
 * installs a custom embedding provider) must then call ISemanticSearchModule::Initialize()
 * explicitly to finalize startup. Set via DefaultEngine.ini [ConsoleVariables].
 */
static bool GSemanticSearchDelayInitialization = false;
static FAutoConsoleVariableRef CVarSemanticSearchDelayInitialization(
	TEXT("SemanticSearch.DelayInitialization"),
	GSemanticSearchDelayInitialization,
	TEXT("If true, defers loading the saved index, starting the consumer queue, and binding asset-registry delegates until ISemanticSearchModule::Initialize() is called explicitly."),
	ECVF_ReadOnly);

void FSemanticSearchModule::StartupModule()
{
	GSemanticSearchShuttingDown.store(false, std::memory_order_release);
	EnabledStateSink = MakeUnique<FAutoConsoleVariableSink>(
		FConsoleCommandDelegate::CreateRaw(this, &FSemanticSearchModule::UpdateEnabledState));
	UpdateEnabledState();
}

void FSemanticSearchModule::UpdateEnabledState()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSemanticSearchModule::UpdateEnabledState);
	check(IsInGameThread());
	if (bFeatureEnabled == IsEnabled())
	{
		return;
	}

	bFeatureEnabled = IsEnabled();
	++GSemanticSearchEnabledStateRevision;
	UE_LOGF(LogSemanticSearch, Log, "Semantic search enabled=%d (Editor=%d, Commandlet=%d)",
		bFeatureEnabled, GIsEditor, IsRunningCommandlet());
	if (bFeatureEnabled)
	{
		RegisterCommands();
		if (!RegisteredEmbeddingProvider)
		{
			TUniquePtr<IEmbeddingProvider> Provider = CreateConfiguredEmbeddingProvider();
			RegisteredEmbeddingProvider = MakeShareable<IEmbeddingProvider>(Provider.Release());
			RegisterDefaultAssetProcessors();
		}
		const bool bWasFilesLoaded = bFilesLoaded;
		if (!GSemanticSearchDelayInitialization)
		{
			Initialize();
		}
		// Disabling cancels pending index updates, which can include shipped records. Until files are
		// loaded, OnFilesLoaded applies the shipped index instead.
		if (bWasFilesLoaded)
		{
			ApplyShippedIndex();
		}
		StartTrackingEvents();
		OnEnabledChanged().Broadcast();
	}
	else
	{
		UnregisterCommands();
		StopTrackingEvents();
		OnEnabledChanged().Broadcast();
		for (const FSearchCacheSessionPtr& Session : ProjectCaches)
		{
			Session->bActive.store(false, std::memory_order_release);
		}
		FSemanticHttpRequest::CancelAll();
		CancelIndexing();
		FHybridSearchIndex::Get().Unload();
		VisibilityFilter.Reset();
		RetryScopeVisibility.Reset();
		RetryScopeIndexedPaths.Empty();
		ShippedCodebookData.Empty();
		bTrackVisibilityChanges = false;
		bIsInitialized = false;
		bIsSwitchingIndexType = false;
	}
}

void FSemanticSearchModule::Initialize()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSemanticSearchModule::Initialize);
	if (!IsEnabled())
	{
		UE_LOGF(LogSemanticSearch, Warning, "Initialize rejected: semantic search is disabled.");
		return;
	}

	check(IsInGameThread());

	if (bIsInitialized)
	{
		UE_LOGF(LogSemanticSearch, Verbose, "Initialize: already initialized; ignoring");
		return;
	}

	if (!RegisteredEmbeddingProvider)
	{
		TUniquePtr<IEmbeddingProvider> Provider = CreateConfiguredEmbeddingProvider();
		RegisteredEmbeddingProvider = MakeShareable<IEmbeddingProvider>(Provider.Release());
		RegisterDefaultAssetProcessors();
	}

	FHybridSearchIndex& Index = FHybridSearchIndex::Get();
	Index.Unload();
	const FString IndexPath = GetSavedIndexPath();
	const int32 ProviderDimension = RegisteredEmbeddingProvider->GetEmbeddingDimension();
	// Resolve the target policy before looking at saved preferences or cached vectors.
	TSharedPtr<IVectorIndex> InitialIndex;
	FSearchCacheSessionPtr NewBaseCache;
	if (ShouldUseShippedCodebook())
	{
		const FString CodebookPath = FHybridSearchIndex::GetCodebookPath(ESemanticSearchIndexType::PQ);
		if (!FFileHelper::LoadFileToArray(ShippedCodebookData, *CodebookPath))
		{
			ShippedCodebookData.Reset();
		}
		InitialIndex = CreateShippedVectorIndex(ProviderDimension);
	}
	if (ShouldUseShippedCodebook())
	{
		Index.EnsureInitialized(ProviderDimension, MoveTemp(InitialIndex));
		TArray<FString> BaseRoots;
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(SemanticSearch_GatherBaseRoots);
			const TArray<TSharedRef<IPlugin>> Plugins = IPluginManager::Get().GetDiscoveredPlugins();
			TSet<FString> UniqueRoots{TEXT("/Engine"), TEXT("/Game")};
			UniqueRoots.Reserve(Plugins.Num() + 2);
			const FString EngineDirectory = FPaths::EngineDir();
			const FString ProjectDirectory = FPaths::ProjectDir();
			for (const TSharedRef<IPlugin>& Plugin : Plugins)
			{
				if (FPaths::IsUnderDirectory(Plugin->GetBaseDir(), EngineDirectory)
					|| FPaths::IsUnderDirectory(Plugin->GetBaseDir(), ProjectDirectory))
				{
					FString Root = Plugin->GetMountedAssetPath();
					Root.RemoveFromEnd(TEXT("/"));
					if (!Root.IsEmpty())
					{
						UniqueRoots.Add(MoveTemp(Root));
					}
				}
			}
			BaseRoots = UniqueRoots.Array();
		}
		NewBaseCache = MakeShared<FSearchCacheSession, ESPMode::ThreadSafe>();
		NewBaseCache->AddRoots(BaseRoots);
		Index.OpenProjectCaches(IndexPath, MoveTemp(BaseRoots));
	}
	else if (Index.LoadFromFile(IndexPath, InitialIndex.Get()))
	{
		FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
		UE_LOGF(LogSemanticSearch, Log, "Opened search cache %ls; visible payloads load in the background", *IndexPath);

		// A custom provider may have been registered before Initialize() in delayed-init mode. The
		// saved index on disk was sized for the previous provider's dimension; if the dimensions
		// disagree the loaded vectors are unusable. Rebuild for the new dimension before
		// the command queue starts so no incompatible embeddings can be added.
		if (ProviderDimension > 0 && Stats.Dimension > 0 && Stats.Dimension != ProviderDimension)
		{
			UE_LOGF(LogSemanticSearch, Log,
				"Saved index dimension %d differs from registered provider dimension %d; rebuilding for the current provider",
				Stats.Dimension, ProviderDimension);
			RebuildVectorIndexForProvider(ProviderDimension);
		}
	}
	else
	{
		Index.EnsureInitialized(ProviderDimension, MoveTemp(InitialIndex));
		// Without a codebook EnsureInitialized falls back to Flat; persist it so the next load accepts this cache.
		const FSemanticSearchIndexStats InitialStats = Index.GetCachedIndexStats();
		if (InitialStats.bIsInitialized && InitialStats.IndexType != USemanticSearchSettings::Get()->IndexType)
		{
			SetIndexTypePreference(InitialStats.IndexType);
		}
	}

	{
		FScopeLock Scope(&ProjectCacheLock);
		BaseCache = MoveTemp(NewBaseCache);
		for (FSearchCacheSessionPtr& Session : ProjectCaches)
		{
			FSearchCacheSessionPtr NewSession = MakeShared<FSearchCacheSession, ESPMode::ThreadSafe>();
			NewSession->Path = Session->Path;
			NewSession->AddRoots(Session->GetRoots());
			Session->bActive.store(false, std::memory_order_release);
			Session = MoveTemp(NewSession);
			Index.MountProjectCache(Session);
		}
	}
	Index.StartCommandQueue();

	bIsInitialized = true;
	GetVisibilityFilter();
	StartTrackingEvents();
}

void FSemanticSearchModule::StartTrackingEvents()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSemanticSearchModule::StartTrackingEvents);
	check(IsInGameThread());
	if (!IsEnabled())
	{
		return;
	}

	// Commandlets get an unrestricted filter, so there is nothing to keep current.
	if (bTrackVisibilityChanges && VisibilityListSubscriptions.IsEmpty() && !IsRunningCommandlet())
	{
		bVisibilityFilterStale = true;
		VisibilityTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
			[this](float)
			{
				GetVisibilityFilter();
				return true;
			}), 0.1f);
		IAssetTools& AssetTools = IAssetTools::Get();
		IContentBrowserSingleton& ContentBrowser = IContentBrowserSingleton::Get();
		const TSharedPtr<FPathPermissionList> Lists[] = {
			AssetTools.GetAssetClassPathPermissionList(EAssetClassAction::ViewAsset),
			AssetTools.GetFolderPermissionList(),
			ContentBrowser.GetShowPrivateContentPermissionList(),
			ContentBrowser.GetShowEpicInternalContentPermissionList(),
		};
		for (const TSharedPtr<FPathPermissionList>& List : Lists)
		{
			if (List)
			{
				VisibilityListSubscriptions.Emplace(List, List->OnFilterChanged().AddRaw(this, &FSemanticSearchModule::MarkVisibilityFilterStale));
			}
		}
		const TSharedRef<FNamePermissionList>& AssetPermissionList = AssetTools.GetAssetPermissionList();
		AssetPermissionListSubscription.Key = AssetPermissionList;
		AssetPermissionListSubscription.Value = AssetPermissionList->OnFilterChanged().AddRaw(this, &FSemanticSearchModule::MarkVisibilityFilterStale);
	}

	if (!bIsInitialized || PackageSavedDelegateHandle.IsValid())
	{
		return;
	}

	IAssetRegistry& AssetRegistry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();

	// Loaded-object tag refreshes and in-memory additions only affect access; search follows saved versions.
	auto UpdateAssetAccess = [this](TConstArrayView<FAssetData> Assets)
	{
		if (bFilesLoaded.load(std::memory_order_acquire))
		{
			FHybridSearchIndex::Get().UpdateAssetMetadata(Assets);
		}
	};

	AssetAddedDelegateHandle = AssetRegistry.OnAssetsAdded().AddLambda(UpdateAssetAccess);
	AssetUpdatedDelegateHandle = AssetRegistry.OnAssetsUpdated().AddLambda(MoveTemp(UpdateAssetAccess));
	// A rescan publishes the file's saved hash, so its assets may have a new saved version.
	AssetUpdatedOnDiskDelegateHandle = AssetRegistry.OnAssetsUpdatedOnDisk().AddLambda([this](TConstArrayView<FAssetData> Assets)
	{
		if (bFilesLoaded.load(std::memory_order_acquire))
		{
			FHybridSearchIndex::Get().UpdateAssetsOnDisk(Assets);
		}
	});
	PackageSavedDelegateHandle = UPackage::PackageSavedWithContextEvent.AddRaw(this, &FSemanticSearchModule::OnPackageSaved);
	AssetRenamedDelegateHandle = AssetRegistry.OnAssetRenamed().AddRaw(this, &FSemanticSearchModule::OnAssetRenamed);
	AssetRemovedDelegateHandle = AssetRegistry.OnAssetRemoved().AddRaw(this, &FSemanticSearchModule::OnAssetRemoved);
	FilesLoadedDelegateHandle = AssetRegistry.OnFilesLoaded().AddRaw(this, &FSemanticSearchModule::OnFilesLoaded);

	if (!AssetRegistry.IsLoadingAssets())
	{
		OnFilesLoaded();
	}
}

void FSemanticSearchModule::StopTrackingEvents()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSemanticSearchModule::StopTrackingEvents);
	check(IsInGameThread());
	for (const TPair<TWeakPtr<FPathPermissionList>, FDelegateHandle>& Subscription : VisibilityListSubscriptions)
	{
		if (const TSharedPtr<FPathPermissionList> List = Subscription.Key.Pin())
		{
			List->OnFilterChanged().Remove(Subscription.Value);
		}
	}
	VisibilityListSubscriptions.Empty();
	if (const TSharedPtr<FNamePermissionList> AssetPermissionList = AssetPermissionListSubscription.Key.Pin())
	{
		AssetPermissionList->OnFilterChanged().Remove(AssetPermissionListSubscription.Value);
	}
	AssetPermissionListSubscription.Key.Reset();
	AssetPermissionListSubscription.Value.Reset();
	FTSTicker::RemoveTicker(VisibilityTickerHandle);
	VisibilityTickerHandle.Reset();
	bVisibilityFilterStale = true;

	bFilesLoaded = false;
	if (GEditor)
	{
		GEditor->GetTimerManager()->ClearTimer(PeriodicSaveTimerHandle);
		for (TPair<FName, FTimerHandle>& Pair : PendingPackageSavedTimers)
		{
			GEditor->GetTimerManager()->ClearTimer(Pair.Value);
		}
	}
	PendingPackageSavedTimers.Empty();

	UPackage::PackageSavedWithContextEvent.Remove(PackageSavedDelegateHandle);

	if (FAssetRegistryModule* AssetRegistryModule = FModuleManager::GetModulePtr<FAssetRegistryModule>(TEXT("AssetRegistry")))
	{
		IAssetRegistry& AssetRegistry = AssetRegistryModule->Get();

		AssetRegistry.OnAssetsAdded().Remove(AssetAddedDelegateHandle);
		AssetRegistry.OnAssetsUpdated().Remove(AssetUpdatedDelegateHandle);
		AssetRegistry.OnAssetsUpdatedOnDisk().Remove(AssetUpdatedOnDiskDelegateHandle);
		AssetRegistry.OnAssetRenamed().Remove(AssetRenamedDelegateHandle);
		AssetRegistry.OnAssetRemoved().Remove(AssetRemovedDelegateHandle);
		AssetRegistry.OnFilesLoaded().Remove(FilesLoadedDelegateHandle);
	}

	AssetAddedDelegateHandle.Reset();
	AssetUpdatedDelegateHandle.Reset();
	AssetUpdatedOnDiskDelegateHandle.Reset();
	PackageSavedDelegateHandle.Reset();
	AssetRenamedDelegateHandle.Reset();
	AssetRemovedDelegateHandle.Reset();
	FilesLoadedDelegateHandle.Reset();
}

void FSemanticSearchModule::ShutdownModule()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSemanticSearchModule::ShutdownModule);
	GSemanticSearchShuttingDown.store(true, std::memory_order_release);
	++GSemanticSearchEnabledStateRevision;
	UnregisterCommands();
	StopTrackingEvents();
	FSemanticHttpRequest::CancelAll();
	EnabledStateSink.Reset();
	UE_LOGF(LogSemanticSearch, Verbose, "SemanticSearch module shutting down");

	CancelIndexingPreparation();
	// Canceled preparation no longer depends on index callbacks, which may be dropped during exit.
	// The wait pumps GT tasks that can append to the member array, so wait on a detached copy.
	const FGraphEventArray PendingPreparationTasks = MoveTemp(IndexingPreparationTasks);
	FTaskGraphInterface::Get().WaitUntilTasksComplete(PendingPreparationTasks, ENamedThreads::GameThread);

	if (bIsInitialized)
	{
		CancelIndexing();
	}
	FAssetProcessorManager::Get().WaitForCancellation();
	ShippedIndexTask.Wait();

	// Flush while the file system and task scheduler are still available, including failed disable saves.
	FHybridSearchIndex::Get().Shutdown();

	if (GEditor)
	{
		GEditor->GetTimerManager()->ClearTimer(DismissTimerHandle);
		GEditor->GetTimerManager()->ClearTimer(PendingOpTimeoutHandle);
	}

	bIsInitialized = false;
}

namespace
{
	FSearchCacheSessionPtr FindProjectSession(FStringView Path, TConstArrayView<FSearchCacheSessionPtr> Sessions)
	{
		for (const FSearchCacheSessionPtr& Session : Sessions)
		{
			if (Session->Owns(Path))
			{
				return Session;
			}
		}
		return nullptr;
	}
}

TArray<FSearchCacheSessionPtr> FSemanticSearchModule::CaptureProjectSessions() const
{
	FScopeLock Scope(&ProjectCacheLock);
	return ProjectCaches;
}

bool FSemanticSearchModule::CanIndexAsset(FStringView Path, TConstArrayView<FSearchCacheSessionPtr> Sessions) const
{
	// MountProjectCache publishes roots and queues the mount while holding this lock.
	// Accepting those roots afterward ensures that a synchronous DDC hit cannot overtake the mount.
	FScopeLock Scope(&ProjectCacheLock);
	if (const FSearchCacheSessionPtr Session = FindProjectSession(Path, Sessions))
	{
		return Session->bActive.load(std::memory_order_acquire) && !Session->bMountFailed.load(std::memory_order_acquire);
	}
	return !BaseCache || BaseCache->Owns(Path);
}

void FSemanticSearchModule::MountProjectCache(const FString& CacheFilePath, TConstArrayView<FString> PackageRoots)
{
	check(IsInGameThread());
	FScopeLock ProjectScope(&ProjectCacheLock);
	FString Path = FPaths::ConvertRelativePathToFull(CacheFilePath);
	FPaths::NormalizeFilename(Path);
	TArray<FString> Roots;
	for (FString Root : PackageRoots)
	{
		Root.RemoveFromEnd(TEXT("/"));
		if (Root.StartsWith(TEXT("/")) && Root.Len() > 1)
		{
			Roots.AddUnique(MoveTemp(Root));
		}
	}

	if (Roots.IsEmpty())
	{
		return;
	}

	FSearchCacheSessionPtr Session;
	for (const FSearchCacheSessionPtr& Existing : ProjectCaches)
	{
		if (FPaths::IsSamePath(Existing->Path, Path))
		{
			Session = Existing;
			continue;
		}
		for (const FString& Root : Roots)
		{
			FSearchCacheSession Candidate;
			Candidate.AddRoots({Root});
			const bool bOwnsExisting = Existing->GetRoots().ContainsByPredicate([&Candidate](const FString& ExistingRoot) { return Candidate.Owns(ExistingRoot); });
			if (Existing->Owns(Root) || bOwnsExisting)
			{
				UE_LOGF(LogSemanticSearch, Error, "Project cache ownership overlaps at %ls", *Root);
				return;
			}
		}
	}

	if (!Session)
	{
		Session = MakeShared<FSearchCacheSession, ESPMode::ThreadSafe>();
		Session->Path = MoveTemp(Path);
		ProjectCaches.Add(Session);
	}

	if (!Session->AddRoots(MoveTemp(Roots)) && !Session->bMountFailed.load(std::memory_order_acquire))
	{
		return;
	}

	if (IsEnabled() && bIsInitialized)
	{
		// A failed asynchronous mount currently needs another mount request (root refresh or project reopen).
		// TODO: Retry transient mount failures with backoff while the project session remains active.
		FHybridSearchIndex::Get().MountProjectCache(MoveTemp(Session));
	}
}

void FSemanticSearchModule::UnmountProjectCache(const FString& CacheFilePath)
{
	check(IsInGameThread());
	FScopeLock ProjectScope(&ProjectCacheLock);
	const FString Path = FPaths::ConvertRelativePathToFull(CacheFilePath);
	for (int32 Index = 0; Index < ProjectCaches.Num(); ++Index)
	{
		const FSearchCacheSessionPtr Session = ProjectCaches[Index];
		if (!FPaths::IsSamePath(Session->Path, Path))
		{
			continue;
		}
		Session->bActive.store(false, std::memory_order_release);

		{
			FWriteScopeLock Lock(GReferencedContentLock);
			for (const FString& Root : Session->GetRoots())
			{
				GReferencedContentVersions.Remove(Root);
			}
		}

		for (auto It = PendingPackageSavedTimers.CreateIterator(); It; ++It)
		{
			if (Session->Owns(It.Key().ToString()))
			{
				if (GEditor)
				{
					GEditor->GetTimerManager()->ClearTimer(It.Value());
				}
				It.RemoveCurrent();
			}
		}

		if (bIsInitialized)
		{
			FHybridSearchIndex::Get().UnmountProjectCache(Session);
		}

		ProjectCaches.RemoveAt(Index);
		return;
	}
}

void FSemanticSearchModule::MountReferencedContent(const FString& CacheFilePath, const TMap<FString, FString>& RootVersions)
{
	check(IsInGameThread());
	if (!IsReferencedContentEnabled())
	{
		return;
	}

	TArray<FString> Roots;
	{
		FWriteScopeLock Lock(GReferencedContentLock);
		for (const TPair<FString, FString>& RootVersion : RootVersions)
		{
			FString Root = RootVersion.Key;
			Root.RemoveFromEnd(TEXT("/"));
			if (Root.StartsWith(TEXT("/")) && Root.Len() > 1 && !RootVersion.Value.IsEmpty())
			{
				GReferencedContentVersions.Add(Root, FIoHash::HashBuffer(*RootVersion.Value, RootVersion.Value.Len() * sizeof(TCHAR)));
				Roots.Add(MoveTemp(Root));
			}
		}
	}

	// The versions are registered first so that the records already in the project cache validate when its roots grow.
	MountProjectCache(CacheFilePath, Roots);
	IndexReferencedContent(Roots);
}

bool FSemanticSearchModule::PruneReferencedContent(const FString& CacheFilePath, TConstArrayView<FString> InstalledRoots)
{
	check(IsInGameThread());
	if (!IsEnabled() || !bIsInitialized || !IsReferencedContentEnabled())
	{
		return false;
	}

	FScopeLock ProjectScope(&ProjectCacheLock);
	FString Path = FPaths::ConvertRelativePathToFull(CacheFilePath);
	FPaths::NormalizeFilename(Path);
	for (const FSearchCacheSessionPtr& Session : ProjectCaches)
	{
		if (FPaths::IsSamePath(Session->Path, Path))
		{
			TArray<FString> Roots;
			for (FString Root : InstalledRoots)
			{
				Root.RemoveFromEnd(TEXT("/"));
				Roots.Add(MoveTemp(Root));
			}
			// Queued after the cache's mount, so the worker prunes the attached file.
			FHybridSearchIndex::Get().PruneRoots(Session, MoveTemp(Roots));
			return true;
		}
	}
	return false;
}

void FSemanticSearchModule::IndexReferencedContent(TConstArrayView<FString> Roots)
{
	check(IsInGameThread());
	if (!IsEnabled() || !bIsInitialized || Roots.IsEmpty())
	{
		return;
	}

	FARFilter Filter = FAssetProcessorManager::Get().MakeSupportedAssetFilter();
	if (Filter.ClassPaths.IsEmpty())
	{
		return;
	}
	for (const FString& Root : Roots)
	{
		Filter.PackagePaths.Add(FName(Root));
	}
	Filter.bRecursivePaths = true;

	// Held by the scan and its query callbacks, so indexing reads as in progress until the batch starts.
	struct FPreparingRootScan
	{
		FPreparingRootScan()
		{
			GPreparingRootScans.fetch_add(1, std::memory_order_acq_rel);
		}
		~FPreparingRootScan()
		{
			GPreparingRootScans.fetch_sub(1, std::memory_order_acq_rel);
		}
	};

	// Like StartPreparation, query and filter off the game thread; the filter and the scope rules are copies.
	IndexingPreparationTasks.RemoveAll([](const FGraphEventRef& Task)
	{
		return Task->IsComplete();
	});
	IndexingPreparationTasks.Add(FFunctionGraphTask::CreateAndDispatchWhenReady(
		[this, Filter = MoveTemp(Filter), IndexedPaths = GetIndexedPaths(), Visibility = GetVisibilityFilter(),
			IndexId = FHybridSearchIndex::Get().GetIndexId(), Sessions = CaptureProjectSessions(),
			Preparing = MakeShared<FPreparingRootScan>()]()
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(SemanticSearch_PrepareReferencedContent);
			if (!IsEnabled())
			{
				return;
			}

			TArray<FAssetData> Assets;
			// Not GetAssets, for the same reason as in StartPreparation: the mount check runs here, outside the
			// asset registry read lock.
			IAssetRegistry::GetChecked().EnumerateAssets(Filter, [&Assets](const FAssetData& Asset)
			{
				if (FPackageName::IsValidPath(FNameBuilder(Asset.PackageName).ToView()))
				{
					Assets.Add(Asset);
				}
				return true;
			}, UE::AssetRegistry::EEnumerateAssetsFlags::AllowUnmountedPaths);
			Assets.RemoveAll([&IndexedPaths, &Visibility](const FAssetData& Asset)
			{
				return !IsInIndexingScope(Asset, IndexedPaths, *Visibility);
			});
			if (Assets.IsEmpty())
			{
				return;
			}

			// Like IndexUnindexedAssets, skip what the caches already hold or failed, so reopening a project costs nothing.
			TArray<int64> IDs;
			IDs.Reserve(Assets.Num());
			for (const FAssetData& Asset : Assets)
			{
				IDs.Add(GetAssetIndexID(Asset));
			}

			struct FPendingReferencedContent
			{
				TArray<FAssetData> Assets;
				TSet<int64> SkippedIDs;
				int32 RemainingQueries = 2;
			};
			const TSharedRef<FPendingReferencedContent> Pending = MakeShared<FPendingReferencedContent>();
			Pending->Assets = MoveTemp(Assets);
			// Query callbacks run on the game thread, where indexing starts. Canceling indexing changes the index ID, and
			// the sessions active when the scan started keep its assets from moving to a reopened project.
			auto OnQueryComplete = [this, Pending, IndexId, Sessions, Preparing](TSet<int64>&& SkippedIDs)
			{
				Pending->SkippedIDs.Append(MoveTemp(SkippedIDs));
				if (--Pending->RemainingQueries > 0 || !IsEnabled() || !bIsInitialized
					|| IndexId != FHybridSearchIndex::Get().GetIndexId())
				{
					return;
				}
				Pending->Assets.RemoveAll([&Pending](const FAssetData& Asset)
				{
					return Pending->SkippedIDs.Contains(GetAssetIndexID(Asset));
				});
				if (!Pending->Assets.IsEmpty())
				{
					IndexAssetsBatch(MoveTemp(Pending->Assets), /*bBuildOnMiss=*/true, Sessions);
				}
			};
			FHybridSearchIndex::Get().ContainsAsync(IDs, OnQueryComplete);
			FHybridSearchIndex::Get().IsFailedAsync(MoveTemp(IDs), MoveTemp(OnQueryComplete));
		}, TStatId(), nullptr, ENamedThreads::AnyBackgroundThreadNormalTask));
}

void FSemanticSearchModule::TriggerIndexing(const FAssetData& AssetData, bool bBuildOnMiss)
{
	if (!IsEnabled() || !bIsInitialized)
	{
		return;
	}

	const TArray<FSearchCacheSessionPtr> Sessions = CaptureProjectSessions();
	const FString PackageName = AssetData.PackageName.ToString();
	if (!CanIndexAsset(PackageName, Sessions)
		|| !FAssetProcessorManager::Get().GetProcessorForAsset(AssetData) || !IsAssetVisible(AssetData))
	{
		return;
	}
	const FSearchCacheSessionPtr Session = FindProjectSession(PackageName, Sessions);
	const FIoHash PackageHash = GetPackageSavedHash(AssetData.PackageName);
	OnIndexingStarted();

	const uint32 CurIndexId = FHybridSearchIndex::Get().GetIndexId();
	const uint32 CapturedEpoch = IndexingEpoch;
	const FAssetIndexingContext Context = FAssetProcessorManager::Get().CaptureIndexingContext();

	FHybridSearchIndex& Index = FHybridSearchIndex::Get();
	FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
	const bool bQuantized = Stats.bSupportsQuantization && Stats.bIsTrained;

	bool bStarted;
	if (bQuantized)
	{
		FIoHash CodebookHash = Index.GetCachedCodebookHash();

		bStarted = FAssetProcessorManager::Get().GetQuantizedIndexingData(AssetData, Context, CodebookHash,
			[Asset = FAssetData(AssetData), CurIndexId, CapturedEpoch, Session, PackageHash](FAssetIndexingResult&& Result, FString&& Error, EAssetIndexFailureReason Reason) mutable
			{
				if (!Error.IsEmpty() || Result.QuantizedCodes.IsEmpty())
				{
					// Only mark failed when we have a classified reason. None = cancel / cache miss — not a failure.
					if (Reason != EAssetIndexFailureReason::None)
					{
						UE_LOGF(LogSemanticSearch, Verbose, "Failed to get quantized codes for %ls: %ls",
							*Asset.GetObjectPathString(), Error.IsEmpty() ? TEXT("empty result") : *Error);
						FHybridSearchIndex::Get().MarkFailedForSession(Asset, Reason, PackageHash, CurIndexId, Session);
					}
					if (FSemanticSearchModule* Module = GetIfLoaded())
					{
						Module->OnIndexingFinished(false, CapturedEpoch, Reason);
					}
					return;
				}

				FHybridSearchIndex::Get().AddQuantizedForSession(
					MoveTemp(Asset), MoveTemp(Result.QuantizedCodes),
					MoveTemp(Result.Caption), MoveTemp(Result.Keywords), PackageHash, CurIndexId, Session);
				if (FSemanticSearchModule* Module = GetIfLoaded())
				{
					Module->OnIndexingFinished(true, CapturedEpoch);
				}
			}, bBuildOnMiss);
	}
	else
	{
		bStarted = FAssetProcessorManager::Get().GetIndexingData(AssetData, Context,
			[Asset = FAssetData(AssetData), bBuildOnMiss, CurIndexId, CapturedEpoch, Session, PackageHash](FAssetIndexingResult&& Result, FString&& Error, EAssetIndexFailureReason Reason) mutable
			{
				if (!Error.IsEmpty() || Result.Embedding.IsEmpty())
				{
					// Only mark failed when we have a classified reason. None = cancel / cache miss — not a failure.
					if (Reason != EAssetIndexFailureReason::None)
					{
						if (bBuildOnMiss)
						{
							UE_LOGF(LogSemanticSearch, Verbose, "Indexing failed for %ls: %ls",
								*Asset.GetObjectPathString(),
								Error.IsEmpty() ? TEXT("empty embedding") : *Error);
						}
						FHybridSearchIndex::Get().MarkFailedForSession(Asset, Reason, PackageHash, CurIndexId, Session);
					}
					if (FSemanticSearchModule* Module = GetIfLoaded())
					{
						Module->OnIndexingFinished(false, CapturedEpoch, Reason);
					}
					return;
				}

				FHybridSearchIndex::Get().AddForSession(
					MoveTemp(Asset), MoveTemp(Result.Embedding),
					MoveTemp(Result.Caption), MoveTemp(Result.Keywords), PackageHash, CurIndexId, Session);
				if (FSemanticSearchModule* Module = GetIfLoaded())
				{
					Module->OnIndexingFinished(true, CapturedEpoch);
				}
			}, bBuildOnMiss);
	}

	if (!bStarted)
	{
		OnIndexingFinished(false, CapturedEpoch);
	}
}

void FSemanticSearchModule::OnAssetAdded(const FAssetData& AssetData)
{
	if (AssetData.IsRedirector() || !IsInIndexedFolder(AssetData)) { return; }

	const int64 ID = GetAssetIndexID(AssetData);
	const FSearchCacheSessionPtr Session = FindProjectSession(AssetData.PackageName.ToString(), CaptureProjectSessions());

	// Skip assets already known to have failed (in either bucket). The retry button — and only the
	// retry button — can pull retryable failures back into indexing; OnAssetAdded is an auto-retry
	// path that the user asked to NOT do.
	FHybridSearchIndex::Get().IsFailedAsync({ID},
		[this, AssetData = FAssetData(AssetData), ID, Session](TSet<int64>&& FailedIDs)
		{
			if ((Session && !Session->bActive.load(std::memory_order_acquire)) || FailedIDs.Contains(ID))
			{
				return;
			}


			// Check staleness asynchronously via consumer thread
			FHybridSearchIndex::Get().ContainsAsync({ID},
				[this, AssetData, ID, Session](TSet<int64>&& ContainedIDs)
				{
					if ((Session && !Session->bActive.load(std::memory_order_acquire)) || ContainedIDs.Contains(ID))
					{
						return;
					}

					const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
					UE_LOGF(LogSemanticSearch, Verbose, "OnAssetAdded: %ls", *AssetData.GetObjectPathString());
					TriggerIndexing(AssetData, Settings && Settings->ShouldAutoIndexUncachedOnStartup());
				});
		});
}

void FSemanticSearchModule::OnPackageSaved(const FString& PackageFileName, UPackage* Package, FObjectPostSaveContext ObjectSaveContext)
{
	// Autosaves, procedural saves, and cooks write elsewhere; only replacing the loaded file creates a new saved version.
	if (!ObjectSaveContext.IsUpdatingLoadedPath() || ObjectSaveContext.IsProceduralSave()
		|| ObjectSaveContext.IsFromAutoSave() || ObjectSaveContext.IsCooking())
	{
		return;
	}

	FName PackageName = Package->GetFName();
	FIoHash SavedHash = Package->GetSavedHash();

	// Retire superseded cached versions even when auto-indexing is off or the folder is no longer indexed.
	if (IsEnabled() && bIsInitialized && bFilesLoaded.load(std::memory_order_acquire))
	{
		TArray<FAssetData> Assets;
		IAssetRegistry::GetChecked().GetAssetsByPackageName(PackageName, Assets);
		FHybridSearchIndex::Get().UpdateSavedAssets(Assets, SavedHash);
	}

	const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
	if (!Settings || !Settings->bAutoIndexOnSave)
	{
		return;
	}

	if (!IsInIndexedFolder(Package->GetName()))
	{
		return;
	}

	UE_LOGF(LogSemanticSearch, Verbose, "OnPackageSaved: %ls (deferring until AR matches hash)", *PackageName.ToString());

	// Defer so the AssetRegistry has time to update its data for the saved package.
	// Timer callbacks run on the game thread via FTimerManager::Tick.
	if (!GEditor)
	{
		return;
	}
	constexpr int32 InitialRetryCount = 0;
	FTimerHandle& Handle = PendingPackageSavedTimers.FindOrAdd(PackageName);
	GEditor->GetTimerManager()->SetTimer(Handle,
		FTimerDelegate::CreateRaw(this, &FSemanticSearchModule::OnPackageSavedDeferred, PackageName, SavedHash, InitialRetryCount),
		0.1f, /*bLoop=*/false);
}

void FSemanticSearchModule::OnPackageSavedDeferred(FName PackageName, FIoHash ExpectedHash, int32 RetryCount)
{
	check(IsInGameThread());
	static constexpr int32 MaxRetries = 10;

	IAssetRegistry& AssetRegistry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();

	FAssetPackageData AssetPackageData;
	UE::AssetRegistry::EExists Result = AssetRegistry.TryGetAssetPackageData(PackageName, AssetPackageData);
	if (Result != UE::AssetRegistry::EExists::Exists || AssetPackageData.GetPackageSavedHash() != ExpectedHash)
	{
		if (RetryCount < MaxRetries)
		{
			UE_LOGF(LogSemanticSearch, Verbose, "OnPackageSavedDeferred: AR not up to date for %ls yet, retrying (%d/%d)",
				*PackageName.ToString(), RetryCount + 1, MaxRetries);
			if (GEditor)
			{
				FTimerHandle& Handle = PendingPackageSavedTimers.FindOrAdd(PackageName);
				GEditor->GetTimerManager()->SetTimer(Handle,
					FTimerDelegate::CreateRaw(this, &FSemanticSearchModule::OnPackageSavedDeferred, PackageName, ExpectedHash, RetryCount + 1),
					0.1f, /*bLoop=*/false);
			}
		}
		else
		{
			UE_LOGF(LogSemanticSearch, Verbose, "OnPackageSavedDeferred: AR hash never matched for %ls after %d retries, giving up",
				*PackageName.ToString(), MaxRetries);
			PendingPackageSavedTimers.Remove(PackageName);
		}

		return;
	}

	PendingPackageSavedTimers.Remove(PackageName);

	TArray<FAssetData> Assets;
	AssetRegistry.GetAssetsByPackageName(PackageName, Assets);
	for (const FAssetData& AssetData : Assets)
	{
		if (IsInIndexedFolder(AssetData))
		{
			UE_LOGF(LogSemanticSearch, Verbose, "OnPackageSavedDeferred: indexing %ls", *AssetData.GetObjectPathString());
			TriggerIndexing(AssetData, /*bBuildOnMiss=*/true);
		}
	}
}

void FSemanticSearchModule::OnAssetRenamed(const FAssetData& NewAssetData, const FString& OldObjectPath)
{
	const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
	const bool bOldInFolder = IsInIndexedFolder(OldObjectPath);
	const bool bNewInFolder = IsInIndexedFolder(NewAssetData);

	UE_LOGF(LogSemanticSearch, Verbose, "OnAssetRenamed: %ls -> %ls (OldInFolder=%d, NewInFolder=%d)",
		*OldObjectPath, *NewAssetData.GetObjectPathString(), bOldInFolder, bNewInFolder);

	if (!bOldInFolder && !bNewInFolder)
	{
		return;
	}

	// An unsaved destination has no saved version to label cached data with, and an unversioned record would
	// stay current through later saves. Saving the renamed package indexes it instead.
	const bool bHasSavedVersion = !GetPackageSavedHash(NewAssetData.PackageName).IsZero();
	UE_CLOGF(bNewInFolder && !bHasSavedVersion, LogSemanticSearch, Verbose, "OnAssetRenamed: deferring indexing of %ls until it is saved",
		*NewAssetData.GetObjectPathString());

	if (bOldInFolder && bNewInFolder)
	{
		// Update via the queue; the consumer thread will handle it as a no-op if not in index.
		// Also trigger indexing as a fallback for assets not yet indexed.
		UE_LOGF(LogSemanticSearch, Verbose, "OnAssetRenamed: enqueuing update for %ls -> %ls",
			*OldObjectPath, *NewAssetData.GetObjectPathString());
		FHybridSearchIndex::Get().RemoveByPath(FString(OldObjectPath));
		if (bHasSavedVersion)
		{
			TriggerIndexing(NewAssetData, Settings && Settings->bAutoIndexOnSave);
		}
	}
	else if (bOldInFolder)
	{
		UE_LOGF(LogSemanticSearch, Verbose, "OnAssetRenamed: removed %ls from index (moved out of indexed folder)",
			*OldObjectPath);
		FHybridSearchIndex::Get().RemoveByPath(FString(OldObjectPath));
	}
	else if (bHasSavedVersion)
	{
		UE_LOGF(LogSemanticSearch, Verbose, "OnAssetRenamed: moved into indexed folder, indexing %ls",
			*NewAssetData.GetObjectPathString());
		TriggerIndexing(NewAssetData, Settings && Settings->bAutoIndexOnSave);
	}
}

void FSemanticSearchModule::OnAssetRemoved(const FAssetData& AssetData)
{
	if (ISemanticSearchModule::IsInIndexedFolder(AssetData))
	{
		FHybridSearchIndex::Get().Remove(FAssetData(AssetData));
	}
}

TSharedPtr<IEmbeddingProvider> FSemanticSearchModule::GetEmbeddingProvider() const
{
	return IsEnabled() ? RegisteredEmbeddingProvider : nullptr;
}

void FSemanticSearchModule::RegisterEmbeddingProvider(TUniquePtr<IEmbeddingProvider>&& EmbeddingProvider, bool bRebuildIndex)
{
	check(IsInGameThread());

	if (!EmbeddingProvider)
	{
		UE_LOGF(LogSemanticSearch, Warning, "RegisterEmbeddingProvider: ignoring null provider");
		return;
	}

	// Cancel all in-flight indexing/HTTP work driven by the current provider and let the FRequestOwner cancellations propagate before swapping. 
	CancelIndexing();

	const int32 NewDimension = EmbeddingProvider->GetEmbeddingDimension();

	if (NewDimension > 0)
	{
		const int32 OldDimension = FHybridSearchIndex::Get().GetCachedIndexStats().Dimension;
		RegisteredEmbeddingProvider = MakeShareable<IEmbeddingProvider>(EmbeddingProvider.Release());

		if (bIsInitialized && (bRebuildIndex || (ShouldUseShippedCodebook() && NewDimension != OldDimension)))
		{
			RebuildVectorIndexForProvider(NewDimension);
			UE_LOGF(LogSemanticSearch, Log,
				"Embedding provider replaced (NewDim=%d, OldDim=%d): rebuilt vector index",
				NewDimension, OldDimension);
		}
		// If !bIsInitialized, Initialize() will compare the loaded index's dimension to the
		// registered provider and rebuild there if they disagree.
	}
	else
	{
		UE_LOGF(LogSemanticSearch, Warning,
			"RegisterEmbeddingProvider: new provider reports dimension %d; leaving hybrid index untouched and keep the previous provider",
			NewDimension);
	}
}

TSharedPtr<IVectorIndex> FSemanticSearchModule::CreateShippedVectorIndex(int32 Dimension) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSemanticSearchModule::CreateShippedVectorIndex);
	const FString CodebookPath = FHybridSearchIndex::GetCodebookPath(ESemanticSearchIndexType::PQ);
	if (!ShippedCodebookData.IsEmpty())
	{
		TSharedPtr<IVectorIndex> NewIndex = DeserializeCodebook(ESemanticSearchIndexType::PQ, ShippedCodebookData, Dimension);
		// The compressed search path uses one byte per subquantizer.
		if (NewIndex && static_cast<FPQVectorIndex*>(NewIndex.Get())->GetNBits() == 8)
		{
			UE_LOGF(LogSemanticSearch, Log, "Using shipped PQ codebook from %ls (dimension=%d)", *CodebookPath, Dimension);
			return NewIndex;
		}
	}

	UE_LOGF(LogSemanticSearch, Warning,
		"Shipped PQ codebook missing or incompatible at %ls (dimension=%d); using Flat", *CodebookPath, Dimension);
	return CreateVectorIndex(ESemanticSearchIndexType::Flat, Dimension, USemanticSearchSettings::Get());
}

void FSemanticSearchModule::RebuildVectorIndexForProvider(int32 NewDimension)
{
	check(IsInGameThread());
	check(NewDimension > 0);

	FHybridSearchIndex& Index = FHybridSearchIndex::Get();
	const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
	TSharedPtr<IVectorIndex> NewIndex = ShouldUseShippedCodebook()
		? CreateShippedVectorIndex(NewDimension)
		: CreateVectorIndex(ESemanticSearchIndexType::Flat, NewDimension, Settings);

	// InvalidateIndexId mirrors CancelIndexing/SwitchToFlatIndex: any TriggerIndexing
	// callbacks still resolving against the old IndexId will be discarded by the
	// consumer thread before they touch the rebuilt index.
	Index.InvalidateIndexId();
	Index.SetVectorIndex(NewIndex);
	Index.ClearBM25();
	Index.ResetBM25AndFailedState();

	// The reset drops shipped records. Until files are loaded, OnFilesLoaded applies them.
	if (bFilesLoaded)
	{
		ApplyShippedIndex();
	}

	if (!ShouldUseShippedCodebook() && Settings && Settings->IndexType != ESemanticSearchIndexType::Flat)
	{
		SetIndexTypePreference(ESemanticSearchIndexType::Flat);
	}
}

void FSemanticSearchModule::SetIndexTypePreference(ESemanticSearchIndexType Type)
{
	check(IsInGameThread());
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	Settings->IndexType = Type;
	if (!bSettingsSaveSuppressedForTesting)
	{
		Settings->SaveConfig();
	}
}

void FSemanticSearchModule::IndexAsset(const FAssetData& AssetData)
{
	if (!IsEnabled() || !bIsInitialized)
	{
		UE_CLOGF(!IsEnabled(), LogSemanticSearch, Warning, "IndexAsset rejected: semantic search is disabled.");
		return;
	}

	TriggerIndexing(AssetData, /*bBuildOnMiss=*/true);
}

void FSemanticSearchModule::IndexAssets(TConstArrayView<FAssetData> Assets)
{
	if (!IsEnabled() || !bIsInitialized)
	{
		UE_CLOGF(!IsEnabled(), LogSemanticSearch, Warning, "IndexAssets rejected: semantic search is disabled.");
		return;
	}

	// Filter to visible assets that have a registered processor
	const TSharedRef<const FAssetVisibilityFilter> Visibility = GetVisibilityFilter();
	TArray<FAssetData> Filtered;
	Filtered.Reserve(Assets.Num());
	for (const FAssetData& Asset : Assets)
	{
		if (FAssetProcessorManager::Get().GetProcessorForAsset(Asset) && Visibility->IsVisible(Asset))
		{
			Filtered.Add(Asset);
		}
	}

	if (Filtered.IsEmpty())
	{
		// Release the pending-op flag set by a UI handler so the button can be clicked again.
		ClearIndexingPending();
		return;
	}
	IndexAssetsBatch(MoveTemp(Filtered), /*bBuildOnMiss=*/true, CaptureProjectSessions());
}

void FSemanticSearchModule::OnIndexingStarted()
{
	ClearIndexingPending();
	++IndexingTotal;
	bIndexingInProgress.store(true, std::memory_order_release);

	if (!IsRunningCommandlet())
	{
		if (!ProgressHandle.IsValid())
		{
			ProgressHandle = FSlateNotificationManager::Get().StartProgressNotification(
				FText::FromString(FString::Printf(TEXT("Processed 0/%d"), IndexingTotal)), IndexingTotal);

			if (GEditor && !ProgressUpdateTimerHandle.IsValid())
			{
				GEditor->GetTimerManager()->SetTimer(ProgressUpdateTimerHandle,
					FTimerDelegate::CreateRaw(this, &FSemanticSearchModule::UpdateProgressNotification),
					0.1f, /*bLoop=*/true);
			}
		}

		if (DismissTimerHandle.IsValid() && GEditor)
		{
			GEditor->GetTimerManager()->ClearTimer(DismissTimerHandle);
		}
	}
}

void FSemanticSearchModule::OnBatchIndexingStarted(int32 Count)
{
	ClearIndexingPending();
	IndexingTotal += Count;
	bIndexingInProgress.store(true, std::memory_order_release);

	if (!IsRunningCommandlet())
	{
		if (!ProgressHandle.IsValid())
		{
			ProgressHandle = FSlateNotificationManager::Get().StartProgressNotification(
				FText::FromString(FString::Printf(TEXT("Processed 0/%d"), IndexingTotal)), IndexingTotal);

			if (GEditor && !ProgressUpdateTimerHandle.IsValid())
			{
				GEditor->GetTimerManager()->SetTimer(ProgressUpdateTimerHandle,
					FTimerDelegate::CreateRaw(this, &FSemanticSearchModule::UpdateProgressNotification),
					0.1f, /*bLoop=*/true);
			}
		}

		if (DismissTimerHandle.IsValid() && GEditor)
		{
			GEditor->GetTimerManager()->ClearTimer(DismissTimerHandle);
		}
	}
}

void FSemanticSearchModule::OnIndexingFinished(bool bSuccess, uint32 Epoch, EAssetIndexFailureReason Reason)
{
	AsyncTask(ENamedThreads::GameThread, [this, bSuccess, Epoch, Reason]()
	{
		if (!IsEnabled() || Epoch != IndexingEpoch)
		{
			return;
		}

		if (bSuccess)
		{
			++IndexingCompleted;
		}
		else if (Reason == EAssetIndexFailureReason::PreProcessor)
		{
			++IndexingPreProcessorFailed;
		}
		else if (Reason == EAssetIndexFailureReason::Provider)
		{
			++IndexingFailed;
		}
		else
		{
			// Reason == None: cancellation or cache-miss-without-buildOnMiss.
			--IndexingTotal;
		}

		const int32 DoneCount = IndexingCompleted + IndexingFailed + IndexingPreProcessorFailed;
		if (DoneCount % 50 == 0)
		{
			FHybridSearchIndex::Get().OnIndexChanged().Broadcast(true);
		}

		if (DoneCount >= IndexingTotal)
		{
			ResetHttpOverrides();
			bIndexingInProgress.store(false, std::memory_order_release);
			if (GEditor)
			{
				GEditor->GetTimerManager()->SetTimer(DismissTimerHandle,
					FTimerDelegate::CreateRaw(this, &FSemanticSearchModule::DismissProgressNotification),
					5.0f, /*bLoop=*/false);
			}
		}
	});
}

void FSemanticSearchModule::UpdateProgressNotification()
{
	if (!ProgressHandle.IsValid() || IsRunningCommandlet())
	{
		return;
	}

	const int32 DoneCount = IndexingCompleted + IndexingFailed + IndexingPreProcessorFailed;
	
	FString Text = FString::Printf(TEXT("Processed %d/%d"), DoneCount, IndexingTotal);

	FSlateNotificationManager::Get().UpdateProgressNotification(
		ProgressHandle, DoneCount, IndexingTotal,
		FText::FromString(Text));
}

void FSemanticSearchModule::DismissProgressNotification()
{
	if (IsRunningCommandlet())
	{
		IndexingTotal = 0;
		IndexingCompleted = 0;
		IndexingFailed = 0;
		IndexingPreProcessorFailed = 0;
		FHybridSearchIndex::Get().OnIndexChanged().Broadcast(true);
		return;
	}

	if (ProgressUpdateTimerHandle.IsValid() && GEditor)
	{
		GEditor->GetTimerManager()->ClearTimer(ProgressUpdateTimerHandle);
	}

	if (ProgressHandle.IsValid())
	{
		FSlateNotificationManager::Get().CancelProgressNotification(ProgressHandle);
		ProgressHandle = FProgressNotificationHandle();
	}
	
	const int32 PersistableOutcomes = IndexingCompleted + IndexingPreProcessorFailed;
	if (PersistableOutcomes >= SaveIndexThreshold)
	{
		SaveIndex();
	}

	IndexingTotal = 0;
	IndexingCompleted = 0;
	IndexingFailed = 0;
	IndexingPreProcessorFailed = 0;

	FHybridSearchIndex::Get().OnIndexChanged().Broadcast(true);
}

void FSemanticSearchModule::ResetProgressState()
{
	++IndexingEpoch;
	bIndexingInProgress.store(false, std::memory_order_release);

	if (GEditor)
	{
		GEditor->GetTimerManager()->ClearTimer(DismissTimerHandle);
	}

	if (ProgressHandle.IsValid())
	{
		FSlateNotificationManager::Get().CancelProgressNotification(ProgressHandle);
		ProgressHandle = FProgressNotificationHandle();
	}

	IndexingTotal = 0;
	IndexingCompleted = 0;
	IndexingFailed = 0;
	ResetHttpOverrides();
	IndexingPreProcessorFailed = 0;
}

void FSemanticSearchModule::ApplyShippedIndex()
{
	if (ShouldUseShippedCodebook() && RegisteredEmbeddingProvider && IsEnabled() && !IsEngineExitRequested())
	{
		ShippedIndexTask = LaunchAddShippedIndex(RegisteredEmbeddingProvider->GetEmbeddingDimension(), ShippedIndexTask);
	}
}

void FSemanticSearchModule::OnFilesLoaded()
{
	MarkVisibilityFilterStale();
	// Guard against OnFilesLoaded being called multiple times by the asset registry
	if (bFilesLoaded)
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(FSemanticSearchModule::OnFilesLoaded);
	bFilesLoaded = true;
	RegisterDefaultAssetProcessors();

	// When nothing is indexed and no failures were loaded there is nothing to save or purge, and enumerating every
	// asset to find that out takes seconds, so skip it; the periodic and exit saves still run.
	const FSemanticSearchIndexStats Stats = FHybridSearchIndex::Get().GetCachedIndexStats();
	if (Stats.VectorCount > 0 || Stats.BM25Count > 0 || Stats.PreProcessorFailedCount > 0)
	{
		SaveIndex();
	}
	ApplyShippedIndex();

	// Start periodic save timer
	if (GEditor)
	{
		static constexpr float PeriodicSaveIntervalSeconds = 3600.0f; // 1 hour
		GEditor->GetTimerManager()->SetTimer(PeriodicSaveTimerHandle,
			FTimerDelegate::CreateRaw(this, &FSemanticSearchModule::SaveIndex),
			PeriodicSaveIntervalSeconds, /*bLoop=*/true);
	}

	// Auto-index on startup if enabled
	const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
	if (Settings && Settings->ShouldAutoIndexCachedOnStartup())
	{
		UE_LOGF(LogSemanticSearch, Log, "Auto-indexing on startup (bBuildUncached=%d)", Settings->ShouldAutoIndexUncachedOnStartup());
		if (!ShouldUseShippedCodebook() && GetIndexStats().IndexType == ESemanticSearchIndexType::Flat)
		{
			SwitchToQuantizedIndex(
				ESemanticSearchIndexType::PQ,
				/*bForceTrain=*/false,
				/*bFailIfNoCodebook=*/true,
				/*bForceBuild=*/false
			);
		}
		else
		{
			IndexAllAssets(/*bForceBuild=*/false);
		}
	}
}

FSemanticSearchIndexStats FSemanticSearchModule::GetIndexStats() const
{
	if (!IsEnabled())
	{
		return {};
	}

	FSemanticSearchIndexStats Stats = FHybridSearchIndex::Get().GetCachedIndexStats();

	Stats.bIsIndexTypeLocked = ShouldUseShippedCodebook();
	const bool bActivelyIndexing = ProgressHandle.IsValid() && IndexingTotal > 0
		&& (IndexingCompleted + IndexingFailed + IndexingPreProcessorFailed) < IndexingTotal;
	// Treat the brief "click received, async work in flight but progress not started yet" window
	// as busy too, so buttons don't feel unresponsive while the op spins up.
	Stats.bIsIndexing = bActivelyIndexing || bHasPendingIndexingOp || bPreparingIndexing.load(std::memory_order_acquire)
		|| GPreparingRootScans.load(std::memory_order_acquire) > 0
		|| GFilteringIndexingBatches.load(std::memory_order_acquire) > 0;

	return Stats;
}

void FSemanticSearchModule::SetIndexingPending()
{
	if (!IsEnabled())
	{
		return;
	}

	check(IsInGameThread());
	bHasPendingIndexingOp = true;

	// Safety timeout — if no indexing actually kicks off (e.g. button handler hits an empty-list
	// early return), clear the pending flag so the UI doesn't stay stuck in "busy" state.
	if (GEditor)
	{
		GEditor->GetTimerManager()->ClearTimer(PendingOpTimeoutHandle);
		GEditor->GetTimerManager()->SetTimer(PendingOpTimeoutHandle,
			FTimerDelegate::CreateRaw(this, &FSemanticSearchModule::ClearIndexingPending),
			5.0f, /*bLoop=*/false);
	}

	// Broadcast so the CB toolbar re-evaluates IsEnabled predicates this frame.
	FHybridSearchIndex::Get().OnIndexChanged().Broadcast(true);
}

void FSemanticSearchModule::ClearIndexingPending()
{
	check(IsInGameThread());
	if (!bHasPendingIndexingOp)
	{
		return;
	}
	bHasPendingIndexingOp = false;
	if (GEditor)
	{
		GEditor->GetTimerManager()->ClearTimer(PendingOpTimeoutHandle);
	}
	FHybridSearchIndex::Get().OnIndexChanged().Broadcast(true);
}

void FSemanticSearchModule::CancelIndexing()
{
	check(IsInGameThread());
	CancelIndexingPreparation();
	++IndexingEpoch;
	FHybridSearchIndex::Get().InvalidateIndexId();

	FHybridSearchIndex::Get().DiscardPendingMutations();
	// The discarded mutations can include shipped records that weren't applied yet.
	ApplyShippedIndex();

	FAssetProcessorManager::Get().CancelAllTasks();

	// Cancel pending HTTP requests in the embedding provider queues to prevent
	// hundreds of already-cancelled requests from being dispatched to the HTTP layer
	if (RegisteredEmbeddingProvider)
	{
		RegisteredEmbeddingProvider->CancelAllPendingRequests();
	}

	if (GEditor)
	{
		GEditor->GetTimerManager()->ClearTimer(DismissTimerHandle);
		GEditor->GetTimerManager()->ClearTimer(ProgressUpdateTimerHandle);
	}

	if (ProgressHandle.IsValid())
	{
		FSlateNotificationManager::Get().CancelProgressNotification(ProgressHandle);
		ProgressHandle = FProgressNotificationHandle();
	}
	
	if (TrainingProgressHandle.IsValid())
	{
		FSlateNotificationManager::Get().CancelProgressNotification(TrainingProgressHandle);
		TrainingProgressHandle = FProgressNotificationHandle();
	}

	const int32 PersistableOutcomes = IndexingCompleted + IndexingPreProcessorFailed;
	// Disabling persists pending records as part of unloading.
	if (PersistableOutcomes > 0 && IsEnabled() && !IsEngineExitRequested())
	{
		SaveIndex();
	}

	IndexingTotal = 0;
	IndexingCompleted = 0;
	IndexingFailed = 0;
	ResetHttpOverrides();
	IndexingPreProcessorFailed = 0;
	ClearIndexingPending();

	bIndexingInProgress.store(false, std::memory_order_release);

	UE_LOGF(LogSemanticSearch, Log, "CancelIndexing: Canceled all tasks (IndexId=%u)",
		FHybridSearchIndex::Get().GetIndexId());
}

void FSemanticSearchModule::SwitchIndexType(ESemanticSearchIndexType NewType)
{
	if (!IsEnabled() || !bIsInitialized)
	{
		UE_CLOGF(!IsEnabled(), LogSemanticSearch, Warning, "SwitchIndexType rejected: semantic search is disabled.");
		return;
	}

	if (ShouldUseShippedCodebook())
	{
		UE_LOGF(LogSemanticSearch, Warning, "SwitchIndexType: disabled by the shipped-codebook policy");
		ClearIndexingPending();
		return;
	}

	if (bIsSwitchingIndexType)
	{
		UE_LOGF(LogSemanticSearch, Warning, "SwitchIndexType: Already switching, ignoring request");
		return;
	}

	const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
	if (!Settings || GetIndexStats().IndexType == NewType)
	{
		return;
	}

	bIsSwitchingIndexType = true;

	if (NewType == ESemanticSearchIndexType::Flat)
	{
		SwitchToFlatIndex();
	}
	else
	{
		SwitchToQuantizedIndex(NewType);
	}
}

void FSemanticSearchModule::SwitchToFlatIndex()
{
	const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
	const int32 Dimension = FHybridSearchIndex::Get().GetCachedIndexStats().Dimension;

	CancelIndexing();

	TSharedPtr<IVectorIndex> NewIndex = CreateVectorIndex(ESemanticSearchIndexType::Flat, Dimension, Settings);
	FHybridSearchIndex::Get().SetVectorIndex(NewIndex);
	FHybridSearchIndex::Get().ClearBM25();

	SetIndexTypePreference(ESemanticSearchIndexType::Flat);

	UE_LOGF(LogSemanticSearch, Log, "Switched to Flat index, re-indexing all assets from DDC...");
	bIsSwitchingIndexType = false;

	// Re-index all assets — TriggerIndexing fetches embeddings from DDC
	IndexAllAssets(/*bForceBuild=*/true);
}

void FSemanticSearchModule::SwitchToQuantizedIndex(
	ESemanticSearchIndexType NewType, bool bForceTrain, bool bFailIfNoCodebook, bool bForceBuild
)
{
	if (ShouldUseShippedCodebook())
	{
		UE_LOGF(LogSemanticSearch, Warning, "SwitchToQuantizedIndex: disabled by the shipped-codebook policy");
		bIsSwitchingIndexType = false;
		ClearIndexingPending();
		FHybridSearchIndex::Get().OnIndexChanged().Broadcast(false);
		return;
	}

	const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
	FHybridSearchIndex& Index = FHybridSearchIndex::Get();
	FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
	const int32 Dimension = Stats.Dimension;

	if (Dimension == 0)
	{
		UE_LOGF(LogSemanticSearch, Log, "SwitchToQuantizedIndex: Current index dimension zero, cannot switch");
		bIsSwitchingIndexType = false;
		FHybridSearchIndex::Get().OnIndexChanged().Broadcast(false);
		return;
	}

	// Try to load existing codebook to skip training (unless forced)
	TSharedPtr<IVectorIndex> NewIndex;
	if (!bForceTrain)
	{
		const FString CodebookPath = FHybridSearchIndex::GetCodebookPath(NewType);
		TArray<uint8> CodebookData;
		if (FFileHelper::LoadFileToArray(CodebookData, *CodebookPath))
		{
			NewIndex = DeserializeCodebook(NewType, CodebookData, Dimension);
			if (NewIndex)
			{
				UE_LOGF(LogSemanticSearch, Log, "Loaded existing codebook from %ls, skipping training", *CodebookPath);
			}
		}
	}

	if (NewIndex)
	{
		CancelIndexing();

		FHybridSearchIndex::Get().SetVectorIndex(NewIndex);
		FHybridSearchIndex::Get().ClearBM25();

		SetIndexTypePreference(NewType);

		UE_LOGF(LogSemanticSearch, Log, "Switched to quantized index with existing codebook, re-indexing from DDC...");
		bIsSwitchingIndexType = false;

		IndexAllAssets(/*bForceBuild=*/bForceBuild);
	}
	else if (bFailIfNoCodebook)
	{
		bIsSwitchingIndexType = false;
		FHybridSearchIndex::Get().OnIndexChanged().Broadcast(false);
		return;
	}
	else
	{
		// No codebook — need to train. Collect vectors from current index for training.
		if (Stats.VectorCount == 0)
		{
			UE_LOGF(LogSemanticSearch, Warning, "SwitchToQuantizedIndex: No vectors available for training");
			bIsSwitchingIndexType = false;
			FHybridSearchIndex::Get().OnIndexChanged().Broadcast(false);
			return;
		}

		// Build candidate ID list from asset registry on the game thread,
		// then extract vectors on the consumer thread to avoid races.
		IAssetRegistry& AssetRegistry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		TArray<FAssetData> AllAssets;
		AssetRegistry.GetAllAssets(AllAssets, /*bIncludeOnlyOnDiskAssets=*/true);

		TArray<int64> CandidateIDs;
		CandidateIDs.Reserve(AllAssets.Num());
		for (const FAssetData& Asset : AllAssets)
		{
			if (!Asset.IsRedirector() && IsInIndexedFolder(Asset))
			{
				CandidateIDs.Add(GetAssetIndexID(Asset));
			}
		}

		Index.ExtractEmbeddingsAsync(MoveTemp(CandidateIDs),
			[this, NewType, Dimension, Settings, Revision = GetEnabledStateRevision()](TArray<int64>&& AllIDs, TArray<float>&& TrainingVectors, int32 Dim)
			{
				if (!IsEnabled() || Revision != GetEnabledStateRevision())
				{
					return;
				}
				if (AllIDs.Num() == 0)
				{
					UE_LOGF(LogSemanticSearch, Warning, "SwitchToQuantizedIndex: Could not retrieve any vectors for training");
					bIsSwitchingIndexType = false;
					FHybridSearchIndex::Get().OnIndexChanged().Broadcast(false);
					return;
				}

				TSharedPtr<IVectorIndex> TrainedIndex = CreateVectorIndex(NewType, Dimension, Settings);

				UE_LOGF(LogSemanticSearch, Log, "Training quantized index (type=%d) with %d vectors (dim=%d)...",
					static_cast<uint8>(NewType), AllIDs.Num(), Dimension);

				FProgressNotificationHandle SwitchProgress = FSlateNotificationManager::Get().StartProgressNotification(
					NSLOCTEXT("SemanticSearch", "TrainingIndex", "Training quantized index..."), 0);
				TrainingProgressHandle = SwitchProgress;

				FString CodebookPath = FHybridSearchIndex::GetCodebookPath(NewType);
				// Train on background thread, then swap and re-index from DDC on game thread
				Async(EAsyncExecution::ThreadPool,
					[this, NewType, TrainedIndex, TrainingVectors = MoveTemp(TrainingVectors), NumVectors = AllIDs.Num(), Revision,
						CodebookPath = MoveTemp(CodebookPath)]() mutable
					{
						if (!IsEnabled() || Revision != GetEnabledStateRevision())
						{
							return;
						}
						TrainedIndex->Train(TrainingVectors, NumVectors);
						if (!IsEnabled() || Revision != GetEnabledStateRevision())
						{
							return;
						}

						auto* QuantizedIndex = static_cast<IQuantizedVectorIndex*>(TrainedIndex.Get());

						// Save codebook
						if (!CodebookPath.IsEmpty())
						{
							TArray<uint8> CodebookData = QuantizedIndex->SerializeCodebook();
							FString CodebookDir = FPaths::GetPath(CodebookPath);
							IFileManager::Get().MakeDirectory(*CodebookDir, /*bTree=*/true);
							if (FFileHelper::SaveArrayToFile(CodebookData, *CodebookPath))
							{
								UE_LOGF(LogSemanticSearch, Log, "Saved codebook to %ls", *CodebookPath);
							}
							else
							{
								UE_LOGF(LogSemanticSearch, Warning, "Failed to save codebook to %ls", *CodebookPath);
							}
						}

						// Finalize on game thread — swap index and re-index all assets from DDC
						AsyncTask(ENamedThreads::GameThread,
							[this, NewType, TrainedIndex = MoveTemp(TrainedIndex), NumVectors, Revision]() mutable
							{
								if (!IsEnabled() || Revision != GetEnabledStateRevision())
								{
									return;
								}
								CancelIndexing();

								FHybridSearchIndex::Get().SetVectorIndex(MoveTemp(TrainedIndex));
								FHybridSearchIndex::Get().ClearBM25();

								SetIndexTypePreference(NewType);
								bIsSwitchingIndexType = false;

						UE_LOGF(LogSemanticSearch, Log, "Quantized index trained, re-indexing %d assets from DDC...", NumVectors);

						IndexAllAssets(/*bForceBuild=*/true);
					});
			});
		});
	}
}

void FSemanticSearchModule::IndexAllAssets(bool bForceBuild)
{
	if (!IsEnabled() || !bIsInitialized)
	{
		UE_CLOGF(!IsEnabled(), LogSemanticSearch, Warning, "IndexAllAssets rejected: semantic search is disabled.");
		return;
	}

	ResetProgressState();
	
	if (bForceBuild)
	{
		FHybridSearchIndex::Get().ResetBM25AndFailedState();
		
		// Clear cached build tasks so fresh DDC lookups are triggered
		FAssetProcessorManager::Get().ClearBuildCache();

		// Clear and recreate the vector index so count drops to 0 and rebuilds
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		const int32 Dimension = ShouldUseShippedCodebook()
			? RegisteredEmbeddingProvider->GetEmbeddingDimension() : Index.GetCachedIndexStats().Dimension;
		if (Dimension > 0)
		{
			const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
			// A manual switch may still be queued; its updated preference carries the requested type.
			const ESemanticSearchIndexType Type = Settings ? Settings->IndexType : ESemanticSearchIndexType::Flat;

			// Try to reload trained codebook for PQ types
			TSharedPtr<IVectorIndex> NewIndex = ShouldUseShippedCodebook() ? CreateShippedVectorIndex(Dimension) : nullptr;
			const FString CodebookPath = FHybridSearchIndex::GetCodebookPath(Type);
			if (!ShouldUseShippedCodebook() && !CodebookPath.IsEmpty())
			{
				TArray<uint8> CodebookData;
				if (FFileHelper::LoadFileToArray(CodebookData, *CodebookPath))
				{
					NewIndex = DeserializeCodebook(Type, CodebookData, Dimension);
				}
			}
			if (!NewIndex)
			{
				NewIndex = CreateVectorIndex(Type, Dimension, Settings);
			}
			Index.SetVectorIndex(NewIndex);
		}

		// The rebuild empties the index, and cooked assets can't be rebuilt from DDC.
		ApplyShippedIndex();
	}

	const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
	const bool bBuildOnMiss = bForceBuild || (Settings && Settings->ShouldAutoIndexUncachedOnStartup());

	StartIndexingPreparation(EIndexingMode::All, bBuildOnMiss, !bForceBuild);
}

void FSemanticSearchModule::FilterIndexableAssets(TArray<FAssetData>& Assets, TConstArrayView<FSearchCacheSessionPtr> Sessions) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(SemanticSearch_FilterIndexableAssets);
	Assets.RemoveAll([this, Sessions](const FAssetData& Asset)
	{
		FNameBuilder PackageName(Asset.PackageName);
		return !CanIndexAsset(PackageName.ToView(), Sessions);
	});
}

void FSemanticSearchModule::IndexAssetsBatch(TArray<FAssetData>&& AssetsToIndex, bool bBuildOnMiss, TArray<FSearchCacheSessionPtr> Sessions)
{
	check(IsInGameThread());
	// Keep captured sessions first so prepared assets cannot migrate from a closed project to its replacement.
	for (const FSearchCacheSessionPtr& Session : CaptureProjectSessions())
	{
		Sessions.AddUnique(Session);
	}
	const FAssetIndexingContext Context = FAssetProcessorManager::Get().CaptureIndexingContext();
	if (AssetsToIndex.IsEmpty() || !Context.EmbeddingProvider)
	{
		ClearIndexingPending();
		FHybridSearchIndex::Get().OnIndexChanged().Broadcast(true);
		return;
	}

	// Checking a large batch against the caches can take a while, so a worker does it. Until the batch starts or is
	// dropped, the guard reports indexing as in progress.
	struct FFilteringGuard
	{
		FFilteringGuard()
		{
			GFilteringIndexingBatches.fetch_add(1, std::memory_order_acq_rel);
		}
		~FFilteringGuard()
		{
			GFilteringIndexingBatches.fetch_sub(1, std::memory_order_acq_rel);
		}
	};
	struct FFilteringBatch
	{
		TArray<FAssetData> Assets;
		TArray<FSearchCacheSessionPtr> Sessions;
	};
	const TSharedRef<FFilteringBatch, ESPMode::ThreadSafe> Batch = MakeShared<FFilteringBatch, ESPMode::ThreadSafe>();
	Batch->Assets = MoveTemp(AssetsToIndex);
	Batch->Sessions = MoveTemp(Sessions);

	IndexingPreparationTasks.RemoveAll([](const FGraphEventRef& Task)
	{
		return Task->IsComplete();
	});
	const FGraphEventRef Filtered = FFunctionGraphTask::CreateAndDispatchWhenReady(
		[this, Batch]()
		{
			FilterIndexableAssets(Batch->Assets, Batch->Sessions);
		}, TStatId(), nullptr, ENamedThreads::AnyBackgroundThreadNormalTask);
	IndexingPreparationTasks.Add(Filtered);
	// Tracked like the filtering, so shutdown waits for the continuation as well.
	IndexingPreparationTasks.Add(FFunctionGraphTask::CreateAndDispatchWhenReady(
		[this, Batch, bBuildOnMiss, Context, IndexId = FHybridSearchIndex::Get().GetIndexId(),
			Filtering = TSharedPtr<FFilteringGuard>(MakeShared<FFilteringGuard>())]() mutable
		{
			// Release the guard first, so the index change StartIndexingBatch broadcasts reports the final state.
			Filtering.Reset();
			StartIndexingBatch(MoveTemp(Batch->Assets), bBuildOnMiss, MoveTemp(Batch->Sessions), Context, IndexId);
		}, TStatId(), Filtered, ENamedThreads::GameThread));
	FHybridSearchIndex::Get().OnIndexChanged().Broadcast(true);
}

void FSemanticSearchModule::StartIndexingBatch(TArray<FAssetData>&& AssetsToIndex, bool bBuildOnMiss, TArray<FSearchCacheSessionPtr> Sessions,
	const FAssetIndexingContext& Context, uint32 IndexId)
{
	check(IsInGameThread());
	// Canceling indexing changes the index ID, and changing the provider or processors changes the context.
	if (AssetsToIndex.IsEmpty() || !IsEnabled() || IndexId != FHybridSearchIndex::Get().GetIndexId()
		|| !FAssetProcessorManager::Get().IsIndexingContextCurrent(Context))
	{
		ClearIndexingPending();
		FHybridSearchIndex::Get().OnIndexChanged().Broadcast(true);
		return;
	}

	const uint32 CurIndexId = IndexId;
	const uint32 CurEpoch = IndexingEpoch;
	ApplyHttpOverrides();
	OnBatchIndexingStarted(AssetsToIndex.Num());

	FHybridSearchIndex& Index = FHybridSearchIndex::Get();
	FSemanticSearchIndexStats IndexStats = Index.GetCachedIndexStats();
	const bool bQuantized = IndexStats.bSupportsQuantization && IndexStats.bIsTrained;

	const FIoHash CodebookHash = Index.GetCachedCodebookHash();
	IndexingPreparationTasks.RemoveAll([](const FGraphEventRef& Task)
	{
		return Task->IsComplete();
	});
	IndexingPreparationTasks.Add(FFunctionGraphTask::CreateAndDispatchWhenReady(
		[this, Assets = MoveTemp(AssetsToIndex), Context, CurIndexId, CurEpoch, bQuantized, CodebookHash, bBuildOnMiss, Sessions = MoveTemp(Sessions)]()
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(SemanticSearch_PrepareDDCBatches);
			if (!IsEnabled() || !FAssetProcessorManager::Get().IsIndexingContextCurrent(Context)
				|| CurIndexId != FHybridSearchIndex::Get().GetIndexId())
			{
				return;
			}

			TSharedRef<TMap<int64, FIoHash>, ESPMode::ThreadSafe> CapturedPackageHashes = MakeShared<TMap<int64, FIoHash>, ESPMode::ThreadSafe>();
			CapturedPackageHashes->Reserve(Assets.Num());
			for (const FAssetData& Asset : Assets)
			{
				if (Context.IsCanceled())
				{
					return;
				}
				CapturedPackageHashes->Add(GetAssetIndexID(Asset), GetPackageSavedHash(Asset.PackageName));
			}

			const TSharedRef<const TMap<int64, FIoHash>, ESPMode::ThreadSafe> PackageHashes = CapturedPackageHashes;
			if (bQuantized)
			{
				FAssetProcessorManager::Get().BatchGetQuantizedIndexingData(Assets, Context, CodebookHash,
					[this, CurIndexId, CurEpoch, Sessions, PackageHashes](const FAssetData& Asset, FAssetIndexingResult&& Result, FString&& Error, EAssetIndexFailureReason Reason)
					{
						const FIoHash& PackageHash = PackageHashes->FindChecked(GetAssetIndexID(Asset));
						const FSearchCacheSessionPtr Session = FindProjectSession(Asset.PackageName.ToString(), Sessions);
						if (Session && !Session->bActive.load(std::memory_order_acquire))
						{
							OnIndexingFinished(false, CurEpoch);
							return;
						}
						if (!Error.IsEmpty() || Result.QuantizedCodes.IsEmpty())
						{
							if (Reason != EAssetIndexFailureReason::None)
							{
								UE_LOGF(LogSemanticSearch, Verbose, "Failed to get quantized codes for %ls: %ls",
									*Asset.GetObjectPathString(), Error.IsEmpty() ? TEXT("empty result") : *Error);
								FHybridSearchIndex::Get().MarkFailedForSession(Asset, Reason, PackageHash, CurIndexId, Session);
							}
							OnIndexingFinished(false, CurEpoch, Reason);
							return;
						}

						FHybridSearchIndex::Get().AddQuantizedForSession(
							FAssetData(Asset), MoveTemp(Result.QuantizedCodes),
							MoveTemp(Result.Caption), MoveTemp(Result.Keywords), PackageHash, CurIndexId, Session);
						OnIndexingFinished(true, CurEpoch);
					}, bBuildOnMiss);
			}
			else
			{
				FAssetProcessorManager::Get().BatchGetIndexingData(Assets, Context,
					[this, CurIndexId, bBuildOnMiss, CurEpoch, Sessions, PackageHashes](const FAssetData& Asset, FAssetIndexingResult&& Result, FString&& Error, EAssetIndexFailureReason Reason)
					{
						const FIoHash& PackageHash = PackageHashes->FindChecked(GetAssetIndexID(Asset));
						const FSearchCacheSessionPtr Session = FindProjectSession(Asset.PackageName.ToString(), Sessions);
						if (Session && !Session->bActive.load(std::memory_order_acquire))
						{
							OnIndexingFinished(false, CurEpoch);
							return;
						}
						if (!Error.IsEmpty() || Result.Embedding.IsEmpty())
						{
							if (Reason != EAssetIndexFailureReason::None)
							{
								if (bBuildOnMiss)
								{
									if (IsPreProcessorFailure(Reason))
									{
										UE_LOGF(LogSemanticSearch, Verbose, "Indexing failed for %ls: %ls",
											*Asset.GetObjectPathString(),
											Error.IsEmpty() ? TEXT("empty embedding") : *Error);
									}
									else
									{
										UE_LOGF(LogSemanticSearch, Warning, "Indexing failed for %ls: %ls",
											*Asset.GetObjectPathString(),
											Error.IsEmpty() ? TEXT("empty embedding") : *Error);
									}
								}
								FHybridSearchIndex::Get().MarkFailedForSession(Asset, Reason, PackageHash, CurIndexId, Session);
							}
							OnIndexingFinished(false, CurEpoch, Reason);
							return;
						}

						FHybridSearchIndex::Get().AddForSession(
							FAssetData(Asset), MoveTemp(Result.Embedding),
							MoveTemp(Result.Caption), MoveTemp(Result.Keywords), PackageHash, CurIndexId, Session);
						OnIndexingFinished(true, CurEpoch);
					}, bBuildOnMiss);
			}
		}, TStatId(), nullptr, ENamedThreads::AnyBackgroundThreadNormalTask));
}

void FSemanticSearchModule::RetrainIndex()
{
	if (!IsEnabled() || !bIsInitialized)
	{
		UE_CLOGF(!IsEnabled(), LogSemanticSearch, Warning, "RetrainIndex rejected: semantic search is disabled.");
		return;
	}

	if (ShouldUseShippedCodebook())
	{
		UE_LOGF(LogSemanticSearch, Warning, "RetrainIndex: disabled by the shipped-codebook policy");
		ClearIndexingPending();
		return;
	}

	const ESemanticSearchIndexType Type = GetIndexStats().IndexType;
	if (Type == ESemanticSearchIndexType::Flat)
	{
		UE_LOGF(LogSemanticSearch, Warning, "RetrainIndex: Current index is Flat, nothing to retrain");
		return;
	}

	if (bIsSwitchingIndexType)
	{
		UE_LOGF(LogSemanticSearch, Warning, "RetrainIndex: Already switching/retraining, ignoring request");
		return;
	}

	bIsSwitchingIndexType = true;
	SwitchToQuantizedIndex(Type, /*bForceTrain=*/true);
}

void FSemanticSearchModule::SaveIndex()
{
	check(IsInGameThread());
	// Commandlet runs push to DDC only; no local .bin needed.
	if (IsRunningCommandlet() || GSemanticSearchShuttingDown.load(std::memory_order_acquire))
	{
		return;
	}

	FHybridSearchIndex& Index = FHybridSearchIndex::Get();
	if (!Index.GetCachedIndexStats().bIsInitialized)
	{
		return;
	}

	if (!ShouldUseShippedCodebook() && ProjectCaches.IsEmpty())
	{
		Index.Save(GetSavedIndexPath(), Index.GetIndexId());
	}
	Index.SaveProjectCaches();
}

void FSemanticSearchModule::SearchAsync(
	const FString& QueryText,
	TConstArrayView<float> QueryEmbedding,
	int32 K,
	TConstArrayView<int64> IDFilter,
	float DistanceCutoff,
	TFunction<void(TArray<FHybridSearchResult>&&)> Callback)
{
	FHybridSearchIndex::Get().SearchAsync(
		FString(QueryText),
		TArray<float>(QueryEmbedding),
		K,
		TArray<int64>(IDFilter),
		DistanceCutoff,
		MoveTemp(Callback));
}

}
