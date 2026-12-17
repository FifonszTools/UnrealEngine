// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/List.h"
#include "Containers/Map.h"
#include "HAL/CriticalSection.h"
#include "HAL/IConsoleManager.h"
#include "IO/IoBuffer.h"
#include "IO/IoChunkId.h"
#include "IO/IoDispatcher.h"
#include "IO/IoHash.h"
#include "IO/IoStatus.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/ScopeLock.h"
#include "Modules/ModuleManager.h"
#include "RenderingThread.h"
#include "RenderResourceAssetBuild.h"
#include "RenderResourceFrameworkPrivate.h"
#include "RenderResourceHandlePrivate.h"
#include "RenderResourcePayloadSource.h"
#include "RenderResourcePayloadSourceOverride.h"
#include "Serialization/DerivedData.h"
#include "Templates/SharedPointer.h"
#include "Templates/TypeHash.h"
#include "Templates/UnrealTemplate.h"

#include <atomic>

DEFINE_LOG_CATEGORY(LogRenderResourceFramework);

static TAutoConsoleVariable<int32> CVarRenderResourceWholePayloadReadMaxSize(
	TEXT("r.RenderResource.WholePayloadReadMaxSize"),
	16 * 1024,
	TEXT("Payloads of at most this many bytes are read whole by their first read, and their later reads are answered from those bytes. 0 disables it."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRenderResourceWholePayloadReadBudget(
	TEXT("r.RenderResource.WholePayloadReadBudget"),
	1024 * 1024,
	TEXT("Bytes of whole payloads kept for the later reads of their loads; the oldest go first over it."),
	ECVF_Default);

namespace UE::RenderResource::Private
{
	/**
	 * Whole payloads kept for the reads of their load that follow the first, keyed by name and record. Any thread.
	 * An entry goes when a read reaches the payload's end, which is taken as the load's last, otherwise oldest first over the byte budget.
	 */
	class FPayloadReadCache
	{
	public:
		/** Answers the read from the payload's kept bytes, before it returns; false when they are not kept. */
		bool TryRead(const FRenderResourceHandle& Name, const FRenderResourceRecord& Record, uint64 Offset, uint64 Size, FOnRenderResourceRead& OnRead)
		{
			FIoBuffer Range;
			{
				FScopeLock ScopeLock(&Lock);
				const FKey Key = MakeKey(Name, Record);
				FEntry* Entry = Entries.Find(Key);
				if (Entry == nullptr)
				{
					return false;
				}
				Range = FIoBuffer(Entry->Bytes.GetView().Mid(Offset, Size), Entry->Bytes);
				if (Offset + Size == Record.PayloadSize)
				{
					RemoveEntry(Key, *Entry);
				}
			}
			OnRead(MoveTemp(Range));
			return true;
		}

		void Add(const FRenderResourceHandle& Name, const FRenderResourceRecord& Record, FIoBuffer&& Bytes)
		{
			FScopeLock ScopeLock(&Lock);
			const FKey Key = MakeKey(Name, Record);
			if (Entries.Contains(Key))
			{
				return;
			}
			const uint64 ByteBudget = static_cast<uint64>(FMath::Max(0, CVarRenderResourceWholePayloadReadBudget.GetValueOnAnyThread()));
			BytesHeld += Bytes.GetSize();
			AgeOrder.AddTail(Key);
			Entries.Add(Key, FEntry { MoveTemp(Bytes), AgeOrder.GetTail() });
			while (BytesHeld > ByteBudget && AgeOrder.GetHead() != nullptr)
			{
				const FKey OldestKey = AgeOrder.GetHead()->GetValue();
				RemoveEntry(OldestKey, Entries.FindChecked(OldestKey));
			}
		}

	private:
		struct FKey
		{
			FRenderResourceHandle Name;
			FIoHash PayloadHash;
			uint64 PayloadSize = 0;

			bool operator==(const FKey& Other) const
			{
				return Name == Other.Name && PayloadHash == Other.PayloadHash && PayloadSize == Other.PayloadSize;
			}

			friend uint32 GetTypeHash(const FKey& Key)
			{
				return HashCombineFast(HashCombineFast(GetTypeHash(Key.Name), GetTypeHash(Key.PayloadHash)), ::GetTypeHash(Key.PayloadSize));
			}
		};

		using FAgeList = TDoubleLinkedList<FKey>;

		struct FEntry
		{
			FIoBuffer Bytes;
			FAgeList::TDoubleLinkedListNode* AgeNode = nullptr;
		};

		static FKey MakeKey(const FRenderResourceHandle& Name, const FRenderResourceRecord& Record)
		{
			return FKey { Name, Record.PayloadHash, Record.PayloadSize };
		}

		/** Entry is Key's element of Entries; it is destroyed. */
		void RemoveEntry(const FKey& Key, FEntry& Entry)
		{
			BytesHeld -= Entry.Bytes.GetSize();
			AgeOrder.RemoveNode(Entry.AgeNode);
			Entries.Remove(Key);
		}

		FCriticalSection Lock;
		TMap<FKey, FEntry> Entries;
		/** Oldest first. */
		FAgeList AgeOrder;
		uint64 BytesHeld = 0;
	};

	/** Never destroyed: read callbacks may run during engine exit. */
	static FPayloadReadCache& GetPayloadReadCache()
	{
		static FPayloadReadCache* Cache = new FPayloadReadCache();
		return *Cache;
	}

	FRenderResourceReadRequest ReadThroughPayloadCache(const FRenderResourceHandle& Handle, const FRenderResourceRecord& Record, uint64 Offset, uint64 Size,
		FOnRenderResourceRead&& OnRead, FIssuePayloadRead IssueRead)
	{
		const bool bInPayload = Size > 0 && Offset <= Record.PayloadSize && Size <= Record.PayloadSize - Offset;
		if (!bInPayload)
		{
			return IssueRead(Offset, Size, MoveTemp(OnRead));
		}
		if (GetPayloadReadCache().TryRead(Handle, Record, Offset, Size, OnRead))
		{
			return FRenderResourceReadRequest();
		}
		const uint64 MaxWholeSize = static_cast<uint64>(FMath::Max(0, CVarRenderResourceWholePayloadReadMaxSize.GetValueOnAnyThread()));
		if (Offset != 0 || Size == Record.PayloadSize || Record.PayloadSize > MaxWholeSize)
		{
			return IssueRead(Offset, Size, MoveTemp(OnRead));
		}
		return IssueRead(0, Record.PayloadSize, [Name = Handle, Record, Size, OnRead = MoveTemp(OnRead)](TIoStatusOr<FIoBuffer> Result)
		{
			if (!Result.IsOk())
			{
				OnRead(MoveTemp(Result));
				return;
			}
			FIoBuffer Whole = Result.ConsumeValueOrDie();
			FIoBuffer FirstRange(Whole.GetView().Left(Size), Whole);
			GetPayloadReadCache().Add(Name, Record, MoveTemp(Whole));
			OnRead(MoveTemp(FirstRange));
		});
	}

	/**
	 * Cooked data has one payload per handle: the derived data whose reference the handle's asset loaded, stored with the asset's package.
	 * A handle resolves while that package stays loaded. The record is the payload's size; it has no payload hash, so reads are checked by size only.
	 */
	class FCookedPayloadSource final : public IRenderResourcePayloadSource
	{
	public:
		virtual FRenderResourceRecord ResolveRecord(const FRenderResourceHandle& Handle) override
		{
			FRenderResourceRecord Record;
			if (!Handle.IsValid())
			{
				return Record;
			}
			// Cooked builds send no notices, so an Error would stay for the session.
			// NotFound is asked again: the IO dispatcher may not be up yet, and an unloaded package may be loaded again.
			Record.Status = ERenderResourceRecordStatus::NotFound;
			if (!FIoDispatcher::IsInitialized())
			{
				return Record;
			}
			UE::FDerivedDataIoBatch Batch;
			const UE::FDerivedDataIoRequest Request = Batch.Exists(MakeReference(Handle));
			// Complete when Dispatch returns: nothing is read to find a cooked reference's size.
			UE::FDerivedDataIoResponse Response;
			Batch.Dispatch(Response);
			if (Response.GetStatus(Request) != UE::EDerivedDataIoStatus::Ok)
			{
				return Record;
			}
			Record.PayloadSize = Response.GetSize(Request);
			Record.Status = Record.PayloadSize > 0 ? ERenderResourceRecordStatus::Ok : ERenderResourceRecordStatus::Error;
			return Record;
		}

		/** Each read is a batch of its own: a batch completes as a whole, and a read's completion does not wait for the other reads of the call. */
		virtual void IssueReads(TArrayView<FRenderResourceRead> Reads, TArrayView<FRenderResourceReadRequest> OutRequests) override
		{
			check(OutRequests.Num() == Reads.Num());
			const bool bCanRead = FIoDispatcher::IsInitialized();
			for (int32 ReadIndex = 0; ReadIndex < Reads.Num(); ++ReadIndex)
			{
				FRenderResourceRead& PayloadRead = Reads[ReadIndex];
				if (!bCanRead || !PayloadRead.Handle.IsValid())
				{
					PayloadRead.OnRead(FIoStatus(EIoErrorCode::InvalidParameter));
					continue;
				}
				const FRenderResourceHandle& Handle = PayloadRead.Handle;
				const uint64 PayloadSize = PayloadRead.Record.PayloadSize;
				const int32 Priority = PayloadRead.Priority;
				OutRequests[ReadIndex] = ReadThroughPayloadCache(Handle, PayloadRead.Record, PayloadRead.Offset, PayloadRead.Size, MoveTemp(PayloadRead.OnRead),
					[&Handle, PayloadSize, Priority](uint64 ReadOffset, uint64 ReadSize, FOnRenderResourceRead&& OnRawRead)
					{
						// Before the read's buffer is allocated: a range outside the payload has no bytes to size it by.
						if (ReadSize == 0 || ReadOffset > PayloadSize || ReadSize > PayloadSize - ReadOffset)
						{
							OnRawRead(FIoStatus(EIoErrorCode::InvalidParameter));
							return FRenderResourceReadRequest();
						}
						return IssueRead(Handle, ReadOffset, ReadSize, Priority, MoveTemp(OnRawRead));
					});
			}
		}

	private:
		struct FReadState
		{
			UE::FDerivedDataIoResponse Response;
			UE::FDerivedDataIoRequest Request;
			/** What the read fills, handed to the read's completion. */
			FIoBuffer Bytes;
		};

		/** Null for an id no cooked reference has. */
		static UE::FDerivedData MakeReference(const FRenderResourceHandle& Handle)
		{
			const FIoChunkId& ChunkId = GetChunkId(Handle);
			return ChunkId.GetChunkType() == EIoChunkType::DerivedData ? UE::FDerivedData(ChunkId) : UE::FDerivedData();
		}

		static FRenderResourceReadRequest IssueRead(const FRenderResourceHandle& Handle, uint64 ReadOffset, uint64 ReadSize, int32 Priority, FOnRenderResourceRead&& OnRawRead)
		{
			// The response must outlive the read, so the completion keeps the state, and with it the response, until it has run.
			TSharedRef<FReadState, ESPMode::ThreadSafe> State = MakeShared<FReadState, ESPMode::ThreadSafe>();
			State->Bytes = FIoBuffer(ReadSize);
			UE::FDerivedDataIoBatch Batch;
			State->Request = Batch.Read(MakeReference(Handle), UE::FDerivedDataIoOptions(State->Bytes.GetMutableView(), ReadOffset));
			Batch.Dispatch(State->Response, UE::FDerivedDataIoPriority { Priority }, [State, ReadSize, OnRawRead = MoveTemp(OnRawRead)]()
			{
				const UE::EDerivedDataIoStatus Status = State->Response.GetStatus(State->Request);
				if (Status == UE::EDerivedDataIoStatus::Canceled)
				{
					OnRawRead(FIoStatus(EIoErrorCode::Cancelled));
					return;
				}
				if (Status != UE::EDerivedDataIoStatus::Ok)
				{
					OnRawRead(FIoStatus(EIoErrorCode::ReadError));
					return;
				}
				if (State->Response.GetSize(State->Request) != ReadSize)
				{
					OnRawRead(FIoStatus(EIoErrorCode::SignatureError));
					return;
				}
				OnRawRead(MoveTemp(State->Bytes));
			});
			// Weak, so a request kept after its read completed does not keep the completed response and its bytes alive.
			return FRenderResourceReadRequest([WeakState = TWeakPtr<FReadState, ESPMode::ThreadSafe>(State)]()
			{
				if (TSharedPtr<FReadState, ESPMode::ThreadSafe> PinnedState = WeakState.Pin())
				{
					PinnedState->Response.Cancel();
				}
			});
		}
	};

	static FCookedPayloadSource GCookedPayloadSource;
#if WITH_DEV_AUTOMATION_TESTS
	static std::atomic<IRenderResourcePayloadSource*> GPayloadSourceOverride { nullptr };
#endif

	IRenderResourcePayloadSource& GetCookedPayloadSource()
	{
		return GCookedPayloadSource;
	}

	struct FChangeSubscriptions
	{
		FCriticalSection Lock;
		TArray<TPair<uint64, FOnRenderResourcesChanged>> Subscribers;
		uint64 NextSubscriptionId = 1;
		/** Set while a notice calls the subscribers, under Lock. */
		bool bDispatching = false;
	};

	/** Never destroyed: a notice in flight may run during engine exit. */
	static FChangeSubscriptions& GetChangeSubscriptions()
	{
		static FChangeSubscriptions* Subscriptions = new FChangeSubscriptions();
		return *Subscriptions;
	}
}

namespace UE::RenderResource
{
	IRenderResourcePayloadSource& GetPayloadSource()
	{
#if WITH_DEV_AUTOMATION_TESTS
		if (IRenderResourcePayloadSource* Override = Private::GPayloadSourceOverride.load(std::memory_order_acquire))
		{
			return *Override;
		}
#endif
#if WITH_EDITOR
		if (IRenderResourcePayloadSource* EditorSource = Private::GetEditorPayloadSource())
		{
			return *EditorSource;
		}
#endif
		return Private::GetCookedPayloadSource();
	}

	uint64 SubscribeToChanges(FOnRenderResourcesChanged&& OnChanged)
	{
		Private::FChangeSubscriptions& Subscriptions = Private::GetChangeSubscriptions();
		FScopeLock ScopeLock(&Subscriptions.Lock);
		checkf(!Subscriptions.bDispatching, TEXT("Render resource change subscriptions cannot change from inside a change callback."));
		const uint64 SubscriptionId = Subscriptions.NextSubscriptionId++;
		Subscriptions.Subscribers.Emplace(SubscriptionId, MoveTemp(OnChanged));
		return SubscriptionId;
	}

	void UnsubscribeFromChanges(uint64 SubscriptionId)
	{
		Private::FChangeSubscriptions& Subscriptions = Private::GetChangeSubscriptions();
		FScopeLock ScopeLock(&Subscriptions.Lock);
		checkf(!Subscriptions.bDispatching, TEXT("Render resource change subscriptions cannot change from inside a change callback."));
		Subscriptions.Subscribers.RemoveAll([SubscriptionId](const TPair<uint64, FOnRenderResourcesChanged>& Subscriber)
		{
			return Subscriber.Key == SubscriptionId;
		});
	}

	void NotifyChanged(TConstArrayView<FRenderResourceHandle> Names)
	{
		check(IsInGameThread());
		if (Names.IsEmpty())
		{
			return;
		}
		// A render command, so notices keep their order with each other and with the render commands of the same tick.
		ENQUEUE_RENDER_COMMAND(RenderResourceNotifyChanged)([ChangedNames = TArray<FRenderResourceHandle>(Names)](FRHICommandListImmediate&)
		{
			Private::FChangeSubscriptions& Subscriptions = Private::GetChangeSubscriptions();
			FScopeLock ScopeLock(&Subscriptions.Lock);
			TGuardValue<bool> DispatchGuard(Subscriptions.bDispatching, true);
			for (const TPair<uint64, FOnRenderResourcesChanged>& Subscriber : Subscriptions.Subscribers)
			{
				Subscriber.Value(ChangedNames);
			}
		});
	}

#if WITH_DEV_AUTOMATION_TESTS
	FScopedPayloadSourceOverride::FScopedPayloadSourceOverride(IRenderResourcePayloadSource& Override)
	{
		IRenderResourcePayloadSource* Previous = Private::GPayloadSourceOverride.exchange(&Override, std::memory_order_acq_rel);
		checkf(Previous == nullptr, TEXT("Render resource payload source overrides do not nest."));
	}

	FScopedPayloadSourceOverride::~FScopedPayloadSourceOverride()
	{
		Private::GPayloadSourceOverride.store(nullptr, std::memory_order_release);
	}
#endif
}

class FRenderResourceFrameworkModule final : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
#if WITH_EDITOR
		UE::RenderResource::Private::StartEditorPayloadSource();
		UE::RenderResource::Private::StartAssetBuild();
#endif
	}

	virtual void ShutdownModule() override
	{
#if WITH_EDITOR
		UE::RenderResource::Private::StopAssetBuild();
#endif
	}

	/** Build and read callbacks in flight run code of this module, and its tables are kept for the process. */
	virtual bool SupportsDynamicReloading() override
	{
		return false;
	}
};

IMPLEMENT_MODULE(FRenderResourceFrameworkModule, RenderResourceFramework)
