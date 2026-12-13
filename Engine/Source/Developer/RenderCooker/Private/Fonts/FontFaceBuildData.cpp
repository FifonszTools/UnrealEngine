// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderCooker/FontFaceBuildData.h"

#if WITH_EDITORONLY_DATA
#include "Engine/IFontBuildHost.h"
#include "Engine/IFontHost.h"
#include "Fonts/FontCache.h"
#include "Fonts/FontGeometryPreprocessing.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(FontFaceBuildData)

#if WITH_EDITORONLY_DATA

void FFontFaceBuildData::CacheSubFaces()
{
	UFontFace& FontFace = GetOwner();

	// The sub-faces are only listed in a process with a UI renderer; elsewhere, such as in commandlets, the transient list
	// stays as it is, which is empty after a load
	if (!UE::RenderAssets::GetFontHost().GetRendererFontCache())
	{
		return;
	}

#if WITH_FREETYPE
	FontFace.SubFaces = UE::FontBuild::GetAvailableSubFaces(FontFace.FontFaceData);
#else
	// Without FreeType no sub-face can be opened
	FontFace.SubFaces.Reset();
#endif

#if WITH_EDITOR && WITH_FREETYPE
	if (FontFace.bEnableDistanceFieldRendering && UE::RenderAssets::GetFontHost().IsDistanceFieldFontRasterizationEnabled() && IsSdfTextFeatureEnabled())
	{
		UE::FontBuild::EnsurePreprocessedFontGeometry(FontFace.FontFaceData);
	}
#endif
}

/** Runs the font face build for UFontFace, which can't see this module. Registered when RenderCooker loads. */
static struct FFontBuildHost final : UE::RenderAssets::IFontBuildHost
{
	FFontBuildHost()
	{
		UE::RenderAssets::SetFontBuildHost(this);
	}

	// RenderAssets can outlive RenderCooker, so it falls back to its default build host when RenderCooker unloads
	~FFontBuildHost()
	{
		UE::RenderAssets::SetFontBuildHost(nullptr);
	}

	virtual void CacheSubFaces(UFontFace& FontFace) override
	{
		FontFace.GetPartial<FFontFaceBuildData>().CacheSubFaces();
	}
} GFontBuildHost;

#endif // WITH_EDITORONLY_DATA
