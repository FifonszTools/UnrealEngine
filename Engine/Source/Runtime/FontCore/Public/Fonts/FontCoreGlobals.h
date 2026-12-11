// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Logging/LogMacros.h"
#include "ProfilingDebugging/CsvProfilerConfig.h"
#include "Stats/Stats.h"

#define UE_API FONTCORE_API

// Checks that the UObjects a shaped glyph sequence references are still valid before they are used (the
// Slate.CheckUObjectShapedGlyphSequence cvar).
#ifndef FONTCORE_CHECK_UOBJECT_SHAPED_GLYPH_SEQUENCE
	#define FONTCORE_CHECK_UOBJECT_SHAPED_GLYPH_SEQUENCE !UE_BUILD_SHIPPING
#endif

// Records the font cache's custom CSV stats.
#ifndef FONTCORE_CSV_TRACKER
	#define FONTCORE_CSV_TRACKER CSV_PROFILER_STATS
#endif

// Adds cycle stats around every glyph load and render. Too costly to keep on.
#ifndef FONTCORE_VERY_VERBOSE_STATS
	#define FONTCORE_VERY_VERBOSE_STATS 0
#endif

UE_API DECLARE_LOG_CATEGORY_EXTERN(LogFontCore, Log, All);

DECLARE_STATS_GROUP(TEXT("Font"), STATGROUP_Font, STATCAT_Advanced);
DECLARE_STATS_GROUP(TEXT("Font Memory"), STATGROUP_FontMemory, STATCAT_Advanced);

namespace UE::FontCore
{
	/** Whether text is shaped with HarfBuzz in this build (WITH_HARFBUZZ is known only inside the font code). */
	UE_API bool IsHarfBuzzEnabled();
}

#undef UE_API
