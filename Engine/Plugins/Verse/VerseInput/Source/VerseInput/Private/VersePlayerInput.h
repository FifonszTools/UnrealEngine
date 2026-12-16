// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Assets/AssetTypes.h"
#include "Cancelable.h"
#include "InterfaceInstance.h"
#include "Listenable.h"
#include "SpatialMath/Vector3.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "VerseEvent.h"
#include "VerseInputReplicatedDataComponent.h"
#include "VerseRational.h"

#include "Input.input_method.gen.h"
#include "Input.screen_orientation.gen.h"
#include "Input.player_input_base.gen.h"
#include "Input.player_input.gen.h"
#include "Input.input_subscription_entry.gen.h"
#include "Input.input_mapping_entry.gen.h"

class UInputAction;

namespace verse
{
	class input_events;
	class cancelable;
	class entity;
	class player;
	class player_input;

	/** Native side of the Verse `input_subscription_entry` cancelable. Verse Cancel calls CancelInternal. */
	class input_subscription_entry : public UObject
	{
		INPUT_SUBSCRIPTION_ENTRY_DEF()

	public:
		void CancelInternal();

		TVal<FVerseRational> Priority;

		// Weak so a subscription never extends its entity's lifetime; a dead pointer marks the
		// entry for removal on the next subscribe or dispatch.
		TWeakObjectPtr<verse::entity> Subscriber;

		// Weak because player_input goes away with its PlayerState, and a handle cancelled after
		// that has nothing left to release.
		TWeakObjectPtr<verse::player_input> OwningPlayerInput;
	};

	/** Native side of the Verse `input_mapping_entry` cancelable. Verse Cancel calls CancelInternal. */
	class input_mapping_entry : public UObject
	{
		INPUT_MAPPING_ENTRY_DEF()

	public:
		void CancelInternal();

		TVal<TNonNullPtr<verse::input_mapping>> Mapping{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };

		// Weak for the same reason as input_subscription_entry::OwningPlayerInput.
		TWeakObjectPtr<verse::player_input> OwningPlayerInput;
	};

	/**
	 * The Verse-exposed API for player input.
	 */
	class player_input final : public UVerseReplicatedInputDataComponent
	{
		PLAYER_INPUT_DEF()

	public:

		// Verse API
		void AddInputMapping(TNonNullPtr<verse::input_mapping> InputMapping);
		void RemoveInputMapping(TNonNullPtr<verse::input_mapping> InputMapping);
		TNonNullPtr<verse::input_events> GetInputEvents(TNonNullPtr<verse::input_action> ActionToBind);

		// Scene Graph input: subscriptions and mappings. Called from the Verse-side Subscribe,
		// and AddMapping, and from the entries' Cancel.
		TInterfaceInstance<verse::cancelable> SubscribeInternal(TNonNullPtr<verse::entity> E, FVerseRational Priority);
		void RemoveSubscriptionInternal(TNonNullPtr<verse::input_subscription_entry> Entry);
		TInterfaceInstance<verse::cancelable> AddMappingInternal(TNonNullPtr<verse::input_mapping> InputMapping);
		void RemoveMappingEntryInternal(TNonNullPtr<verse::input_mapping_entry> Entry);

		// Builds the change event and applies the Verse-declared defaults, which NewObject never runs. Call once before RegisterComponent, with a Verse execution context active.
		void InitializeScreenOrientationFields();

		// Client: this player_input's copy of the server's input_events numbered Serial, made on first use. The copy
		// has no event fields until Predicts binds it and fills them with its objects for the server's events.
		input_events* FindOrCreateInputEvents_Client(uint32 Serial);

		virtual UVerseInputEventsBase* FindCurrentInputEvents(const UInputAction* InputAction) override;
		virtual void ForEachUsableClientInputEvents(TFunctionRef<void(const UVerseInputEventsBase&)> Visit) const override;

		static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

		TPtr<Einput_method> PreferredInputMethod;
		TPtr<verse::available_input_devices> AvailableInputDevices;
		TPtr<bool> SupportsPortrait;
		TPtr<Escreen_orientation> ScreenOrientation;
		TVal<TInterfaceInstance<verse::listenable>> ScreenOrientationChangeEvent{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };

		// Storage for the Verse `Subscriptions` and `MappingEntries` fields.
		TPtr<TArray<TNonNullPtr<verse::input_subscription_entry>>> Subscriptions;
		TPtr<TArray<TNonNullPtr<verse::input_mapping_entry>>> MappingEntries;

	protected:

		// False until the change event was built; the reporting ensure is compiled out in Test and Shipping, so the result has to be recorded.
		bool bScreenOrientationFieldsInitialized = false;

		virtual bool HasVerseScreenOrientationSurface() const override { return true; }

		virtual void Server_OnPreferredInputMethodReceived(uint8 NewMethod) override
		{
			PreferredInputMethod.Set(static_cast<Einput_method>(NewMethod), this);
		}

		virtual void Server_OnAvailableInputDevicesReceived(const FVerseAvailableInputDevices& NewDevices) override
		{
			verse::available_input_devices Devices;
			Devices.Gamepad  = NewDevices.Gamepad;
			Devices.Keyboard = NewDevices.Keyboard;
			Devices.Mouse    = NewDevices.Mouse;
			Devices.Touch    = NewDevices.Touch;
			AvailableInputDevices.Set(Devices, this);
		}

		virtual bool Server_TryReadSupportsPortrait(bool& bOutSupportsPortrait) const override
		{
			bOutSupportsPortrait = SupportsPortrait.Get();
			return true;
		}

		virtual void Server_OnScreenOrientationReceived(uint8 NewOrientation) override;

		virtual UVerseInputEventsBase* GetInputEvents_Internal(const UInputAction* NativeInputAction) override;

		//~ Begin UVerseReplicatedInputDataComponent Scene Graph input hooks
		virtual bool DispatchSceneGraphInputEvent(verse::player* Player, const UInputAction* InputAction, const FVector& InputValue, ETriggerEvent TriggerEvent, float ElapsedTime) override;
		virtual bool HasAnySceneGraphInputSubscribers() const override;
		virtual void ResetSceneGraphInputState() override;
		virtual void ReleaseSceneGraphAssetsUnder(FStringView MountedAssetPath) override;
		//~ End Scene Graph input hooks

	private:

		// True when this server bound the action for the player: it is in a Verse-added mapping or
		// Verse asked for its events. Anything else reported by a client is ignored.
		bool IsActionBoundForPlayer(const UInputAction* InputAction) const;

		// Finds the Verse input_action asset for a native UInputAction; it becomes the event's Action.
		verse::input_action* ResolveVerseInputAction(const UInputAction* NativeAction);

		// Takes Entry out of MappingEntries and releases its hold. With bRestoreOnRollback, a failure of the Verse transaction
		// gives the entry and its hold back: a cancel's does. An aborted AddMapping's rollback has nothing to give back.
		void ReleaseMappingEntry(TNonNullPtr<verse::input_mapping_entry> Entry, bool bRestoreOnRollback);

		// Cache for ResolveVerseInputAction. GetInputEvents fills it too, since it holds both objects.
		// Weak: the garbage collector does not see this map, so a collected asset must read as empty.
		TMap<TObjectKey<const UInputAction>, TWeakObjectPtr<verse::input_action>> VerseActionCache;

		// Server: the input_actions ResolveVerseInputAction made for actions no Verse code names, reported to the garbage collector
		// by AddReferencedObjects. Held so Event.Action keeps its identity, and clients their replicated copy, when Verse keeps no reference.
		TMap<TObjectKey<const UInputAction>, TObjectPtr<verse::input_action>> SynthesizedVerseActions;

		// Server: the serial of the input_events GetInputEvents made last.
		uint32 LastInputEventsSerial = 0;

		// Client: the copies FindOrCreateInputEvents_Client made, by serial. Weak: Predicts keeps a copy alive while a
		// payload or a binding needs it, and an entry whose copy was collected goes when the next copy is added.
		TMap<uint32, TWeakObjectPtr<input_events>> ClientInputEventsBySerial;
	};
}
