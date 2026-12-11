// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Fonts/FontCache.h"
#include "Fonts/FontTypes.h"
#include "Textures/TextureAtlas.h"

// Slate-prefixed names for the FontCore font cache and texture atlas types and functions; Slate and its callers keep
// using these.
using FSlateFontCache = FFontCache;
inline bool IsSlateSdfTextFeatureEnabled() { return IsSdfTextFeatureEnabled(); }

using ISlateFontTexture = IFontTexture;
using FSlateFontAtlas = FFontAtlas;
using ISlateFontAtlasFactory = IFontAtlasFactory;

using ESlateFontAtlasContentType = EFontAtlasContentType;
using ESlateTextureAtlasPaddingStyle = ETextureAtlasPaddingStyle;
using ESlateTextureAtlasThreadId = ETextureAtlasThreadId;
using FSlateTextureAtlas = FTextureAtlas;
using FSlateFlushableAtlasCache = FFlushableAtlasCache;
inline ETextureAtlasThreadId GetCurrentSlateTextureAtlasThreadId() { return GetCurrentTextureAtlasThreadId(); }
inline const TCHAR* GetCurrentSlateTextureAtlasThreadIdAsString() { return GetCurrentTextureAtlasThreadIdAsString(); }
inline uint32 GetSlateFontAtlasContentBytesPerPixel(EFontAtlasContentType InContentType) { return GetFontAtlasContentBytesPerPixel(InContentType); }
