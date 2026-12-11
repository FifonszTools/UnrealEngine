// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "ProfilingDebugging/CsvProfiler.h"

// The font stats are recorded in the Slate CSV category. The font code does not depend on Slate, so the category's
// index comes through the font host (IFontCoreHost in Fonts/IFontCoreHost.h).
#if CSV_PROFILER_STATS
namespace UE::FontCore::Private
{
	/** Returns the index of the CSV category that the font stats are recorded in. The global category if no host is registered. */
	uint32 GetFontCsvCategoryIndex();
}

#define FONTCORE_CSV_SCOPED_TIMING_STAT(StatName) \
	const uint32 _CsvCategoryIndex_ ## StatName = UE::FontCore::Private::GetFontCsvCategoryIndex(); \
	TRACE_CSV_PROFILER_INLINE_STAT(#StatName, _CsvCategoryIndex_ ## StatName); \
	FScopedCsvStat _ScopedCsvStat_ ## StatName (#StatName, _CsvCategoryIndex_ ## StatName, "CSV_"#StatName);
#else
#define FONTCORE_CSV_SCOPED_TIMING_STAT(StatName)
#endif // CSV_PROFILER_STATS
