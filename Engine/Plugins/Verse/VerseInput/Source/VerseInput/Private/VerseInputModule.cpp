// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Iris/ReplicationSystem/NetRefHandle.h"
#include "Iris/ReplicationSystem/ReplicationSystem.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Net/Iris/ReplicationSystem/EngineReplicationBridge.h"
#include "Net/Iris/ReplicationSystem/ReplicationSystemUtil.h"
#include "UObject/UObjectGlobals.h"
#include "VerseInputEvents.h"
#include "VerseInputEventsBase.h"
#include "VersePlayerInput.h"
#include "IVersePredictsModule.h"
#include "VersePredictsTypes.h"

namespace VerseInputModule_Internal
{
	static UObjectReplicationBridge* FindReplicationBridge(UWorld* World)
	{
		if (!World) return nullptr;
		if (auto* RepSystem = UE::Net::FReplicationSystemUtil::GetReplicationSystem(World))
		{
			return RepSystem->GetReplicationBridgeAs<UObjectReplicationBridge>();
		}
		return nullptr;
	}

	static UE::Net::FNetRefHandle FindNetRefHandle(UObject* Obj, UWorld* World)
	{
		if (!Obj || !World) return UE::Net::FNetRefHandle{};
		if (UObjectReplicationBridge* Bridge = FindReplicationBridge(World))
		{
			return Bridge->GetReplicatedRefHandle(Obj);
		}
		return UE::Net::FNetRefHandle{};
	}

	// Walks the Outer chain: UVerseInputEventsBase -> player_input. Returns nullptr if Events
	// isn't outered to a player_input.
	static verse::player_input* ResolveOwningPlayerInput(const UVerseInputEventsBase* Events)
	{
		if (!Events)
		{
			return nullptr;
		}
		return Cast<verse::player_input>(Events->GetOuter());
	}

	// Registers a single managed-object handler with the predicts runtime that claims any
	// UVerseInputEventsBase outered to a verse::player_input. The container itself (not its
	// individual events) is the unit of replication identity: the runtime auto-instantiates
	// the container's <predicts> event fields once we resolve the container on the client, so
	// per-event identity is implicit and we only need to round-trip the container key.
	//
	// Identity = (player_input.NetRefHandle, serial). A player_input numbers the containers it makes,
	// so the ones Verse code keeps across a reset and the ones made after it are different objects on
	// a client too. Which container an Input Action's input goes through is not part of the identity:
	// the player_input replicates it (UVerseReplicatedInputDataComponent::CurrentInputEvents).
	static void RegisterPredictsTypes()
	{
		VersePredicts().WithManagedObjectHandler(TEXT("VerseInput:input_events"),
			[](FVersePredictsManagedObjectHandler& Handler)
		{
			Handler.ServerClaimObject = [](UObject* Obj) -> bool
			{
				auto* Events = Cast<UVerseInputEventsBase>(Obj);
				return Events && ResolveOwningPlayerInput(Events) != nullptr;
			};

			Handler.ServerGetObjectID = [](UObject* Obj, FVersePredictsManagedObjectServer& Info)
			{
				auto* Events = Cast<UVerseInputEventsBase>(Obj);
				check(Events);

				verse::player_input* PlayerInput = ResolveOwningPlayerInput(Events);
				check(PlayerInput);

				UWorld* World = PlayerInput->GetWorld();
				UE::Net::FNetRefHandle PlayerInputHandle = FindNetRefHandle(PlayerInput, World);
				Info.ManagedID << PlayerInputHandle;

				uint32 Serial = Events->GetSerial();
				Info.ManagedID << Serial;
			};

			/**
			 * The identity is built from the player_input's Iris handle, so the events follow it: relevant to the clients
			 * that player_input replicates to, and gone from Predicts when its handle ends, as when the player leaves.
			 * player_input lives on the PlayerState, which replicates to every client.
			 */
			Handler.ServerGetIrisRelevancyInfo = [](UObject* Obj) -> FIrisRelevancyInfo
			{
				UVerseInputEventsBase* Events = Cast<UVerseInputEventsBase>(Obj);
				verse::player_input* PlayerInput = Events ? ResolveOwningPlayerInput(Events) : nullptr;

				/**
				 * A client finds the events through its Iris replica of the player_input. No client can while the
				 * player_input is gone, which Verse code that keeps its events does not prevent, or without Iris.
				 */
				UWorld* World = IsValid(PlayerInput) ? PlayerInput->GetWorld() : nullptr;
				if (FindReplicationBridge(World) == nullptr)
				{
					return { FIrisRelevancyInfo::EStatus::NeverRelevant };
				}

				return { FIrisRelevancyInfo::EStatus::Tracked, PlayerInput };
			};

			Handler.ClientFindObjectWithID = [](FVersePredictsManagedObjectClient& Info) -> UObject*
			{
				UE::Net::FNetRefHandle PlayerInputHandle;
				Info.ManagedID << PlayerInputHandle;

				uint32 Serial = 0;
				Info.ManagedID << Serial;

				UWorld* World = Info.WorldContext ? Info.WorldContext->GetWorld() : nullptr;
				if (!World || !PlayerInputHandle.IsValid() || Serial == 0)
				{
					return nullptr;
				}

				UObjectReplicationBridge* Bridge = FindReplicationBridge(World);
				if (!Bridge)
				{
					return nullptr;
				}

				auto* PlayerInput = Cast<verse::player_input>(Bridge->GetReplicatedObject(PlayerInputHandle));
				if (!IsValid(PlayerInput))
				{
					return nullptr;
				}

				return PlayerInput->FindOrCreateInputEvents_Client(Serial);
			};

			Handler.ClientIsObjectValidWithoutID = [](const UObject* Obj) -> bool
			{
				const auto* Events = Cast<UVerseInputEventsBase>(Obj);
				return IsValid(Obj) && Events && IsValid(ResolveOwningPlayerInput(Events));
			};
		});
	}
}

/**
 * This is the C++ module for the "VerseInput" module.
 * This module contains the native C++ implementation of input in Verse
 * and the generated Verse Types from the *.native.verse files for the
 * "Verse.org/Input" module.
 */
class FVerseInputModule final : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		VerseInputModule_Internal::RegisterPredictsTypes();
	}
};

IMPLEMENT_MODULE(FVerseInputModule, VerseInput)
