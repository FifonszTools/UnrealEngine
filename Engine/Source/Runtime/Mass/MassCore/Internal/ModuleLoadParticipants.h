// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/ModuleUnloadTypes.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"

namespace UE::Mass
{
/** Signature of a module-load participant - the contract lives on ModuleElementLedger::RegisterLoadParticipant. */
using FModuleLoadParticipantFunction = TFunction<void()>;
} // namespace UE::Mass

/** The module element ledger's load-participant surface, engine-internal; see Mass/ModuleElementLedger.h for the ledger's lifetime and threading. */
namespace UE::Mass::ModuleElementLedger
{
	/**
	 * Registers a participant notified when compiled-in types register while at least one load participant exists:
	 * a module loaded at runtime (merged-module libraries, game feature plugins, split libraries) or, where WITH_RELOAD
	 * is set, a completed reload (FCoreUObjectDelegates::ReloadCompleteDelegate).
	 * The ledger records each terminal registration broadcast, named or not (delayed compiled-in types register under no module name),
	 * binds to FCoreDelegates::OnBeginFrame only while such a record is pending, and notifies all load participants once from that
	 * begin frame, on the game thread, unbinding inside the same handler. Deferring to the frame start also lets a reload's
	 * reinstancing, which follows the registration broadcast, flag the replaced classes CLASS_NewerVersionExists before participants look.
	 * No relevance filter is applied: one merged-library load drains every pending compiled-in registration, so participants rescan.
	 * Delivery needs the engine main loop, which broadcasts OnBeginFrame (FEngineLoop::Tick).
	 * A host ticking worlds without it, such as a commandlet using CommandletHelpers::TickEngine, keeps the notification pending.
	 * Creates or revives the ledger, from any thread. Unregistration blocks while a notification executes a callback,
	 * the same as for unload participants, so a callback must not block waiting on another thread.
	 * @param Callback invoked on the game thread, once per notification
	 * @param DebugName identifies the participant in diagnostics
	 * @return handle for UnregisterLoadParticipant; invalid when rejected (unbound callback, retiring ledger)
	 */
	MASSCORE_API FModuleLoadParticipantHandle RegisterLoadParticipant(FModuleLoadParticipantFunction&& Callback, FName DebugName);

	/** Removes a previously registered load participant and resets the handle. Never creates or revives the ledger. */
	MASSCORE_API void UnregisterLoadParticipant(FModuleLoadParticipantHandle& Handle);

	/** Load-participant counterpart of IsParticipantRegistrationCurrent. */
	MASSCORE_API bool IsLoadParticipantRegistrationCurrent(const FModuleLoadParticipantHandle& Handle);
} // namespace UE::Mass::ModuleElementLedger
