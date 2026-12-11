// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#define UE_API FONTCORE_API

namespace UE::FontCore
{
	/**
	 * A number that changes when any FFontCache drops cached character data or atlas textures. Never 0. Can be read from any thread.
	 * Code that keeps data copied from FCharacterEntry or from a font atlas texture must drop that data when the number changes.
	 */
	UE_API uint32 GetFontCacheGeneration();
}

#undef UE_API
