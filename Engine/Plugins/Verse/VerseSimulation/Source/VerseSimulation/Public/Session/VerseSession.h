// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/Optional.h"
#include "Simulation.session.gen.h"
#include "Simulation.session_environment.gen.h"
#include "Templates/NonNullPointer.h"

namespace verse {
class session : public UObject
{
	SESSION_BODY();

public:
	/** Creates the process-wide session; called once by Simulation::GetSession. */
	static TNonNullPtr<session> Create();

	/** Set by the game server once the session type is known. Commandlets are set to Live when the session is created, so cooked content is built against Live. */
	VERSESIMULATION_API static void SetEnvironment(Esession_environment InEnvironment);
	Esession_environment GetEnvironment() const;

	/** The current session's environment, or unset if it hasn't been set yet (eg in the editor). Unlike GetEnvironment, it doesn't log an error when unset. */
	VERSESIMULATION_API static TOptional<Esession_environment> TryGetEnvironment();
	
private:
	Esession_environment Environment = Esession_environment::Live;
	bool bHasReceivedEnvironment = false;
};
}
