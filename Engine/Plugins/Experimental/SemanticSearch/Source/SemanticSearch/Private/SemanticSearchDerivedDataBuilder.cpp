// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SemanticSearchDerivedDataBuilder.h"

#include "AssetProcessorManager.h"
#include "Containers/SharedString.h"
#include "HybridSearchIndex.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Containers/Map.h"
#include "Containers/StringFwd.h"
#include "DerivedDataCache.h"
#include "DerivedDataCacheRecord.h"
#include "HAL/IConsoleManager.h"
#include "Memory/SharedBuffer.h"
#include "Interfaces/IAssetProcessor.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "Misc/ScopeRWLock.h"
#include "SemanticSearchModule.h"
#include "ISemanticSearchModule.h"
#include "Serialization/MemoryHasher.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "String/Find.h"
#include "Misc/StringBuilder.h"

namespace UE::SemanticSearch::Private
{

DerivedData::FValueId GetEmbeddingDatachunkId()
{
	return DerivedData::FValueId::FromName(TEXT("EmbeddingData"));
}

DerivedData::FValueId GetCaptionDatachunkId()
{
	return DerivedData::FValueId::FromName(TEXT("CaptionData"));
}

DerivedData::FValueId GetQuantizedEmbeddingDatachunkId()
{
	return DerivedData::FValueId::FromName(TEXT("QuantizedEmbeddingData"));
}

void SerializeEmbedding(FEmbeddingDerivedData& Embedding, FArchive& Archive)
{
	Archive << Embedding.Embedding;
}

void SerializeQuantizedEmbedding(FQuantizedEmbeddingDerivedData& QuantizedEmbedding, FArchive& Archive)
{
	Archive << QuantizedEmbedding.QuantizedEmbedding;
}

void SerializeCaption(FCaptionDerivedData& Caption, FArchive& Archive)
{
	Archive << Caption.Caption;
	Archive << Caption.Keywords;
}

DerivedData::ECachePolicy GetCachePolicy()
{
	using namespace DerivedData;
	// We will need to revisit the non deterministic part of that if we are to cook the embedding data in a cook editor at some point.
	return ECachePolicy::Default | ECachePolicy::NonDeterministic;
}

static void OnSessionOnlyCacheChanged(IConsoleVariable* Variable);

/** Live FScopedSessionOnlyCacheForTesting scopes. Counted apart from the console variable so tests never change it. */
static std::atomic<int32> GSessionOnlyCacheTestScopes{0};

static TAutoConsoleVariable<bool> CVarSemanticSearchSessionOnlyCache(
	TEXT("SemanticSearch.Debug.SessionOnlyCache"),
	false,
	TEXT("When true, the captions, embeddings and quantized codes semantic search builds are kept in memory for this session instead of the DDC. ")
	TEXT("No local or shared DDC store is read or written, so assets are built again by their processor and the embedding provider, and nothing built outlives the session. ")
	TEXT("Turning it off drops the records kept in memory. For developing and testing asset processors and embedding providers."),
	FConsoleVariableDelegate::CreateStatic(&OnSessionOnlyCacheChanged));

/** Records built while the session-only cache is on, kept until it is turned off or the process exits. */
struct FSessionOnlyCache
{
	FRWLock Lock;
	TMap<DerivedData::FCacheKey, DerivedData::FCacheRecord> Records;
};

static FSessionOnlyCache& GetSessionOnlyCache()
{
	static FSessionOnlyCache Cache;
	return Cache;
}

static bool IsSessionOnlyCacheEnabled()
{
	return GSessionOnlyCacheTestScopes.load(std::memory_order_acquire) > 0 || CVarSemanticSearchSessionOnlyCache.GetValueOnAnyThread();
}

static void ClearSessionOnlyCacheIfDisabled()
{
	if (!IsSessionOnlyCacheEnabled())
	{
		FSessionOnlyCache& Cache = GetSessionOnlyCache();
		FWriteScopeLock WriteLock(Cache.Lock);
		Cache.Records.Empty();
	}
}

static void OnSessionOnlyCacheChanged(IConsoleVariable* Variable)
{
	ClearSessionOnlyCacheIfDisabled();
}

static TOptional<DerivedData::FCacheRecord> FindInSessionOnlyCache(const DerivedData::FCacheKey& Key)
{
	FSessionOnlyCache& Cache = GetSessionOnlyCache();
	FReadScopeLock ReadLock(Cache.Lock);
	if (const DerivedData::FCacheRecord* Record = Cache.Records.Find(Key))
	{
		return *Record;
	}
	return {};
}

FScopedSessionOnlyCacheForTesting::FScopedSessionOnlyCacheForTesting()
{
	GSessionOnlyCacheTestScopes.fetch_add(1, std::memory_order_acq_rel);
}

FScopedSessionOnlyCacheForTesting::~FScopedSessionOnlyCacheForTesting()
{
	GSessionOnlyCacheTestScopes.fetch_sub(1, std::memory_order_acq_rel);
	ClearSessionOnlyCacheIfDisabled();
}

// The three wrappers below forward to the DDC unless the session-only cache is on. Session-only requests complete inline on
// the calling thread, as the DDC may also do.

static void GetRecordsFromCache(
	TConstArrayView<DerivedData::FCacheGetRequest> Requests,
	DerivedData::IRequestOwner& Owner,
	DerivedData::FOnCacheGetComplete&& OnComplete)
{
	using namespace DerivedData;
	if (!IsSessionOnlyCacheEnabled())
	{
		GetCache().Get(Requests, Owner, MoveTemp(OnComplete));
		return;
	}
	for (const FCacheGetRequest& Request : Requests)
	{
		FCacheGetResponse Response = Request.MakeResponse(Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error);
		if (Response.Status != EStatus::Canceled)
		{
			if (TOptional<FCacheRecord> Record = FindInSessionOnlyCache(Request.Key))
			{
				Response.Record = MoveTemp(*Record);
				Response.Status = EStatus::Ok;
			}
		}
		OnComplete(MoveTemp(Response));
	}
}

static void GetChunksFromCache(
	TConstArrayView<DerivedData::FCacheGetChunkRequest> Requests,
	DerivedData::IRequestOwner& Owner,
	DerivedData::FOnCacheGetChunkComplete&& OnComplete)
{
	using namespace DerivedData;
	if (!IsSessionOnlyCacheEnabled())
	{
		GetCache().GetChunks(Requests, Owner, MoveTemp(OnComplete));
		return;
	}
	for (const FCacheGetChunkRequest& Request : Requests)
	{
		FCacheGetChunkResponse Response = Request.MakeResponse(Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error);
		if (Response.Status != EStatus::Canceled)
		{
			// Every chunk request here asks for a whole value, so the offset and size are not applied.
			const TOptional<FCacheRecord> Record = FindInSessionOnlyCache(Request.Key);
			const FValueWithId* Value = Record ? &Record->GetValue(Request.Id) : nullptr;
			if (Value && Value->HasData())
			{
				Response.RawData = Value->GetData().Decompress();
				Response.RawSize = Response.RawData.GetSize();
				Response.RawHash = Value->GetRawHash();
				Response.Status = EStatus::Ok;
			}
		}
		OnComplete(MoveTemp(Response));
	}
}

static void PutRecordsInCache(
	TConstArrayView<DerivedData::FCachePutRequest> Requests,
	DerivedData::IRequestOwner& Owner,
	DerivedData::FOnCachePutComplete&& OnComplete)
{
	using namespace DerivedData;
	if (!IsSessionOnlyCacheEnabled())
	{
		GetCache().Put(Requests, Owner, MoveTemp(OnComplete));
		return;
	}
	FSessionOnlyCache& Cache = GetSessionOnlyCache();
	for (const FCachePutRequest& Request : Requests)
	{
		{
			FWriteScopeLock WriteLock(Cache.Lock);
			Cache.Records.Add(Request.Record.GetKey(), Request.Record);
		}
		if (OnComplete)
		{
			OnComplete(Request.MakeResponse(EStatus::Ok));
		}
	}
}

TSharedPtr<FSemanticSearchBuildCacheTask> FSemanticSearchBuildCacheTask::Create(
	const FAssetData& InAssetData,
	const TSharedRef<IAssetProcessor>& InAssetProcessor,
	DerivedData::FCacheKey&& InKey,
	const FAssetIndexingContext& InContext)
{
	return MakeShared<FSemanticSearchBuildCacheTask>(FAssetData(InAssetData), InAssetProcessor, MoveTemp(InKey), InContext);
}

TSharedPtr<FSemanticSearchBuildCacheTask> FSemanticSearchBuildCacheTask::Create(
	FAssetData&& InAssetData,
	const TSharedRef<IAssetProcessor>& InAssetProcessor,
	DerivedData::FCacheKey&& InKey,
	const FAssetIndexingContext& InContext)
{
	return MakeShared<FSemanticSearchBuildCacheTask>(MoveTemp(InAssetData), InAssetProcessor, MoveTemp(InKey), InContext);
}


FSemanticSearchBuildCacheTask::FSemanticSearchBuildCacheTask(
	FAssetData&& InAssetData,
	const TSharedRef<IAssetProcessor>& InAssetProcessor,
	DerivedData::FCacheKey&& InAssetKey,
	const FAssetIndexingContext& InContext)
	: DerivedData::FRequestOwner(DerivedData::EPriority::Low)
	, Asset(MakeShared<FAssetData>(MoveTemp(InAssetData)))
	, AssetProcessor(InAssetProcessor)
	, Context(InContext)
	, AssetKey(MoveTemp(InAssetKey))
	, DDCRequestName(FString::Format(TEXT("DDCSemanticSearch:%s"), {FStringFormatArg(Asset->GetObjectPathString())}))
{
}

bool FSemanticSearchBuildCacheTask::SupportsSlowPath() const
{
	return AssetProcessor->SupportsSlowPath();
}

void FSemanticSearchBuildCacheTask::GetEmbeddingData(TUniqueFunction<void(FEmbeddingDerivedData&& EmbeddingData, FString&& ErrorMessage, EAssetIndexFailureReason Reason)>&& InOnDataAvailable, bool bBuildOnMiss)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetEmbeddingData");
	{
		FReadScopeLock ReadLock(IsBuildingDerivedDataLock);
		QueuedEmbeddingRequests.Enqueue(MoveTemp(InOnDataAvailable));
		bool bPreviousValue = false;
		HasActiveEmbeddingRequest.compare_exchange_strong(bPreviousValue, true);
		if (bIsBuildingDerivedData || bPreviousValue)
		{
			return;
		}
	}

	using namespace DerivedData;

	FCacheGetChunkRequest Request;
	Request.Name = DDCRequestName;
	Request.Key = AssetKey;
	Request.Id = GetEmbeddingDatachunkId();
	Request.Policy = GetCachePolicy();

	FRequestBarrier Barrier(*this);
	GetChunksFromCache({ Request }, *this, [this, bBuildOnMiss, SelfKeepAlive = AsShared()](FCacheGetChunkResponse&& Response) mutable
		{
			if (Response.Status == EStatus::Ok && Response.RawData.GetSize() > 0)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetEmbeddingData::DDCHit");
				FEmbeddingDerivedData Data;

				FMemoryReaderView Reader(Response.RawData.GetView(), true);
				SerializeEmbedding(Data, Reader);
				Response.RawData.Reset();

				BroadcastQueuedEmbeddingRequest(MoveTemp(Data), FString(), EAssetIndexFailureReason::None);
			}
			else if (Response.Status != EStatus::Canceled)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetEmbeddingData::DDCMiss");
				if (bBuildOnMiss)
				{
					this->BuildDerivedData();
				}
				else
				{
					// Cache miss without a build fallback — not a failure to mark.
					BroadcastQueuedEmbeddingRequest(FEmbeddingDerivedData(), FString(TEXT("Not cached")), EAssetIndexFailureReason::None);
				}
			}
			else
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetEmbeddingData::DDCCanceled");
				BroadcastQueuedEmbeddingRequest(FEmbeddingDerivedData(), FString(TEXT("The data request was cancelled")), EAssetIndexFailureReason::None);
			}
		});
}

void FSemanticSearchBuildCacheTask::GetCaptionData(TUniqueFunction<void(FCaptionDerivedData&& CaptionData, FString&& ErrorMessage, EAssetIndexFailureReason Reason)>&& InOnDataAvailable, bool bBuildOnMiss)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetCaptionData");
	{
		FReadScopeLock ReadLock(IsBuildingDerivedDataLock);
		QueuedCaptionRequests.Enqueue(MoveTemp(InOnDataAvailable));
		bool bPreviousValue = false;
		HasActiveCaptionRequest.compare_exchange_strong(bPreviousValue, true);
		if (bIsBuildingDerivedData || bPreviousValue)
		{
			return;
		}
	}

	using namespace DerivedData;
	FCacheGetChunkRequest Request;
	Request.Name = DDCRequestName;
	Request.Key = AssetKey;
	Request.Id = GetCaptionDatachunkId();
	Request.Policy = GetCachePolicy();

	FRequestBarrier Barrier(*this);
	GetChunksFromCache({ Request }, *this, [this, bBuildOnMiss, SelfKeepAlive = AsShared()](FCacheGetChunkResponse&& Response) mutable
		{
			if (Response.Status == EStatus::Ok && Response.RawData.GetSize() > 0)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetCaptionData::DDCHit");
				FCaptionDerivedData Data;
				FMemoryReaderView Reader(Response.RawData.GetView(), true);
				SerializeCaption(Data, Reader);
				Response.RawData.Reset();

				BroadcastQueuedCaptionRequest(MoveTemp(Data), FString(), EAssetIndexFailureReason::None);
			}
			else if (Response.Status != EStatus::Canceled)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetCaptionData::DDCMiss");
				if (bBuildOnMiss)
				{
					BuildDerivedData();
				}
				else
				{
					BroadcastQueuedCaptionRequest(FCaptionDerivedData(), FString(TEXT("Not cached")), EAssetIndexFailureReason::None);
				}
			}
			else
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetCaptionData::DDCCanceled");
				BroadcastQueuedCaptionRequest(FCaptionDerivedData(), FString(TEXT("The data request was cancelled")), EAssetIndexFailureReason::None);
			}
		});
}

void FSemanticSearchBuildCacheTask::BuildCaptionData(TUniqueFunction<void(FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BuildCaptionData");
	{
		FReadScopeLock ReadLock(IsBuildingDerivedDataLock);
		QueuedCaptionRequests.Enqueue(MoveTemp(InOnDataAvailable));
		bool bPreviousValue = false;
		HasActiveCaptionRequest.compare_exchange_strong(bPreviousValue, true);
		if (bIsBuildingDerivedData || bPreviousValue)
		{
			return;
		}
	}

	BuildDerivedData();
}

void FSemanticSearchBuildCacheTask::BuildRecordData(TUniqueFunction<void(FEmbeddingDerivedData&&, FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BuildRecordData");
	{
		FReadScopeLock ReadLock(IsBuildingDerivedDataLock);
		QueuedRecordRequests.Enqueue(MoveTemp(InOnDataAvailable));
		bool bPreviousValue = false;
		HasActiveRecordRequest.compare_exchange_strong(bPreviousValue, true);
		if (bIsBuildingDerivedData || bPreviousValue)
		{
			return;
		}
	}

	BuildDerivedData();
}

void FSemanticSearchBuildCacheTask::BuildQuantizedEmbeddingData(const FIoHash& CodebookHash, TUniqueFunction<void(FQuantizedEmbeddingDerivedData&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BuildQuantizedEmbeddingData");
	{
		QueuedQuantizedRequests.Enqueue(MoveTemp(InOnDataAvailable));
		bool bPreviousValue = false;
		HasActiveQuantizedRequest.compare_exchange_strong(bPreviousValue, true);
		if (bPreviousValue)
		{
			return;
		}
	}

	BuildQuantizedDerivedData(CodebookHash, /*bBuildOnMiss=*/true);
}

void FSemanticSearchBuildCacheTask::GetQuantizedEmbeddingData(
	const FIoHash& CodebookHash,
	TUniqueFunction<void(FQuantizedEmbeddingDerivedData&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable,
	bool bBuildOnMiss)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetQuantizedEmbeddingData");

	{
		QueuedQuantizedRequests.Enqueue(MoveTemp(InOnDataAvailable));
		bool bPreviousValue = false;
		HasActiveQuantizedRequest.compare_exchange_strong(bPreviousValue, true);
		if (bPreviousValue)
		{
			return;
		}
	}

	DerivedData::FCacheKey QuantizedKey = GenerateQuantizedCacheKey(AssetKey, CodebookHash);

	using namespace DerivedData;

	FCacheGetChunkRequest Request;
	Request.Name = DDCRequestName;
	Request.Key = QuantizedKey;
	Request.Id = GetQuantizedEmbeddingDatachunkId();
	Request.Policy = GetCachePolicy();

	FRequestBarrier Barrier(*this);
	GetChunksFromCache({ Request }, *this,
		[this, CodebookHash, bBuildOnMiss, SelfKeepAlive = AsShared()](FCacheGetChunkResponse&& Response) mutable
		{
			if (Response.Status == EStatus::Ok && Response.RawData.GetSize() > 0)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetQuantizedEmbeddingData::DDCHit");
				FQuantizedEmbeddingDerivedData Data;
				FMemoryReaderView Reader(Response.RawData.GetView(), true);
				SerializeQuantizedEmbedding(Data, Reader);
				Response.RawData.Reset();
				BroadcastQueuedQuantizedRequest(MoveTemp(Data), FString(), EAssetIndexFailureReason::None);
			}
			else
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetQuantizedEmbeddingData::DDCMiss");
				BuildQuantizedDerivedData(CodebookHash, bBuildOnMiss);
			}
		});
}

void FSemanticSearchBuildCacheTask::GetRecordData(
	TUniqueFunction<void(FEmbeddingDerivedData&&, FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable,
	bool bBuildOnMiss)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetRecordData");
	{
		FReadScopeLock ReadLock(IsBuildingDerivedDataLock);
		QueuedRecordRequests.Enqueue(MoveTemp(InOnDataAvailable));
		bool bPreviousValue = false;
		HasActiveRecordRequest.compare_exchange_strong(bPreviousValue, true);
		if (bIsBuildingDerivedData || bPreviousValue)
		{
			return;
		}
	}

	using namespace DerivedData;

	FCacheGetRequest Request;
	Request.Name = DDCRequestName;
	Request.Key = AssetKey;
	Request.Policy = GetCachePolicy();

	FRequestBarrier Barrier(*this);
	GetRecordsFromCache({ Request }, *this,
		[this, bBuildOnMiss, SelfKeepAlive = AsShared()](FCacheGetResponse&& Response) mutable
		{
			if (Response.Status == EStatus::Ok)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetRecordData::DDCHit");

				FEmbeddingDerivedData EmbeddingData;
				const FValueWithId& EmbeddingValue = Response.Record.GetValue(GetEmbeddingDatachunkId());
				if (EmbeddingValue.HasData())
				{
					FSharedBuffer RawBuffer = EmbeddingValue.GetData().Decompress();
					FMemoryReaderView Reader(RawBuffer.GetView(), true);
					SerializeEmbedding(EmbeddingData, Reader);
				}

				FCaptionDerivedData CaptionData;
				const FValueWithId& CaptionValue = Response.Record.GetValue(GetCaptionDatachunkId());
				if (CaptionValue.HasData())
				{
					FSharedBuffer RawBuffer = CaptionValue.GetData().Decompress();
					FMemoryReaderView Reader(RawBuffer.GetView(), true);
					SerializeCaption(CaptionData, Reader);
				}

				BroadcastQueuedRecordRequest(MoveTemp(EmbeddingData), MoveTemp(CaptionData), FString(), EAssetIndexFailureReason::None);
			}
			else if (Response.Status != EStatus::Canceled)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetRecordData::DDCMiss");
				if (bBuildOnMiss)
				{
					this->BuildDerivedData();
				}
				else
				{
					// Cache miss without a build fallback — not a failure to mark.
					BroadcastQueuedRecordRequest(
						FEmbeddingDerivedData(), FCaptionDerivedData(), FString(TEXT("Not cached")), EAssetIndexFailureReason::None);
				}
			}
			else
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::GetRecordData::DDCCanceled");
				BroadcastQueuedRecordRequest(
					FEmbeddingDerivedData(), FCaptionDerivedData(), FString(TEXT("The data request was cancelled")), EAssetIndexFailureReason::None);
			}
		});
}

void FSemanticSearchBuildCacheTask::CacheData()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::CacheData");
	{
		FReadScopeLock ReadLock(IsBuildingDerivedDataLock);
		if (bIsBuildingDerivedData)
		{
			return;
		}
	}

	using namespace DerivedData;

	FCacheGetRequest Request;
	Request.Name = DDCRequestName;
	Request.Key = AssetKey;
	Request.Policy = GetCachePolicy() | ECachePolicy::SkipData;

	FRequestBarrier Barrier(*this);
	GetRecordsFromCache({ Request }, *this, [this, SelfKeepAlive = AsShared()](FCacheGetResponse&& Response) mutable
		{
			if (Response.Status != EStatus::Ok && Response.Status != EStatus::Canceled)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::CachedData::DDCMiss");
				BuildDerivedData();
			}
		});
}

DerivedData::FCacheKey FSemanticSearchBuildCacheTask::GenerateCacheKey(const FAssetData& InAssetData, const TSharedRef<IAssetProcessor>& InAssetProcessor, const FAssetIndexingContext& Context)
{
	constexpr FGuid SemanticSearchDerivedDataGuid(0x538A7DB0, 0x80304195, 0x84016942, 0xD8879E0A);
	FMemoryHasherBlake3 HashWriter;

	// The Hasher won't modify the value
	HashWriter << const_cast<FGuid&>(SemanticSearchDerivedDataGuid);
	if (!InAssetProcessor->GenerateAssetHash(InAssetData, HashWriter))
	{
		// Invalid Key Generation
		return DerivedData::FCacheKey{};
	}

	if (!Context.EmbeddingProvider)
	{
		return DerivedData::FCacheKey{};
	}
	uint32 ConfigHash = Context.ProviderConfigHash;
	HashWriter << ConfigHash;

	DerivedData::FCacheKey CacheKey;
	CacheKey.Hash = HashWriter.Finalize();
	CacheKey.Bucket = GetCacheKeyBucket(InAssetProcessor);
	return CacheKey;
}

DerivedData::FCacheKey FSemanticSearchBuildCacheTask::GenerateQuantizedCacheKey(
	const DerivedData::FCacheKey& BaseCacheKey, const FIoHash& CodebookHash)
{
	FMemoryHasherBlake3 HashWriter;

	// Combine base key hash with codebook hash
	FIoHash BaseHash = BaseCacheKey.Hash;
	HashWriter << BaseHash;
	FIoHash MutableCodebookHash = CodebookHash;
	HashWriter << MutableCodebookHash;

	DerivedData::FCacheKey QuantizedKey;
	QuantizedKey.Hash = HashWriter.Finalize();
	QuantizedKey.Bucket = BaseCacheKey.Bucket;
	return QuantizedKey;
}

DerivedData::FCacheBucket FSemanticSearchBuildCacheTask::GetCacheKeyBucket(const TSharedRef<IAssetProcessor>& InAssetProcessor)
{
	TStringBuilder<256> Builder;
	Builder.Append(TEXTVIEW("SemanticSearch"));
	Builder.Append(InAssetProcessor->GetProcessSubBucketName());
	return DerivedData::FCacheBucket(FStringView(Builder));
}


int32 FSemanticSearchBuildCacheTask::GetNumBuildsStarted()
{
	return NumBuildsStarted.load(std::memory_order_relaxed);
}

void FSemanticSearchBuildCacheTask::BuildDerivedData()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BuildDerivedData");
	{
		FWriteScopeLock WriteLock(IsBuildingDerivedDataLock);
		if (bIsBuildingDerivedData)
		{
			return;
		}

		bIsBuildingDerivedData = true;
	}
	NumBuildsStarted.fetch_add(1, std::memory_order_relaxed);

	DispatchBuildAttempt(AssetProcessor->SupportsSlowPath() ? Context.SlowPathMode : ESlowPathMode::Disabled);
}

void FSemanticSearchBuildCacheTask::DispatchBuildAttempt(ESlowPathMode Mode)
{
	if (!ISemanticSearchModule::IsEnabled() || IsCanceled())
	{
		BroadcastQueuedRequests({}, {}, FString(TEXT("Semantic search indexing was canceled or disabled.")), EAssetIndexFailureReason::None);
		return;
	}

	const bool bSlowPath = (Mode == ESlowPathMode::Force);

	DerivedData::FRequestBarrier Barrier(*this);
	AssetProcessor->GenerateCaptionRequest(Asset, bSlowPath, *this,
		[this, Mode, SelfKeepAlive = AsShared(), Revision = FSemanticSearchModule::GetEnabledStateRevision()]
		(bool bHasGeneratedRequest, FCaptionRequest&& CaptionRequest, FString&& ErrorMessage, EAssetIndexFailureReason ProcessorReason)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BuildDerivedData::CaptionRequestReady");
			if (!ISemanticSearchModule::IsEnabled() || IsCanceled() || Revision != FSemanticSearchModule::GetEnabledStateRevision())
			{
				BroadcastQueuedRequests({}, {}, FString(TEXT("Semantic search indexing was canceled or disabled.")), EAssetIndexFailureReason::None);
				return;
			}
			if (bHasGeneratedRequest)
			{
				if (TSharedPtr<IEmbeddingProvider> EmbeddingProvider = Context.EmbeddingProvider)
				{
					EmbeddingProvider->GenerateCaptionAsync(MoveTemp(CaptionRequest), [this, EmbeddingProvider, SelfKeepAlive = AsShared(), Revision](FCaptionResponse&& Caption)
						{
							TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BuildDerivedData::CaptionResponseReceived");
							if (!ISemanticSearchModule::IsEnabled() || IsCanceled() || Revision != FSemanticSearchModule::GetEnabledStateRevision())
							{
								BroadcastQueuedRequests({}, {}, FString(TEXT("Semantic search indexing was canceled or disabled.")), EAssetIndexFailureReason::None);
								return;
							}
							if (Caption.ErrorMessage.IsEmpty())
							{
								FString CaptionString = Caption.Caption;
								EmbeddingProvider->GenerateEmbeddingAsync(CaptionString, [this, UsedCaption = MoveTemp(Caption), SelfKeepAlive = AsShared(), Revision](FEmbeddingResponse&& Embedding) mutable
									{
										TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BuildDerivedData::EmbeddingResponseReceived");
										// Once this check passes, the final provider response may finish processing and
										// writing DDC even if disable races with this callback; cancellation drains the task.
										if (!ISemanticSearchModule::IsEnabled() || IsCanceled() || Revision != FSemanticSearchModule::GetEnabledStateRevision())
										{
											BroadcastQueuedRequests({}, {}, FString(TEXT("Semantic search indexing was canceled or disabled.")), EAssetIndexFailureReason::None);
											return;
										}
										if (Embedding.ErrorMessage.IsEmpty())
										{
											FCaptionDerivedData CaptionDerivedData;
											CaptionDerivedData.Caption = MoveTemp(UsedCaption.Caption);
											CaptionDerivedData.Keywords = MoveTemp(UsedCaption.Keywords);
											FEmbeddingDerivedData EmbeddingDerivedData;
											EmbeddingDerivedData.Embedding = Embedding.Embedding;

											if (AssetKey == GenerateCacheKey(*Asset, AssetProcessor, Context))
											{
												using namespace DerivedData;

												FCacheRecordBuilder RecordBuilder(AssetKey);

												// Save the caption and keywords
												{
													TArray<uint8> Buffer;
													FMemoryWriter Writer(Buffer);
													SerializeCaption(CaptionDerivedData, Writer);
													RecordBuilder.AddValue(GetCaptionDatachunkId(), MakeSharedBufferFromArray(MoveTemp(Buffer)));
												}

												// Save the embeddings
												{
													TArray<uint8> Buffer;
													FMemoryWriter Writer(Buffer);
													SerializeEmbedding(EmbeddingDerivedData, Writer);
													RecordBuilder.AddValue(GetEmbeddingDatachunkId(), MakeSharedBufferFromArray(MoveTemp(Buffer)));
												}

												DerivedData::FCachePutRequest PutRequest{ DDCRequestName, RecordBuilder.Build(), GetCachePolicy() | ECachePolicy::SkipData };

												FRequestBarrier Barrier(*this);
												PutRecordsInCache(
													{ PutRequest },
													*this,
													[AssetPtr = Asset](DerivedData::FCachePutResponse&& Response)
													{
														TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BuildDerivedData::DDCPutResponse");
														if (Response.Status == EStatus::Ok)
														{
															UE_LOGF(LogSemanticSearch, Verbose, "Successfully stored semantic data in DDC for: %ls", *AssetPtr->GetObjectPathString());
														}
														else
														{
															UE_LOGF(LogSemanticSearch, Verbose, "Failed to store data in DDC for: %ls (%ls)", *AssetPtr->GetObjectPathString(), *WriteToString<256>(Response.Status));
														}
													});

												BroadcastQueuedRequests(MoveTemp(EmbeddingDerivedData), MoveTemp(CaptionDerivedData), FString(), EAssetIndexFailureReason::None);
											}
											else
											{
												UE_LOGF(LogSemanticSearch, Verbose, "Data used to generate the semantic data changed while building it for: %ls, Result won't be saved to DDC since they might be inaccurate", *Asset->GetObjectPathString());
												BroadcastQueuedRequests(MoveTemp(EmbeddingDerivedData), MoveTemp(CaptionDerivedData), FString(), EAssetIndexFailureReason::None);
											}
										}
										else
										{
											// Embedding-step failure (provider).
											BroadcastQueuedRequests({}, {}, MoveTemp(Embedding.ErrorMessage), Embedding.FailureReason);
										}

									}, this);
							}
							else
							{
								// Caption-step failure (provider).
								BroadcastQueuedRequests({}, {}, MoveTemp(Caption.ErrorMessage), Caption.FailureReason);
							}
						}, this);
				}
				else
				{
					BroadcastQueuedRequests({}, {}, FString(TEXT("No Embedding provider is active")), EAssetIndexFailureReason::Provider);
				}
			}
			else
			{
				// Pre-processor failure. If this was the fast attempt under Fallback mode, retry as Force.
				if (Mode == ESlowPathMode::Fallback && AssetProcessor->SupportsSlowPath())
				{
					UE_LOGF(LogSemanticSearch, Verbose, "Fast preprocessor failed for %ls; falling back to slow path", *Asset->GetObjectPathString());
					DispatchBuildAttempt(ESlowPathMode::Force);
					return;
				}
				BroadcastQueuedRequests({}, {}, MoveTemp(ErrorMessage), ProcessorReason);
			}
		});
}


TUniqueFunction<void(FEmbeddingDerivedData&&, FString&&, EAssetIndexFailureReason)> FSemanticSearchBuildCacheTask::NoLock_GetEmbeddingRequest()
{
	TArray<TUniqueFunction<void(FEmbeddingDerivedData&&, FString&&, EAssetIndexFailureReason)>, TInlineAllocator<4>> Callbacks;
	bool bPreviousValue = true;
	HasActiveEmbeddingRequest.compare_exchange_strong(bPreviousValue, false);
	if (bPreviousValue)
	{
		TUniqueFunction<void(FEmbeddingDerivedData&&, FString&&, EAssetIndexFailureReason)> Callback;
		while (QueuedEmbeddingRequests.Dequeue(Callback))
		{
			Callbacks.Add(MoveTemp(Callback));
		}
	}

	if (Callbacks.IsEmpty())
	{
		return {};
	}

	return [Callbacks = MoveTemp(Callbacks)](FEmbeddingDerivedData&& EmbeddingData, FString&& ErrorMessage, EAssetIndexFailureReason Reason) mutable
	{
		for (int32 Index = 0; Index < Callbacks.Num(); ++Index)
		{
			if (Callbacks[Index])
			{
				if (Index < Callbacks.Num() - 1)
				{
					Callbacks[Index](FEmbeddingDerivedData(EmbeddingData), FString(ErrorMessage), Reason);
				}
				else
				{
					Callbacks[Index](MoveTemp(EmbeddingData), MoveTemp(ErrorMessage), Reason);
				}
			}
		}
	};
}

TUniqueFunction<void(FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)> FSemanticSearchBuildCacheTask::NoLock_GetCaptionRequests()
{
	TArray<TUniqueFunction<void(FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)>, TInlineAllocator<4>> Callbacks;
	bool bPreviousValue = true;
	HasActiveCaptionRequest.compare_exchange_strong(bPreviousValue, false);
	if (bPreviousValue)
	{
		TUniqueFunction<void(FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)> Callback;
		while (QueuedCaptionRequests.Dequeue(Callback))
		{
			Callbacks.Add(MoveTemp(Callback));
		}
	}

	if (Callbacks.IsEmpty())
	{
		return {};
	}

	return [Callbacks = MoveTemp(Callbacks)](FCaptionDerivedData&& CaptionData, FString&& ErrorMessage, EAssetIndexFailureReason Reason) mutable
	{
		for (int32 Index = 0; Index < Callbacks.Num(); ++Index)
		{
			if (Callbacks[Index])
			{
				if (Index < Callbacks.Num() - 1)
				{
					Callbacks[Index](FCaptionDerivedData(CaptionData), FString(ErrorMessage), Reason);
				}
				else
				{
					Callbacks[Index](MoveTemp(CaptionData), MoveTemp(ErrorMessage), Reason);
				}
			}
		}
	};
}

void FSemanticSearchBuildCacheTask::BroadcastQueuedEmbeddingRequest(FEmbeddingDerivedData&& EmbeddingData, FString&& ErrorMessage, EAssetIndexFailureReason Reason)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BroadcastEmbeddingRequest");
	TUniqueFunction<void(FEmbeddingDerivedData&&, FString&&, EAssetIndexFailureReason)> EmbeddingCallback;
	{
		FWriteScopeLock WriteLock(IsBuildingDerivedDataLock);
		EmbeddingCallback = NoLock_GetEmbeddingRequest();
	}

	if (EmbeddingCallback)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BroadcastEmbeddingRequest::Dispatch");
		EmbeddingCallback(MoveTemp(EmbeddingData), MoveTemp(ErrorMessage), Reason);
	}
}

void FSemanticSearchBuildCacheTask::BroadcastQueuedCaptionRequest(FCaptionDerivedData&& CaptionData, FString&& ErrorMessage, EAssetIndexFailureReason Reason)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BroadcastCaptionRequest");
	TUniqueFunction<void(FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)> CaptionCallback;
	{
		FWriteScopeLock WriteLock(IsBuildingDerivedDataLock);
		CaptionCallback = NoLock_GetCaptionRequests();
	}

	if (CaptionCallback)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BroadcastCaptionRequest::Dispatch");
		CaptionCallback(MoveTemp(CaptionData), MoveTemp(ErrorMessage), Reason);
	}
}

void FSemanticSearchBuildCacheTask::BroadcastQueuedRequests(FEmbeddingDerivedData&& EmbeddingData, FCaptionDerivedData&& CaptionData, FString&& ErrorMessage, EAssetIndexFailureReason Reason)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BroadcastAllRequests");
	TUniqueFunction<void(FEmbeddingDerivedData&&, FString&&, EAssetIndexFailureReason)> EmbeddingCallback;
	TUniqueFunction<void(FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)> CaptionCallback;
	TUniqueFunction<void(FEmbeddingDerivedData&&, FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)> RecordCallback;

	{
		FWriteScopeLock WriteLock(IsBuildingDerivedDataLock);
		bIsBuildingDerivedData = false;
		EmbeddingCallback = NoLock_GetEmbeddingRequest();
		CaptionCallback = NoLock_GetCaptionRequests();
		RecordCallback = NoLock_GetRecordRequests();
	}

	// Count remaining consumers to know when we can move vs copy
	int32 RemainingConsumers = !!EmbeddingCallback + !!CaptionCallback + !!RecordCallback;

	if (EmbeddingCallback)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BroadcastAllRequests::DispatchEmbedding");
		--RemainingConsumers;
		if (RemainingConsumers > 0)
		{
			EmbeddingCallback(FEmbeddingDerivedData(EmbeddingData), FString(ErrorMessage), Reason);
		}
		else
		{
			EmbeddingCallback(MoveTemp(EmbeddingData), MoveTemp(ErrorMessage), Reason);
		}
	}

	if (RecordCallback)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BroadcastAllRequests::DispatchRecord");
		--RemainingConsumers;
		if (RemainingConsumers > 0)
		{
			RecordCallback(FEmbeddingDerivedData(EmbeddingData), FCaptionDerivedData(CaptionData), FString(ErrorMessage), Reason);
		}
		else
		{
			RecordCallback(MoveTemp(EmbeddingData), MoveTemp(CaptionData), MoveTemp(ErrorMessage), Reason);
		}
	}

	if (CaptionCallback)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BroadcastAllRequests::DispatchCaption");
		CaptionCallback(MoveTemp(CaptionData), MoveTemp(ErrorMessage), Reason);
	}
}

TUniqueFunction<void(FQuantizedEmbeddingDerivedData&&, FString&&, EAssetIndexFailureReason)> FSemanticSearchBuildCacheTask::NoLock_GetQuantizedRequests()
{
	TArray<TUniqueFunction<void(FQuantizedEmbeddingDerivedData&&, FString&&, EAssetIndexFailureReason)>, TInlineAllocator<4>> Callbacks;
	bool bPreviousValue = true;
	HasActiveQuantizedRequest.compare_exchange_strong(bPreviousValue, false);
	if (bPreviousValue)
	{
		TUniqueFunction<void(FQuantizedEmbeddingDerivedData&&, FString&&, EAssetIndexFailureReason)> Callback;
		while (QueuedQuantizedRequests.Dequeue(Callback))
		{
			Callbacks.Add(MoveTemp(Callback));
		}
	}

	if (Callbacks.IsEmpty())
	{
		return {};
	}

	return [Callbacks = MoveTemp(Callbacks)](FQuantizedEmbeddingDerivedData&& Data, FString&& ErrorMessage, EAssetIndexFailureReason Reason) mutable
	{
		for (int32 Index = 0; Index < Callbacks.Num(); ++Index)
		{
			if (Callbacks[Index])
			{
				if (Index < Callbacks.Num() - 1)
				{
					Callbacks[Index](FQuantizedEmbeddingDerivedData(Data), FString(ErrorMessage), Reason);
				}
				else
				{
					Callbacks[Index](MoveTemp(Data), MoveTemp(ErrorMessage), Reason);
				}
			}
		}
	};
}

void FSemanticSearchBuildCacheTask::BroadcastQueuedQuantizedRequest(FQuantizedEmbeddingDerivedData&& QuantizedData, FString&& ErrorMessage, EAssetIndexFailureReason Reason)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BroadcastQuantizedRequest");
	TUniqueFunction<void(FQuantizedEmbeddingDerivedData&&, FString&&, EAssetIndexFailureReason)> QuantizedCallback = NoLock_GetQuantizedRequests();

	if (QuantizedCallback)
	{
		QuantizedCallback(MoveTemp(QuantizedData), MoveTemp(ErrorMessage), Reason);
	}
}

TUniqueFunction<void(FEmbeddingDerivedData&&, FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)> FSemanticSearchBuildCacheTask::NoLock_GetRecordRequests()
{
	TArray<TUniqueFunction<void(FEmbeddingDerivedData&&, FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)>, TInlineAllocator<4>> Callbacks;
	bool bPreviousValue = true;
	HasActiveRecordRequest.compare_exchange_strong(bPreviousValue, false);
	if (bPreviousValue)
	{
		TUniqueFunction<void(FEmbeddingDerivedData&&, FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)> Callback;
		while (QueuedRecordRequests.Dequeue(Callback))
		{
			Callbacks.Add(MoveTemp(Callback));
		}
	}

	if (Callbacks.IsEmpty())
	{
		return {};
	}

	return [Callbacks = MoveTemp(Callbacks)](FEmbeddingDerivedData&& EmbeddingData, FCaptionDerivedData&& CaptionData, FString&& ErrorMessage, EAssetIndexFailureReason Reason) mutable
	{
		for (int32 Index = 0; Index < Callbacks.Num(); ++Index)
		{
			if (Callbacks[Index])
			{
				if (Index < Callbacks.Num() - 1)
				{
					Callbacks[Index](FEmbeddingDerivedData(EmbeddingData), FCaptionDerivedData(CaptionData), FString(ErrorMessage), Reason);
				}
				else
				{
					Callbacks[Index](MoveTemp(EmbeddingData), MoveTemp(CaptionData), MoveTemp(ErrorMessage), Reason);
				}
			}
		}
	};
}

void FSemanticSearchBuildCacheTask::BroadcastQueuedRecordRequest(FEmbeddingDerivedData&& EmbeddingData, FCaptionDerivedData&& CaptionData, FString&& ErrorMessage, EAssetIndexFailureReason Reason)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BroadcastRecordRequest");
	TUniqueFunction<void(FEmbeddingDerivedData&&, FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)> RecordCallback;
	{
		FWriteScopeLock WriteLock(IsBuildingDerivedDataLock);
		RecordCallback = NoLock_GetRecordRequests();
	}

	if (RecordCallback)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BroadcastRecordRequest::Dispatch");
		RecordCallback(MoveTemp(EmbeddingData), MoveTemp(CaptionData), MoveTemp(ErrorMessage), Reason);
	}
}

void FSemanticSearchBuildCacheTask::BuildQuantizedDerivedData(const FIoHash& CodebookHash, bool bBuildOnMiss)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SemanticSearch::BuildQuantizedDerivedData");

	// Get the float embedding (DDC hit in most cases, or triggers full BuildDerivedData if bBuildOnMiss)
	// SelfKeepAlive: BroadcastQueuedQuantizedRequest below can release the last strong ref (held by
	// BatchGetQuantizedRecordData's fallback BatchState) and self-destruct this FRequestOwner mid-callback
	// while an HTTP LaunchTask barrier on *this is still live up the stack.
	GetEmbeddingData([this, CodebookHash, SelfKeepAlive = AsShared()](FEmbeddingDerivedData&& EmbeddingData, FString&& Error, EAssetIndexFailureReason Reason)
		{
			if (!Error.IsEmpty() || EmbeddingData.Embedding.IsEmpty())
			{
				BroadcastQueuedQuantizedRequest(FQuantizedEmbeddingDerivedData(), MoveTemp(Error), Reason);
				return;
			}

			// Quantize on the consumer thread to avoid racing with index mutations (Need to revisit the pattern for that one)
			// SelfKeepAlive pins `this` until after the FRequestBarrier below exits — broadcasting can release the last
			// strong ref (held by batch state) and self-destruct this FRequestOwner mid-callback otherwise.
			FHybridSearchIndex::Get().QuantizeAsync(MoveTemp(EmbeddingData.Embedding),
				[this, CodebookHash, SelfKeepAlive = AsShared()](TArray<uint8>&& QuantizedCodes, bool bSuccess)
				{
					if (!bSuccess || QuantizedCodes.IsEmpty())
					{
						// Quantized index isn't trained — treat as retryable (once trained, the next attempt will succeed).
						BroadcastQueuedQuantizedRequest(FQuantizedEmbeddingDerivedData(), FString(TEXT("No trained quantized index")), EAssetIndexFailureReason::Provider);
						return;
					}

					FQuantizedEmbeddingDerivedData QuantizedData;
					QuantizedData.QuantizedEmbedding = MoveTemp(QuantizedCodes);

					// Write to DDC
					using namespace DerivedData;
					FCacheKey QuantizedKey = GenerateQuantizedCacheKey(AssetKey, CodebookHash);
					FCacheRecordBuilder RecordBuilder(QuantizedKey);
					TArray<uint8> Buffer;
					FMemoryWriter Writer(Buffer);
					SerializeQuantizedEmbedding(QuantizedData, Writer);
					RecordBuilder.AddValue(GetQuantizedEmbeddingDatachunkId(), MakeSharedBufferFromArray(MoveTemp(Buffer)));

					FCachePutRequest PutRequest{ DDCRequestName, RecordBuilder.Build(), GetCachePolicy() | ECachePolicy::SkipData };
					FRequestBarrier Barrier(*this);
					PutRecordsInCache({ PutRequest }, *this,
						[AssetPtr = Asset](FCachePutResponse&& Response)
						{
							if (Response.Status != DerivedData::EStatus::Ok)
							{
								UE_LOGF(LogSemanticSearch, Verbose, "Failed to store quantized codes in DDC for: %ls", *AssetPtr->GetObjectPathString());
							}
						});

					BroadcastQueuedQuantizedRequest(MoveTemp(QuantizedData), FString(), EAssetIndexFailureReason::None);
				});
		}, bBuildOnMiss);
}

// --- Batch DDC operations ---

/**
 * Shared state for a batch DDC Get() call.
 * Captures entries, callback, and request owner; destroyed when all responses complete.
 */
struct FBatchGetRecordState
{
	TArray<FBatchDDCEntry> Entries;
	TFunction<void(const FAssetData&, FEmbeddingDerivedData&&, FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)> Callback;
	bool bBuildOnMiss = true;
	TSharedPtr<DerivedData::FRequestOwner> RequestOwner;

	explicit FBatchGetRecordState(
		TFunction<void(const FAssetData&, FEmbeddingDerivedData&&, FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)>&& InCallback,
		bool bInBuildOnMiss)
		: Callback(MoveTemp(InCallback))
		, bBuildOnMiss(bInBuildOnMiss)
	{
	}
};

void FSemanticSearchBuildCacheTask::BatchGetRecordData(
	TArray<FBatchDDCEntry>&& Entries,
	TFunctionRef<TSharedPtr<DerivedData::FRequestOwner>()> CreateRequestOwner,
	TFunction<void(const FAssetData&, FEmbeddingDerivedData&&, FCaptionDerivedData&&, FString&&, EAssetIndexFailureReason)> OnAssetResult,
	bool bBuildOnMiss)
{
	using namespace DerivedData;

	if (Entries.IsEmpty())
	{
		return;
	}

	TSharedRef<FBatchGetRecordState> BatchState = MakeShared<FBatchGetRecordState>(MoveTemp(OnAssetResult), bBuildOnMiss);
	TArray<FCacheGetRequest> Requests;
	Requests.Reserve(Entries.Num());

	BatchState->Entries = MoveTemp(Entries);

	for (int32 i = 0; i < BatchState->Entries.Num(); ++i)
	{
		const FBatchDDCEntry& Entry = BatchState->Entries[i];

		FCacheGetRequest Request;
		Request.Name = Entry.Task->GetDDCRequestName();
		Request.Key = Entry.CacheKey;
		Request.Policy = GetCachePolicy();
		Request.UserData = static_cast<uint64>(i);
		Requests.Add(MoveTemp(Request));
	}

	auto OnResponse = [BatchState](FCacheGetResponse&& Response)
		{
			const int32 EntryIndex = static_cast<int32>(Response.UserData);
			FBatchDDCEntry& Entry = BatchState->Entries[EntryIndex];

			if (Response.Status == EStatus::Ok)
			{
				FEmbeddingDerivedData EmbData;
				const FValueWithId& EmbVal = Response.Record.GetValue(GetEmbeddingDatachunkId());
				if (EmbVal.HasData())
				{
					FSharedBuffer Buf = EmbVal.GetData().Decompress();
					FMemoryReaderView Reader(Buf.GetView(), true);
					SerializeEmbedding(EmbData, Reader);
				}

				FCaptionDerivedData CapData;
				const FValueWithId& CapVal = Response.Record.GetValue(GetCaptionDatachunkId());
				if (CapVal.HasData())
				{
					FSharedBuffer Buf = CapVal.GetData().Decompress();
					FMemoryReaderView Reader(Buf.GetView(), true);
					SerializeCaption(CapData, Reader);
				}

				BatchState->Callback(Entry.Asset, MoveTemp(EmbData), MoveTemp(CapData), FString(), EAssetIndexFailureReason::None);
			}
			else if (Response.Status != EStatus::Canceled)
			{
				// A miss may race cancellation of the build task and its separate chunk owner.
				if (Entry.Task && Entry.Task->IsCanceled())
				{
					BatchState->Callback(Entry.Asset, FEmbeddingDerivedData(), FCaptionDerivedData(), FString(TEXT("Cancelled")), EAssetIndexFailureReason::None);
				}
				// We already know DDC missed from the batch Get, so skip the redundant lookup and go straight to a build.
				else if (BatchState->bBuildOnMiss && Entry.Task)
				{
					Entry.Task->BuildRecordData(
						[Asset = FAssetData(Entry.Asset), Callback = BatchState->Callback](
							FEmbeddingDerivedData&& EmbData,
							FCaptionDerivedData&& CapData,
							FString&& Error,
							EAssetIndexFailureReason Reason) mutable
						{
							Callback(Asset, MoveTemp(EmbData), MoveTemp(CapData), MoveTemp(Error), Reason);
						});
				}
				else
				{
					// Cache miss without a build fallback — not a failure to mark.
					BatchState->Callback(Entry.Asset, FEmbeddingDerivedData(), FCaptionDerivedData(), FString(TEXT("Not cached")), EAssetIndexFailureReason::None);
				}
			}
			else
			{
				// Cancel — not a failure to mark.
				BatchState->Callback(Entry.Asset, FEmbeddingDerivedData(), FCaptionDerivedData(), FString(TEXT("Cancelled")), EAssetIndexFailureReason::None);
			}
		};

	BatchState->RequestOwner = CreateRequestOwner();
	if (!BatchState->RequestOwner)
	{
		return;
	}
	FRequestBarrier Barrier(*BatchState->RequestOwner);
	GetRecordsFromCache(Requests, *BatchState->RequestOwner, MoveTemp(OnResponse));
}

/**
 * Shared state for a quantized batch DDC operation (requires two parallel batch Get calls).
 */
struct FBatchGetQuantizedState
{
	struct FEntry
	{
		FAssetData Asset;
		TSharedPtr<FSemanticSearchBuildCacheTask> Task;
		DerivedData::FCacheKey BaseKey;
		DerivedData::FCacheKey QuantizedKey;
	};

	TArray<FEntry> Entries;
	TFunction<void(const FAssetData&, FCaptionDerivedData&&, FQuantizedEmbeddingDerivedData&&, FString&&, EAssetIndexFailureReason)> Callback;
	bool bBuildOnMiss = true;
	FIoHash CodebookHash;
	TSharedPtr<DerivedData::FRequestOwner> BaseRequestOwner;
	TSharedPtr<DerivedData::FRequestOwner> QuantizedRequestOwner;

	// Per-asset tracking: atomic counter + partial results
	struct FPerAssetTracker
	{
		FCriticalSection Lock;
		FCaptionDerivedData CaptionResult;
		FQuantizedEmbeddingDerivedData QuantizedResult;
		FString Error;
		EAssetIndexFailureReason Reason = EAssetIndexFailureReason::None;
		std::atomic<int32> CompletedCount{0};
	};
	TArray<TUniquePtr<FPerAssetTracker>> Trackers;

	explicit FBatchGetQuantizedState(
		TFunction<void(const FAssetData&, FCaptionDerivedData&&, FQuantizedEmbeddingDerivedData&&, FString&&, EAssetIndexFailureReason)>&& InCallback,
		bool bInBuildOnMiss, const FIoHash& InCodebookHash)
		: Callback(MoveTemp(InCallback))
		, bBuildOnMiss(bInBuildOnMiss)
		, CodebookHash(InCodebookHash)
	{
	}
};

void FSemanticSearchBuildCacheTask::BatchGetQuantizedRecordData(
	TArray<FBatchDDCEntry>&& Entries,
	const FIoHash& CodebookHash,
	TFunctionRef<TSharedPtr<DerivedData::FRequestOwner>()> CreateRequestOwner,
	TFunction<void(const FAssetData&, FCaptionDerivedData&&, FQuantizedEmbeddingDerivedData&&, FString&&, EAssetIndexFailureReason)> OnAssetResult,
	bool bBuildOnMiss)
{
	using namespace DerivedData;

	if (Entries.IsEmpty())
	{
		return;
	}

	TSharedRef<FBatchGetQuantizedState> BatchState = MakeShared<FBatchGetQuantizedState>(MoveTemp(OnAssetResult), bBuildOnMiss, CodebookHash);
	TArray<FCacheGetChunkRequest> BaseRequests;
	TArray<FCacheGetRequest> QuantizedRequests;
	BaseRequests.Reserve(Entries.Num());
	QuantizedRequests.Reserve(Entries.Num());
	BatchState->Entries.Reserve(Entries.Num());

	for (int32 i = 0; i < Entries.Num(); ++i)
	{
		FBatchDDCEntry& Entry = Entries[i];
		FCacheKey QuantizedKey = GenerateQuantizedCacheKey(Entry.CacheKey, CodebookHash);

		const uint64 EntryIdx = static_cast<uint64>(BatchState->Entries.Num());

		// Base caption chunk request (skips the embedding payload we don't need here)
		{
			FCacheGetChunkRequest Request;
			Request.Name = Entry.Task->GetDDCRequestName();
			Request.Key = Entry.CacheKey;
			Request.Id = GetCaptionDatachunkId();
			Request.Policy = GetCachePolicy();
			Request.UserData = EntryIdx;
			BaseRequests.Add(MoveTemp(Request));
		}

		// Quantized record request (for quantized codes)
		{
			FCacheGetRequest Request;
			Request.Name = Entry.Task->GetDDCRequestName();
			Request.Key = QuantizedKey;
			Request.Policy = GetCachePolicy();
			Request.UserData = EntryIdx;
			QuantizedRequests.Add(MoveTemp(Request));
		}

		BatchState->Entries.Add({ MoveTemp(Entry.Asset), MoveTemp(Entry.Task), MoveTemp(Entry.CacheKey), MoveTemp(QuantizedKey) });
		BatchState->Trackers.Add(MakeUnique<FBatchGetQuantizedState::FPerAssetTracker>());
	}

	auto TryFireCallback = [BatchState](int32 EntryIndex)
	{
		FBatchGetQuantizedState::FPerAssetTracker& Tracker = *BatchState->Trackers[EntryIndex];
		if (Tracker.CompletedCount.fetch_add(1, std::memory_order_acq_rel) == 1)
		{

			// Fix this.
			FScopeLock ScopeLock(&Tracker.Lock);
			BatchState->Callback(BatchState->Entries[EntryIndex].Asset, MoveTemp(Tracker.CaptionResult), MoveTemp(Tracker.QuantizedResult), MoveTemp(Tracker.Error), Tracker.Reason);
		}
	};

	// Batch 1: Caption chunk only (the embedding chunk in the base record is not needed here)
	auto OnBaseResponse = [BatchState, TryFireCallback](FCacheGetChunkResponse&& Response)
		{
			const int32 EntryIndex = static_cast<int32>(Response.UserData);
			FBatchGetQuantizedState::FPerAssetTracker& Tracker = *BatchState->Trackers[EntryIndex];
			FBatchGetQuantizedState::FEntry& Entry = BatchState->Entries[EntryIndex];

			if (Response.Status == EStatus::Ok && Response.RawData.GetSize() > 0)
			{
				FCaptionDerivedData CapData;
				FMemoryReaderView Reader(Response.RawData.GetView(), true);
				SerializeCaption(CapData, Reader);
				Response.RawData.Reset();

				FScopeLock ScopeLock(&Tracker.Lock);
				Tracker.CaptionResult = MoveTemp(CapData);
			}
			else if (Response.Status != EStatus::Canceled && BatchState->bBuildOnMiss && Entry.Task && !Entry.Task->IsCanceled())
			{
				// We already know DDC missed from the batch Get, so skip the redundant lookup and go straight to a build.
				Entry.Task->BuildCaptionData(
					[BatchState, EntryIndex, TryFireCallback](
						FCaptionDerivedData&& CapData, FString&& Error, EAssetIndexFailureReason Reason) mutable
					{
						FBatchGetQuantizedState::FPerAssetTracker& FallbackTracker = *BatchState->Trackers[EntryIndex];
						{
							FScopeLock ScopeLock(&FallbackTracker.Lock);
							FallbackTracker.CaptionResult = MoveTemp(CapData);
							if (!Error.IsEmpty() && FallbackTracker.Error.IsEmpty())
							{
								FallbackTracker.Error = MoveTemp(Error);
								FallbackTracker.Reason = Reason;
							}
						}
						TryFireCallback(EntryIndex);
					});
				return; // TryFireCallback will be invoked by the nested callback
			}
			else if (Response.Status != EStatus::Canceled)
			{
				// Cache miss without a build fallback — not a failure to mark.
				FScopeLock ScopeLock(&Tracker.Lock);
				if (Tracker.Error.IsEmpty())
				{
					Tracker.Error = TEXT("Caption cache miss");
				}
			}
			else
			{
				// Cancel — not a failure to mark.
				FScopeLock ScopeLock(&Tracker.Lock);
				Tracker.Error = TEXT("Cancelled");
			}

			TryFireCallback(EntryIndex);
		};

	// Batch 2: Quantized records (quantized codes)
	auto OnQuantizedResponse = [BatchState, TryFireCallback](FCacheGetResponse&& Response)
		{
			const int32 EntryIndex = static_cast<int32>(Response.UserData);
			FBatchGetQuantizedState::FPerAssetTracker& Tracker = *BatchState->Trackers[EntryIndex];
			FBatchGetQuantizedState::FEntry& Entry = BatchState->Entries[EntryIndex];

			if (Response.Status == EStatus::Ok)
			{
				const FValueWithId& QVal = Response.Record.GetValue(GetQuantizedEmbeddingDatachunkId());
				if (QVal.HasData())
				{
					FQuantizedEmbeddingDerivedData QData;
					FSharedBuffer Buf = QVal.GetData().Decompress();
					FMemoryReaderView Reader(Buf.GetView(), true);
					SerializeQuantizedEmbedding(QData, Reader);

					FScopeLock ScopeLock(&Tracker.Lock);
					Tracker.QuantizedResult = MoveTemp(QData);
				}
			}
			else if (Response.Status != EStatus::Canceled && BatchState->bBuildOnMiss && Entry.Task && !Entry.Task->IsCanceled())
			{
				// We already know DDC missed from the batch Get, so skip the redundant lookup and go straight to a build.
				Entry.Task->BuildQuantizedEmbeddingData(BatchState->CodebookHash,
					[BatchState, EntryIndex, TryFireCallback](
						FQuantizedEmbeddingDerivedData&& QData, FString&& Error, EAssetIndexFailureReason Reason) mutable
					{
						FBatchGetQuantizedState::FPerAssetTracker& FallbackTracker = *BatchState->Trackers[EntryIndex];
						{
							FScopeLock ScopeLock(&FallbackTracker.Lock);
							FallbackTracker.QuantizedResult = MoveTemp(QData);
							if (!Error.IsEmpty() && FallbackTracker.Error.IsEmpty())
							{
								FallbackTracker.Error = MoveTemp(Error);
								FallbackTracker.Reason = Reason;
							}
						}
						TryFireCallback(EntryIndex);
					});
				return; // TryFireCallback called by the nested callback
			}
			else
			{
				// Cache miss / cancel — not a failure to mark.
				FScopeLock ScopeLock(&Tracker.Lock);
				if (Tracker.Error.IsEmpty())
				{
					Tracker.Error = Response.Status == EStatus::Canceled ? TEXT("Cancelled") : TEXT("Not cached");
				}
			}

			TryFireCallback(EntryIndex);
		};

	check(QuantizedRequests.Num() == BaseRequests.Num());
	BatchState->BaseRequestOwner = CreateRequestOwner();
	BatchState->QuantizedRequestOwner = CreateRequestOwner();
	if (!BatchState->BaseRequestOwner || !BatchState->QuantizedRequestOwner)
	{
		return;
	}

	FRequestBarrier BaseBarrier(*BatchState->BaseRequestOwner);
	FRequestBarrier QuantizedBarrier(*BatchState->QuantizedRequestOwner);
	GetChunksFromCache(BaseRequests, *BatchState->BaseRequestOwner, MoveTemp(OnBaseResponse));
	GetRecordsFromCache(QuantizedRequests, *BatchState->QuantizedRequestOwner, MoveTemp(OnQuantizedResponse));
}

}
