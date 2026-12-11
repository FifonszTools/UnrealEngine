// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#define UE_OLD_WORLD_MAX			2097152.0						/* UE4 maximum world size */
#define UE_OLD_HALF_WORLD_MAX		(UE_OLD_WORLD_MAX * 0.5)		/* UE4 half maximum world size */
#define UE_OLD_HALF_WORLD_MAX1		(UE_OLD_HALF_WORLD_MAX - 1)		/* UE4 half maximum world size minus one */

#define UE_LARGE_WORLD_MAX			8796093022208.0					/* LWC maximum world size, Approx 87,960,930.2 km across, or 43,980,465.1 km from the origin */
#define UE_LARGE_HALF_WORLD_MAX		(UE_LARGE_WORLD_MAX * 0.5)		/* LWC half maximum world size */
#define UE_LARGE_HALF_WORLD_MAX1	(UE_LARGE_HALF_WORLD_MAX - 1)	/* LWC half maximum world size minus one */

#ifndef UE_USE_UE4_WORLD_MAX
#define UE_USE_UE4_WORLD_MAX		0						// Force UE4 WORLD_MAX for converted UE4 titles that explicitly rely on it.
#endif // UE_USE_UE4_WORLD_MAX

// Note: Modifying WORLD_MAX affects UE_LWC_RENDER_TILE_SIZE in Engine\Source\Runtime\Core\Private\Misc\LargeWorldRenderPosition.cpp and may introduce precision issues in shaders using world coordinates.
#if UE_USE_UE4_WORLD_MAX
#define WORLD_MAX					(UE_OLD_WORLD_MAX)
#else // UE_USE_UE4_WORLD_MAX
#define WORLD_MAX					(UE_LARGE_WORLD_MAX)
#endif // UE_USE_UE4_WORLD_MAX

#define HALF_WORLD_MAX				(WORLD_MAX * 0.5)		/* Half the maximum size of the world */
#define HALF_WORLD_MAX1				(HALF_WORLD_MAX - 1.0)	/* Half the maximum size of the world minus one */

#define UE_FLOAT_HUGE_DISTANCE		1048576.0				/* Maximum distance representable by a float whilst maintaining precision of at least 0.0625 units (1/16th of a cm) - Precision issues may occur for positions/distances represented by float types that exceed this value */
#define UE_DOUBLE_HUGE_DISTANCE		562949953421312.0		/* Maximum distance representable by a double whilst maintaining precision of at least 0.0625 units (1/16th of a cm) - Precision issues may occur for positions/distances represented by double types that exceed this value */
