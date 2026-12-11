// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Fonts/IFontCoreHost.h"
#include "Fonts/FontCoreCsv.h"

namespace UE::FontCore
{

// Default host: nothing outside the font code is told about anything, and the font stats go to the global CSV category.
static constinit struct FDefaultFontCoreHost final : IFontCoreHost
{
	virtual void OnFontFaceAdded() override {}
	virtual bool InvalidateTextLayouts() override { return false; }
	virtual void OnFontCacheFlushed() override {}
	virtual void OnSdfTextEnablementChanged() override {}
	virtual bool UseSharedBreakIterator() const override { return false; }
#if CSV_PROFILER_STATS
	virtual uint32 GetCsvCategoryIndex() const override { return uint32(CSV_CATEGORY_INDEX_GLOBAL); }
#endif
} GDefaultFontCoreHost;

// Constant-initialized, so that it is valid whichever static initializer runs first.
static constinit IFontCoreHost* GFontCoreHost = &GDefaultFontCoreHost;

void SetFontCoreHost(IFontCoreHost* Host)
{
	GFontCoreHost = Host ? Host : &GDefaultFontCoreHost;
}

IFontCoreHost& GetFontCoreHost()
{
	return *GFontCoreHost;
}

#if CSV_PROFILER_STATS
namespace Private
{
	uint32 GetFontCsvCategoryIndex()
	{
		return GetFontCoreHost().GetCsvCategoryIndex();
	}
}
#endif // CSV_PROFILER_STATS

} // namespace UE::FontCore
