// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Fonts/FontRasterizationMode.h"
#include "Templates/SharedPointer.h"

#define UE_API FONTCORE_API

class FFreeTypeFace;

/**
 * Internal class used to hold the FreeType data within the shaped glyph sequence.
 */
class FShapedGlyphFaceData
{
public:
	UE_API FShapedGlyphFaceData(TWeakPtr<FFreeTypeFace> InFontFace, const uint32 InGlyphFlags, const float InFontSize, const float InFontScale, const float InFontSkew, const EFontRasterizationMode InRasterizationMode, const int16 InSdfPpem);

	/** Weak pointer to the FreeType face to render with */
	TWeakPtr<FFreeTypeFace> FontFace;
	/** Provides the glyph flags used to render the font */
	uint32 GlyphFlags;
	/** Provides the point size used to render the font */
	float FontSize;
	/** Provides the final scale used to render to the font */
	float FontScale;
	/** Any additional scale that should be applied when rendering this glyph */
	float BitmapRenderScale;
	/** The skew transform amount for the rendered font */
	float FontSkew;
	/** The glyph rasterization mode (bitmap / distance field) */
	EFontRasterizationMode RasterizationMode;
	/** Distance field px/em resolution, not used if RasterizationMode is Bitmap */
	int16 SdfPpem;
};

#undef UE_API
