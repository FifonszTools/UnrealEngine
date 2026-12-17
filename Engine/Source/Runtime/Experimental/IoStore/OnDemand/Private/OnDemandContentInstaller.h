// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Mutex.h"
#include "Containers/Set.h"
#include "Experimental/UnifiedError/CoreErrorTypes.h"
#include "IO/IoStoreOnDemand.h"
#include "IO/OnDemandError.h"
#include "IO/PackageId.h"
#include "IO/IoStoreOnDemandInternals.h"
#include "IO/IoAllocators.h"
#include "IO/IoContainers.h"
#include "IO/HttpIoDispatcher.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/TVariant.h"
#include "OnDemandContentFilter.h"
#include "OnDemandIoStore.h"
#include "Serialization/PackageStore.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"

#include <atomic>

class FIoBuffer;
class FPackageStoreReadScope;
struct FAnalyticsEventAttribute;

namespace UE::IoStore
{

class FInstallCacheHandle;
class FOnDemandHttpThread;
class FOnDemandIoStore;

using FSharedOnDemandContainer = TSharedPtr<struct FOnDemandContainer, ESPMode::ThreadSafe>;

using FEagerDefragChunkList = TOnDemandChunkInfoList<TInlineAllocator<64>>;

namespace Private
{

////////////////////////////////////////////////////////////////////////////////
/** Returns true to continue visiting dependencies */
using FPackageDependencyVisitor = TFunctionRef<
	bool(FPackageId /*PackageId*/,
		EPackageStoreEntryStatus /*EntryStatus*/,
		const FPackageStoreEntry& /*PackageStoreEntry*/,
		bool /*bOnDemand*/
	)>;

/**
 * Returns true if the soft package reference should be included. Referencer is the package holding the soft reference.
 * The answer is reused for every other package that holds the same soft reference, so it must only depend on SoftRef.
 */
using FFPackageDependencySoftRefFilter = TFunctionRef<bool(FPackageId /*SoftRef*/, FPackageId /*Referencer*/)>;

void VisitPackageDependencies(
	const TSharedPtr<IOnDemandPackageStoreBackend>& OnDemandPackageStore,
	const TSet<FPackageId>& PackageIds, 
	bool bIncludeSoftReferences, 
	FPackageDependencyVisitor Visitor, 
	TOptional<FFPackageDependencySoftRefFilter> SoftRefFilter = {},
	FPackageStoreReadScope* InReadScope = nullptr,
	bool bPreferOnDemandPackageStore = false);

/** Package name when it can be resolved (editor, or container metadata staged with -ContainerMeta), otherwise the ID. Only intended for logging. */
FString GetPackageIdDebugString(FPackageId PackageId);

////////////////////////////////////////////////////////////////////////////////
enum class EResolveChunksToInstallOptions : uint8
{
	None						= 0,
	IncludeSoftReferences		= 1 << 0,
	/** Resolve each shader map to the one copy the resolved content downloads, for measuring it. Installs pin every
	 *  mounted copy instead, since a shader map loads from whichever library holding it has the highest priority. */
	ResolveOneShaderMapCopy		= 1 << 1,
	/** Count a package as on-demand whenever a mounted on-demand container has it, even if another backend does too. */
	PreferOnDemandPackageStore	= 1 << 2,
};
ENUM_CLASS_FLAGS(EResolveChunksToInstallOptions);

void ResolveChunksToInstall(
	const TSharedPtr<IOnDemandPackageStoreBackend>& OnDemandPackageStore,
	const TSet<FSharedOnDemandContainer>& Containers,
	const FStringView MountId,
	const TSet<FPackageId>& PackageIds,
	const TArray<FPackageId>& ExcludedPackageIds,
	const FOnDemandContentFilterSet& ContentFilters,
	EResolveChunksToInstallOptions Options,

	FOnDemandResolvedChunkEntries& OutResolvedContainerChunks,
	TSet<FIoChunkId>& OutMissing);

} // namespace Private

////////////////////////////////////////////////////////////////////////////////
/** How a finished chunk download is reported to a request waiting on it. */
enum class EDownloadedChunkFlags : uint8
{
	None			= 0,
	/** The download was cancelled. */
	Cancelled		= 1 << 0,
	/** Add the chunk to the request's install progress. */
	CountProgress	= 1 << 1,
};
ENUM_CLASS_FLAGS(EDownloadedChunkFlags);

////////////////////////////////////////////////////////////////////////////////
class FInstallerThread;

////////////////////////////////////////////////////////////////////////////////
class FOnDemandContentInstaller
{
	struct FRequest;

	struct FChunkHttpRequestHandle : public TIntrusiveListElement<FChunkHttpRequestHandle>
	{
		FChunkHttpRequestHandle*	Next = nullptr;
		FRequest*					OwnerRequest = nullptr;

		int32						ContainerIndex = INDEX_NONE;
		int32						EntryIndex = INDEX_NONE;
	};

	struct FRequest
	{
		struct FInstall
		{
			/** Downloads the content and calls back with the install result. */
			struct FDownload
			{
				FDownload(UPTRINT InstallerRequest, FOnDemandInstallCompleted&& InOnCompleted, FOnDemandInstallProgressed&& InOnProgress);

				FOnDemandInstallCompleted					OnCompleted;
				FSharedInternalInstallRequest				Request;
				TArray<FChunkHttpRequestHandle>				HttpRequestHandles;
				uint64										DownloadedChunkCount = 0;
				uint64										SucceededChunkCount = 0;
				uint64										LastProgressCycles = 0;
				bool										bHttpRequestsIssued = false;
			};

			/** Downloads nothing and calls back with what the install would do to each install cache. */
			struct FDryRun
			{
				explicit FDryRun(FOnDemandDryRunCompleted&& InOnCompleted) : OnCompleted(MoveTemp(InOnCompleted)) { }

				FOnDemandDryRunCompleted	OnCompleted;
				TStaticArray<FOnDemandInstallCacheEstimate, EOnDemandInstallCasType::Count> CacheEstimates;
			};

			FInstall(
				UPTRINT InstallerRequest,
				FOnDemandInstallArgs&& InArgs,
				FOnDemandInstallCompleted&& InOnCompleted,
				FOnDemandInstallProgressed&& InOnProgress);
			FInstall(
				FOnDemandInstallArgs&& InArgs,
				FOnDemandDryRunCompleted&& InOnCompleted);

			~FInstall();

			bool										IsDryRun() const	{ return Mode.IsType<FDryRun>(); }
			FDownload&									AsDownload()		{ return Mode.Get<FDownload>(); }
			FDryRun&									AsDryRun()			{ return Mode.Get<FDryRun>(); }

			FOnDemandInstallArgs						Args;
			TVariant<FDownload, FDryRun>				Mode;
			// The install cache keeps pointers to these entries for deferred memory mapped pins (see PinCachedChunks
			// and PinWhenFlushed), so they must not be added to or reallocated after pinning starts, and the cache's
			// ReleaseDeferredPins must run before they are moved or emptied.
			FOnDemandResolvedChunkEntries				ResolvedChunks;
			FOnDemandInstallProgress					Progress;
			TUniquePtr<FInstallCacheHandle>				CacheHandle;
		};

		struct FPurge
		{
			FPurge(FOnDemandPurgeArgs&& InArgs, FOnDemandPurgeCompleted&& InOnCompleted)
				: Args(MoveTemp(InArgs))
				, OnCompleted(MoveTemp(InOnCompleted)) { }

			FOnDemandPurgeArgs		Args;
			FOnDemandPurgeCompleted	OnCompleted;
		};

		struct FDefrag
		{
			FDefrag(FOnDemandDefragArgs&& InArgs, FOnDemandDefragCompleted&& InOnCompleted)
				: Args(MoveTemp(InArgs))
				, OnCompleted(MoveTemp(InOnCompleted)) { }

			FOnDemandDefragArgs			Args;
			FOnDemandDefragCompleted	OnCompleted;
		};

		struct FVerify
		{
			FVerify(FOnDemandVerifyCacheCompleted&& InOnCompleted)
				: OnCompleted(MoveTemp(InOnCompleted)) { }

			FOnDemandVerifyCacheCompleted	OnCompleted;
		};

		struct FResize
		{
			FResize(FOnDemandResizeArgs&& InArgs, FOnDemandResizeCompleted&& InOnCompleted)
				: Args(MoveTemp(InArgs))
				, OnCompleted(MoveTemp(InOnCompleted)) { }

			FOnDemandResizeArgs			Args;
			FOnDemandResizeCompleted	OnCompleted;
			uint64						OldDiskQuota = 0;
			uint64						NewDiskQuota = 0;
		};

		struct FPrune
		{
			FPrune(FOnDemandPruneArgs&& InArgs, FOnDemandPruneCompleted&& InOnCompleted)
				: Args(MoveTemp(InArgs))
				, OnCompleted(MoveTemp(InOnCompleted)) { }

			FOnDemandPruneArgs			Args;
			FOnDemandPruneCompleted		OnCompleted;
			uint64						PrunedSize = 0;
			uint64						RewrittenSize = 0;
		};

		using FRequestVariant = TVariant<FEmptyVariantState, FInstall, FPurge, FDefrag, FVerify, FResize, FPrune>;

		FRequest(FOnDemandInstallArgs&& Args, FOnDemandInstallCompleted&& OnCompleted, FOnDemandInstallProgressed&& OnProgress)
		{
			Variant.Emplace<FInstall>(UPTRINT(this), MoveTemp(Args), MoveTemp(OnCompleted), MoveTemp(OnProgress));
		}

		FRequest(FOnDemandInstallArgs&& Args, FOnDemandDryRunCompleted&& OnCompleted)
		{
			Variant.Emplace<FInstall>(MoveTemp(Args), MoveTemp(OnCompleted));
		}

		FRequest(FOnDemandPurgeArgs&& Args, FOnDemandPurgeCompleted&& OnCompleted)
		{
			Variant.Emplace<FPurge>(MoveTemp(Args), MoveTemp(OnCompleted));
		}

		FRequest(FOnDemandDefragArgs&& Args, FOnDemandDefragCompleted&& OnCompleted)
		{
			Variant.Emplace<FDefrag>(MoveTemp(Args), MoveTemp(OnCompleted));
		}

		FRequest(FOnDemandVerifyCacheCompleted&& OnCompleted)
		{
			Variant.Emplace<FVerify>(MoveTemp(OnCompleted));
		}

		FRequest(FOnDemandResizeArgs&& Args, FOnDemandResizeCompleted&& OnCompleted)
		{
			Variant.Emplace<FResize>(MoveTemp(Args), MoveTemp(OnCompleted));
		}

		FRequest(FOnDemandPruneArgs&& Args, FOnDemandPruneCompleted&& OnCompleted)
		{
			Variant.Emplace<FPrune>(MoveTemp(Args), MoveTemp(OnCompleted));
		}

		bool				IsCancelled() const			{ return bCancelled.load(std::memory_order_relaxed); }
		bool				TryCancel()
		{ 
			bool bExpected = false; 
			return bCancelled.compare_exchange_strong(bExpected, true);
		}
		bool				IsOk() const				{ return !IsCancelled() && !Result.HasError(); }
		FString				GetErrorString() const		{ return IsOk() ? TEXT("Ok") : IsCancelled() ? TEXT("Cancelled") : LexToString(Result.GetError()); }

		bool				IsInstall() const			{ return Variant.IsType<FInstall>(); }
		bool				IsPurge() const				{ return Variant.IsType<FPurge>(); }
		bool				IsDefrag() const			{ return Variant.IsType<FDefrag>(); }
		bool				IsVerify() const			{ return Variant.IsType<FVerify>(); }
		bool				IsResize() const			{ return Variant.IsType<FResize>(); }
		bool				IsPrune() const				{ return Variant.IsType<FPrune>(); }
		FInstall&			AsInstall()			{ return Variant.Get<FInstall>(); }
		FPurge&				AsPurge()			{ return Variant.Get<FPurge>(); }
		FDefrag&			AsDefrag()			{ return Variant.Get<FDefrag>(); }
		FVerify&			AsVerify()			{ return Variant.Get<FVerify>(); }
		FResize&			AsResize()			{ return Variant.Get<FResize>(); }
		FPrune&				AsPrune()			{ return Variant.Get<FPrune>(); }

		const FInstall&		AsInstall() const { return Variant.Get<FInstall>(); }
		const FPurge&		AsPurge() const { return Variant.Get<FPurge>(); }
		const FDefrag&		AsDefrag() const { return Variant.Get<FDefrag>(); }
		const FVerify&		AsVerify() const { return Variant.Get<FVerify>(); }
		const FResize&		AsResize() const { return Variant.Get<FResize>(); }
		const FPrune&		AsPrune() const { return Variant.Get<FPrune>(); }

		TOptional<UE::UnifiedError::FError> ConsumeError();

		static std::atomic<uint32>	NextSeqNo;

		uint32						SeqNo = NextSeqNo.fetch_add(1, std::memory_order_relaxed);
		int32						Priority = 0;
		uint64						StartTimeCycles = FPlatformTime::Cycles64();
		FResult						Result = MakeValue();
		std::atomic_bool			bCancelled{ false };
		FRequestVariant				Variant;
	};

	struct FChunkDownloadRequest
	{
		FIoHttpRequest							HttpHandle;
		TIntrusiveList<FChunkHttpRequestHandle> ChunkRequestHttpHandles;
		// Should only be used to compare two requests for the same iochunk, otherwise RequestId is not unique
		uint32									RequestId = 0;
		bool									bChunkCanceled = false;
		// Set once any request waiting for the chunk has EOnDemandInstallOptions::AllowBackgroundDownload
		bool									bAllowBackgroundDownload = false;
	};

	static bool RequestSortPredicate(const FRequest& LHS, const FRequest& RHS)
	{
		if (LHS.Variant.GetIndex() == RHS.Variant.GetIndex())
		{
			if (LHS.Priority == RHS.Priority)
			{
				return LHS.SeqNo < RHS.SeqNo;
			}

			return LHS.Priority > RHS.Priority;
		}

		return LHS.SeqNo < RHS.SeqNo;
	}

	using FRequestAllocator	= TSingleThreadedSlabAllocator<FRequest, 32>;


public:
									FOnDemandContentInstaller(FOnDemandIoStore& IoStore);
									~FOnDemandContentInstaller();

	FSharedInternalInstallRequest	EnqueueInstallRequest(
										FOnDemandInstallArgs&& Args,
										FOnDemandInstallCompleted&& OnCompleted,
										FOnDemandInstallProgressed&& OnProgress);
	void							EnqueueDryRunRequest(FOnDemandInstallArgs&& Args, FOnDemandDryRunCompleted&& OnCompleted);
	void							EnqueuePurgeRequest(FOnDemandPurgeArgs&& Args, FOnDemandPurgeCompleted&& OnCompleted);
	void							EnqueueDefragRequest(FOnDemandDefragArgs&& Args, FOnDemandDefragCompleted&& OnCompleted);
	void							EnqueueVerifyRequest(FOnDemandVerifyCacheCompleted&& OnCompleted);
	void							EnqueueResizeRequest(FOnDemandResizeArgs&& Args, FOnDemandResizeCompleted&& OnCompleted);
	void							EnqueuePruneRequest(FOnDemandPruneArgs&& Args, FOnDemandPruneCompleted&& OnCompleted);
	void							ReleaseContent(FOnDemandInternalContentHandle& ContentHandle);
	void							CancelInstallRequest(FSharedInternalInstallRequest InstallRequest);
	void							UpdateInstallRequestPriority(FSharedInternalInstallRequest InstallRequest, int32 NewPriority);
	void							ReportAnalytics(TArray<FAnalyticsEventAttribute>& OutAnalyticsArray) const;
	void							GetCacheUsageByHandle(TArray<FOnDemandInstallHandleCacheUsage>& OutUsages);
	EOnDemandInstallPressure		GetInstallPressure() const;
	FOnDemandInstallPressureChanged& GetOnInstallPressureChangedDelegate();

private:
									template<typename ResultType, typename CompletedType, typename... ArgTypes>
	void							EnqueueRequest(const TCHAR* RequestType, CompletedType&& OnCompleted, ArgTypes&&... Args);
	bool							CanExecuteRequest(FRequest& Request) const;
	void							TryExecuteNextRequest();
	void							ExecuteRequest(FRequest& Request);
	FResult							PinCachedChunks(
										FRequest::FInstall& InstallRequest,
										TFunctionRef<void(int32, int32, bool)> OnChunkFound) const;
	void							ProcessInstallRequest(FRequest& Request);
	void							ExecuteInstallRequest(FRequest& Request);
	void							ExecuteDryRunRequest(FRequest& Request);
	void							ExecutePurgeRequest(FRequest& Request);
	void							ExecuteDefragRequest(FRequest& Request);
	void							ExecuteVerifyRequest(FRequest& Request);
	void							ExecuteResizeRequest(FRequest& Request);
	void							ExecutePruneRequest(FRequest& Request);
	void							ProcessDownloadedChunk(
										const FOnDemandChunkHash& Hash,
										uint32 RequestId, 
										EIoErrorCode InErrorCode, 
										uint32 HttpStatusCode, 
										FIoBuffer&& Chunk);
	void							OnProcessDownloadedChunkNotifyRequest(const FChunkHttpRequestHandle& HttpRequest, EOnDemandInstallCasType CasType, const FResult& ChunkDownloadResult, EDownloadedChunkFlags Flags);
	EOnDemandInstallCasType			GetCasType(EIoChunkType ChunkType, const FOnDemandContainer& Container) const;
	EOnDemandInstallCasType			GetCasType(const FOnDemandChunkInfoList& ContainerChunks, int32 EntryIndex) const;
	void							TryCancelHttpRequestsForInstallRequest(FRequest::FInstall& InstallRequest, int32& OutNumCancelled);
	void							NotifyInstallProgress(FRequest& Request);
	FRequest*						AllocRequest();
	void							FreeRequest(FRequest* Request);
	void							DestroyRequest(FRequest& Request);
	void							CompleteInstallRequest(FRequest& Request);
	void							CompleteInstallRequestWithoutCache(FRequest& Request);
	void							CompletePurgeRequest(FRequest& Request);
	void							CompleteDefragRequest(FRequest& Request);
	void							CompleteVerifyRequest(FRequest& Request);
	void							CompleteResizeRequest(FRequest& Request);
	void							CompletePruneRequest(FRequest& Request);
	void							Shutdown();
	void							OnParentPreFork();
	void							UpdateInstallerPressure();
	bool							ShouldReject(FRequest& Request);
	bool							TryAcquireChunkPins(TConstArrayView<FIoChunkId> ChunkIds, TSharedPtr<void>& OutPins);

	FOnDemandIoStore&				IoStore;
	TUniquePtr<FInstallerThread>	InstallerThread;

	FMutex							Mutex;
	FRequestAllocator				RequestAllocator;
	int32							AllocatedRequestCount = 0;
	TArray<FRequest*>				RequestQueue;
	TArray<FRequest*>				RunningRequests;
	// This needs to be a multimap to support cancelation. At any time, there may be multiple
	// requests for the same iochunk but only one of them should be active with the remainder
	// waiting on final callbacks after being cancelled. See FChunkDownloadRequest.
	TMultiMap<FOnDemandChunkHash, FChunkDownloadRequest> PendingChunkDownloads;
	uint64							PendingDownloadBytes = 0; // kept in sync with the PendingChunkDownloads's sizes

	std::atomic_bool				bShuttingDown{false};
	std::atomic<EOnDemandInstallPressure> InstallPressure{EOnDemandInstallPressure::Normal};
	FOnDemandInstallPressureChanged	OnInstallPressureChangedDelegate;
};

} // namespace UE::IoStore
