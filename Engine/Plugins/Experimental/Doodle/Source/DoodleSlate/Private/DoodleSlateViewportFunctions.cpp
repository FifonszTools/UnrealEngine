// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DoodleSlateViewportFunctions.h"
#include "Engine/EngineTypes.h"
#include "Misc/AssertionMacros.h"

namespace UE::Doodle
{

ESizeMode GetViewportSizeMode(EAspectRatioAxisConstraint InAxisConstraint, FIntPoint InViewportSize)
{
	switch (InAxisConstraint)
	{
	case AspectRatio_MaintainYFOV:
		return ESizeMode::FitHeight;

	case AspectRatio_MaintainXFOV:
		return ESizeMode::FitWidth;

	case AspectRatio_MajorAxisFOV:
		return InViewportSize.X > InViewportSize.Y
			? ESizeMode::FitWidth
			: ESizeMode::FitHeight;

	default:
		break;
	}

	ensureMsgf(0, TEXT("Unable to determine the Doodle Canvas size mode. Is there an unhandled AspectRatioAxisConstraint entry?"));
	return ESizeMode::Fit;
}

} // UE::Doodle
