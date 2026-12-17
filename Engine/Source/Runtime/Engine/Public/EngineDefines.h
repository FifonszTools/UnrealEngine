// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// 
// Public defines form the Engine

#pragma once

#include "HAL/Platform.h"
#include "RenderSceneDefines.h"
#include "ViewUniformShaderConstants.h"
#include "WorldSizeDefines.h"

/*-----------------------------------------------------------------------------
	Configuration defines
-----------------------------------------------------------------------------*/

#ifndef UE_ENABLE_STATS_HUD
	// DrawStatsHUD: stat commands, screen messages and the viewport stats subsystem. Set to 0 only in targets that never show them,
	// such as Shipping; at 0, nothing expires screen debug messages.
	#define UE_ENABLE_STATS_HUD 1
#endif

#ifndef UE_ENABLE_DEBUG_DRAW_SERVICE
	// UDebugDrawService drawers. Set to 0 only in targets that never show them, such as Shipping; at 0, the API stays declared,
	// registering returns a handle that never draws, Setup does nothing, and Draw only creates DebugCanvasObject if it's missing.
	#define UE_ENABLE_DEBUG_DRAW_SERVICE 1
#endif

#ifndef ENABLE_VISUAL_LOG
	// Deliberately not derived from UE_ENABLE_DEBUG_DRAWING: visual-log recording stays available on dedicated servers.
	// Only the rendering path (UE_DEBUG_RENDERING_ENABLED) is gone there.
	#define ENABLE_VISUAL_LOG (PLATFORM_DESKTOP && !NO_LOGGING && (WITH_EDITOR || !(UE_BUILD_SHIPPING || UE_BUILD_TEST)))
#endif // ENABLE_VISUAL_LOG

// Whether lightmass generates FSHVector2 or FSHVector3. Linked with VER_UE4_INDIRECT_LIGHTING_SH3
#define NUM_INDIRECT_LIGHTING_SH_COEFFICIENTS 9

#define MIN_ORTHOZOOM				1.0							/* 2D ortho viewport zoom >= MIN_ORTHOZOOM */
#define MAX_ORTHOZOOM				1e25						/* 2D ortho viewport zoom <= MAX_ORTHOZOOM */
#define DEFAULT_ORTHOZOOM			10000.0						/* Default 2D ortho viewport zoom */
#define DEFAULT_ORTHOWIDTH			1536.0f						/* Default 2D ortho viewport width */
#define DEFAULT_ORTHONEARPLANE		-DEFAULT_ORTHOWIDTH/2.0f	/* Default 2D ortho viewport nearplane */
#define DEFAULT_ORTHOFARPLANE		UE_OLD_WORLD_MAX			/* Default 2D ortho viewport farplane */
