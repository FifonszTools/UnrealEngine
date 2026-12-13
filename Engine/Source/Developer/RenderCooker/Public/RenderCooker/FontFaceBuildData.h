// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/FontFace.h"

#include "FontFaceBuildData.generated.h"

#define UE_API RENDERCOOKER_API

#if WITH_EDITORONLY_DATA

/**
 * The editor build of a font face: lists its sub-faces and, for distance field fonts, preprocesses the glyph geometry that
 * the distance field rasterizer needs, which the font face then saves with its font data.
 */
UPARTIAL(UFontFace)
struct FFontFaceBuildData
{
	GENERATED_BODY()

	/**
	 * Fills SubFaces from FontFaceData and, when distance field rendering is enabled for the face and the project, builds
	 * the preprocessed font geometry. Call it after changing FontFaceData; the font face calls it through IFontBuildHost
	 * when it loads or its properties change.
	 */
	UE_API void CacheSubFaces();
};

#endif // WITH_EDITORONLY_DATA

#undef UE_API
