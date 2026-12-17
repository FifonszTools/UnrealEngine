// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CachedSystemScalabilityCVars.h"

/** Writable storage behind GetCachedScalabilityCVars. Write on the game thread, after flushing rendering commands. */
RENDERCORE_API FCachedSystemScalabilityCVars& GetMutableCachedScalabilityCVars();
