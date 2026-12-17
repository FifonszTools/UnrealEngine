// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ISolarisEngineHooks.h"

#include "Misc/AssertionMacros.h"

namespace Verse
{
namespace
{
	/** What every hook answers in a program, which has no Engine: nothing is there. */
	class FNoSolarisEngineHooks final : public ISolarisEngineHooks
	{
	public:
		virtual const TSharedRef<verse::FContentScope>* FindWorldScope(UWorld* World) override
		{
			return nullptr;
		}

		virtual UWorld* GetFallbackWorld() const override
		{
			return nullptr;
		}

		virtual void GetPluginsToCook(TSet<FString>& OutPlugins) const override
		{
		}

#if WITH_EDITOR
		virtual int32 GetBlueprintStatus(const UClass& Class) const override
		{
			return -1;
		}
#endif
	};

	FNoSolarisEngineHooks GNoSolarisEngineHooks;
	ISolarisEngineHooks* GRegisteredSolarisEngineHooks = nullptr;
	// Classes and tasks can outlive SolarisEngine; once it has unregistered at shutdown, what they still ask is answered
	// as in a program rather than reported.
	bool bSolarisEngineHooksWereUnregistered = false;
}

void ISolarisEngineHooks::Register(ISolarisEngineHooks& Hooks)
{
	checkf(GRegisteredSolarisEngineHooks == nullptr, TEXT("An ISolarisEngineHooks implementation is already registered."));
	GRegisteredSolarisEngineHooks = &Hooks;
}

void ISolarisEngineHooks::Unregister(ISolarisEngineHooks& Hooks)
{
	checkf(GRegisteredSolarisEngineHooks == &Hooks, TEXT("Unregistering an ISolarisEngineHooks implementation that is not the registered one."));
	GRegisteredSolarisEngineHooks = nullptr;
	bSolarisEngineHooksWereUnregistered = true;
}

ISolarisEngineHooks& ISolarisEngineHooks::Get()
{
	if (GRegisteredSolarisEngineHooks)
	{
		return *GRegisteredSolarisEngineHooks;
	}
#if WITH_ENGINE
	ensureMsgf(bSolarisEngineHooksWereUnregistered, TEXT("ISolarisEngineHooks used before an implementation was registered (the Solaris plugin's SolarisEngine module); answering as a program without Engine would."));
#endif
	return GNoSolarisEngineHooks;
}
}
