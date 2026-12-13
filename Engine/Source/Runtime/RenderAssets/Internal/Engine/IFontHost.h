// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "HAL/Platform.h"
#include "Templates/SharedPointer.h"

#define UE_API RENDERASSETS_API

class FFontCache;

namespace UE::RenderAssets
{

/**
 * What UFont and UFontFace need from the layers above RenderAssets: the font caches that Engine and the UI renderer own,
 * and Engine's user interface settings. Registered by Engine at startup with SetFontHost().
 * A process without Engine uses a default host that has no font caches and no distance field fonts.
 */
class IFontHost
{
public:
	/** The game thread font cache that Canvas text and UFont measure with. Null when there is none, as on a dedicated server. Game thread. */
	virtual TSharedPtr<FFontCache> GetRuntimeFontCache() = 0;

	/** The font cache of the UI renderer. Null when there is no UI renderer. */
	virtual TSharedPtr<FFontCache> GetRendererFontCache() = 0;

	/** Whether the project allows distance field font rasterization at all. Font faces also have to opt in. */
	virtual bool IsDistanceFieldFontRasterizationEnabled() = 0;

#if WITH_EDITOR
	/** Flushes the UI renderer's font caches, and the text measurements made with them, after a font face was edited. */
	virtual void FlushRendererFontCache(const TCHAR* Reason) = 0;

	/** The value of the asset registry source file tag for an asset imported from SourceFilename. Empty leaves the tag out. */
	virtual FString MakeSourceFileTagValue(const FString& SourceFilename) = 0;
#endif // WITH_EDITOR

protected:
	~IFontHost() = default;
};

/** Sets the font host of the process; null restores the default host. Call at startup, before fonts load. The host must outlive font usage. */
UE_API void SetFontHost(IFontHost* Host);

/** The font host of the process: the one set with SetFontHost(), or the default host. */
UE_API IFontHost& GetFontHost();

} // namespace UE::RenderAssets

#undef UE_API
