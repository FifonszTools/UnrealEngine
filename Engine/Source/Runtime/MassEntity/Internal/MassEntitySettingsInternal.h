// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MassEntitySettings.h"

namespace UE::Mass::Settings::Private
{
	/** Engine-internal access to UMassEntitySettings' late-loaded processor broadcast, for the runners built from the settings' processor list. */
	struct FProcessorsAddedAccess
	{
		using FOnProcessorsAdded = UMassEntitySettings::FOnProcessorsAdded;

		/**
		 * Broadcast on the game thread when processor classes registered after the list was built join it.
		 * See ModuleElementLedger::RegisterLoadParticipant for the load signal.
		 * Carries the listed auto-registering CDOs (ShouldAutoAddToGlobalList) whose classes are not yet announced.
		 * A class is announced by the initial build, by every load-notification rebuild listing it and by AddToActiveProcessorsList;
		 * a module unload withdraws its classes, so a remounted module's processors are carried again.
		 * The phase configs already include them when it fires.
		 * A class replacing a reinstanced one under the same path is not reported: its running instances are left to reinstancing.
		 * Fires from inside a load-participant callback, so a handler must not block waiting on another thread.
		 * Needs the engine main loop, as the load signal does: a commandlet ticking through CommandletHelpers::TickEngine gets no broadcast.
		 */
		static FOnProcessorsAdded& GetOnProcessorsAdded(UMassEntitySettings& Settings)
		{
			return Settings.OnProcessorsAdded;
		}

		/**
		 * Bumped right before each GetOnProcessorsAdded broadcast; 0 until the first.
		 * A consumer reading the phase configs records it and ignores broadcasts at or below it, since its copy already holds those CDOs.
		 */
		static uint32 GetProcessorsAddedSerial(const UMassEntitySettings& Settings)
		{
			return Settings.ProcessorsAddedSerial;
		}
	};
} // namespace UE::Mass::Settings::Private
