// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetSearchCache.h"
#include "AssetVisibilityFilter.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/Array.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HybridSearchIndex.h"
#include "ISemanticSearchModule.h"
#include "Interfaces/IEmbeddingProvider.h"
#include "Math/NumericLimits.h"
#include "Misc/AutomationTest.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "SemanticSearchModule.h"
#include "Settings/SemanticSearchSettings.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/SoftObjectPath.h"
#include "VectorIndex/FlatVectorIndex.h"
#include "VectorIndex/VectorIndexFactory.h"

#include <atomic>
#include <initializer_list>

namespace UE::SemanticSearch::Private::Tests
{
/**
 * Runs game thread tasks, where index and indexing callbacks complete, until IsDone returns true.
 * Returns false on timeout. Game thread only.
 */
inline bool PumpGameThreadUntil(TFunctionRef<bool()> IsDone, double TimeoutSeconds = 10.0)
{
	check(IsInGameThread());
	const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
	while (!IsDone())
	{
		if (FPlatformTime::Seconds() > Deadline)
		{
			return false;
		}
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		FPlatformProcess::SleepNoStats(0.0005f);
	}
	return true;
}

/** A registered asset from /Engine/BasicShapes (Cube, Cone, Cylinder, Plane, Sphere), or an invalid FAssetData. */
inline FAssetData GetBasicShapeAsset(const TCHAR* ShapeName)
{
	const FString ObjectPath = FString::Printf(TEXT("/Engine/BasicShapes/%s.%s"), ShapeName, ShapeName);
	return IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(ObjectPath), true);
}

/**
 * Returns true, with an info entry, when the editor's visibility rules hide one of the assets, as UEFN's rules hide
 * /Engine. The index never makes a hidden asset resident, so a test that needs the assets resident skips there.
 */
inline bool SkipIfAssetsHidden(FAutomationTestBase& Test, std::initializer_list<FAssetData> Assets)
{
	for (const FAssetData& Asset : Assets)
	{
		if (!ISemanticSearchModule::IsAssetVisible(Asset))
		{
			Test.AddInfo(FString::Printf(TEXT("Skipped: the editor's visibility rules hide the fixture asset %s."), *Asset.GetObjectPathString()));
			return true;
		}
	}
	return false;
}

/** Sets a console variable for the scope, then restores its value and how it was set. Game thread only. */
class FScopedConsoleVariable : public FNoncopyable
{
public:
	FScopedConsoleVariable(const TCHAR* Name, const TCHAR* Value)
		: Variable(IConsoleManager::Get().FindConsoleVariable(Name))
	{
		if (Variable)
		{
			OriginalValue = Variable->GetString();
			OriginalFlags = Variable->GetFlags();
			Set(Value);
		}
	}

	~FScopedConsoleVariable()
	{
		Restore();
	}

	bool IsValid() const
	{
		return Variable != nullptr;
	}

	/** Changes the value again, running the variable's sinks. The original value is still restored. */
	void Set(const TCHAR* Value)
	{
		if (Variable)
		{
			Variable->Set(Value, ECVF_SetByConsole);
			IConsoleManager::Get().CallAllConsoleVariableSinks();
		}
	}

	/** Restores the original value now instead of at the end of the scope. */
	void Restore()
	{
		if (Variable && !bRestored)
		{
			bRestored = true;
			Variable->Set(*OriginalValue, ECVF_SetByConsole);
			Variable->SetFlags(OriginalFlags);
			IConsoleManager::Get().CallAllConsoleVariableSinks();
		}
	}

private:
	IConsoleVariable* Variable = nullptr;
	FString OriginalValue;
	EConsoleVariableFlags OriginalFlags = ECVF_Default;
	bool bRestored = false;
};

/**
 * Provider that completes every request inline on the calling thread, without network access. Rejects requests while
 * the feature is disabled, as IEmbeddingProvider requires. Configure the responses before handing it to the module or
 * to an FAssetIndexingContext; the counters are safe to read from any thread.
 */
class FTestEmbeddingProvider : public IEmbeddingProvider
{
public:
	explicit FTestEmbeddingProvider(int32 InDimension = 2, uint32 InConfigHash = 0x5E57u)
		: Dimension(InDimension)
		, ConfigHash(InConfigHash)
	{
	}

	/** Builds the caption response. Defaults to a fixed caption and keyword. Called on any thread. */
	TFunction<FCaptionResponse(const FCaptionRequest&)> MakeCaption;

	/** Builds the embedding response. Defaults to a unit vector on the first axis. Called on any thread. */
	TFunction<FEmbeddingResponse(FStringView)> MakeEmbedding;

	std::atomic<int32> CaptionRequestCount{0};
	std::atomic<int32> EmbeddingRequestCount{0};
	std::atomic<int32> CancelCount{0};

	virtual int32 GetEmbeddingDimension() const override
	{
		return Dimension;
	}

	virtual uint32 GetConfigHash() const override
	{
		return ConfigHash;
	}

	virtual void GenerateCaptionAsync(FCaptionRequest&& Request, FOnCaptionComplete&& OnComplete, DerivedData::FRequestOwner* RequestOwner) override
	{
		++CaptionRequestCount;
		FCaptionResponse Response;
		if (!ISemanticSearchModule::IsEnabled())
		{
			Response.ErrorMessage = TEXT("Semantic search is disabled.");
		}
		else if (MakeCaption)
		{
			Response = MakeCaption(Request);
		}
		else
		{
			Response.Caption = TEXT("test caption");
			Response.Keywords = {TEXT("test")};
		}
		OnComplete(MoveTemp(Response));
	}

	virtual void GenerateEmbeddingAsync(const FStringView Text, FOnEmbeddingComplete&& OnComplete, DerivedData::FRequestOwner* RequestOwner) override
	{
		++EmbeddingRequestCount;
		FEmbeddingResponse Response;
		if (!ISemanticSearchModule::IsEnabled())
		{
			Response.ErrorMessage = TEXT("Semantic search is disabled.");
		}
		else if (MakeEmbedding)
		{
			Response = MakeEmbedding(Text);
		}
		else
		{
			Response.Embedding.SetNumZeroed(Dimension);
			Response.Embedding[0] = 1.0f;
		}
		OnComplete(MoveTemp(Response));
	}

	virtual void CancelAllPendingRequests() override
	{
		++CancelCount;
	}

private:
	int32 Dimension;
	uint32 ConfigHash;
};

/** Makes the module use Provider for the scope, then puts the original provider object back. Game thread only. */
class FScopedModuleEmbeddingProvider : public FNoncopyable
{
public:
	explicit FScopedModuleEmbeddingProvider(TSharedRef<IEmbeddingProvider> Provider)
		: Original(FSemanticSearchModule::Get().GetRegisteredEmbeddingProvider())
	{
		FSemanticSearchModule::Get().RestoreEmbeddingProviderForTesting(MoveTemp(Provider));
	}

	~FScopedModuleEmbeddingProvider()
	{
		if (FSemanticSearchModule* Module = FSemanticSearchModule::GetIfLoaded())
		{
			Module->RestoreEmbeddingProviderForTesting(MoveTemp(Original));
		}
	}

private:
	TSharedPtr<IEmbeddingProvider> Original;
};

/**
 * Enables the feature with hybrid search on and startup auto-indexing off, and replaces the index with an empty Flat
 * index of the given dimension backed by a temporary cache file. On destruction, disables the feature, unloads the
 * fixture, deletes its file and restores the settings and feature state, which reloads the previous index if it was
 * enabled. While it exists, index type changes never save the settings (SetSettingsSaveSuppressedForTesting). Declare
 * other scoped overrides after the fixture so they are undone first. Game thread only.
 */
class FScopedSemanticSearchIndexFixture : public FNoncopyable
{
public:
	explicit FScopedSemanticSearchIndexFixture(FAutomationTestBase& InTest, int32 InDimension = 2)
		: Test(InTest)
		, Dimension(InDimension)
	{
		USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
		bOriginalAutoIndexCached = Settings->bAutoIndexCachedOnStartup;
		bOriginalAutoIndexUncached = Settings->bAutoIndexUncachedOnStartup;
		bOriginalHybrid = Settings->bEnableHybridSearch;
		OriginalIndexType = Settings->IndexType;
		Settings->bAutoIndexCachedOnStartup = false;
		Settings->bAutoIndexUncachedOnStartup = false;
		Settings->bEnableHybridSearch = true;
		// Enabling loads ModuleIndexPath, which only accepts a cache of the preferred type.
		Settings->IndexType = ESemanticSearchIndexType::Flat;
		const FString Folder = FPaths::ProjectIntermediateDir() / TEXT("SemanticSearchTests");
		const FString Name = FGuid::NewGuid().ToString();
		Path = Folder / (Name + TEXT(".cache"));
		// The module may rebuild its cache for the provider's dimension, so it gets its own file.
		ModuleIndexPath = Folder / (Name + TEXT(".module.cache"));
		FAssetSearchCachePolicy Policy;
		Policy.IndexType = static_cast<uint8>(ESemanticSearchIndexType::Flat);
		Policy.Dimension = Dimension;
		Policy.VectorBytes = Dimension * sizeof(float);
		bReady = true;
		for (const FString& CachePath : {Path, ModuleIndexPath})
		{
			FAssetSearchCache Cache;
			Cache.Create(CachePath, Policy);
			bReady &= Cache.Save(CachePath);
		}
		FSemanticSearchModule::SetSavedIndexPathForTesting(ModuleIndexPath);
		FSemanticSearchModule::SetSettingsSaveSuppressedForTesting(true);
		Enabled.Emplace(TEXT("SemanticSearch.Enabled"), TEXT("1"));
		ISemanticSearchModule::Get().Initialize();

		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		bReady = bReady && Index.Unload();
		const FFlatVectorIndex Expected(Dimension);
		bReady = bReady && Index.LoadFromFile(Path, &Expected);
		if (bReady)
		{
			Index.StartCommandQueue();
			Index.SetAssetVisibilityFilter(ISemanticSearchModule::GetAssetVisibilityFilter());
			bReady = PumpGameThreadUntil([&Index]() { return !Index.GetCachedIndexStats().bIsLoading; });
		}
		Test.TestTrue(TEXT("The test index fixture loads"), bReady);
	}

	~FScopedSemanticSearchIndexFixture()
	{
		Enabled->Set(TEXT("0"));
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		Index.Unload();
		// Loading another cache waits for the retired save, so the fixture file can be deleted.
		Index.LoadFromFile(FString());
		FSemanticSearchModule::SetSavedIndexPathForTesting(FString());
		USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
		Settings->bAutoIndexCachedOnStartup = bOriginalAutoIndexCached;
		Settings->bAutoIndexUncachedOnStartup = bOriginalAutoIndexUncached;
		Settings->bEnableHybridSearch = bOriginalHybrid;
		Settings->IndexType = OriginalIndexType;
		Enabled.Reset();
		IFileManager::Get().Delete(*Path);
		IFileManager::Get().Delete(*ModuleIndexPath);
		// Last, because restoring the feature state above can initialize the module, which may persist a Flat fallback.
		FSemanticSearchModule::SetSettingsSaveSuppressedForTesting(false);
	}

	bool IsReady() const
	{
		return bReady;
	}

	int32 GetDimension() const
	{
		return Dimension;
	}

	const FString& GetCachePath() const
	{
		return Path;
	}

	FHybridSearchIndex& GetIndex() const
	{
		return FHybridSearchIndex::Get();
	}

	/**
	 * Makes the fixture index keep every asset resident, as in an editor without visibility rules, so a test can use
	 * /Engine assets where the editor's rules hide them (UEFN). Only the index's copy changes: IsAssetVisible and
	 * module-side indexing keep the editor's rules, and the module pushes its own copy again when the rules change.
	 * The fixture's teardown unloads the index, which drops it. Call it before adding or mounting anything. Game thread only.
	 */
	void ShowAllAssets() const
	{
		FHybridSearchIndex::Get().SetAssetVisibilityFilter(MakeShared<FAssetVisibilityFilter>());
	}

	/** Queues an add for the current index generation. Assets must be registered, e.g. GetBasicShapeAsset. */
	void Add(const FAssetData& Asset, TArray<float> Embedding, FString Caption, TArray<FString> Keywords = {}) const
	{
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		Index.Add(Asset, MoveTemp(Embedding), MoveTemp(Caption), MoveTemp(Keywords), Index.GetIndexId());
	}

	/**
	 * Waits until the index's consumer has applied the mutations queued so far, up to one batch (256). A batch answers
	 * its queries before it applies its mutations, and posts ContainsAsync answers once it stops taking queries, so the
	 * second query, sent after the first answer arrived, is answered by a later batch.
	 */
	bool Flush() const
	{
		for (int32 Round = 0; Round < 2; ++Round)
		{
			const TSharedRef<std::atomic<bool>> bAnswered = MakeShared<std::atomic<bool>>(false);
			FHybridSearchIndex::Get().ContainsAsync({}, [bAnswered](TSet<int64>&&)
			{
				*bAnswered = true;
			});
			if (!PumpGameThreadUntil([bAnswered]() { return bAnswered->load(); }))
			{
				return false;
			}
		}
		return true;
	}

	/** Waits until the cached stats report VectorCount resident vectors. */
	bool WaitForVectorCount(int32 VectorCount) const
	{
		return PumpGameThreadUntil([VectorCount]() { return FHybridSearchIndex::Get().GetCachedIndexStats().VectorCount == VectorCount; });
	}

	/** Runs FHybridSearchIndex::SearchAsync and waits for its results. Unset on timeout. */
	TOptional<TArray<FHybridSearchResult>> Search(
		FString QueryText,
		TArray<float> QueryEmbedding,
		int32 K,
		TArray<int64> IDFilter = {},
		float DistanceCutoff = TNumericLimits<float>::Max()) const
	{
		const TSharedRef<TOptional<TArray<FHybridSearchResult>>> Results = MakeShared<TOptional<TArray<FHybridSearchResult>>>();
		FHybridSearchIndex::Get().SearchAsync(MoveTemp(QueryText), MoveTemp(QueryEmbedding), K, MoveTemp(IDFilter), DistanceCutoff,
			[Results](TArray<FHybridSearchResult>&& Found)
			{
				Results->Emplace(MoveTemp(Found));
			});
		if (!PumpGameThreadUntil([Results]() { return Results->IsSet(); }))
		{
			Test.AddError(TEXT("Search did not complete."));
		}
		return *Results;
	}

private:
	FAutomationTestBase& Test;
	int32 Dimension;
	FString Path;
	FString ModuleIndexPath;
	bool bReady = false;
	bool bOriginalAutoIndexCached = false;
	bool bOriginalAutoIndexUncached = false;
	bool bOriginalHybrid = true;
	ESemanticSearchIndexType OriginalIndexType = ESemanticSearchIndexType::Flat;
	TOptional<FScopedConsoleVariable> Enabled;
};

/**
 * Holds the index's consumer inside a QuantizeAsync callback, so commands queued while it is held run in its batch.
 * The consumer continues on Release, on destruction, or after the AutoReleaseSeconds given to Park, so a test bug
 * can't hang the editor. Declare it after FScopedSemanticSearchIndexFixture, so it is released before the fixture
 * unloads. Game thread only.
 */
class FScopedParkedIndexConsumer : public FNoncopyable
{
public:
	~FScopedParkedIndexConsumer()
	{
		Release();
	}

	/** Queues the holding callback and waits until the consumer runs it. Returns false if it never did. */
	bool Park(double AutoReleaseSeconds = 5.0)
	{
		check(IsInGameThread());
		FHybridSearchIndex::Get().QuantizeAsync({1.0f, 0.0f}, [State = State, AutoReleaseSeconds](TArray<uint8>&&, bool)
		{
			// Unload answers a queued quantize on the game thread, which is the only thread that can release it.
			if (IsInGameThread())
			{
				return;
			}
			State->bParked = true;
			const double Deadline = FPlatformTime::Seconds() + AutoReleaseSeconds;
			while (!State->bReleased && FPlatformTime::Seconds() < Deadline)
			{
				FPlatformProcess::SleepNoStats(0.0005f);
			}
			State->bTimedOut = !State->bReleased;
			State->bReturned = true;
		});
		return PumpGameThreadUntil([this]() { return State->bParked.load(); });
	}

	/** Lets the consumer continue. */
	void Release()
	{
		State->bReleased = true;
	}

	/** True once the holding callback has returned to the consumer's batch. */
	bool HasReturned() const
	{
		return State->bReturned;
	}

	/** True if the consumer continued because AutoReleaseSeconds passed, not because of Release. */
	bool TimedOut() const
	{
		return State->bTimedOut;
	}

private:
	struct FState
	{
		std::atomic<bool> bParked{false};
		std::atomic<bool> bReleased{false};
		std::atomic<bool> bReturned{false};
		std::atomic<bool> bTimedOut{false};
	};
	// Shared with the callback, which can run after this object is gone.
	TSharedRef<FState, ESPMode::ThreadSafe> State = MakeShared<FState, ESPMode::ThreadSafe>();
};

/** A one-subquantizer, 4-bit PQ codebook for 2-dimensional vectors whose centroid K is (K, 0). */
inline TArray<uint8> MakeTestPQCodebook()
{
	constexpr uint64 Dimension = 2;
	constexpr uint64 NumSubquantizers = 1;
	constexpr uint64 NBits = 4;
	constexpr uint64 NumCentroids = uint64(1) << NBits;
	// The layout DeserializeCodebook documents: d, M, nbits and the centroid count as 64-bit values, then the centroids.
	const uint64 Header[4] = {Dimension, NumSubquantizers, NBits, Dimension * NumCentroids};
	TArray<float> Centroids;
	for (uint64 Code = 0; Code < NumCentroids; ++Code)
	{
		Centroids.Add(static_cast<float>(Code));
		Centroids.Add(0.0f);
	}

	TArray<uint8> Data;
	Data.Append(reinterpret_cast<const uint8*>(Header), sizeof(Header));
	Data.Append(reinterpret_cast<const uint8*>(Centroids.GetData()), Centroids.Num() * sizeof(float));
	return Data;
}

/**
 * Makes FHybridSearchIndex::GetCodebookPath point into a new folder under Intermediate/SemanticSearchTests for the scope,
 * then deletes the folder. Declare it after FScopedSemanticSearchIndexFixture, so it is undone before the fixture
 * initializes the module again, and wait for any switch or retrain it starts to finish. Game thread only.
 */
class FScopedCodebookDirectoryForTesting : public FNoncopyable
{
public:
	FScopedCodebookDirectoryForTesting()
		: Directory(FPaths::ProjectIntermediateDir() / TEXT("SemanticSearchTests") / FGuid::NewGuid().ToString())
	{
		FHybridSearchIndex::SetCodebookDirectoryForTesting(Directory);
	}

	~FScopedCodebookDirectoryForTesting()
	{
		FHybridSearchIndex::SetCodebookDirectoryForTesting(FString());
		IFileManager::Get().DeleteDirectory(*Directory, /*RequireExists=*/false, /*Tree=*/true);
	}

	/** Writes Codebook where GetCodebookPath(PQ) points now. */
	bool WritePQCodebook(const TArray<uint8>& Codebook) const
	{
		return FFileHelper::SaveArrayToFile(Codebook, *FHybridSearchIndex::GetCodebookPath(ESemanticSearchIndexType::PQ));
	}

private:
	FString Directory;
};

/**
 * Records the modification times of the user's settings config and of the project's Config/SemanticSearch PQ codebook,
 * so a test can check that it wrote neither.
 */
class FSettingsFilesSnapshot
{
public:
	FSettingsFilesSnapshot()
		: ConfigPath(USemanticSearchSettings::Get()->GetClass()->GetConfigName())
		, CodebookPath(FPaths::ProjectConfigDir() / TEXT("SemanticSearch") / GetCodebookFilename(ESemanticSearchIndexType::PQ))
		, ConfigTime(IFileManager::Get().GetTimeStamp(*ConfigPath))
		, CodebookTime(IFileManager::Get().GetTimeStamp(*CodebookPath))
	{
	}

	void TestUnchanged(FAutomationTestBase& Test) const
	{
		Test.TestEqual(TEXT("The settings are never saved to the user's config"), IFileManager::Get().GetTimeStamp(*ConfigPath), ConfigTime);
		Test.TestEqual(TEXT("The project's Config/SemanticSearch codebook is never written"), IFileManager::Get().GetTimeStamp(*CodebookPath), CodebookTime);
	}

private:
	FString ConfigPath;
	FString CodebookPath;
	FDateTime ConfigTime;
	FDateTime CodebookTime;
};
}

#endif // WITH_DEV_AUTOMATION_TESTS
