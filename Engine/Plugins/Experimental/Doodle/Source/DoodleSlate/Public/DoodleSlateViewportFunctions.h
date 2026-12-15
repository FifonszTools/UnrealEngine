// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DoodleView.h"
#include "Math/IntPoint.h"

#define UE_API DOODLESLATE_API

enum EAspectRatioAxisConstraint : int;

namespace UE::Doodle
{

/** Returns how a viewport with the given axis constraint and size fits drawings, so that they stay on what they are drawn over when the viewport is resized */
UE_API ESizeMode GetViewportSizeMode(EAspectRatioAxisConstraint InAxisConstraint, FIntPoint InViewportSize);

} // UE::Doodle

#undef UE_API
