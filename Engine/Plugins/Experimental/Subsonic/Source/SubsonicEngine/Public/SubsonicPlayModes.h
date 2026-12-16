// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "UObject/ObjectMacros.h"

#include "SubsonicPlayModes.generated.h"

namespace UE::Subsonic
{
	// What a play does when its name already has Max Count sounds playing, as Play Source and Play Sound decide it. Below
	// Max Count, earlier sounds play out under either mode.
	//~ A loop (ESoundContainerPlaybackMode::Loop) never ends, so the next play on its name stops it whatever the trigger
	//~ mode.
	UENUM()
	enum class ESubsonicTriggerMode : uint8
	{
		// Stops the name's oldest sound to make room for the new one. A Max Count of 1 plays one sound at a time.
		Steal,

		// Ignores the play, with a warning, and leaves the name's sounds to play out.
		Limit
	};
} // namespace UE::Subsonic
