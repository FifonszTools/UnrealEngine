// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetProcessorManager.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Async/Async.h"
#include "ISemanticSearchModule.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeRWLock.h"
#include "Misc/ScopeLock.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "SemanticSearchDerivedDataBuilder.h"
#include "DerivedDataRequestTypes.h"
#include "SemanticSearchModule.h"
#include "ShippedSearchIndex.h"
#include "UObject/Class.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "UObject/NameTypes.h"

#include <atomic>

namespace UE::SemanticSearch
{
	// Bounds DDC request sizes to avoid Zen timeouts. Does not bound memory: each batch's entries
	// stay alive until all of its DDC responses arrive.
	constexpr int32 MaxDDCBatchSize = 5000;

	FAssetProcessorManager& FAssetProcessorManager::Get()
	{
		static FAssetProcessorManager ManagerSingleton;
		return ManagerSingleton;
	}

	FAssetProcessorManager::FAssetProcessorManager()
	{
		OnObjectsReinstancedHandle = FCoreUObjectDelegates::OnObjectsReinstanced.AddRaw(this, &FAssetProcessorManager::OnObjectsReinstanced);
		OnModuleUnloadedHandle = FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.AddRaw(this, &FAssetProcessorManager::OnModuleUnloaded);
		OnHotReloadCompleteHandle = FCoreUObjectDelegates::ReloadReinstancingCompleteDelegate.AddRaw(this, &FAssetProcessorManager::OnHotReloadComplete);
	}

	FAssetProcessorManager::~FAssetProcessorManager()
	{
		FCoreUObjectDelegates::OnObjectsReinstanced.Remove(OnObjectsReinstancedHandle);
		FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Remove(OnModuleUnloadedHandle);
		FCoreUObjectDelegates::ReloadReinstancingCompleteDelegate.Remove(OnHotReloadCompleteHandle);
	}

	TSharedPtr<IAssetProcessor> FAssetProcessorManager::GetProcessorForAsset(const FAssetData& InAssetData) const
	{
		{
			FReadScopeLock ReadLock(AssetTypeToProcessorLock);
			if (const TSharedPtr<IAssetProcessor>* Ptr = AssetTypeToProcessor.Find(InAssetData.AssetClassPath))
			{
				return *Ptr;
			}
		}

		// Subclasses the asset registry did not know when their root registered (classes of modules loaded later,
		// Blueprint classes created since) resolve to their nearest ancestor that handles derived classes.
		// The asset registry is queried without holding the lock, as PopulateChildClassesCache does.
		IAssetRegistry* AssetRegistry = IAssetRegistry::Get();
		TArray<FTopLevelAssetPath> AncestorClassPaths;
		if (!AssetRegistry || !AssetRegistry->GetAncestorClassNames(InAssetData.AssetClassPath, AncestorClassPaths))
		{
			// Not cached: the class may resolve once the asset registry knows it.
			return nullptr;
		}

		FWriteScopeLock WriteLock(AssetTypeToProcessorLock);
		if (const TSharedPtr<IAssetProcessor>* Ptr = AssetTypeToProcessor.Find(InAssetData.AssetClassPath))
		{
			return *Ptr;
		}

		TSharedPtr<IAssetProcessor> Processor;
		for (const FTopLevelAssetPath& AncestorClassPath : AncestorClassPaths)
		{
			const TSharedPtr<IAssetProcessor>* AncestorProcessor = AssetTypeToProcessor.Find(AncestorClassPath);
			if (AncestorProcessor && *AncestorProcessor && (*AncestorProcessor)->SupportDerivedClasses())
			{
				Processor = *AncestorProcessor;
				break;
			}
		}

		// Misses are cached as null entries, which every other query skips. Registering a processor for an ancestor
		// replaces them, since PopulateChildClassesCache visits every subclass the asset registry knows.
		AssetTypeToProcessor.Add(InAssetData.AssetClassPath, Processor);
		return Processor;
	}

	TSet<FName> FAssetProcessorManager::GetSupportedClassNames() const
	{
		FReadScopeLock ReadLock(AssetTypeToProcessorLock);
		TSet<FName> Out;
		Out.Reserve(AssetTypeToProcessor.Num());
		for (const TPair<FTopLevelAssetPath, TSharedPtr<IAssetProcessor>>& Pair : AssetTypeToProcessor)
		{
			if (Pair.Value)
			{
				Out.Add(Pair.Key.GetAssetName());
			}
		}
		return Out;
	}

	TArray<TPair<UClass*, bool>> FAssetProcessorManager::GetSupportedRootClasses() const
	{
		check(IsInGameThread());
		TArray<TPair<UClass*, bool>> Out;
		FReadScopeLock ReadLock(AssetTypeToProcessorLock);
		Out.Reserve(AssetTypeToProcessor.Num());
		for (const TPair<FTopLevelAssetPath, TSharedPtr<IAssetProcessor>>& Pair : AssetTypeToProcessor)
		{
			if (!Pair.Value)
			{
				continue;
			}

			// Derived-class entries share the root's processor but are keyed by the subclass path;
			// only entries keyed by the processor's own supported class are root registrations.
			UClass& RootClass = Pair.Value->GetSupportedClass();
			if (RootClass.GetClassPathName() != Pair.Key)
			{
				continue;
			}

			Out.Emplace(&RootClass, Pair.Value->SupportDerivedClasses());
		}
		return Out;
	}

	void FAssetProcessorManager::GetSupportedAssetCountAsync(TUniqueFunction<void(int32)>&& OnComplete) const
	{
		check(IsInGameThread());
		TArray<FString> IndexedPaths = ISemanticSearchModule::GetIndexedPaths();
		AsyncTask(ENamedThreads::AnyBackgroundThreadNormalTask,
			[this, IndexedPaths = MoveTemp(IndexedPaths), OnComplete = MoveTemp(OnComplete)]() mutable
			{
				const int32 Count = ComputeSupportedAssetCount(IndexedPaths);
				AsyncTask(ENamedThreads::GameThread, [Count, OnComplete = MoveTemp(OnComplete)]() mutable
				{
					OnComplete(Count);
				});
			});
	}

	void FAssetProcessorManager::ClearBuildCache()
	{
		CancelAllTasks();
	}

	void FAssetProcessorManager::SetSlowPathMode(ESlowPathMode InMode)
	{
		check(IsInGameThread());
		SlowPathMode = InMode;
	}

	FARFilter FAssetProcessorManager::MakeSupportedAssetFilter() const
	{
		FARFilter Filter;

		// Collect all unique class paths that have a processor entry.
		// Derived classes are pre-populated by PopulateChildClassesCache.
		{
			FReadScopeLock ReadLock(AssetTypeToProcessorLock);
			Filter.ClassPaths.Reserve(AssetTypeToProcessor.Num());
			for (const auto& Pair : AssetTypeToProcessor)
			{
				if (Pair.Value)
				{
					Filter.ClassPaths.Add(Pair.Key);
				}
			}
		}

		Filter.bRecursiveClasses = false;
		// Must stay true: enumerating with this filter off the game thread otherwise takes the
		// in-memory path, which asserts. Unsaved assets are excluded as a result, which is correct
		// here anyway — GenerateAssetHash cannot key an asset with no saved package data.
		Filter.bIncludeOnlyOnDiskAssets = true;
		return Filter;
	}

	int32 FAssetProcessorManager::ComputeSupportedAssetCount(TConstArrayView<FString> IndexedPaths) const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(SemanticSearch::ComputeSupportedAssetCount);

		const FARFilter Filter = MakeSupportedAssetFilter();
		if (Filter.ClassPaths.IsEmpty())
		{
			return 0;
		}

		int32 Total = 0;
		IAssetRegistry::GetChecked().EnumerateAssets(Filter,
			[&Total, IndexedPaths](const FAssetData& Asset)
			{
				const FNameBuilder PackageName(Asset.PackageName);
				// The mount check is done here instead of by the asset registry, which would run it on every asset
				// while holding the read lock that the game thread's asset registry tick waits on.
				if (!Asset.IsRedirector() && ISemanticSearchModule::IsInIndexedFolder(PackageName.ToView(), IndexedPaths)
					&& FPackageName::IsValidPath(PackageName.ToView()))
				{
					++Total;
				}
				return true;
			}, UE::AssetRegistry::EEnumerateAssetsFlags::AllowUnmountedPaths);

		return Total;
	}

	FAssetIndexingContext FAssetProcessorManager::CaptureIndexingContext() const
	{
		check(IsInGameThread());
		FAssetIndexingContext Context;
		Context.EmbeddingProvider = ISemanticSearchModule::Get().GetEmbeddingProvider();
		Context.ProviderConfigHash = Context.EmbeddingProvider ? Context.EmbeddingProvider->GetConfigHash() : 0;
		Context.SubmissionGeneration = SubmissionGeneration->load(std::memory_order_relaxed);
		Context.CurrentGeneration = SubmissionGeneration;
		Context.SlowPathMode = SlowPathMode;
		return Context;
	}

	bool FAssetProcessorManager::IsIndexingContextCurrent(const FAssetIndexingContext& Context) const
	{
		return Context.EmbeddingProvider && Context.CurrentGeneration == SubmissionGeneration && !Context.IsCanceled();
	}

	void FAssetProcessorManager::CancelAllTasks()
	{
		check(IsInGameThread());
		TMap<DerivedData::FCacheKey, TSharedRef<Private::FSemanticSearchBuildCacheTask>> Tasks;
		TArray<TWeakPtr<DerivedData::FRequestOwner>> Owners;
		{
			FScopeLock Lock(&SubmissionLock);
			++*SubmissionGeneration;
			Tasks = MoveTemp(BuildsJobs);
			Owners = MoveTemp(BatchRequestOwners);
		}
		CancellationTasks.RemoveAll([](const FGraphEventRef& Task)
		{
			return Task->IsComplete();
		});
		if (Tasks.IsEmpty() && Owners.IsEmpty())
		{
			return;
		}
		// Owner cancellation waits for DDC/HTTP callbacks. Destruction of the detached cache can also be expensive.
		CancellationTasks.Add(FFunctionGraphTask::CreateAndDispatchWhenReady(
			[Tasks = MoveTemp(Tasks), Owners = MoveTemp(Owners)]() mutable
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(SemanticSearch_CancelIndexingRequests);
				for (const TPair<DerivedData::FCacheKey, TSharedRef<Private::FSemanticSearchBuildCacheTask>>& Pair : Tasks)
				{
					Pair.Value->KeepAlive();
					Pair.Value->Cancel();
				}
				for (const TWeakPtr<DerivedData::FRequestOwner>& WeakOwner : Owners)
				{
					if (TSharedPtr<DerivedData::FRequestOwner> Owner = WeakOwner.Pin())
					{
						Owner->Cancel();
					}
				}
				Tasks.Empty();
				Owners.Empty();
			}, TStatId(), nullptr, ENamedThreads::AnyBackgroundThreadNormalTask));
	}

	void FAssetProcessorManager::WaitForCancellation()
	{
		check(IsInGameThread());
		FTaskGraphInterface::Get().WaitUntilTasksComplete(CancellationTasks, ENamedThreads::GameThread);
		CancellationTasks.Empty();
	}

	TSharedPtr<DerivedData::FRequestOwner> FAssetProcessorManager::CreateBatchRequestOwner(const FAssetIndexingContext& Context)
	{
		FScopeLock Lock(&SubmissionLock);
		if (!IsIndexingContextCurrent(Context))
		{
			return nullptr;
		}
		BatchRequestOwners.RemoveAll([](const TWeakPtr<DerivedData::FRequestOwner>& Owner)
		{
			return !Owner.IsValid();
		});
		TSharedRef<DerivedData::FRequestOwner> Owner = MakeShared<DerivedData::FRequestOwner>(DerivedData::EPriority::Low);
		Owner->KeepAlive();
		BatchRequestOwners.Add(Owner);
		return Owner;
	}

	TSharedPtr<Private::FSemanticSearchBuildCacheTask> FAssetProcessorManager::FindOrCreateTask(
		const FAssetData& Asset,
		const TSharedRef<IAssetProcessor>& Processor,
		const DerivedData::FCacheKey& CacheKey,
		const FAssetIndexingContext& Context)
	{
		FScopeLock Lock(&SubmissionLock);
		if (!IsIndexingContextCurrent(Context))
		{
			return nullptr;
		}
		if (const TSharedRef<Private::FSemanticSearchBuildCacheTask>* Task = BuildsJobs.Find(CacheKey))
		{
			return *Task;
		}
		TSharedRef<Private::FSemanticSearchBuildCacheTask> Task =
			Private::FSemanticSearchBuildCacheTask::Create(Asset, Processor, DerivedData::FCacheKey(CacheKey), Context).ToSharedRef();
		BuildsJobs.Add(CacheKey, Task);
		return Task;
	}

	bool FAssetProcessorManager::GetOrCreateTask(
		const FAssetData& InAssetData,
		const FAssetIndexingContext& Context,
		TFunctionRef<void(const TSharedRef<Private::FSemanticSearchBuildCacheTask>&)> InApply)
	{
		if (!ISemanticSearchModule::IsEnabled())
		{
			UE_LOGF(LogSemanticSearch, Warning, "Indexing data request rejected: semantic search is disabled.");
			return false;
		}

		if (!IsIndexingContextCurrent(Context))
		{
			return false;
		}

		TSharedPtr<IAssetProcessor> AssetProcessor = GetProcessorForAsset(InAssetData);
		if (!AssetProcessor)
		{
			return false;
		}

		DerivedData::FCacheKey CacheKey = Private::FSemanticSearchBuildCacheTask::GenerateCacheKey(InAssetData, AssetProcessor.ToSharedRef(), Context);
		if (CacheKey == DerivedData::FCacheKey::Empty)
		{
			return false;
		}

		TSharedPtr<Private::FSemanticSearchBuildCacheTask> Task = FindOrCreateTask(InAssetData, AssetProcessor.ToSharedRef(), CacheKey, Context);
		if (!Task)
		{
			return false;
		}
		InApply(Task.ToSharedRef());

		return true;
	}

	bool FAssetProcessorManager::GetCaptionData(
		const FAssetData& InAssetData,
		const FAssetIndexingContext& Context,
		TUniqueFunction<void(FAssetCaptionResult&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable)
	{
		// A shipped asset shows the caption its shipped record was built from. Cooked assets can't be captioned locally.
		// A request GetOrCreateTask would reject skips this, so it is still rejected without a callback.
		FAssetCaptionResult ShippedResult;
		if (ISemanticSearchModule::IsEnabled() && IsIndexingContextCurrent(Context)
			&& Private::TryGetShippedCaption(InAssetData, ShippedResult.Caption, ShippedResult.Keywords))
		{
			InOnDataAvailable(MoveTemp(ShippedResult), FString(), EAssetIndexFailureReason::None);
			return true;
		}

		return GetOrCreateTask(InAssetData, Context, [&InOnDataAvailable](const TSharedRef<Private::FSemanticSearchBuildCacheTask>& Task)
		{
			Task->GetCaptionData([OnDataAvailable = MoveTemp(InOnDataAvailable)](Private::FCaptionDerivedData&& CaptionData, FString&& ErrorMessage, EAssetIndexFailureReason Reason) mutable
			{
				FAssetCaptionResult Result;
				Result.Caption   = MoveTemp(CaptionData.Caption);
				Result.Keywords  = MoveTemp(CaptionData.Keywords);
				OnDataAvailable(MoveTemp(Result), MoveTemp(ErrorMessage), Reason);
			});
		});
	}

	bool FAssetProcessorManager::GetQuantizedEmbeddingData(
		const FAssetData& InAssetData,
		const FAssetIndexingContext& Context,
		const FIoHash& CodebookHash,
		TUniqueFunction<void(FAssetQuantizedEmbeddingResult&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable,
		bool bBuildOnMiss)
	{
		return GetOrCreateTask(InAssetData, Context, [&InOnDataAvailable, &CodebookHash, bBuildOnMiss](const TSharedRef<Private::FSemanticSearchBuildCacheTask>& Task)
		{
			Task->GetQuantizedEmbeddingData(CodebookHash,
				[OnDataAvailable = MoveTemp(InOnDataAvailable)](Private::FQuantizedEmbeddingDerivedData&& QuantizedData, FString&& ErrorMessage, EAssetIndexFailureReason Reason) mutable
				{
					FAssetQuantizedEmbeddingResult Result;
					Result.QuantizedCodes = MoveTemp(QuantizedData.QuantizedEmbedding);
					OnDataAvailable(MoveTemp(Result), MoveTemp(ErrorMessage), Reason);
				}, bBuildOnMiss);
		});
	}

	bool FAssetProcessorManager::GetEmbeddingData(
		const FAssetData& InAssetData,
		const FAssetIndexingContext& Context,
		TUniqueFunction<void(FAssetEmbeddingResult&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable,
		bool bBuildOnMiss)
	{
		return GetOrCreateTask(InAssetData, Context, [&InOnDataAvailable, bBuildOnMiss](const TSharedRef<Private::FSemanticSearchBuildCacheTask>& Task)
		{
			Task->GetEmbeddingData([OnDataAvailable = MoveTemp(InOnDataAvailable)](Private::FEmbeddingDerivedData&& EmbeddingData, FString&& ErrorMessage, EAssetIndexFailureReason Reason) mutable
			{
				FAssetEmbeddingResult Result;
				Result.Embedding = MoveTemp(EmbeddingData.Embedding);
				OnDataAvailable(MoveTemp(Result), MoveTemp(ErrorMessage), Reason);
			}, bBuildOnMiss);
		});
	}

	/**
	 * Shared completion tracker for combined indexing data fetches.
	 * Holds partial results from caption and embedding/quantized callbacks,
	 * fires the final callback when both have completed.
	 */
	struct FIndexingDataTracker
	{
		TUniqueFunction<void(FAssetIndexingResult&&, FString&&, EAssetIndexFailureReason)> Callback;
		FCriticalSection Lock;
		FAssetIndexingResult Result;
		FString Error;
		EAssetIndexFailureReason Reason = EAssetIndexFailureReason::None;
		std::atomic<int32> CompletedCount{0};

		explicit FIndexingDataTracker(TUniqueFunction<void(FAssetIndexingResult&&, FString&&, EAssetIndexFailureReason)>&& InCallback)
			: Callback(MoveTemp(InCallback)) {}

		void OnCaptionComplete(FAssetCaptionResult&& InCaption, FString&& InError, EAssetIndexFailureReason InReason)
		{
			{
				FScopeLock ScopeLock(&Lock);
				Result.Caption = MoveTemp(InCaption.Caption);
				Result.Keywords = MoveTemp(InCaption.Keywords);
				if (!InError.IsEmpty() && Error.IsEmpty()) { Error = MoveTemp(InError); Reason = InReason; }
			}
			TryFireCallback();
		}

		void OnEmbeddingComplete(FAssetEmbeddingResult&& InEmbedding, FString&& InError, EAssetIndexFailureReason InReason)
		{
			{
				FScopeLock ScopeLock(&Lock);
				Result.Embedding = MoveTemp(InEmbedding.Embedding);
				if (!InError.IsEmpty() && Error.IsEmpty()) { Error = MoveTemp(InError); Reason = InReason; }
			}
			TryFireCallback();
		}

		void OnQuantizedComplete(FAssetQuantizedEmbeddingResult&& InQuantized, FString&& InError, EAssetIndexFailureReason InReason)
		{
			{
				FScopeLock ScopeLock(&Lock);
				Result.QuantizedCodes = MoveTemp(InQuantized.QuantizedCodes);
				if (!InError.IsEmpty() && Error.IsEmpty()) { Error = MoveTemp(InError); Reason = InReason; }
			}
			TryFireCallback();
		}

	private:
		void TryFireCallback()
		{
			if (CompletedCount.fetch_add(1, std::memory_order_acq_rel) == 1)
			{
				Callback(MoveTemp(Result), MoveTemp(Error), Reason);
			}
		}
	};

	bool FAssetProcessorManager::GetIndexingData(
		const FAssetData& InAssetData,
		const FAssetIndexingContext& Context,
		TUniqueFunction<void(FAssetIndexingResult&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable,
		bool bBuildOnMiss)
	{
		return GetOrCreateTask(InAssetData, Context,
			[&InOnDataAvailable, bBuildOnMiss](const TSharedRef<Private::FSemanticSearchBuildCacheTask>& Task)
			{
				Task->GetRecordData(
					[OnDataAvailable = MoveTemp(InOnDataAvailable)](
						Private::FEmbeddingDerivedData&& EmbeddingData,
						Private::FCaptionDerivedData&& CaptionData,
						FString&& ErrorMessage,
						EAssetIndexFailureReason Reason) mutable
					{
						FAssetIndexingResult Result;
						Result.Caption = MoveTemp(CaptionData.Caption);
						Result.Keywords = MoveTemp(CaptionData.Keywords);
						Result.Embedding = MoveTemp(EmbeddingData.Embedding);
						OnDataAvailable(MoveTemp(Result), MoveTemp(ErrorMessage), Reason);
					}, bBuildOnMiss);
			});
	}

	bool FAssetProcessorManager::GetQuantizedIndexingData(
		const FAssetData& InAssetData,
		const FAssetIndexingContext& Context,
		const FIoHash& CodebookHash,
		TUniqueFunction<void(FAssetIndexingResult&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable,
		bool bBuildOnMiss)
	{
		TSharedRef<FIndexingDataTracker> Tracker = MakeShared<FIndexingDataTracker>(MoveTemp(InOnDataAvailable));

		return GetOrCreateTask(InAssetData, Context,
			[&Tracker, &CodebookHash, bBuildOnMiss](const TSharedRef<Private::FSemanticSearchBuildCacheTask>& Task)
			{
				Task->GetCaptionData(
					[Tracker](Private::FCaptionDerivedData&& CaptionData, FString&& ErrorMessage, EAssetIndexFailureReason Reason) mutable
					{
						FAssetCaptionResult Result;
						Result.Caption = MoveTemp(CaptionData.Caption);
						Result.Keywords = MoveTemp(CaptionData.Keywords);
						Tracker->OnCaptionComplete(MoveTemp(Result), MoveTemp(ErrorMessage), Reason);
					}, bBuildOnMiss);

				Task->GetQuantizedEmbeddingData(CodebookHash,
					[Tracker](Private::FQuantizedEmbeddingDerivedData&& QuantizedData, FString&& ErrorMessage, EAssetIndexFailureReason Reason) mutable
					{
						FAssetQuantizedEmbeddingResult Result;
						Result.QuantizedCodes = MoveTemp(QuantizedData.QuantizedEmbedding);
						Tracker->OnQuantizedComplete(MoveTemp(Result), MoveTemp(ErrorMessage), Reason);
					}, bBuildOnMiss);
			});
	}

	bool FAssetProcessorManager::PrepareBatchEntries(
		TConstArrayView<FAssetData> Assets,
		const FAssetIndexingContext& Context,
		TFunctionRef<void(const FAssetData&, FAssetIndexingResult&&, FString&&, EAssetIndexFailureReason)> OnAssetResult,
		TArray<Private::FBatchDDCEntry>& OutEntries)
	{
		if (!ISemanticSearchModule::IsEnabled())
		{
			for (const FAssetData& Asset : Assets)
			{
				OnAssetResult(Asset, {}, FString(TEXT("Semantic search is disabled.")), EAssetIndexFailureReason::None);
			}
			return false;
		}

		OutEntries.Reserve(Assets.Num());

		for (const FAssetData& Asset : Assets)
		{
			if (!IsIndexingContextCurrent(Context))
			{
				return false;
			}
			TSharedPtr<IAssetProcessor> Processor = GetProcessorForAsset(Asset);
			if (!Processor)
			{
				OnAssetResult(Asset, FAssetIndexingResult(), FString(TEXT("No processor")), EAssetIndexFailureReason::None);
				continue;
			}

			DerivedData::FCacheKey CacheKey = Private::FSemanticSearchBuildCacheTask::GenerateCacheKey(Asset, Processor.ToSharedRef(), Context);
			if (CacheKey == DerivedData::FCacheKey::Empty)
			{
				OnAssetResult(Asset, FAssetIndexingResult(), FString(TEXT("Invalid cache key")), EAssetIndexFailureReason::None);
				continue;
			}

			TSharedPtr<Private::FSemanticSearchBuildCacheTask> Task = FindOrCreateTask(Asset, Processor.ToSharedRef(), CacheKey, Context);
			if (!Task)
			{
				return false;
			}

			OutEntries.Add({ FAssetData(Asset), Task, MoveTemp(CacheKey) });
		}

		return true;
	}

	void FAssetProcessorManager::BatchGetIndexingData(
		TConstArrayView<FAssetData> Assets,
		const FAssetIndexingContext& Context,
		TFunction<void(const FAssetData& Asset, FAssetIndexingResult&&, FString&&, EAssetIndexFailureReason)> OnAssetResult,
		bool bBuildOnMiss)
	{
		for (int32 BatchStart = 0; BatchStart < Assets.Num(); BatchStart += MaxDDCBatchSize)
		{
			const int32 BatchSize = FMath::Min(MaxDDCBatchSize, Assets.Num() - BatchStart);
			const TConstArrayView<FAssetData> Batch = Assets.Slice(BatchStart, BatchSize);
			TArray<Private::FBatchDDCEntry> Entries;
			if (!PrepareBatchEntries(Batch, Context, OnAssetResult, Entries))
			{
				return;
			}

			Private::FSemanticSearchBuildCacheTask::BatchGetRecordData(MoveTemp(Entries),
				[this, &Context]()
				{
					return CreateBatchRequestOwner(Context);
				},
				[OnAssetResult](const FAssetData& Asset, Private::FEmbeddingDerivedData&& EmbData,
					Private::FCaptionDerivedData&& CapData, FString&& Error, EAssetIndexFailureReason Reason)
				{
					FAssetIndexingResult Result;
					Result.Embedding = MoveTemp(EmbData.Embedding);
					Result.Caption = MoveTemp(CapData.Caption);
					Result.Keywords = MoveTemp(CapData.Keywords);
					OnAssetResult(Asset, MoveTemp(Result), MoveTemp(Error), Reason);
				}, bBuildOnMiss);
		}
	}

	void FAssetProcessorManager::BatchGetQuantizedIndexingData(
		TConstArrayView<FAssetData> Assets,
		const FAssetIndexingContext& Context,
		const FIoHash& CodebookHash,
		TFunction<void(const FAssetData& Asset, FAssetIndexingResult&&, FString&&, EAssetIndexFailureReason)> OnAssetResult,
		bool bBuildOnMiss)
	{
		for (int32 BatchStart = 0; BatchStart < Assets.Num(); BatchStart += MaxDDCBatchSize)
		{
			const int32 BatchSize = FMath::Min(MaxDDCBatchSize, Assets.Num() - BatchStart);
			const TConstArrayView<FAssetData> Batch = Assets.Slice(BatchStart, BatchSize);
			TArray<Private::FBatchDDCEntry> Entries;
			if (!PrepareBatchEntries(Batch, Context, OnAssetResult, Entries))
			{
				return;
			}

			Private::FSemanticSearchBuildCacheTask::BatchGetQuantizedRecordData(MoveTemp(Entries), CodebookHash,
				[this, &Context]()
				{
					return CreateBatchRequestOwner(Context);
				},
				[OnAssetResult](const FAssetData& Asset, Private::FCaptionDerivedData&& CapData,
					Private::FQuantizedEmbeddingDerivedData&& QData, FString&& Error, EAssetIndexFailureReason Reason)
				{
					FAssetIndexingResult Result;
					Result.Caption = MoveTemp(CapData.Caption);
					Result.Keywords = MoveTemp(CapData.Keywords);
					Result.QuantizedCodes = MoveTemp(QData.QuantizedEmbedding);
					OnAssetResult(Asset, MoveTemp(Result), MoveTemp(Error), Reason);
				}, bBuildOnMiss);
		}
	}

	void FAssetProcessorManager::RegisterAssetProcessor(TSharedRef<IAssetProcessor>&& AssetProcessor)
	{
		UClass& AssetClass = AssetProcessor->GetSupportedClass();

		if (!ensureMsgf(AssetClass.HasAnyClassFlags(CLASS_Native), TEXT("The asset processor only support native asset type. The unreal is not really made to properly support non native asset types.")))
		{
			return;
		}

		const FTopLevelAssetPath ClassPath = AssetClass.GetClassPathName();
		
		TSharedPtr<IAssetProcessor> ExistingAssetProcessor;
		{
			FReadScopeLock ReadLock(AssetTypeToProcessorLock);
			ExistingAssetProcessor = AssetTypeToProcessor.FindRef(ClassPath);
		}

		if (ExistingAssetProcessor)
		{
			UnregisterAssetProcessor(AssetClass);
		}

		TSharedPtr<IAssetProcessor> ProcessorPtr = AssetProcessor;
		{
			FWriteScopeLock WriteLock(AssetTypeToProcessorLock);
			AssetTypeToProcessor.Add(ClassPath, MoveTemp(AssetProcessor));
		}

		PopulateChildClassesCache(AssetClass, ProcessorPtr);
	}

	void FAssetProcessorManager::UnregisterAssetProcessor(UClass& Class)
	{
		{
			FWriteScopeLock WriteLock(AssetTypeToProcessorLock);
			AssetTypeToProcessor.Remove(Class.GetClassPathName());
		}

		PopulateChildClassesCache(Class, nullptr);
	}

	void FAssetProcessorManager::PopulateChildClassesCache(UClass& Class, TSharedPtr<IAssetProcessor> Processor)
	{
		IAssetRegistry& AR = IAssetRegistry::GetChecked();
		const FTopLevelAssetPath RootClassPath = Class.GetClassPathName();
		TSet<FTopLevelAssetPath> DerivedClassPaths;
		AR.GetDerivedClassNames({ RootClassPath }, {}, DerivedClassPaths);

		FWriteScopeLock WriteLock(AssetTypeToProcessorLock);
		for (const FTopLevelAssetPath& ChildClassPath : DerivedClassPaths)
		{
			if (ChildClassPath == RootClassPath)
			{
				continue;
			}
			if (Processor && Processor->SupportDerivedClasses())
			{
				AssetTypeToProcessor.Add(ChildClassPath, Processor);
			}
			else
			{
				AssetTypeToProcessor.Remove(ChildClassPath);
			}
		}
	}

	void FAssetProcessorManager::OnObjectsReinstanced(const TMap<UObject*, UObject*>& InReplacementObjects)
	{
		FWriteScopeLock WriteLock(AssetTypeToProcessorLock);
		TChunkedArray<TPair<FTopLevelAssetPath, TSharedPtr<IAssetProcessor>>> ProcessorsToAdd;
		for (auto It = AssetTypeToProcessor.CreateIterator(); It; ++It)
		{
			if (UObject* const* NewObject = InReplacementObjects.Find(FindObject<UClass>(nullptr, *It->Key.ToString())))
			{
				if (*NewObject)
				{
					if (const UClass* NewClass = Cast<const UClass>(*NewObject))
					{
						if (NewClass->HasAnyClassFlags(CLASS_Native))
						{
							ProcessorsToAdd.AddElement(TPair<FTopLevelAssetPath, TSharedPtr<IAssetProcessor>>(NewClass->GetClassPathName(), MoveTemp(It->Value)));
						}
					}
				}
				It.RemoveCurrent();
			}
		}

		AssetTypeToProcessor.Reserve(AssetTypeToProcessor.Num() + ProcessorsToAdd.Num());
		for (TPair<FTopLevelAssetPath, TSharedPtr<IAssetProcessor>>& Pair : ProcessorsToAdd)
		{
			AssetTypeToProcessor.Add(MoveTemp(Pair.Key), MoveTemp(Pair.Value));
		}
	}

	void FAssetProcessorManager::OnModuleUnloaded(TConstArrayView<UPackage*> UnloadingPackages)
	{
		FWriteScopeLock WriteLock(AssetTypeToProcessorLock);
		for (auto It = AssetTypeToProcessor.CreateIterator(); It ; ++It)
		{
			if (const UClass* Class = FindObject<UClass>(nullptr, *It->Key.ToString()))
			{
				if (UnloadingPackages.Contains(Class->GetPackage()))
				{
					It.RemoveCurrent();
				}
			}
		}
	}

	void FAssetProcessorManager::OnHotReloadComplete()
	{
		FWriteScopeLock WriteLock(AssetTypeToProcessorLock);
		for (auto It = AssetTypeToProcessor.CreateIterator(); It; ++It)
		{
			if (!FindObject<UClass>(nullptr, *It->Key.ToString()))
			{
				It.RemoveCurrent();
			}
		}
	}

}