// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ToonProfileHost.h"

namespace UE::RenderAssets
{

/** The host of a process without Engine (the Engine-less cookers, Layer1Project, the RenderAssets tests), which has no toon profile atlas. */
static class FDefaultToonProfileHost final : public IToonProfileHost
{
public:
#if WITH_EDITOR
	virtual void OnProfileChanged(const UToonProfile&) override {}
#endif
	virtual void OnProfileDestroyed(const UToonProfile&) override {}
} GDefaultToonProfileHost;

static constinit IToonProfileHost* GToonProfileHost = &GDefaultToonProfileHost;

void SetToonProfileHost(IToonProfileHost* Host)
{
	GToonProfileHost = Host ? Host : &GDefaultToonProfileHost;
}

IToonProfileHost& GetToonProfileHost()
{
	return *GToonProfileHost;
}

} // namespace UE::RenderAssets
