// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IO/HttpIoDispatcher.h"

#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "Containers/AnsiString.h"
#include "HAL/CriticalSection.h"
#include "IO/HttpIoDispatcherInternal.h"
#include "IO/IoChunkId.h"
#include "IO/IoDispatcherPrioritizer.h"
#include "IO/IoStoreOnDemand.h"
#include "Misc/ScopeLock.h"
#include "Misc/StringBuilder.h"

#include <atomic>

DEFINE_LOG_CATEGORY(LogHttpIoDispatcher);

namespace UE
{

////////////////////////////////////////////////////////////////////////////////
TSharedPtr<IHttpIoDispatcher> GHttpIoDispatcher;
const FIoHttpOptions FIoHttpOptions::Default = FIoHttpOptions();

// Prioritizer is held on the facade (not on the IHttpIoDispatcher instance)
// so callers can register before the dispatcher initializes - see
// SetPrioritizer doc comment. TSharedPtr storage with a critical section
// gives us:
//   * Thread-safe load/store (the lock guards the TSharedPtr fields)
//   * Read-side lifetime extension (Get returns a copy, ref count++)
//   * No use-after-free if the registering plugin shuts down while the HTTP
//     backend is mid-GetPriority - the in-flight caller's TSharedPtr keeps
//     the instance alive until they're done.
static FCriticalSection							GHttpPrioritizerLock;
static TSharedPtr<IIoDispatcherPrioritizer>		GHttpPrioritizer;

// Held on the facade for the same reasons as the prioritizer. GHasHttpLocalChunkSource lets the issue path skip the
// lock when no source is registered.
static FMutex									GHttpLocalChunkSourceLock;
static TSharedPtr<IIoHttpLocalChunkSource>		GHttpLocalChunkSource;
static std::atomic<bool>						GHasHttpLocalChunkSource = false;

////////////////////////////////////////////////////////////////////////////////
FIoHttpHeaders& FIoHttpHeaders::Add(FAnsiString&& HeaderName, FAnsiString&& HeaderValue)
{
	Headers.Add(MoveTemp(HeaderName));
	Headers.Add(MoveTemp(HeaderValue));
	return *this;
}

FIoHttpHeaders& FIoHttpHeaders::Add(FAnsiStringView HeaderName, FAnsiStringView HeaderValue)
{
	Headers.Emplace(HeaderName);
	Headers.Emplace(HeaderValue);
	return *this;
}

FAnsiStringView FIoHttpHeaders::Get(FAnsiStringView Key) const
{
	for (int32 Idx = 0, Count = Headers.Num(); Idx < Count; Idx += 2)
	{
		FAnsiStringView Header = Headers[Idx];
		if (Header.Equals(Key, ESearchCase::IgnoreCase))
		{
			return Headers[Idx + 1];
		}
	}

	return FAnsiStringView();
}

FAnsiStringView FIoHttpHeaders::Get(const FAnsiString& Key) const
{
	FAnsiStringView KeyView = Key;
	return Get(KeyView);
}

bool FIoHttpHeaders::Remove(FAnsiStringView Key)
{
	for (int32 Idx = 0, Count = Headers.Num(); Idx < Count; Idx += 2)
	{
		if (FAnsiStringView(Headers[Idx]).Equals(Key, ESearchCase::IgnoreCase))
		{
			Headers.RemoveAt(Idx, 2);
			return true;
		}
	}

	return false;
}

TArray<FAnsiString> FIoHttpHeaders::ToArray() &&
{
	return MoveTemp(Headers);
}

FIoHttpHeaders FIoHttpHeaders::Create(FAnsiString&& HeaderName, FAnsiString&& HeaderValue)
{
	FIoHttpHeaders Headers;
	Headers.Add(MoveTemp(HeaderName), MoveTemp(HeaderValue));
	return Headers;
}

FIoHttpHeaders FIoHttpHeaders::Create(FAnsiStringView HeaderName, FAnsiStringView HeaderValue)
{
	FIoHttpHeaders Headers;
	Headers.Add(HeaderName, HeaderValue);
	return Headers;
}

FIoHttpHeaders FIoHttpHeaders::Create(TArray<FAnsiString>&& Headers)
{
	check(Headers.IsEmpty() || ((Headers.Num() % 2) == 0));
	return FIoHttpHeaders(MoveTemp(Headers));
}

////////////////////////////////////////////////////////////////////////////////
FIoRelativeUrl FIoRelativeUrl::From(FAnsiStringView Url)
{
	if (Url.IsEmpty())
	{
		return FIoRelativeUrl();
	}

	if (Url[0] != ANSICHAR('/'))
	{
		TAnsiStringBuilder<128> Sb;
		Sb << "/" << Url;
		return FIoRelativeUrl(Sb.ToString());
	}

	return FIoRelativeUrl(Url);
}

////////////////////////////////////////////////////////////////////////////////
void FIoHttpRequest::Cancel()
{
	FIoHttpRequest ToCancel(*this);
	GHttpIoDispatcher->CancelRequest(ToCancel);
}

void FIoHttpRequest::UpdatePriorty(int32 NewPriority)
{
	FIoHttpRequest ToUpdate(*this);
	GHttpIoDispatcher->UpdateRequestPriority(ToUpdate, NewPriority);
}

void FIoHttpRequest::AllowBackgroundDownload()
{
	FIoHttpRequest ToUpdate(*this);
	GHttpIoDispatcher->AllowBackgroundDownload(ToUpdate);
}

EIoErrorCode FIoHttpRequest::Status() const
{
	return Handle.IsValid() ? Handle->GetStatus() : EIoErrorCode::InvalidCode;
}

FIoHttpRequest&	FIoHttpRequest::operator=(FIoHttpRequest&& Other)
{
	Handle = MoveTemp(Other.Handle);
	return *this;
}

////////////////////////////////////////////////////////////////////////////////
FIoHttpRequest FIoHttpBatch::Get(
	const FName& HostGroup,
	const FIoRelativeUrl& RelativeUrl,
	FIoHttpHeaders&& Headers,
	const FIoHttpOptions& Options,
	const FIoHash& ChunkHash,
	FIoHttpRequestCompleted&& OnCompleted)
{
	return GHttpIoDispatcher->CreateRequest(
		First,
		Last,
		HostGroup,
		RelativeUrl,
		Options,
		MoveTemp(Headers),
		MoveTemp(OnCompleted),
		&ChunkHash);
}

FIoHttpRequest FIoHttpBatch::Get(
	const FName& HostGroup,
	const FIoRelativeUrl& RelativeUrl,
	FIoHttpHeaders&& Headers,
	const FIoHttpOptions& Options,
	FIoHttpRequestCompleted&& OnCompleted)
{
	return GHttpIoDispatcher->CreateRequest(
		First,
		Last,
		HostGroup,
		RelativeUrl,
		Options,
		MoveTemp(Headers),
		MoveTemp(OnCompleted));
}

FIoHttpRequest FIoHttpBatch::Get(
	const FName& HostGroup,
	const FIoRelativeUrl& RelativeUrl,
	FIoHttpHeaders&& Headers,
	FIoHttpRequestCompleted&& OnCompleted)
{
	return Get(HostGroup, RelativeUrl, MoveTemp(Headers), FIoHttpOptions::Default, MoveTemp(OnCompleted));
}

FIoHttpRequest FIoHttpBatch::Get(
	const FName& HostGroup,
	const FIoRelativeUrl& RelativeUrl,
	FIoHttpRequestCompleted&& OnCompleted)
{
	return Get(HostGroup, RelativeUrl, FIoHttpHeaders(), FIoHttpOptions::Default, MoveTemp(OnCompleted));
}

void FIoHttpBatch::Issue()
{
	if (IIoHttpRequestHandle* ToIssue = First)
	{
		First = Last = nullptr;
		GHttpIoDispatcher->IssueRequest(*ToIssue);
	}
}

////////////////////////////////////////////////////////////////////////////////
bool FHttpIoDispatcher::IsInitialized()
{
	return GHttpIoDispatcher.IsValid();
}

FIoStatus FHttpIoDispatcher::Initialize(TSharedPtr<IHttpIoDispatcher> Dispatcher)
{
	if (GHttpIoDispatcher.IsValid())
	{
		return FIoStatus(EIoErrorCode::InvalidCode);
	}

	UE_LOGF(LogHttpIoDispatcher, Log, "Initializing HTTP I/O dispatcher");
	GHttpIoDispatcher = Dispatcher;

	return FIoStatus::Ok;
}

FIoStatus FHttpIoDispatcher::Shutdown()
{
	if (GHttpIoDispatcher.IsValid() == false)
	{
		return FIoStatus::Invalid;
	}

	UE_LOGF(LogHttpIoDispatcher, Log, "Shutting down HTTP I/O dispatcher");
	GHttpIoDispatcher->Shutdown();
	GHttpIoDispatcher.Reset();

	return FIoStatus::Ok;
}

void FHttpIoDispatcher::GetHttpStats(FOnDemandHttpStats& Out)
{
	if (GHttpIoDispatcher.IsValid())
	{
		GHttpIoDispatcher->GetHttpStats(Out);
	}
}

FIoStatus FHttpIoDispatcher::RegisterHostGroup(IoStore::FOnDemandRegisterHostGroupArgs&& Args)
{
	if (GHttpIoDispatcher.IsValid())
	{
		return GHttpIoDispatcher->RegisterHostGroup(MoveTemp(Args));
	}

	return FIoStatus(EIoErrorCode::InvalidCode, TEXT("HTTP I/O dispatcher is not initialized"));
}

bool FHttpIoDispatcher::IsHostGroupRegistered(const FName& HostGroup)
{
	return GHttpIoDispatcher.IsValid() ? GHttpIoDispatcher->IsHostGroupRegistered(HostGroup) : false;
}

FIoHttpBatch FHttpIoDispatcher::NewBatch()
{
	check(GHttpIoDispatcher.IsValid());
	return FIoHttpBatch();
}

FIoHttpRequest FHttpIoDispatcher::Get(
	const FName& HostGroup,
	const FIoRelativeUrl& RelativeUrl,
	FIoHttpHeaders&& Headers,
	const FIoHttpOptions& Options,
	FIoHttpRequestCompleted&& OnCompleted)
{
	ensure(GHttpIoDispatcher.IsValid());

	IIoHttpRequestHandle* First = nullptr;
	IIoHttpRequestHandle* Last = nullptr;

	FIoHttpRequest Request = GHttpIoDispatcher->CreateRequest(
		First,
		Last,
		HostGroup,
		RelativeUrl,
		Options,
		MoveTemp(Headers),
		MoveTemp(OnCompleted));

	if (ensure(First != nullptr))
	{
		GHttpIoDispatcher->IssueRequest(*First);
	}

	return Request; 
}

FIoHttpRequest FHttpIoDispatcher::Get(
	const FName& HostGroup,
	const FIoRelativeUrl& RelativeUrl,
	FIoHttpHeaders&& Headers,
	FIoHttpRequestCompleted&& OnCompleted)
{
	return Get(HostGroup, RelativeUrl, MoveTemp(Headers), FIoHttpOptions::Default, MoveTemp(OnCompleted));
}

FIoHttpRequest FHttpIoDispatcher::Get(
	const FName& HostGroup,
	const FIoRelativeUrl& RelativeUrl,
	FIoHttpRequestCompleted&& OnCompleted)
{
	return Get(HostGroup, RelativeUrl, FIoHttpHeaders(), FIoHttpOptions::Default, MoveTemp(OnCompleted));
}

FIoStatus FHttpIoDispatcher::CacheResponse(const FIoHttpResponse& Response)
{
	 check(GHttpIoDispatcher.IsValid());
	 return GHttpIoDispatcher->CacheResponse(Response);
}

FIoStatus FHttpIoDispatcher::EvictFromCache(const FIoHttpResponse& Response)
{
	check(GHttpIoDispatcher.IsValid());
	return GHttpIoDispatcher->EvictFromCache(Response);
}

FIoStatus FHttpIoDispatcher::EvictFromCache(const FIoHash& CacheKey)
{
	check(GHttpIoDispatcher.IsValid());
	return GHttpIoDispatcher->EvictFromCache(FIoHttpResponse(CacheKey, FIoBuffer(), EIoErrorCode::Ok, 200, EIoHttpResponseFlags::Cached));
}

void FHttpIoDispatcher::SetPrioritizer(TSharedPtr<IIoDispatcherPrioritizer> InPrioritizer)
{
	FScopeLock Lock(&GHttpPrioritizerLock);
	GHttpPrioritizer = MoveTemp(InPrioritizer);
}

TSharedPtr<IIoDispatcherPrioritizer> FHttpIoDispatcher::GetPrioritizer()
{
	FScopeLock Lock(&GHttpPrioritizerLock);
	return GHttpPrioritizer;
}

FIoHttpSuspension FHttpIoDispatcher::Suspend()
{
	FIoHttpSuspension Suspension;
	if (GHttpIoDispatcher.IsValid())
	{
		Suspension.SuspensionId = GHttpIoDispatcher->Suspend(Suspension.Downloads);
	}
	return Suspension;
}

static void SetLocalChunkSource(TSharedPtr<IIoHttpLocalChunkSource> Source)
{
	TUniqueLock Lock(GHttpLocalChunkSourceLock);
	GHasHttpLocalChunkSource.store(Source.IsValid(), std::memory_order_relaxed);
	GHttpLocalChunkSource = MoveTemp(Source);
}

void FHttpIoDispatcher::SetPreviousRunChunkSource(TSharedPtr<IIoHttpLocalChunkSource> Source)
{
	SetLocalChunkSource(MoveTemp(Source));
}

////////////////////////////////////////////////////////////////////////////////
FIoHttpSuspension::FIoHttpSuspension(FIoHttpSuspension&& Other)
	: SuspensionId(Other.SuspensionId)
	, Downloads(MoveTemp(Other.Downloads))
{
	Other.SuspensionId = 0;
}

FIoHttpSuspension::~FIoHttpSuspension()
{
	Resume();
}

FIoHttpSuspension& FIoHttpSuspension::operator=(FIoHttpSuspension&& Other)
{
	if (this != &Other)
	{
		Resume();
		SuspensionId		= Other.SuspensionId;
		Downloads			= MoveTemp(Other.Downloads);
		Other.SuspensionId	= 0;
	}
	return *this;
}

void FIoHttpSuspension::Resume(TSharedPtr<IIoHttpLocalChunkSource> Source)
{
	if (Source.IsValid())
	{
		SetLocalChunkSource(MoveTemp(Source));
	}

	const uint32 Id = SuspensionId;
	SuspensionId = 0;
	Downloads = FIoHttpBackgroundDownloads();

	if (Id != 0 && GHttpIoDispatcher.IsValid())
	{
		GHttpIoDispatcher->Resume(Id);
	}
}

////////////////////////////////////////////////////////////////////////////////
namespace HttpIoDispatcher::Private
{

bool HasLocalChunkSource()
{
	return GHasHttpLocalChunkSource.load(std::memory_order_relaxed);
}

TSharedPtr<IIoHttpLocalChunkSource> GetLocalChunkSource()
{
	TUniqueLock Lock(GHttpLocalChunkSourceLock);
	return GHttpLocalChunkSource;
}

void UnregisterLocalChunkSourceIfEmpty(const IIoHttpLocalChunkSource& Source)
{
	// Destroyed after the lock is released
	TSharedPtr<IIoHttpLocalChunkSource> Unregistered;
	{
		// Checked again under the lock, so a source that was filled and registered again in the meantime stays
		TUniqueLock Lock(GHttpLocalChunkSourceLock);
		if (GHttpLocalChunkSource.Get() != &Source || !Source.IsEmpty())
		{
			return;
		}

		GHasHttpLocalChunkSource.store(false, std::memory_order_relaxed);
		Unregistered = MoveTemp(GHttpLocalChunkSource);
	}
}

} // namespace HttpIoDispatcher::Private

} // namespace UE
