// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/MpscQueue.h"
#include "DataProviders/AudioToolkitDataChannel.h"
#include "HAL/CriticalSection.h"
#include "Interfaces/AudioThreadSafeDataRangeReceiver.h"
#include "Interfaces/AudioThreadSafeDataReceiver.h"
#include "Interfaces/IAudioDataRangeProvider.h"
#include "Interfaces/IAudioDataRangeReceiver.h"
#include "Interfaces/IAudioDataReceiver.h"
#include "Interfaces/IAudioDataValueProvider.h"
#include "Internationalization/Text.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Misc/ScopeLock.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

namespace UE::Audio::WidgetToolkit
{
	// A registered receiver of data product DataType.
	template <typename DataType>
	struct TAudioDataReceiverEntry
	{
		TWeakPtr<IAudioDataReceiver<DataType>> Receiver;

		// Owned by the receiver, so only dereference under a pinned Receiver.
		TAudioDataChannel<DataType>* Inbox = nullptr;

		// A null inbox means the provider delivers inline on the provider's thread.
		// A non-null inbox means the provider delivers to the receiver's inbox.
		bool IsDeferredReceiver() const
		{
			return Inbox != nullptr;
		}
	};

	// A registered receiver of ranged data product DataType.
	template <typename DataType>
	struct TAudioDataRangeReceiverEntry
	{
		TWeakPtr<IAudioDataReceiver<DataType>> Receiver;

		// Owned by the receiver, so only dereference under a pinned Receiver.
		TAudioDataChannel<DataType>* Inbox = nullptr;

		// Set only when the receiver was registered through the range overload. Drives the view-range recompute.
		TWeakPtr<IAudioDataRangeReceiver<DataType>> RangeReceiver;

		// Set only when the receiver was registered through a stream overload: each sample once, never a window.
		// Its view and inbox size do not follow the window, so a resize leaves it alone; an empty product tells
		// it the stream started over or ended.
		bool bStreamReceiver = false;

		// Range of the latest data this receiver was delivered, in the provider's domain units.
		// An empty range means the full captured window.
		FAudioToolkitViewRange DeliveredRange;

		// The receiver's view request (requested range and max range).
		FAudioToolkitViewRequest ViewRequest;

		// A null inbox means the provider delivers inline on the provider's thread
		// A non-null inbox means the provider delivers to the receiver's inbox.
		bool IsDeferredReceiver() const
		{
			return Inbox != nullptr;
		}
	};

	/**
	 * Shared receiver-management for data providers. Holds a weak receiver list and implements register/deregister/broadcast bookkeeping via a command queue.
	 *
	 * EntryType carries the weak receiver in its .Receiver member, plus any per-receiver metadata (e.g. a view range).
	 * Registration and removal may be called from any thread, but a given receiver must always be wired from one thread.
	 * Command queue is drained on the provider's thread at the top of each pass.
	 */
	template <typename InterfaceType, typename DataType, typename EntryType>
	class TAudioDataProviderBase : public InterfaceType
	{
	public:
		virtual ~TAudioDataProviderBase()
		{
			for (EntryType& Entry : Receivers)
			{
				const TSharedPtr<IAudioDataReceiver<DataType>> ReceiverPinned = Entry.Receiver.Pin();
				if (ReceiverPinned.IsValid())
				{
					ClearInlineReceiverView(*ReceiverPinned.Get(), Entry);
				}
			}
		}

		// Registers a receiver which receives data inline from the provider's thread immediately (push).
		// Use this when you want the receiver's data to update from the same thread as the provider.
		// Held weakly, so a receiver destroyed without deregistering is dropped on the next delivery. Re-registering is invalid and ensures.
		// Applied on the provider's next delivery pass, not immediately. Call from the receiver's own thread.
		virtual void AddReceiver(const TSharedRef<IAudioDataReceiver<DataType>>& InReceiver) override final
		{
			EnqueueAddEntry(InReceiver, nullptr);
		}

		// Registers a receiver which receives data into its inbox, for consumption on the receiver's own thread (pull).
		// Use this when you want the receiver to access data from the provider on a different thread to the provider's data update.
		// Held weakly, so a receiver destroyed without deregistering is dropped on the next delivery. Re-registering is invalid and ensures.
		// Applied on the provider's next delivery pass, not immediately. Call from the receiver's own thread.
		virtual void AddCrossThreadReceiver(const TSharedRef<TAudioThreadSafeDataReceiver<DataType>>& InReceiver) override final
		{
			EnqueueAddEntry(InReceiver, &InReceiver->GetInbox());
		}

		// Removes a previously-registered receiver. Applied on the provider's next delivery pass.
		virtual void RemoveReceiver(const TSharedRef<IAudioDataReceiver<DataType>>& InReceiver) override final
		{
			// On the caller's thread, so any delegate a subclass bound on the receiver is gone before this returns.
			UnregisterReceiverBindings(InReceiver);

			EnqueueRemoveCommand(InReceiver);
		}

		// Names the audio this provider taps, for display. Game thread only.
		void SetSourceDisplayName(const FText& InSourceDisplayName)
		{
			SourceDisplayName = InSourceDisplayName;
		}

		// IAudioDataProviderHandle interface overrides
		virtual FText GetSourceDisplayName() const override
		{
			return SourceDisplayName;
		}

	protected:
		// Returns the entry for the given receiver, or nullptr if it is not registered.
		EntryType* FindEntry(const IAudioDataReceiver<DataType>* InTarget)
		{
			for (EntryType& Entry : Receivers)
			{
				const TSharedPtr<IAudioDataReceiver<DataType>> ReceiverPinned = Entry.Receiver.Pin();
				if (ReceiverPinned.IsValid() && ReceiverPinned.Get() == InTarget)
				{
					return &Entry;
				}
			}

			return nullptr;
		}

		// Any thread. Builds and queues a plain registration entry. Null inbox means inline delivery.
		void EnqueueAddEntry(const TSharedRef<IAudioDataReceiver<DataType>>& InReceiver, TAudioDataChannel<DataType>* const InInbox)
		{
			EntryType NewEntry;
			NewEntry.Receiver = InReceiver;
			NewEntry.Inbox = InInbox;

			EnqueueAddCommand(MoveTemp(NewEntry));
		}

		// Any thread. Queues a registration; the caller has fully populated the entry.
		void EnqueueAddCommand(EntryType&& InEntry)
		{
			FReceiverCommand Command;
			Command.Type = FReceiverCommand::EType::Add;
			Command.Entry = MoveTemp(InEntry);

			PendingCommands.Enqueue(MoveTemp(Command));
		}

		// Any thread. Queues the removal of InReceiver's registration, applied at the next drain.
		void EnqueueRemoveCommand(const TWeakPtr<IAudioDataReceiver<DataType>>& InReceiver)
		{
			FReceiverCommand Command;
			Command.Type = FReceiverCommand::EType::Remove;
			Command.Entry.Receiver = InReceiver;

			PendingCommands.Enqueue(MoveTemp(Command));
		}

		// Any thread. Queues a refresh of an entry's cached per-receiver state; the caller has populated the values.
		void EnqueueSetReceiverViewRequest(EntryType&& InCommandEntry)
		{
			FReceiverCommand Command;
			Command.Type = FReceiverCommand::EType::SetReceiverViewRequest;
			Command.Entry = MoveTemp(InCommandEntry);

			PendingCommands.Enqueue(MoveTemp(Command));
		}

		// Producer thread only. Applies every queued command, coalescing recompute requests into one.
		void DrainPendingCommands()
		{
			bool bNeedsRecompute = false;

			// A view request can race ahead of the Add it belongs to; unmatched ones retry once after the loop.
			TArray<EntryType, TInlineAllocator<2>> DeferredViewRequests;

			TOptional<FReceiverCommand> Command = PendingCommands.Dequeue();
			while (Command.IsSet())
			{
				switch (Command->Type)
				{
					case FReceiverCommand::EType::Add:
						ApplyAdd(MoveTemp(Command->Entry));
						bNeedsRecompute = true;
						break;

					case FReceiverCommand::EType::Remove:
						ApplyRemove(Command->Entry.Receiver);
						bNeedsRecompute = true;
						break;

					case FReceiverCommand::EType::SetReceiverViewRequest:
						if (!ApplyReceiverViewRequest(Command->Entry))
						{
							DeferredViewRequests.Add(MoveTemp(Command->Entry));
						}
						bNeedsRecompute = true;
						break;
				}

				Command = PendingCommands.Dequeue();
			}

			for (const EntryType& DeferredEntry : DeferredViewRequests)
			{
				ApplyReceiverViewRequest(DeferredEntry);
			}

			if (bNeedsRecompute)
			{
				OnRecomputeRequested();
			}
		}

		// Called on RemoveReceiver's calling thread, for subclasses that bound delegates on the receiver at registration.
		// Default does nothing; the plain add overloads bind nothing.
		virtual void UnregisterReceiverBindings(const TSharedRef<IAudioDataReceiver<DataType>>& InReceiver) {}

		// Called on the producer's thread just before an entry is dropped.
		// Only an inline receiver can hold a view into provider-owned memory, so the default revokes its borrow.
		virtual void OnReceiverRemoving(IAudioDataReceiver<DataType>& InReceiver, const EntryType& InEntry)
		{
			ClearInlineReceiverView(InReceiver, InEntry);
		}

		// Refreshes an inline receiver's borrowed view with an empty product; a deferred receiver views its own inbox, so it needs nothing here.
		void ClearInlineReceiverView(IAudioDataReceiver<DataType>& InReceiver, const EntryType& InEntry)
		{
			if (!InEntry.IsDeferredReceiver())
			{
				InReceiver.SetData(DataType());
			}
		}

		// Called once per drain when any window change was queued. Default does nothing.
		virtual void OnRecomputeRequested() {}

		// Applies a SetReceiverViewRequest command to the matching registered entry. Returns false when no entry matched.
		virtual bool ApplyReceiverViewRequest(const EntryType& InCommandEntry) { return true; }

		// Invokes InVisitor for each live receiver (with its entry), pruning any that have expired.
		void ForEachLiveReceiver(TFunctionRef<void(IAudioDataReceiver<DataType>&, const EntryType&)> InVisitor)
		{
			// A visitor can start another pass, for example a receiver stopping the provider from its SetData. Only the outermost
			// pass drains and prunes, so Receivers never changes under a pass, or a drain, still in progress.
			const bool bOutermostPass = NumPassesInProgress++ == 0;

			// Drained first, so Receivers is only ever written on this thread, and so any nesting the drain
			// causes settles before the loop below reads Num().
			if (bOutermostPass)
			{
				DrainPendingCommands();
			}

			bool bPrunedAny = false;

			for (int32 Index = Receivers.Num() - 1; Index >= 0; --Index)
			{
				const TSharedPtr<IAudioDataReceiver<DataType>> Pinned = Receivers[Index].Receiver.Pin();

				if (Pinned.IsValid())
				{
					InVisitor(*Pinned, Receivers[Index]);
				}
				else if (bOutermostPass)
				{
					Receivers.RemoveAtSwap(Index);

					bPrunedAny = true;
				}
			}

			// Notified after the loop, so the hook cannot invalidate the traversal above, and still inside this pass, so a pass
			// the hook starts (a receiver stopping the provider from SetData) neither drains nor prunes under the hook's own loop.
			if (bPrunedAny)
			{
				OnReceiversPruned();
			}

			--NumPassesInProgress;
		}

		// Called after expired receivers were dropped on delivery, for subclasses holding state derived from the receiver set.
		virtual void OnReceiversPruned() {}

		// Invalidates every Deferred inbox's stream.
		void ClearAllInboxes()
		{
			ForEachLiveReceiver([](IAudioDataReceiver<DataType>& InReceiver, const EntryType& InEntry)
			{
				if (InEntry.IsDeferredReceiver())
				{
					InEntry.Inbox->ClearStream();
				}
			});
		}

		// Honours the receiver's registration. A thread-safe receiver's inbox is stored to, never called here.
		void DeliverToReceiver(IAudioDataReceiver<DataType>& InReceiver, const EntryType& InEntry, const DataType& InData)
		{
			if (InEntry.IsDeferredReceiver())
			{
				InEntry.Inbox->StoreData(InData);
			}
			else
			{
				InReceiver.SetData(InData);
			}
		}

		// A queued mutation of provider state. The caller fully populates Entry; the producer applies it.
		struct FReceiverCommand
		{
			enum class EType : uint8
			{
				Add,
				Remove,
				SetReceiverViewRequest
			};

			EType Type = EType::Add;
			EntryType Entry;
		};

		// Any thread enqueues; only the producer drains. Both ends allocate, so never enqueue from a realtime thread.
		TMpscQueue<FReceiverCommand> PendingCommands;

		// Registered receivers and their per-receiver metadata.
		TArray<EntryType> Receivers;

		// Producer thread only. How many ForEachLiveReceiver passes are running, counting the ones nested in a visitor.
		int32 NumPassesInProgress = 0;

	private:
		// Producer thread only. Re-registering is a misuse: the duplicate is ensured on and dropped.
		void ApplyAdd(EntryType&& InEntry)
		{
			const TSharedPtr<IAudioDataReceiver<DataType>> Pinned = InEntry.Receiver.Pin();
			if (!Pinned.IsValid())
			{
				return;
			}

			if (!ensureAlwaysMsgf(FindEntry(Pinned.Get()) == nullptr, TEXT("Receiver is already registered with this provider; remove it before re-registering. The duplicate registration was dropped.")))
			{
				return;
			}

			Receivers.Add(MoveTemp(InEntry));
		}

		// Producer thread only. Also trims any entry whose receiver has expired.
		void ApplyRemove(const TWeakPtr<IAudioDataReceiver<DataType>>& InReceiver)
		{
			const TSharedPtr<IAudioDataReceiver<DataType>> TargetPinned = InReceiver.Pin();

			if (TargetPinned.IsValid())
			{
				const EntryType* const Entry = FindEntry(TargetPinned.Get());
				if (Entry)
				{
					OnReceiverRemoving(*TargetPinned, *Entry);
				}
			}

			Receivers.RemoveAll([&TargetPinned](const EntryType& InEntry)
			{
				const TSharedPtr<IAudioDataReceiver<DataType>> EntryPinned = InEntry.Receiver.Pin();

				return !EntryPinned.IsValid() || (TargetPinned.IsValid() && EntryPinned.Get() == TargetPinned.Get());
			});
		}

		FText SourceDisplayName;
	};

	// Shared base for value (single-value) providers.
	template <typename DataType>
	using TAudioDataValueProviderBase = TAudioDataProviderBase<IAudioDataValueProvider<DataType>, DataType, TAudioDataReceiverEntry<DataType>>;

	// Shared base for range (windowed) providers.
	template <typename DataType>
	class TAudioDataRangeProviderBase : public TAudioDataProviderBase<IAudioDataRangeProvider<DataType>, DataType, TAudioDataRangeReceiverEntry<DataType>>
	{
		using Super = TAudioDataProviderBase<IAudioDataRangeProvider<DataType>, DataType, TAudioDataRangeReceiverEntry<DataType>>;

	public:
		// The construction range is the floor; the captured domain never shrinks below it. Fixed at construction, so
		// the baseline is published to the producer thread together with the provider itself and needs no synchronisation.
		explicit TAudioDataRangeProviderBase(const FAudioToolkitViewRange& InBaselineRange)
			: BaselineRange(InBaselineRange)
			, RequiredRange(InBaselineRange)
		{
		}

		virtual ~TAudioDataRangeProviderBase()
		{
			// Unbind every auto-subscribed delegate so a receiver that outlives this provider never calls back into freed memory.
			// Receivers enter the registry at the add call, so this sweep covers registrations the drain has applied and adds still queued as commands alike.
			FScopeLock Lock(&BoundReceiversLock);

			for (const TWeakPtr<IAudioDataRangeReceiver<DataType>>& BoundReceiverWeak : BoundReceivers)
			{
				const TSharedPtr<IAudioDataRangeReceiver<DataType>> BoundPinned = BoundReceiverWeak.Pin();
				if (BoundPinned.IsValid())
				{
					BoundPinned->OnViewRequestChanged().RemoveAll(this);
				}
			}
		}

		// Registers a range-aware receiver delivered inline on the provider's thread, viewing InViewRequest. Re-registering is invalid and ensures.
		virtual void AddRangeReceiver(const TSharedRef<IAudioDataRangeReceiver<DataType>>& InReceiver, const FAudioToolkitViewRequest& InViewRequest) override final
		{
			EnqueueAddRangeEntry(InReceiver, InViewRequest, nullptr);
		}

		// Registers a range-aware receiver delivered into its inbox, for consumption on the receiver's own thread, viewing InViewRequest. Re-registering is invalid and ensures.
		virtual void AddCrossThreadRangeReceiver(const TSharedRef<TAudioThreadSafeDataRangeReceiver<DataType>>& InReceiver, const FAudioToolkitViewRequest& InViewRequest) override final
		{
			EnqueueAddRangeEntry(InReceiver, InViewRequest, &InReceiver->GetInbox());
		}

		// Registers a stream receiver delivered inline on the provider's thread. Re-registering is invalid and ensures.
		// The concrete provider decides what is new: its delivery pass must branch on bStreamReceiver, and a stream entry's view
		// must not borrow a buffer that can resize. This entry takes no part in the view-range recompute.
		virtual void AddStreamReceiver(const TSharedRef<IAudioDataReceiver<DataType>>& InReceiver) override final
		{
			EnqueueAddStreamEntry(InReceiver, nullptr);
		}

		// Registers a stream receiver delivered into its inbox, for consumption on the receiver's own thread. Re-registering is invalid and ensures.
		// The inbox is sized by SizeStreamInbox, never by the view-range recompute; an inbox that refuses stream reads (a
		// resize-locked one) has its registration removed at the next pass.
		virtual void AddCrossThreadStreamReceiver(const TSharedRef<TAudioThreadSafeDataReceiver<DataType>>& InReceiver) override final
		{
			EnqueueAddStreamEntry(InReceiver, &InReceiver->GetInbox());
		}

	protected:
		// Unbinds this provider from the receiver's view-request delegate, on the remove caller's thread.
		// The registry recovers the range-typed receiver from the sink-typed parameter.
		// A receiver registered through the plain overloads will not be added to BoundReceivers, so nothing is ever downcast on a guess.
		virtual void UnregisterReceiverBindings(const TSharedRef<IAudioDataReceiver<DataType>>& InReceiver) override
		{
			TSharedPtr<IAudioDataRangeReceiver<DataType>> BoundPinned;

			{
				FScopeLock Lock(&BoundReceiversLock);

				for (int32 Index = BoundReceivers.Num() - 1; Index >= 0; --Index)
				{
					const TSharedPtr<IAudioDataRangeReceiver<DataType>> Pinned = BoundReceivers[Index].Pin();

					// Prune expired registrations opportunistically; their bindings died with their receivers.
					if (!Pinned.IsValid())
					{
						BoundReceivers.RemoveAtSwap(Index);
					}
					else if (Pinned.Get() == &InReceiver.Get())
					{
						BoundPinned = Pinned;
						BoundReceivers.RemoveAtSwap(Index);
					}
				}
			}

			// Outside the registry lock: the delegate takes its own lock and needs nothing from the registry.
			if (BoundPinned.IsValid())
			{
				BoundPinned->OnViewRequestChanged().RemoveAll(this);
			}
		}

		// Producer thread only, reached from the drain once per pass however many changes were queued.
		virtual void OnRecomputeRequested() override
		{
			RecomputeViewRanges();
		}

		// A dropped range receiver may have been the one holding the aggregate window up, so re-derive it from those left.
		virtual void OnReceiversPruned() override
		{
			RecomputeViewRanges();
		}

		// A stream inbox outlives its registration, so its backlog is dropped here: a later re-add then starts with a reset, not stale samples.
		virtual void OnReceiverRemoving(IAudioDataReceiver<DataType>& InReceiver, const TAudioDataRangeReceiverEntry<DataType>& InEntry) override
		{
			if (InEntry.bStreamReceiver && InEntry.IsDeferredReceiver())
			{
				InEntry.Inbox->ClearStream();
			}

			Super::OnReceiverRemoving(InReceiver, InEntry);
		}

		// Producer thread only. Refreshes the cached view request of the matching registered entry
		virtual bool ApplyReceiverViewRequest(const TAudioDataRangeReceiverEntry<DataType>& InCommandEntry) override
		{
			const TSharedPtr<IAudioDataReceiver<DataType>> Pinned = InCommandEntry.Receiver.Pin();
			if (!Pinned.IsValid())
			{
				return true;
			}

			TAudioDataRangeReceiverEntry<DataType>* const Entry = this->FindEntry(Pinned.Get());
			if (Entry == nullptr)
			{
				return false;
			}

			Entry->ViewRequest = InCommandEntry.ViewRequest;

			return true;
		}

		// Sizes one inbox for a delivered range, in the provider's domain units. The concrete provider knows the format.
		// A resize is published through the inbox and adopted on the receiver's own thread at its next read.
		// The capacity chosen must be a whole number of frames, so the inbox's pops stay channel-aligned.
		virtual void SizeInbox(TAudioDataChannel<DataType>& InInbox, const FAudioToolkitViewRange& InRange) {}

		// Sizes a stream receiver's inbox for the current format. It must not depend on any window, so a window change never resets a stream.
		// Every range provider accepts stream receivers, so each must size them and deliver them only samples they have not had yet.
		// Returns false when the inbox rejects stream reads.
		virtual bool SizeStreamInbox(TAudioDataChannel<DataType>& InInbox) = 0;

		// Sizes a deferred entry's inbox the way its registration asks for. InEntry must be a deferred receiver's, under a pinned receiver.
		void SizeEntryInbox(const TAudioDataRangeReceiverEntry<DataType>& InEntry)
		{
			if (InEntry.bStreamReceiver)
			{
				// An inbox that cannot read a stream would be fed windows, so the receiver is removed at the next drain.
				if (!SizeStreamInbox(*InEntry.Inbox))
				{
					this->EnqueueRemoveCommand(InEntry.Receiver);
				}
			}
			else
			{
				SizeInbox(*InEntry.Inbox, InEntry.DeliveredRange);
			}
		}

		// The domain the provider should currently hold: the baseline unioned with every range receiver's envelope.
		const FAudioToolkitViewRange& GetRequiredViewRange() const
		{
			return RequiredRange;
		}

		// Resizes the concrete provider's capture buffer when the required domain changes.
		virtual void ApplyRequiredViewRange(const FAudioToolkitViewRange& InRequiredRange) = 0;

	private:
		// Shared body of the range-receiver registrations. Null inbox means inline delivery.
		// The window delegate is thread-safe, so binding here may overlap the receiver's own broadcasts.
		// The handler is bound raw: that is safe only while it touches nothing of this provider beyond PendingCommands:
		// The one member that is still alive when a broadcast lands during the derived provider's destruction, before this base's destructor unbinds.
		void EnqueueAddRangeEntry(const TSharedRef<IAudioDataRangeReceiver<DataType>>& InReceiver, const FAudioToolkitViewRequest& InViewRequest, TAudioDataChannel<DataType>* const InInbox)
		{
			// Guard against a re-add double-binding the same delegate.
			InReceiver->OnViewRequestChanged().RemoveAll(this);

			TAudioDataRangeReceiverEntry<DataType> NewEntry;
			NewEntry.Receiver = InReceiver;
			NewEntry.Inbox = InInbox;
			NewEntry.RangeReceiver = InReceiver;
			NewEntry.ViewRequest = InViewRequest;

			InReceiver->OnViewRequestChanged().AddRaw(this, &TAudioDataRangeProviderBase::OnReceiverViewRequestChanged, TWeakPtr<IAudioDataRangeReceiver<DataType>>(InReceiver));

			// Recorded before the command is queued, so the unbind hook and the destructor sweep can always
			// recover the typed receiver, even for an add the drain has not applied yet.
			{
				FScopeLock Lock(&BoundReceiversLock);

				// Prune expired registrations opportunistically; their bindings died with their receivers.
				for (int32 Index = BoundReceivers.Num() - 1; Index >= 0; --Index)
				{
					if (!BoundReceivers[Index].IsValid())
					{
						BoundReceivers.RemoveAtSwap(Index);
					}
				}

				BoundReceivers.AddUnique(TWeakPtr<IAudioDataRangeReceiver<DataType>>(InReceiver));
			}

			this->EnqueueAddCommand(MoveTemp(NewEntry));
		}

		// Shared body of the stream registrations. Null inbox means inline delivery. Binds nothing: a stream has no view request.
		void EnqueueAddStreamEntry(const TSharedRef<IAudioDataReceiver<DataType>>& InReceiver, TAudioDataChannel<DataType>* const InInbox)
		{
			TAudioDataRangeReceiverEntry<DataType> NewEntry;
			NewEntry.Receiver = InReceiver;
			NewEntry.Inbox = InInbox;
			NewEntry.bStreamReceiver = true;

			this->EnqueueAddCommand(MoveTemp(NewEntry));
		}

		// Bound to a receiver's request-change delegate; the new values travel with the broadcast, so this touches nothing but PendingCommands.
		void OnReceiverViewRequestChanged(const FAudioToolkitViewRequest& InViewRequest, TWeakPtr<IAudioDataRangeReceiver<DataType>> InReceiverWeak)
		{
			TAudioDataRangeReceiverEntry<DataType> CommandEntry;
			CommandEntry.Receiver = InReceiverWeak;
			CommandEntry.ViewRequest = InViewRequest;

			this->EnqueueSetReceiverViewRequest(MoveTemp(CommandEntry));
		}

		// Ensures the stored data window inside the provider covers the maximum view range of all registered receivers.
		void RecomputeViewRanges()
		{
			FAudioToolkitViewRange NewRequiredRange = BaselineRange;

			// First compute the required view range
			for (TAudioDataRangeReceiverEntry<DataType>& Entry : this->Receivers)
			{
				if (Entry.RangeReceiver.IsValid())
				{
					NewRequiredRange.Min = FMath::Min(NewRequiredRange.Min, Entry.ViewRequest.MaxViewRange.Min);
					NewRequiredRange.Max = FMath::Max(NewRequiredRange.Max, Entry.ViewRequest.MaxViewRange.Max);
				}
			}

			// Secondly size the receiver's delivered range clamped by the first pass's result.
			for (TAudioDataRangeReceiverEntry<DataType>& Entry : this->Receivers)
			{
				// Pinned because the receiver owns the inbox sized below, so it must stay alive through the resize.
				const TSharedPtr<IAudioDataReceiver<DataType>> Pinned = Entry.Receiver.Pin();
				if (!Pinned.IsValid())
				{
					continue;
				}

				// A plain base receiver (registered through the sink overloads) has no range receiver; it keeps the full window.
				// Valid without its own pin: the range receiver is the same object the pin above holds alive.
				const bool bIsRangeEntry = Entry.RangeReceiver.IsValid();
				if (bIsRangeEntry)
				{
					// Never empty, which is reserved for the plain receiver's full window.
					Entry.DeliveredRange.Max = FMath::Max(FMath::Min(Entry.ViewRequest.ViewRange.Max, NewRequiredRange.Max), NewRequiredRange.Min + UE_DOUBLE_SMALL_NUMBER);
					Entry.DeliveredRange.Min = FMath::Min(FMath::Max(Entry.ViewRequest.ViewRange.Min, NewRequiredRange.Min), Entry.DeliveredRange.Max - UE_DOUBLE_SMALL_NUMBER);
				}

				// A thread-safe receiver's inbox has to hold the range it is about to be delivered;
				// a plain entry keeps its empty sentinel, resolved to the provider's full capture in SizeInbox.
				if (Entry.IsDeferredReceiver())
				{
					SizeEntryInbox(Entry);
				}
			}

			if (NewRequiredRange != RequiredRange)
			{
				RequiredRange = NewRequiredRange;

				// The resize below may free the capture buffer an inline receiver's view borrows, so clear those
				// borrows first; the next delivery pass repopulates them. A stream receiver borrows nothing and its stream goes on.
				for (TAudioDataRangeReceiverEntry<DataType>& Entry : this->Receivers)
				{
					const TSharedPtr<IAudioDataReceiver<DataType>> Pinned = Entry.Receiver.Pin();
					if (Pinned.IsValid() && !Entry.bStreamReceiver)
					{
						this->ClearInlineReceiverView(*Pinned, Entry);
					}
				}

				ApplyRequiredViewRange(RequiredRange);
			}
		}

		FAudioToolkitViewRange BaselineRange;
		FAudioToolkitViewRange RequiredRange;

		// Wiring-side record of every receiver this provider bound a delegate on, so the sink-typed unbind hook
		// can recover the range-typed receiver without a downcast. Locked because adds and removes may come from
		// different wiring threads; never touched by the producer's delivery pass.
		TArray<TWeakPtr<IAudioDataRangeReceiver<DataType>>> BoundReceivers;
		FCriticalSection BoundReceiversLock;
	};
}
