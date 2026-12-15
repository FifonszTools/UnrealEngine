// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SemanticSearchIndexCommandlet.h"

#include "AssetProcessorManager.h"
#include "AssetProcessors/AssetProcessorUtils.h"
#include "HybridSearchIndex.h"
#include "ISemanticSearchModule.h"
#include "SemanticSearchDerivedDataBuilder.h"
#include "SemanticSearchModule.h"
#include "ShippedSearchIndex.h"
#include "VectorIndex/PQVectorIndex.h"
#include "VectorIndex/VectorIndexFactory.h"

#include "AssetCompilingManager.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "HAL/ConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HttpManager.h"
#include "HttpModule.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "ShaderCompiler.h"
#include "Containers/Ticker.h"

#include <atomic>

DEFINE_LOG_CATEGORY_STATIC(LogSemanticSearchCommandlet, Log, All);

namespace UE::SemanticSearch::Private
{

/** Pumps the engine systems that indexing callbacks depend on until IsDone returns true. Returns false on timeout. */
static bool PumpEngineUntil(TFunctionRef<bool()> IsDone, int32 TimeoutSeconds)
{
	const double StartTime = FPlatformTime::Seconds();
	const float DeltaTime = 0.05f;

	while (!IsDone())
	{
		if (FPlatformTime::Seconds() - StartTime > static_cast<double>(TimeoutSeconds))
		{
			return false;
		}

		// Drain async asset compilation (static meshes, skeletal meshes, textures) so slow-path
		// renders see fully-built data instead of compiling placeholders.
		FAssetCompilingManager::Get().ProcessAsyncTasks();

		// Drain async shader compilation; CaptureVisuals' SceneCapture2D needs shaders ready.
		if (GShaderCompilingManager)
		{
			GShaderCompilingManager->ProcessAsyncResults(false, false);
		}

		// Tick HTTP so embedding requests complete
		FHttpModule::Get().GetHttpManager().Tick(DeltaTime);

		// Tick async tasks (DDC, FCaptureVisuals callbacks scheduled via FTSTicker, etc.)
		FTSTicker::GetCoreTicker().Tick(DeltaTime);

		// Process game-thread tasks dispatched via AsyncTask(ENamedThreads::GameThread, ...)
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);

		FPlatformProcess::Sleep(DeltaTime);
	}
	return true;
}

/**
 * Writes a shipped index for the assets in an allow list: a text file with one object path per line (for example the
 * assets a cooked editor exposes to its users). Reads captions and embeddings from DDC only, so assets the nightly
 * index did not cache are left out instead of being captioned here.
 */
static int32 ExportShippedIndex(const FString& Params, const FString& OutputPath, int32 TimeoutSeconds)
{
	FString AllowedAssetListPath;
	if (!FParse::Value(*Params, TEXT("-AllowedAssetList="), AllowedAssetListPath))
	{
		UE_LOGF(LogSemanticSearchCommandlet, Error, "-ExportShippedIndex requires -AllowedAssetList=<text file with one object path per line>");
		return 1;
	}
	// Fraction of indexable allowed assets that must have cached data
	float MinCoverage = 0.0f;
	FParse::Value(*Params, TEXT("-MinCoverage="), MinCoverage);
	// Fraction of allowed assets that must exist in this editor's asset registry. Catches a broken list or missing content.
	float MinRegistryCoverage = 0.0f;
	FParse::Value(*Params, TEXT("-MinRegistryCoverage="), MinRegistryCoverage);

	TArray<FString> AllowedLines;
	if (!FFileHelper::LoadFileToStringArray(AllowedLines, *AllowedAssetListPath))
	{
		UE_LOGF(LogSemanticSearchCommandlet, Error, "Failed to read allowed asset list %ls", *AllowedAssetListPath);
		return 1;
	}
	TSet<FSoftObjectPath> AllowedPaths;
	AllowedPaths.Reserve(AllowedLines.Num());
	for (FString& Line : AllowedLines)
	{
		Line.TrimStartAndEndInline();
		if (!Line.IsEmpty())
		{
			AllowedPaths.Add(FSoftObjectPath(Line));
		}
	}
	UE_LOGF(LogSemanticSearchCommandlet, Log, "Loaded %d allowed assets from %ls", AllowedPaths.Num(), *AllowedAssetListPath);

	ISemanticSearchModule& Module = ISemanticSearchModule::Get();
	const TSharedPtr<IEmbeddingProvider> Provider = Module.GetEmbeddingProvider();
	if (!Provider)
	{
		UE_LOGF(LogSemanticSearchCommandlet, Error, "No embedding provider is registered");
		return 1;
	}
	const int32 Dimension = Provider->GetEmbeddingDimension();

	const FString CodebookPath = FHybridSearchIndex::GetCodebookPath(ESemanticSearchIndexType::PQ);
	TArray<uint8> CodebookData;
	if (!FFileHelper::LoadFileToArray(CodebookData, *CodebookPath))
	{
		UE_LOGF(LogSemanticSearchCommandlet, Error, "Failed to read PQ codebook %ls", *CodebookPath);
		return 1;
	}
	const TSharedPtr<IVectorIndex> Codebook = DeserializeCodebook(ESemanticSearchIndexType::PQ, CodebookData, Dimension);
	// The editor only accepts 8-bit codebooks for the shipped codebook path (see CreateShippedVectorIndex).
	if (!Codebook || static_cast<FPQVectorIndex*>(Codebook.Get())->GetNBits() != 8)
	{
		UE_LOGF(LogSemanticSearchCommandlet, Error, "PQ codebook %ls is not an 8-bit codebook for dimension %d", *CodebookPath, Dimension);
		return 1;
	}
	const IQuantizedVectorIndex& Quantizer = *static_cast<const IQuantizedVectorIndex*>(Codebook.Get());

	// Only assets the nightly index covers can have cached data, so apply the same folder filter.
	IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
	const TArray<FString> IndexedPaths = ISemanticSearchModule::GetIndexedPaths();
	TArray<FAssetData> Candidates;
	int32 NumInRegistry = 0;
	int32 NumOutsideIndexedFolders = 0;
	int32 NumUnsupported = 0;
	AssetRegistry.EnumerateAllAssets([&](const FAssetData& Asset)
		{
			if (Asset.IsRedirector() || !AllowedPaths.Contains(Asset.GetSoftObjectPath()))
			{
				return true;
			}
			++NumInRegistry;
			FNameBuilder PackageName(Asset.PackageName);
			if (!ISemanticSearchModule::IsInIndexedFolder(PackageName.ToView(), IndexedPaths))
			{
				++NumOutsideIndexedFolders;
			}
			else if (!FAssetProcessorManager::Get().GetProcessorForAsset(Asset))
			{
				++NumUnsupported;
			}
			else
			{
				Candidates.Add(Asset);
			}
			return true;
		}, UE::AssetRegistry::EEnumerateAssetsFlags::OnlyOnDiskAssets);
	UE_LOGF(LogSemanticSearchCommandlet, Log,
		"Allowed assets: %d listed, %d in the asset registry (%d outside indexed folders, %d with no asset processor), %d to fetch",
		AllowedPaths.Num(), NumInRegistry, NumOutsideIndexedFolders, NumUnsupported, Candidates.Num());

	const float RegistryCoverage = AllowedPaths.IsEmpty() ? 0.0f : static_cast<float>(NumInRegistry) / static_cast<float>(AllowedPaths.Num());
	if (RegistryCoverage < MinRegistryCoverage)
	{
		UE_LOGF(LogSemanticSearchCommandlet, Error, "Only %.1f%% of allowed assets are in the asset registry, below -MinRegistryCoverage=%.1f%%; not writing %ls",
			RegistryCoverage * 100.0f, MinRegistryCoverage * 100.0f, *OutputPath);
		return 1;
	}

	struct FFetchedAsset
	{
		FString ObjectPath;
		TArray<float> Embedding;
		FString Caption;
		TArray<FString> Keywords;
	};
	// Shared so DDC callbacks that land after a timeout don't touch this stack frame.
	struct FFetchState
	{
		FCriticalSection Lock;
		TArray<FFetchedAsset> Fetched;
		std::atomic<int32> NumCompleted = 0;
	};
	const TSharedRef<FFetchState> State = MakeShared<FFetchState>();

	const FAssetIndexingContext Context = FAssetProcessorManager::Get().CaptureIndexingContext();
	FAssetProcessorManager::Get().BatchGetIndexingData(Candidates, Context,
		[State, Dimension](const FAssetData& Asset, FAssetIndexingResult&& Result, FString&& Error, EAssetIndexFailureReason Reason)
		{
			if (Error.IsEmpty() && Result.Embedding.Num() == Dimension)
			{
				FScopeLock Lock(&State->Lock);
				State->Fetched.Add({ Asset.GetObjectPathString(), MoveTemp(Result.Embedding), MoveTemp(Result.Caption), MoveTemp(Result.Keywords) });
			}
			State->NumCompleted.fetch_add(1, std::memory_order_release);
		},
		/*bBuildOnMiss=*/false);

	const int32 NumCandidates = Candidates.Num();
	if (!PumpEngineUntil([&State, NumCandidates]() { return State->NumCompleted.load(std::memory_order_acquire) >= NumCandidates; }, TimeoutSeconds))
	{
		UE_LOGF(LogSemanticSearchCommandlet, Error, "Fetching cached data timed out after %d seconds", TimeoutSeconds);
		FAssetProcessorManager::Get().CancelAllTasks();
		return 1;
	}
	TArray<FFetchedAsset> Fetched;
	{
		FScopeLock Lock(&State->Lock);
		Fetched = MoveTemp(State->Fetched);
	}

	const float Coverage = Candidates.IsEmpty() ? 0.0f : static_cast<float>(Fetched.Num()) / static_cast<float>(Candidates.Num());
	UE_LOGF(LogSemanticSearchCommandlet, Log, "Found cached data for %d of %d indexable assets (%.1f%%), %.1f%% of all allowed assets",
		Fetched.Num(), Candidates.Num(), Coverage * 100.0f,
		AllowedPaths.IsEmpty() ? 0.0f : 100.0f * static_cast<float>(Fetched.Num()) / static_cast<float>(AllowedPaths.Num()));
	if (Fetched.IsEmpty() || Coverage < MinCoverage)
	{
		UE_LOGF(LogSemanticSearchCommandlet, Error, "Cache coverage %.1f%% is below -MinCoverage=%.1f%%; not writing %ls",
			Coverage * 100.0f, MinCoverage * 100.0f, *OutputPath);
		return 1;
	}

	FShippedIndexHeader Header;
	Header.CodebookHash = Quantizer.GetCodebookHash();
	Header.Dimension = Dimension;
	Header.ProviderConfigHash = Provider->GetConfigHash();

	TArray<FShippedIndexRecord> Records;
	Records.Reserve(Fetched.Num());
	for (FFetchedAsset& Asset : Fetched)
	{
		FShippedIndexRecord& Record = Records.AddDefaulted_GetRef();
		Record.ObjectPath = MoveTemp(Asset.ObjectPath);
		Record.Codes = Quantizer.Quantize(Asset.Embedding);
		Record.Caption = MoveTemp(Asset.Caption);
		Record.Keywords = MoveTemp(Asset.Keywords);
	}
	Header.CodeSize = Records[0].Codes.Num();

	if (!WriteShippedIndex(OutputPath, Header, Records))
	{
		UE_LOGF(LogSemanticSearchCommandlet, Error, "Failed to write %ls", *OutputPath);
		return 1;
	}
	UE_LOGF(LogSemanticSearchCommandlet, Log, "Wrote %d assets to %ls", Records.Num(), *OutputPath);
	return 0;
}

/** Appends a CSV field, quoted when it holds a separator, a quote or a line break. */
static void AppendCsvField(FString& Csv, FStringView Field)
{
	bool bQuoted = false;
	for (TCHAR Char : Field)
	{
		bQuoted |= Char == TEXT(',') || Char == TEXT('"') || Char == TEXT('\n') || Char == TEXT('\r');
	}
	if (!bQuoted)
	{
		Csv += Field;
		return;
	}
	Csv.AppendChar(TEXT('"'));
	for (TCHAR Char : Field)
	{
		if (Char == TEXT('"'))
		{
			Csv.AppendChar(TEXT('"'));
		}
		Csv.AppendChar(Char);
	}
	Csv.AppendChar(TEXT('"'));
}

/** Writes the records of a shipped index of the current format to a UTF-8 CSV file, for reviews of what a cooked editor ships. */
static int32 DumpShippedIndex(const FString& IndexPath, const FString& CsvPath)
{
	FShippedIndexHeader Header;
	TArray<FShippedIndexRecord> Records;
	if (!ReadShippedIndex(IndexPath, Header, Records))
	{
		UE_LOGF(LogSemanticSearchCommandlet, Error, "Failed to read shipped index %ls", *IndexPath);
		return 1;
	}
	FString Csv = TEXT("Index,ObjectPath,Caption,KeywordCount,Keywords\r\n");
	for (int32 RecordIndex = 0; RecordIndex < Records.Num(); ++RecordIndex)
	{
		const FShippedIndexRecord& Record = Records[RecordIndex];
		Csv.Appendf(TEXT("%d,"), RecordIndex);
		AppendCsvField(Csv, Record.ObjectPath);
		Csv.AppendChar(TEXT(','));
		AppendCsvField(Csv, Record.Caption);
		Csv.Appendf(TEXT(",%d,"), Record.Keywords.Num());
		AppendCsvField(Csv, FString::Join(Record.Keywords, TEXT(";")));
		Csv += TEXT("\r\n");
	}
	if (!FFileHelper::SaveStringToFile(Csv, *CsvPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		UE_LOGF(LogSemanticSearchCommandlet, Error, "Failed to write %ls", *CsvPath);
		return 1;
	}
	UE_LOGF(LogSemanticSearchCommandlet, Log, "Wrote %d records of %ls to %ls", Records.Num(), *IndexPath, *CsvPath);
	return 0;
}

}

USemanticSearchIndexCommandlet::USemanticSearchIndexCommandlet()
{
	// IsClient=true allocates a real FScene, required for SceneCapture2D / FAssetPreviewScene to
	// render headlessly when the slow path dispatches CaptureVisuals. Caller must additionally pass
	// -AllowCommandletRendering on the command line.
	IsClient = true;
	IsEditor = true;
	IsServer = false;
	LogToConsole = true;

	// Indexing loads every asset, which logs errors from content unrelated to indexing. Main() reports its own failures.
	UseCommandletResultAsExitCode = true;
}

int32 USemanticSearchIndexCommandlet::Main(const FString& Params)
{
	// Reads a file only, so it needs neither the asset registry nor an enabled module
	FString DumpPath;
	if (FParse::Value(*Params, TEXT("-DumpShippedIndex="), DumpPath))
	{
		FString CsvPath = FPaths::ChangeExtension(DumpPath, TEXT("csv"));
		FParse::Value(*Params, TEXT("-Csv="), CsvPath);
		return UE::SemanticSearch::Private::DumpShippedIndex(DumpPath, CsvPath);
	}

	if (!UE::SemanticSearch::ISemanticSearchModule::IsEnabled())
	{
		UE_LOGF(LogSemanticSearchCommandlet, Error, "Semantic search is disabled.");
		return 1;
	}

	using namespace UE::SemanticSearch;

	LogSemanticSearch.SetVerbosity(ELogVerbosity::Verbose);
	LogSemanticSearchCommandlet.SetVerbosity(ELogVerbosity::Verbose);

	// Parse timeout (default 4 hours)
	int32 TimeoutSeconds = 14400;
	FParse::Value(*Params, TEXT("-Timeout="), TimeoutSeconds);

	// Parse -SlowPath=<off|fallback|force>. Default: off (fast-only).
	FString SlowPathArg;
	ESlowPathMode SlowPathMode = ESlowPathMode::Disabled;
	const TCHAR* SlowPathLabel = TEXT("off");
	if (FParse::Value(*Params, TEXT("-SlowPath="), SlowPathArg))
	{
		if (SlowPathArg.Equals(TEXT("fallback"), ESearchCase::IgnoreCase))
		{
			SlowPathMode = ESlowPathMode::Fallback;
			SlowPathLabel = TEXT("fallback");
		}
		else if (SlowPathArg.Equals(TEXT("force"), ESearchCase::IgnoreCase))
		{
			SlowPathMode = ESlowPathMode::Force;
			SlowPathLabel = TEXT("force");
		}
		else if (!SlowPathArg.Equals(TEXT("off"), ESearchCase::IgnoreCase))
		{
			UE_LOGF(LogSemanticSearchCommandlet, Warning, "Unrecognised -SlowPath=%ls; defaulting to off", *SlowPathArg);
		}
	}

	UE_LOGF(LogSemanticSearchCommandlet, Log, "SemanticSearchIndex commandlet starting (timeout=%ds, slowPath=%ls)",
		TimeoutSeconds, SlowPathLabel);

	// 1. Wait for asset registry to finish scanning
	UE_LOGF(LogSemanticSearchCommandlet, Log, "Waiting for asset registry...");
	IAssetRegistry& AssetRegistry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	AssetRegistry.SearchAllAssets(/*bSynchronousSearch=*/true);
	UE_LOGF(LogSemanticSearchCommandlet, Log, "Asset registry loaded");

	FAssetProcessorManager::Get().SetSlowPathMode(SlowPathMode);

	ISemanticSearchModule& Module = ISemanticSearchModule::Get();
	Module.Initialize();

	FString ExportPath;
	if (FParse::Value(*Params, TEXT("-ExportShippedIndex="), ExportPath))
	{
		const int32 Result = UE::SemanticSearch::Private::ExportShippedIndex(Params, ExportPath, TimeoutSeconds);
		FHybridSearchIndex::Get().StopCommandQueue();
		return Result;
	}

	// 2. Kick off full indexing
	Module.Initialize();
	const int32 NumBuildsBefore = UE::SemanticSearch::Private::FSemanticSearchBuildCacheTask::GetNumBuildsStarted();
	Module.IndexAllAssets(/*bForceBuild=*/true);

	// 3. Pump engine systems until indexing completes or timeout
	const double StartTime = FPlatformTime::Seconds();

	UE_LOGF(LogSemanticSearchCommandlet, Log, "Indexing in progress, pumping engine systems...");

	if (!UE::SemanticSearch::Private::PumpEngineUntil([&Module]() { return !Module.IsIndexingInProgress(); }, TimeoutSeconds))
	{
		UE_LOGF(LogSemanticSearchCommandlet, Error, "Indexing timed out after %d seconds", TimeoutSeconds);
		Module.CancelIndexing();
		FHybridSearchIndex::Get().StopCommandQueue();
		return 1;
	}

	const double ElapsedTotal = FPlatformTime::Seconds() - StartTime;

	// Log final stats
	FSemanticSearchIndexStats Stats = FHybridSearchIndex::Get().GetCachedIndexStats();
	// Failures aren't cached, so every failure counted here comes from a build this run rather than a cache hit
	const int32 NumBuilt = UE::SemanticSearch::Private::FSemanticSearchBuildCacheTask::GetNumBuildsStarted() - NumBuildsBefore;
	UE_LOGF(LogSemanticSearchCommandlet, Log, "Indexing complete in %.1fs (vector: %d, BM25: %d, built: %d, failed: %d, preprocessor-rejected: %d)",
		ElapsedTotal, Stats.VectorCount, Stats.BM25Count, NumBuilt, Stats.FailedCount, Stats.PreProcessorFailedCount);

	// 4. Drain the command queue and shut down
	FHybridSearchIndex::Get().StopCommandQueue();

	// Too few builds to judge by a fraction: a handful of bad assets would fail the run
	constexpr int32 MinBuildsForFailureCheck = 100;
	if (NumBuilt >= MinBuildsForFailureCheck && int64(Stats.FailedCount) * 2 > NumBuilt)
	{
		UE_LOGF(LogSemanticSearchCommandlet, Error, "Indexing failed for %d of the %d assets built, more than half", Stats.FailedCount, NumBuilt);
		return 1;
	}
	return 0;
}
