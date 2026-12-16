// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VersePlayerInput.h"

#include "Assets/AssetTypes.h"
#include "Entity.h"
#include "EntityVerseEngineSubsystem.h"
#include "GameFramework/PlayerController.h"
#include "InputAction.h"
#include "InputActionValue.h"
#include "InputMappingContext.h"
#include "IVersePredictsModule.h"
#include "Misc/PackageName.h"
#include "SpatialMath/Vector3.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectIterator.h"
#include "Utils/ContentScopeRepository.h"
#include "VerseInputEvents.h"
#include "VerseInputLogging.h"
#include "VerseInputSceneEvents.h"
#include "VerseStm.h"
#include "VerseString.h"
#include "VerseVM/VVMRuntimeError.h"

#include "Input.input_method.gen.ipp"
#include "Input.screen_orientation.gen.ipp"
#include "Input.player_input_base.gen.ipp"
#include "Input.player_input.gen.ipp"
#include "Input.input_subscription_entry.gen.ipp"
#include "Input.input_mapping_entry.gen.ipp"

namespace VerseInputUtils
{
	// FVerseRational has no operator<. Same comparison as modifier_stack::RationalLessThan.
	static bool RationalLessThan(const FVerseRational& A, const FVerseRational& B)
	{
		const FVerseRational AReduced = A.ReduceAndNormalizeSigns();
		const FVerseRational BReduced = B.ReduceAndNormalizeSigns();

		if (AReduced.Denominator == BReduced.Denominator)
		{
			return AReduced.Numerator < BReduced.Numerator;
		}
		return AReduced.Numerator * BReduced.Denominator < BReduced.Numerator * AReduced.Denominator;
	}

	// Verse-defined objects are named __verse_0x<hash>_<Name>, and creators only know <Name>.
	static FString GetVerseDisplayName(const UObject* Object)
	{
		FString Name = GetNameSafe(Object);
		const FStringView Prefix = TEXTVIEW("__verse_0x");
		if (Name.StartsWith(Prefix, ESearchCase::CaseSensitive))
		{
			const int32 NameStart = Name.Find(TEXT("_"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Prefix.Len());
			if (NameStart != INDEX_NONE)
			{
				Name.RightChopInline(NameStart + 1);
			}
		}
		return Name;
	}

	// True where PlayerInput makes its input_events, false where it only has copies of them.
	static bool HasAuthority(const UActorComponent& PlayerInput)
	{
		const AActor* Owner = PlayerInput.GetOwner();
		return Owner && Owner->HasAuthority();
	}
}

namespace verse
{
	PLAYER_INPUT_IMPL()
	INPUT_SUBSCRIPTION_ENTRY_IMPL()
	INPUT_MAPPING_ENTRY_IMPL()

	void player_input::AddInputMapping(TNonNullPtr<verse::input_mapping> InputMapping)
	{
		UInputMappingContext* NativeIMC = InputMapping->Get<UInputMappingContext>();
		NotifyServerOfMappingContextAdd(NativeIMC, EMappingHold::Legacy);
	}

	void player_input::RemoveInputMapping(TNonNullPtr<verse::input_mapping> InputMapping)
	{
		// TODO: We could buffer these calls in a command queue on the server and only send them once per-frame

		UInputMappingContext* NativeIMC = InputMapping->Get<UInputMappingContext>();

		// Releases only the holds AddInputMapping took, so AddMapping handles keep the mapping active.
		NotifyServerOfMappingContextRemove(NativeIMC, EMappingHold::Legacy);
	}

	TNonNullPtr<verse::input_events> player_input::GetInputEvents(TNonNullPtr<verse::input_action> ActionToBind)
	{
		const UInputAction* NativeInputAction = ActionToBind.Get()->Get<UInputAction>();

		// An input_action built as a bare literal, or by a MakeAsset whose path did not resolve, has no asset path and
		// resolves to a null UInputAction. The global replication list is not a usable proxy for this: it only exists on
		// servers and digest-generated assets never join it.
		if (!NativeInputAction)
		{
			if (ActionToBind->GetSoftObjectPath().IsNull())
			{
				// The object path is null when MakeAsset could not resolve the path it was given, so that path cannot be named.
				RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal,
					TEXT("GetInputEvents: input_action '%s' has no asset path. Either it was not created with MakeAsset, or the asset given to MakeAsset was not found or cannot be loaded in this project. Use MakeAsset with a valid asset path, or expose the asset through the asset digest."),
					*VerseInputUtils::GetVerseDisplayName(ActionToBind.Get()));
			}
			else
			{
				RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal,
					TEXT("GetInputEvents: input_action '%s' (path '%s') does not resolve to an Input Action asset."),
					*VerseInputUtils::GetVerseDisplayName(ActionToBind.Get()),
					*ActionToBind->GetSoftObjectPath().ToString());
			}

			return TNonNullPtr<verse::input_events>(EDefaultConstructNonNullPtr::Uninitialized);
		}

		VerseActionCache.Add(NativeInputAction, ActionToBind.Get());
		input_events* Events = Cast<input_events>(GetInputEvents_Internal(NativeInputAction));
		if (!Events)
		{
			RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal,
				TEXT("GetInputEvents: this client has not received the input_events of input_action '%s' from the server."),
				*VerseInputUtils::GetVerseDisplayName(ActionToBind.Get()));
			return TNonNullPtr<input_events>(EDefaultConstructNonNullPtr::Uninitialized);
		}
		return Events;
	}

	static input_events* UsableClientCopy(const TWeakObjectPtr<input_events>& Copy)
	{
		input_events* Events = Copy.Get();
		return VersePredicts().IsBoundClientObjectUsable(Events) ? Events : nullptr;
	}

	UVerseInputEventsBase* player_input::FindCurrentInputEvents(const UInputAction* InputAction)
	{
		if (VerseInputUtils::HasAuthority(*this))
		{
			return UVerseReplicatedInputDataComponent::FindCurrentInputEvents(InputAction);
		}

		const TWeakObjectPtr<input_events>* Copy = ClientInputEventsBySerial.Find(FindCurrentInputEventsSerial(InputAction));
		return Copy ? UsableClientCopy(*Copy) : nullptr;
	}

	void player_input::ForEachUsableClientInputEvents(TFunctionRef<void(const UVerseInputEventsBase&)> Visit) const
	{
		for (const TPair<uint32, TWeakObjectPtr<input_events>>& Entry : ClientInputEventsBySerial)
		{
			if (const input_events* Events = UsableClientCopy(Entry.Value))
			{
				Visit(*Events);
			}
		}
	}

	void player_input::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
	{
		Super::AddReferencedObjects(InThis, Collector);

		player_input* This = static_cast<player_input*>(InThis);
		for (TPair<TObjectKey<const UInputAction>, TObjectPtr<verse::input_action>>& Pair : This->SynthesizedVerseActions)
		{
			Collector.AddReferencedObject(Pair.Value, This);
		}
	}

	input_events* player_input::FindOrCreateInputEvents_Client(uint32 Serial)
	{
		if (const TWeakObjectPtr<input_events>* Existing = ClientInputEventsBySerial.Find(Serial))
		{
			if (input_events* Events = Existing->Get())
			{
				return Events;
			}
		}

		for (TMap<uint32, TWeakObjectPtr<input_events>>::TIterator It = ClientInputEventsBySerial.CreateIterator(); It; ++It)
		{
			if (!It.Value().IsValid())
			{
				It.RemoveCurrent();
			}
		}

		input_events* Events = NewObject<input_events>(this);
		Events->SetSerial(Serial);
		ClientInputEventsBySerial.Add(Serial, Events);
		return Events;
	}

	UVerseInputEventsBase* player_input::GetInputEvents_Internal(const UInputAction* NativeInputAction)
	{
		// TODO: can we consolidate this into the parent class?
		
		if (!NativeInputAction)
		{
			UE_LOGF(LogVerseInput, Error, "Attempting to get input events for a null input action.")
			return nullptr;
		}

		// Only the server creates input_events. A client can only use a copy received from Predicts.
		if (!VerseInputUtils::HasAuthority(*this))
		{
			return FindCurrentInputEvents(NativeInputAction);
		}

		// Take this opportunity to clear out any invalid entries
		TArray<TObjectPtr<const UInputAction>> ListToRemove;
		for (TPair<TObjectPtr<const UInputAction>, TObjectPtr<UObject>> const& Pair : InputEventMap)
		{
			if (!Pair.Key)
			{
				ListToRemove.Add(Pair.Key);
			}
		}
		for (TObjectPtr<const UInputAction> const& KeyToRemove : ListToRemove)
		{
			InputEventMap.Remove(KeyToRemove);
		}

		TObjectPtr<UObject>& RawInputEvents = InputEventMap.FindOrAdd(NativeInputAction);
		if (RawInputEvents.Get() == nullptr)
		{
			UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), this);
			TIfNoRuntimeError<TOptional<TNonNullPtr<verse::input_events>>> FunctionCallResult;
			switch (NativeInputAction->ValueType)
			{
			case EInputActionValueType::Boolean:
				FunctionCallResult = MakeLogicInputEvents(verse::FExecutionContext::GetActiveContext());
				break;
			case EInputActionValueType::Axis1D:
				FunctionCallResult = MakeFloatInputEvents(verse::FExecutionContext::GetActiveContext());
				break;
			// TODO: Vector2 spatial math API is not approved yet, so shove any 2D input actions into 3d for now because its approved.
			// We will need to change PlayerInput.native.verse to expose the vector 2 events when it gets approved, replacing "vector2" with whatever it is we need:
			//case EInputActionValueType::Axis2D:
				//FunctionCallResult = MakeVector2InputEvents(verse::FExecutionContext::GetActiveContext());
				//break;
			case EInputActionValueType::Axis2D:	
			case EInputActionValueType::Axis3D:
				FunctionCallResult = MakeVector3InputEvents(verse::FExecutionContext::GetActiveContext());
				break;
			default:
				ensureMsgf(false, TEXT("Unknown value type:%d"), EnumToUnderlyingType(NativeInputAction->ValueType));
				break;
			}
			ensure(FunctionCallResult.GetNativeCallResult() == EVerseNativeCallResult::Valid);
			TNonNullPtr<verse::input_events>* InputEventsPtr = FunctionCallResult->GetPtrOrNull();
			if (ensure(InputEventsPtr))
			{
				verse::input_events* NewInstance = InputEventsPtr->Get();

				// The serial tells these input_events from the ones a reset dropped, which Verse code may still hold.
				NewInstance->SetSerial(++LastInputEventsSerial);
				RawInputEvents = TObjectPtr<UObject>(NewInstance);
				Server_UpdateCurrentInputEvents();

				// Register the events container itself as the predicts Root, with its 5 listenable
				// fields (now <predicts>) as the triggers. The managed-object handler in
				// VerseInputModule.cpp claims any UVerseInputEventsBase outered to a player_input,
				// and names this container by this player_input and the serial. A client makes its copy
				// of the container when the runtime asks for that name (FindOrCreateInputEvents_Client),
				// and the runtime fills the copy's <predicts> event fields.
				VersePredicts().ServerAddEventTriggers(GetWorld(), NewInstance, {
					NewInstance->GetActivationTriggeredEvent(),
					NewInstance->GetActivationCanceledEvent(),
					NewInstance->GetDetectionBeginEvent(),
					NewInstance->GetDetectionOngoingEvent(),
					NewInstance->GetDetectionEndEvent(),
				});
			}
		}

		// Mark the action as needing a binding-mask refresh so the client gets bound to the enhanced
		// input action.
		Server_HandleInputActionEventBindingChange(NativeInputAction);

		input_events* InputEvents = Cast<verse::input_events>(RawInputEvents.Get());
		check(InputEvents);
		return InputEvents;
	}

	void player_input::InitializeScreenOrientationFields()
	{
		// Mirrors the Verse-declared defaults, which NewObject never applies.
		SupportsPortrait.Set(false, this);
		ScreenOrientation.Set(Escreen_orientation::Landscape, this);

		UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), this);
		TIfNoRuntimeError<TInterfaceInstance<verse::listenable>> ChangeEvent =
			MakeScreenOrientationChangeEvent(verse::FExecutionContext::GetActiveContext());
		if (ensure(ChangeEvent.GetNativeCallResult() == EVerseNativeCallResult::Valid))
		{
			ScreenOrientationChangeEvent.Init(*ChangeEvent, this);
			bScreenOrientationFieldsInitialized = true;
		}
	}

	void player_input::Server_OnScreenOrientationReceived(const uint8 NewOrientation)
	{
		if (!bScreenOrientationFieldsInitialized)
		{
			UE_LOGF(LogVerseInput, Error, "[%ls] Dropping screen orientation report: orientation fields were never initialized.",
				*GetNameSafe(GetOwner()));
			return;
		}

		const Escreen_orientation ResolvedOrientation = static_cast<Escreen_orientation>(NewOrientation);

		// Set before signalling, so a handler reading ScreenOrientation sees the reported orientation.
		ScreenOrientation.Set(ResolvedOrientation, this);

		if (verse::subscribable_event_intrnl* Event = Cast<verse::subscribable_event_intrnl>(ScreenOrientationChangeEvent.Get().GetObject().Get()))
		{
			Event->Signal(FVerseValue(ResolvedOrientation));
		}
	}

	TInterfaceInstance<verse::cancelable> player_input::SubscribeInternal(TNonNullPtr<verse::entity> E, FVerseRational Priority)
	{
		input_subscription_entry* Entry = NewObject<input_subscription_entry>(this, NAME_None, RF_Transactional);
		Entry->OwningPlayerInput = this;
		Entry->Priority.Init(Priority, Entry);
		Entry->Subscriber = E.Get();

		// Sorted insert, descending priority. Equal priorities keep subscription order (FIFO), so
		// insert before the first entry with strictly lower priority.
		Subscriptions.Mutate(this, [Entry, &Priority](TArray<TNonNullPtr<verse::input_subscription_entry>>& InEntries)
		{
			InEntries.RemoveAll([](const TNonNullPtr<verse::input_subscription_entry>& Existing)
			{
				return !Existing->Subscriber.IsValid();
			});

			int32 InsertIndex = INDEX_NONE;
			for (int32 Index = 0, Count = InEntries.Num(); Index < Count; ++Index)
			{
				if (VerseInputUtils::RationalLessThan(InEntries[Index]->Priority.Get(), Priority))
				{
					InsertIndex = Index;
					break;
				}
			}

			if (InsertIndex == INDEX_NONE)
			{
				InEntries.Add(Entry);
			}
			else
			{
				InEntries.Insert(Entry, InsertIndex);
			}
		});

		return TInterfaceInstance<verse::cancelable>{ Entry };
	}

	void input_subscription_entry::CancelInternal()
	{
		if (player_input* PlayerInput = OwningPlayerInput.Get())
		{
			PlayerInput->RemoveSubscriptionInternal(this);
		}
	}

	void input_mapping_entry::CancelInternal()
	{
		if (player_input* PlayerInput = OwningPlayerInput.Get())
		{
			PlayerInput->RemoveMappingEntryInternal(this);
		}
	}

	void player_input::RemoveSubscriptionInternal(TNonNullPtr<verse::input_subscription_entry> Entry)
	{
		// Cancelling twice does nothing.
		Subscriptions.Mutate(this, [Entry](TArray<TNonNullPtr<verse::input_subscription_entry>>& InEntries)
		{
			InEntries.Remove(Entry);
		});
	}

	TInterfaceInstance<verse::cancelable> player_input::AddMappingInternal(TNonNullPtr<verse::input_mapping> InputMapping)
	{
		input_mapping_entry* Entry = NewObject<input_mapping_entry>(this, NAME_None, RF_Transactional);
		Entry->OwningPlayerInput = this;
		Entry->Mapping.Init(InputMapping, Entry);

		// Registered before the hold is counted, so a listener that resets from inside the added
		// broadcast orphans this handle along with the hold.
		MappingEntries.Mutate(this, [Entry](TArray<TNonNullPtr<verse::input_mapping_entry>>& InEntries)
		{
			InEntries.Add(Entry);
		});
		// Without the AutoRTFM runtime, a failed Verse expression rolls back no native state, so an aborted AddMapping is
		// cancelled here: its entry, hold and any stack place go, whatever VerseInput.Rollback.AddMappingUsesRegistrationOrder
		// is. A cancel later in the same transaction rolls back first and gives the hold back for this to release; an entry
		// reset later has nothing left to give back.
		::Verse::Stm::OnRollback([WeakThis = TWeakObjectPtr<player_input>(this), WeakEntry = TWeakObjectPtr<input_mapping_entry>(Entry)]()
		{
			player_input* This = WeakThis.Get();
			input_mapping_entry* AbortedEntry = WeakEntry.Get();
			if (This && AbortedEntry)
			{
				This->ReleaseMappingEntry(AbortedEntry, /*bRestoreOnRollback*/ false);
			}
		});
		NotifyServerOfMappingContextAdd(InputMapping->Get<UInputMappingContext>(), EMappingHold::Handle, Entry);

		return TInterfaceInstance<verse::cancelable>{ Entry };
	}

	void player_input::RemoveMappingEntryInternal(TNonNullPtr<verse::input_mapping_entry> Entry)
	{
		ReleaseMappingEntry(Entry, /*bRestoreOnRollback*/ true);
	}

	void player_input::ReleaseMappingEntry(TNonNullPtr<verse::input_mapping_entry> Entry, bool bRestoreOnRollback)
	{
		int32 RemovedIndex = INDEX_NONE;
		MappingEntries.Mutate(this, [Entry, &RemovedIndex](TArray<TNonNullPtr<verse::input_mapping_entry>>& InEntries)
		{
			RemovedIndex = InEntries.IndexOfByKey(Entry);
			if (RemovedIndex != INDEX_NONE)
			{
				InEntries.RemoveAt(RemovedIndex);
			}
		});

		// Releases this handle's hold only. The client hears about it when the last hold goes, or when the mapping moves
		// back to an older registration.
		if (RemovedIndex != INDEX_NONE)
		{
			UInputMappingContext* Context = Entry->Mapping.Get()->Get<UInputMappingContext>();
			if (bRestoreOnRollback)
			{
				// Registered here, not in the rollback of an aborted AddMapping: a rollback callback registered while the
				// STM rolls back runs in the same rollback.
				Server_RestoreMappingHoldOnRollback(Context, Entry.Get());
				// STM does not journal MappingEntries, so the entry goes back with the hold. This runs before the rollback of
				// an AddMapping earlier in the transaction, which then finds the entry and releases it with its hold.
				::Verse::Stm::OnRollback([WeakThis = TWeakObjectPtr<player_input>(this), WeakEntry = TWeakObjectPtr<input_mapping_entry>(Entry.Get()), RemovedIndex]()
				{
					player_input* This = WeakThis.Get();
					input_mapping_entry* RestoredEntry = WeakEntry.Get();
					if (This && RestoredEntry)
					{
						This->MappingEntries.Mutate(This, [RestoredEntry, RemovedIndex](TArray<TNonNullPtr<verse::input_mapping_entry>>& InEntries)
						{
							if (!InEntries.Contains(RestoredEntry))
							{
								InEntries.Insert(RestoredEntry, FMath::Min(RemovedIndex, InEntries.Num()));
							}
						});
					}
				});
			}
			NotifyServerOfMappingContextRemove(Context, EMappingHold::Handle, Entry.Get());
		}
	}

	bool player_input::HasAnySceneGraphInputSubscribers() const
	{
		return !Subscriptions.Get().IsEmpty();
	}

	void player_input::ResetSceneGraphInputState()
	{
		// The mappings behind these entries are gone; cancelling one afterwards is a harmless no-op.
		MappingEntries.Mutate(this, [](TArray<TNonNullPtr<verse::input_mapping_entry>>& InEntries)
		{
			InEntries.Empty();
		});
	}

	void player_input::ReleaseSceneGraphAssetsUnder(FStringView MountedAssetPath)
	{
		for (TMap<TObjectKey<const UInputAction>, TObjectPtr<verse::input_action>>::TIterator It = SynthesizedVerseActions.CreateIterator(); It; ++It)
		{
			const UInputAction* NativeAction = It.Key().ResolveObjectPtr();
			if (!NativeAction || UVerseReplicatedInputDataComponent::IsAssetUnderMountedPath(NativeAction, MountedAssetPath))
			{
				It.RemoveCurrent();
			}
		}

		// As a reset does, scoped to the released mappings: cancelling one of these handles afterwards does nothing.
		// ReleaseAssetsUnder already dropped the holds on released contexts; a handle released only for its
		// input_mapping gives its hold back here, since nothing can cancel it any more.
		// The entries are kept alive: once out of MappingEntries nothing else may hold them, and a listener of a removal
		// below can run a garbage collection before the next one is released.
		TArray<TPair<UInputMappingContext*, TStrongObjectPtr<const verse::input_mapping_entry>>, TInlineAllocator<8>> OrphanedHolds;
		MappingEntries.Mutate(this, [MountedAssetPath, &OrphanedHolds](TArray<TNonNullPtr<verse::input_mapping_entry>>& InEntries)
		{
			InEntries.RemoveAll([MountedAssetPath, &OrphanedHolds](const TNonNullPtr<verse::input_mapping_entry>& Entry)
			{
				verse::input_mapping* Mapping = Entry->Mapping.Get().Get();
				UInputMappingContext* Context = Mapping->Get<UInputMappingContext>();
				if (UVerseReplicatedInputDataComponent::IsAssetUnderMountedPath(Context, MountedAssetPath))
				{
					return true;
				}
				if (UVerseReplicatedInputDataComponent::IsAssetUnderMountedPath(Mapping, MountedAssetPath))
				{
					OrphanedHolds.Emplace(Context, TStrongObjectPtr<const verse::input_mapping_entry>(Entry.Get()));
					return true;
				}
				return false;
			});
		});
		for (const TPair<UInputMappingContext*, TStrongObjectPtr<const verse::input_mapping_entry>>& Orphaned : OrphanedHolds)
		{
			NotifyServerOfMappingContextRemove(Orphaned.Key, EMappingHold::Handle, Orphaned.Value.Get());
		}
	}

	bool player_input::IsActionBoundForPlayer(const UInputAction* InputAction) const
	{
		if (InputEventMap.Contains(InputAction))
		{
			return true;
		}

		for (const TPair<TObjectPtr<const UInputMappingContext>, int32>& ActiveMapping : ServerActiveMappings)
		{
			const UInputMappingContext* Mapping = ActiveMapping.Key;
			if (!Mapping)
			{
				continue;
			}
			for (const FEnhancedActionKeyMapping& KeyMapping : Mapping->GetMappings())
			{
				if (KeyMapping.Action == InputAction)
				{
					return true;
				}
			}
		}
		return false;
	}

	bool player_input::DispatchSceneGraphInputEvent(verse::player* Player, const UInputAction* InputAction, const FVector& InputValue, ETriggerEvent TriggerEvent, float ElapsedTime)
	{
		// No subscribers, so no event to build.
		if (Subscriptions.Get().IsEmpty() || !InputAction)
		{
			return false;
		}

		// Reports come from the client over an unvalidated RPC. Only actions this server bound for
		// the player (through a Verse-added mapping or GetInputEvents) may reach subscribers.
		if (!IsActionBoundForPlayer(InputAction))
		{
			return false;
		}

		verse::input_action* ActionAsset = ResolveVerseInputAction(InputAction);
		if (!ActionAsset)
		{
			return false;
		}

		Einput_evaluation_phase Phase;
		// ElapsedSeconds stays zero for BeginDetect and TriggerActivation, as input_event documents.
		double ElapsedSeconds = 0.0;
		switch (TriggerEvent)
		{
		case ETriggerEvent::Started:
			Phase = Einput_evaluation_phase::BeginDetect;
			break;
		case ETriggerEvent::Ongoing:
			Phase = Einput_evaluation_phase::DetectionOngoing;
			ElapsedSeconds = ElapsedTime;
			break;
		case ETriggerEvent::Triggered:
			Phase = Einput_evaluation_phase::TriggerActivation;
			break;
		case ETriggerEvent::Canceled:
			Phase = Einput_evaluation_phase::CancelActivation;
			ElapsedSeconds = ElapsedTime;
			break;
		case ETriggerEvent::Completed:
			Phase = Einput_evaluation_phase::EndDetect;
			ElapsedSeconds = ElapsedTime;
			break;
		default:
			return false;
		}

		verse::input_event* Event = nullptr;
		{
			UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), this);
			switch (InputAction->ValueType)
			{
			case EInputActionValueType::Boolean:
			{
				// Enhanced Input's rule: any non-zero value is true.
				const bool bValue = FInputActionValue(EInputActionValueType::Boolean, InputValue).Get<bool>();
				TIfNoRuntimeError<TNonNullPtr<verse::logic_input_event>> Result =
					MakeLogicInputEvent(verse::FExecutionContext::GetActiveContext(), Player, ActionAsset, bValue, Phase, ElapsedSeconds);
				if (ensure(Result.GetNativeCallResult() == EVerseNativeCallResult::Valid))
				{
					Event = Result.GetValue().Get();
				}
				break;
			}
			case EInputActionValueType::Axis1D:
			{
				TIfNoRuntimeError<TNonNullPtr<verse::float_input_event>> Result =
					MakeFloatInputEvent(verse::FExecutionContext::GetActiveContext(), Player, ActionAsset, InputValue.X, Phase, ElapsedSeconds);
				if (ensure(Result.GetNativeCallResult() == EVerseNativeCallResult::Valid))
				{
					Event = Result.GetValue().Get();
				}
				break;
			}
			// Two-axis actions use the vector3 event until a vector2 type exists, as MakeVerseValueForInput does.
			case EInputActionValueType::Axis2D:
			case EInputActionValueType::Axis3D:
			{
				TIfNoRuntimeError<TNonNullPtr<verse::vector_input_event>> Result =
					MakeVectorInputEvent(verse::FExecutionContext::GetActiveContext(), Player, ActionAsset, VerseSpatialMath::FromScalarFVector(InputValue), Phase, ElapsedSeconds);
				if (ensure(Result.GetNativeCallResult() == EVerseNativeCallResult::Valid))
				{
					Event = Result.GetValue().Get();
				}
				break;
			}
			default:
				ensureMsgf(false, TEXT("Unknown value type:%d"), EnumToUnderlyingType(InputAction->ValueType));
				break;
			}
		}

		if (!Event)
		{
			return false;
		}

		// Subscriptions is sorted, highest priority first. Iterate a copy: an OnReceive may cancel
		// subscriptions while we dispatch, and a cancelled entry gets nothing more, not even this
		// event. The first OnReceive that returns true consumes the event.
		// Entries whose entity is gone are removed afterwards. An entity that is alive but out of
		// the scene is skipped and keeps its subscription, since it may be added back.
		bool bConsumed = false;
		TArray<TNonNullPtr<verse::input_subscription_entry>, TInlineAllocator<8>> DeadEntries;
		const TArray<TNonNullPtr<verse::input_subscription_entry>> Snapshot = Subscriptions.Get();
		for (const TNonNullPtr<verse::input_subscription_entry>& Entry : Snapshot)
		{
			if (!Subscriptions.Get().Contains(Entry))
			{
				continue;
			}

			verse::entity* Subscriber = Entry->Subscriber.Get();
			if (!Subscriber)
			{
				DeadEntries.Add(Entry);
				continue;
			}

			if (!Subscriber->IsInScene())
			{
				continue;
			}

			if (Subscriber->SendDown(Event))
			{
				bConsumed = true;
				break;
			}
		}

		for (const TNonNullPtr<verse::input_subscription_entry>& Dead : DeadEntries)
		{
			RemoveSubscriptionInternal(Dead);
		}

		return bConsumed;
	}

	verse::input_action* player_input::ResolveVerseInputAction(const UInputAction* NativeAction)
	{
		if (!NativeAction)
		{
			return nullptr;
		}

		if (const TWeakObjectPtr<verse::input_action>* Cached = VerseActionCache.Find(NativeAction))
		{
			if (verse::input_action* CachedAction = Cached->Get())
			{
				return CachedAction;
			}
		}

		// Use the island's own input_action asset when one exists. input_action is <unique>, so Verse
		// `=` only matches that exact object; this keeps Event.Action comparable to the digest constants.
		// NativeAction is loaded, so a candidate that names its path resolves without loading anything. Only when none does are
		// the others loaded, which follows a redirector left by a rename. A candidate whose package does not exist is skipped:
		// loading it fails with a warning, and the /Verse.org/Input actions name assets most projects do not have.
		TArray<verse::input_action*, TInlineAllocator<16>> Unresolved;
		for (TObjectIterator<verse::input_action> It; It; ++It)
		{
			verse::input_action* Candidate = *It;
			if (!Candidate)
			{
				continue;
			}
			// A client in the same process (PIE) holds replicated copies of this server's wrappers.
			// Those can't be referenced from server state, so only candidates of no world or of this one qualify.
			if (const UWorld* CandidateWorld = Candidate->GetWorld(); CandidateWorld && CandidateWorld != GetWorld())
			{
				continue;
			}
			// Another player's synthesized input_action lives only as long as that player's component holds it.
			if (const UVerseReplicatedInputDataComponent* CandidateOwner = Candidate->GetTypedOuter<UVerseReplicatedInputDataComponent>(); CandidateOwner && CandidateOwner != this)
			{
				continue;
			}
			const TSoftObjectPtr<UObject>& CandidatePath = Candidate->GetSoftObjectPtr();
			if (CandidatePath.Get() == NativeAction)
			{
				VerseActionCache.Add(NativeAction, Candidate);
				return Candidate;
			}
			if (CandidatePath.IsPending())
			{
				Unresolved.Add(Candidate);
			}
		}
		for (verse::input_action* Candidate : Unresolved)
		{
			if (FPackageName::DoesPackageExist(Candidate->GetSoftObjectPtr().GetLongPackageName()) && Candidate->Get<UInputAction>() == NativeAction)
			{
				VerseActionCache.Add(NativeAction, Candidate);
				return Candidate;
			}
		}

		// Fallback for actions Verse never named: a mapping enabled from Verse binds every action in
		// it, and only the mapping asset exists on the Verse side. Build an asset reference from the
		// native path so the event still arrives; its Action will not compare equal to the digest
		// constants.
		//
		// No digest declares this action, so clients only get the wrapper once the server replicates it.
		// Creating it in this component's content scope outers it in the server world,
		// which InitializeNetworkReplication needs to find the replication subsystem.
		verse::input_action* Synthesized = nullptr;
		{
			UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), this);
			TNonNullPtr<verse::asset> Asset = verse::Assets::MakeAsset(
				verse::subtype<verse::asset>(verse::input_action::StaticClass()),
				FStringToVerseString(NativeAction->GetPathName()));
			Synthesized = Cast<verse::input_action>(Asset.Get());
		}
		if (Synthesized)
		{
			Synthesized->InitializeNetworkReplication();
			SynthesizedVerseActions.Add(NativeAction, Synthesized);
			VerseActionCache.Add(NativeAction, Synthesized);
		}
		return Synthesized;
	}
}
