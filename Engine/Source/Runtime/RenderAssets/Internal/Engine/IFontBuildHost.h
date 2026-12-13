// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"
#include "Misc/CoreMiscDefines.h"

#define UE_API RENDERASSETS_API

class UFontFace;

#if WITH_EDITORONLY_DATA

namespace UE::RenderAssets
{

/**
 * The font face build, which UFontFace starts when its data loads or changes. RenderCooker implements it and registers it
 * with SetFontBuildHost(). A process without RenderCooker uses a default host that builds nothing.
 */
class IFontBuildHost
{
public:
	/** Caches the sub-faces of FontFace and, when it renders with distance fields, builds its preprocessed font geometry. */
	virtual void CacheSubFaces(UFontFace& FontFace) = 0;

protected:
	~IFontBuildHost() = default;
};

/** Sets the font build host of the process; null restores the default host. The host must outlive font usage. */
UE_API void SetFontBuildHost(IFontBuildHost* Host);

/** The font build host of the process: the one set with SetFontBuildHost(), or the default host. */
IFontBuildHost& GetFontBuildHost();

} // namespace UE::RenderAssets

#endif // WITH_EDITORONLY_DATA

#undef UE_API
