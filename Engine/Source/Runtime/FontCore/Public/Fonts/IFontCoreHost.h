// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "ProfilingDebugging/CsvProfilerConfig.h"

#define UE_API FONTCORE_API

namespace UE::FontCore
{

/**
 * What the font code needs from the layer that owns the text layouts, the widgets and the renderer (Slate).
 * The font code calls Slate only through this host, so that it does not depend on Slate.
 * Registered by Slate during static initialization via SetFontCoreHost() (SlateFontCoreHost.cpp).
 * A process without Slate uses a no-op default host.
 */
class IFontCoreHost
{
public:
	/** Called on the thread that loaded the face (game thread or a font loading thread) when a font face has been added to the composite font cache, so that text layouts using it can be regenerated. */
	virtual void OnFontFaceAdded() = 0;

	/**
	 * Game thread. Invalidates everything that was laid out with font faces that had not finished loading.
	 * Returns false if there was nothing to invalidate (no UI running).
	 */
	virtual bool InvalidateTextLayouts() = 0;

	/** Game thread. Called when a font cache has flushed its data, so that everything that holds on to glyph or atlas data can be invalidated. */
	virtual void OnFontCacheFlushed() = 0;

	/** Game thread. Called when the UI.SlateSDFText.Enable console variable changes, so that the font caches in use can be flushed. */
	virtual void OnSdfTextEnablementChanged() = 0;

	/** Any thread. Returns true if text shaping should use one shared break iterator rather than one per shaper. */
	virtual bool UseSharedBreakIterator() const = 0;

#if CSV_PROFILER_STATS
	/** Any thread. Returns the index of the CSV profiler category that the font stats are recorded in. */
	virtual uint32 GetCsvCategoryIndex() const = 0;
#endif

protected:
	~IFontCoreHost() = default;
};

/**
 * Sets the font host of the process. Must outlive every font cache. Null goes back to the default host.
 * Call only during startup, before other threads use fonts: the host pointer is read without synchronization.
 */
UE_API void SetFontCoreHost(IFontCoreHost* Host);
UE_API IFontCoreHost& GetFontCoreHost();

} // namespace UE::FontCore

#undef UE_API
