// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#define UE_API FONTCORE_API

#if WITH_FREETYPE

namespace FreeTypeUtils
{

/**
 * Compute the actual size that will be used by Freetype to render or do any process on glyphs.
 */
UE_API uint32 ComputeFontPixelSize(float InFontSize, float InFontScale);

}

#endif // WITH_FREETYPE

#undef UE_API
