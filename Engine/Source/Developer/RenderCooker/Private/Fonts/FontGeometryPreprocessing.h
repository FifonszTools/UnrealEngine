// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Fonts/CompositeFont.h"
#include "Fonts/FontCacheFreeType.h"
#include "Fonts/PreprocessedFontGeometry.h"

// Exported for the RenderCooker tests only; the font face build reaches these through FFontFaceBuildData
#define UE_API RENDERCOOKER_API

#if WITH_FREETYPE

namespace UE::FontBuild
{

/**
 * The names of the sub-faces of the font, as "Family (Style)". Typically there is one unless it is a TTC/OTC font.
 * Sub-faces that FreeType fails to open are left out.
 */
UE_API TArray<FString> GetAvailableSubFaces(FFontFaceDataConstRef FontFaceData);

#if WITH_EDITOR

/** Fills an FPreprocessedFontGeometry, which FontCore only reads. */
class FPreprocessedFontGeometryWriter
{
public:
	/** Adds a single preprocessed glyph, identified by the numeric glyph index. */
	static void AddGlyph(FontCore::FPreprocessedFontGeometry& FontGeometry, const int32 GlyphIndex, const FontCore::FPreprocessedGlyphGeometryView& GlyphView);

	/** Makes every glyph not added report FLAG_REVERSE_WINDINGS, and every glyph added with that flag report none. */
	static void SetGlobalWindingReversal(FontCore::FPreprocessedFontGeometry& FontGeometry, bool bGlobalWindingReversal);

	/** The size of the data FontGeometry serializes. */
	UE_API static SIZE_T GetDataSize(const FontCore::FPreprocessedFontGeometry& FontGeometry);
};

/** Produces the preprocessed font geometry of the given FreeType font face. Returns true on success. */
UE_API bool PreprocessFontGeometry(FontCore::FPreprocessedFontGeometry& OutPreprocessedFontGeometry, FT_Face InFreeTypeFace);

/**
 * Builds the preprocessed geometries of the font face data, one per sub-face, if it has none yet. Returns true if it built them.
 * Closed: FFontFaceData::SetData resets the geometries in the closed, so they are only written in the closed too, and only
 * FreeType runs in the open.
 */
UE_API bool EnsurePreprocessedFontGeometry(FFontFaceDataRef FontFaceData);

#endif // WITH_EDITOR

} // namespace UE::FontBuild

#endif // WITH_FREETYPE

#undef UE_API
