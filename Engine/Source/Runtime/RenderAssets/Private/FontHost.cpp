// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/IFontBuildHost.h"
#include "Engine/IFontHost.h"

namespace UE::RenderAssets
{

/**
 * The host of a process without Engine (the Engine-less cookers, Layer1Project, the RenderAssets tests). None of them has a UI
 * renderer or Engine's font services, so there are no font caches to measure with or flush; fonts are bitmap only, and font
 * faces get no source file tag, whose import info format is Engine's.
 */
static class FDefaultFontHost final : public IFontHost
{
public:
	virtual TSharedPtr<FFontCache> GetRuntimeFontCache() override { return nullptr; }
	virtual TSharedPtr<FFontCache> GetRendererFontCache() override { return nullptr; }
	virtual bool IsDistanceFieldFontRasterizationEnabled() override { return false; }
#if WITH_EDITOR
	virtual void FlushRendererFontCache(const TCHAR*) override {}
	virtual FString MakeSourceFileTagValue(const FString&) override { return FString(); }
#endif // WITH_EDITOR
} GDefaultFontHost;

static constinit IFontHost* GFontHost = &GDefaultFontHost;

void SetFontHost(IFontHost* Host)
{
	GFontHost = Host ? Host : &GDefaultFontHost;
}

IFontHost& GetFontHost()
{
	return *GFontHost;
}

#if WITH_EDITORONLY_DATA

/** The build host of a process that doesn't load RenderCooker, such as the RenderAssets tests: font faces get no sub-face list and no preprocessed geometry. */
static class FDefaultFontBuildHost final : public IFontBuildHost
{
public:
	virtual void CacheSubFaces(UFontFace&) override {}
} GDefaultFontBuildHost;

static constinit IFontBuildHost* GFontBuildHost = &GDefaultFontBuildHost;

void SetFontBuildHost(IFontBuildHost* Host)
{
	GFontBuildHost = Host ? Host : &GDefaultFontBuildHost;
}

IFontBuildHost& GetFontBuildHost()
{
	return *GFontBuildHost;
}

#endif // WITH_EDITORONLY_DATA

} // namespace UE::RenderAssets
