// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"

#define UE_API RENDERASSETS_API

class UToonProfile;

namespace UE::RenderAssets
{

/**
 * What UToonProfile needs from the layers above RenderAssets: Engine's toon profile atlas, which renders every profile a material
 * uses into one texture. Registered by Engine at startup with SetToonProfileHost().
 * A process without Engine uses a default host that does nothing, as it has no atlas.
 */
class IToonProfileHost
{
public:
#if WITH_EDITOR
	/** Profile's settings were edited: the atlas re-renders its slice, if it has one. Game thread. */
	virtual void OnProfileChanged(const UToonProfile& Profile) = 0;
#endif

	/** Profile is being destroyed: the atlas frees its slice, if it has one. Game thread. */
	virtual void OnProfileDestroyed(const UToonProfile& Profile) = 0;

protected:
	~IToonProfileHost() = default;
};

/** Sets the toon profile host of the process; null restores the default host. Call at startup, before toon profiles load. The host must outlive them. */
UE_API void SetToonProfileHost(IToonProfileHost* Host);

} // namespace UE::RenderAssets

#undef UE_API
