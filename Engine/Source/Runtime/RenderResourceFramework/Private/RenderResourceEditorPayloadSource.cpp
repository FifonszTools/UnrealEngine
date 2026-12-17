// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderResourceEditorPayloadSource.h"

#include "RenderResourceFrameworkPrivate.h"
#include "RenderResourcePayloadSource.h"

#if WITH_EDITOR

#include "Async/Async.h"
#include "Containers/Array.h"
#include "Containers/SharedString.h"
#include "DerivedDataCache.h"
#include "DerivedDataCachePolicy.h"
#include "DerivedDataCacheRecord.h"
#include "DerivedDataRequestOwner.h"
#include "DerivedDataValue.h"
#include "HAL/PlatformProperties.h"
#include "RenderResourceAssetBuild.h"
#include "RenderResourceCreation.h"
#include "RenderResourceNameTable.h"
#include "Tasks/Task.h"
#include "Templates/SharedPointer.h"

namespace UE::RenderResource::Private
{
	// Shared, so a request pays no per-handle string formatting; failures log the handle themselves.
	static const FSharedString& GetReadRequestName()
	{
		static const FSharedString Name(TEXTVIEW("RenderResourceRead"));
		return Name;
	}

	void ReportLocationMiss(const FRenderResourceHandle& Name, const FNameLocation& MissedLocation)
	{
		AsyncTask(ENamedThreads::GameThread, [Name, MissedLocation]()
		{
			if (FAssetBuild* Build = GetAssetBuild())
			{
				Build->OnLocationMiss(Name, MissedLocation);
			}
		});
	}

	/**
	 * The editor's payload source.
	 * A published name resolves through the name table and is NotFound while it has no location, such as while its edit builds.
	 * The resolve does not ask the DDC: a location the DDC lost is found by the first read and rebuilt on the game thread.
	 * Unpublished names are cooked data. A read of a payload that is no longer the name's fails quietly.
	 */
	class FEditorPayloadSource final : public IRenderResourcePayloadSource
	{
	public:
		virtual FRenderResourceRecord ResolveRecord(const FRenderResourceHandle& Handle) override
		{
			if (Handle.IsValid() && !HasEntry(Handle))
			{
				return GetCookedPayloadSource().ResolveRecord(Handle);
			}
			FNameLocation Location;
			if (!Handle.IsValid() || !FindLocation(Handle, Location))
			{
				return FRenderResourceRecord { ERenderResourceRecordStatus::NotFound };
			}
			return FRenderResourceRecord { ERenderResourceRecordStatus::Ok, Location.PayloadHash, Location.PayloadSize };
		}

		/**
		 * Reads of unpublished names go to the cooked source in one call.
		 * Each DDC read is its own cache request: a request owner cancels every request it was given, and each read must cancel alone.
		 */
		virtual void IssueReads(TArrayView<FRenderResourceRead> Reads, TArrayView<FRenderResourceReadRequest> OutRequests) override
		{
			check(OutRequests.Num() == Reads.Num());
			TArray<FRenderResourceRead> CookedReads;
			TArray<int32> CookedReadIndices;
			for (int32 ReadIndex = 0; ReadIndex < Reads.Num(); ++ReadIndex)
			{
				FRenderResourceRead& PayloadRead = Reads[ReadIndex];
				if (PayloadRead.Handle.IsValid() && !HasEntry(PayloadRead.Handle))
				{
					CookedReadIndices.Add(ReadIndex);
					CookedReads.Add(MoveTemp(PayloadRead));
					continue;
				}
				OutRequests[ReadIndex] = ReadPublished(PayloadRead.Handle, PayloadRead.Record, PayloadRead.Offset, PayloadRead.Size, MoveTemp(PayloadRead.OnRead));
			}
			if (CookedReads.IsEmpty())
			{
				return;
			}
			TArray<FRenderResourceReadRequest> CookedRequests;
			CookedRequests.SetNum(CookedReads.Num());
			GetCookedPayloadSource().IssueReads(CookedReads, CookedRequests);
			for (int32 CookedIndex = 0; CookedIndex < CookedReads.Num(); ++CookedIndex)
			{
				OutRequests[CookedReadIndices[CookedIndex]] = MoveTemp(CookedRequests[CookedIndex]);
			}
		}

	private:
		static FRenderResourceReadRequest ReadPublished(const FRenderResourceHandle& Handle, const FRenderResourceRecord& Record, uint64 Offset, uint64 Size,
			FOnRenderResourceRead&& OnRead)
		{
			const FIoHash& PayloadHash = Record.PayloadHash;
			if (!Handle.IsValid() || PayloadHash.IsZero())
			{
				OnRead(FIoStatus(EIoErrorCode::InvalidParameter));
				return FRenderResourceReadRequest();
			}
			FNameLocation Location;
			if (!FindLocation(Handle, Location))
			{
				OnRead(FIoStatus(EIoErrorCode::NotFound));
				return FRenderResourceReadRequest();
			}
			// The name was published again since this read's load resolved its record: the load is superseded and its notice follows.
			if (Location.PayloadHash != PayloadHash)
			{
				UE_LOGF(LogRenderResourceFramework, Verbose, "Render resource %ls: a read of superseded payload %ls fails; the name now has %ls.",
					*LexToString(Handle), *LexToString(PayloadHash), *LexToString(Location.PayloadHash));
				OnRead(FIoStatus(EIoErrorCode::NotFound));
				return FRenderResourceReadRequest();
			}

			return ReadThroughPayloadCache(Handle, Record, Offset, Size, MoveTemp(OnRead),
				[&Handle, &Location, &PayloadHash](uint64 ReadOffset, uint64 ReadSize, FOnRenderResourceRead&& OnRawRead)
				{
					return ReadFromDdc(Handle, Location, PayloadHash, ReadOffset, ReadSize, MoveTemp(OnRawRead));
				});
		}

		static FRenderResourceReadRequest ReadFromDdc(const FRenderResourceHandle& Handle, const FNameLocation& Location, const FIoHash& PayloadHash, uint64 Offset, uint64 Size,
			FOnRenderResourceRead&& OnRead)
		{
			using namespace UE::DerivedData;

			FCacheGetChunkRequest ChunkRequest;
			ChunkRequest.Name = GetReadRequestName();
			ChunkRequest.Key = Location.Location.RecordKey;
			ChunkRequest.Id = GetPayloadValueId();
			ChunkRequest.RawOffset = Offset;
			ChunkRequest.RawSize = Size;
			// Not passed as RawHash: the check below then sees what the store holds, so a mismatch is reported as one, not as a miss.

			// One owner per read, so cancelling it cancels only this read. Kept alive: dropping the request handed back does not cancel.
			TSharedRef<FRequestOwner> ReadOwner = MakeShared<FRequestOwner>(EPriority::Normal);
			ReadOwner->KeepAlive();
			GetCache().GetChunks(MakeArrayView(&ChunkRequest, 1), *ReadOwner,
				[OnRead = MoveTemp(OnRead), PayloadHash, Size, Handle, Location](FCacheGetChunkResponse&& Response)
				{
					if (Response.Status == EStatus::Canceled)
					{
						OnRead(FIoStatus(EIoErrorCode::Cancelled));
						return;
					}
					if (Response.Status != EStatus::Ok)
					{
						ReportLocationMiss(Handle, Location);
						OnRead(FIoStatus(EIoErrorCode::NotFound));
						return;
					}
					if (Response.RawHash != PayloadHash || Response.RawData.GetSize() != Size)
					{
						UE_LOGF(LogRenderResourceFramework, Warning, "Render resource %ls: the cache served payload %ls (%llu bytes) where %ls (%llu bytes) was expected.",
							*LexToString(Handle), *LexToString(Response.RawHash), Response.RawData.GetSize(), *LexToString(PayloadHash), Size);
						OnRead(FIoStatus(EIoErrorCode::SignatureError));
						return;
					}
					// FIoBuffer cannot take shared ownership of the cache's buffer, so the bytes are copied once.
					OnRead(FIoBuffer(FIoBuffer::Clone, Response.RawData.GetData(), Response.RawData.GetSize()));
				});
			// FRequestOwner::Cancel returns only once the request has unwound, so it runs on a task: the caller, the manager's intake, never waits for the cache.
			return FRenderResourceReadRequest([ReadOwner]()
			{
				UE::Tasks::Launch(UE_SOURCE_LOCATION, [ReadOwner]()
				{
					ReadOwner->Cancel();
				});
			});
		}
	};

	// Written on the game thread at module startup, before any manager reads through it; read from any thread afterwards, never reset.
	static FEditorPayloadSource* GEditorPayloadSource = nullptr;

	void StartEditorPayloadSource()
	{
		check(IsInGameThread());
		checkf(GEditorPayloadSource == nullptr, TEXT("The render resource editor payload source is already started."));
		if (FPlatformProperties::RequiresCookedData())
		{
			return;
		}
		// Never deleted: DDC callbacks of reads in flight may run during engine exit.
		GEditorPayloadSource = new FEditorPayloadSource();
	}

	IRenderResourcePayloadSource* GetEditorPayloadSource()
	{
		return GEditorPayloadSource;
	}
}

namespace UE::RenderResource
{
	bool IsEditorPayloadSourceActive()
	{
		return Private::GEditorPayloadSource != nullptr;
	}
}

#endif
