// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IBPVerseEngineHooks.h"

#include "Misc/AssertionMacros.h"

namespace Verse::BPVerseInterop
{
namespace
{
	/** What every hook answers in a program, which has no Engine: nothing is there. */
	class FNoBPVerseEngineHooks final : public IBPVerseEngineHooks
	{
	public:
		virtual UScriptStruct* GetLatentActionInfoStruct() const override
		{
			return nullptr;
		}

		virtual void WriteLatentActionInfo(void* Destination, int32 Linkage, int32 UUID, const TCHAR* ExecutionFunction, UObject* CallbackTarget) const override
		{
		}

		virtual UObject* GetWorldFromContextObject(const UObject* WorldContextObject) const override
		{
			return nullptr;
		}

		virtual int32 GetNumLatentActionsForObject(UObject* World, UObject* Object) const override
		{
			return 0;
		}

		virtual void RemoveLatentActionsForObject(UObject* World, UObject* Object) const override
		{
		}

		virtual void PopulateReplicatedPropertyPlan(const UClass& Owner, const FProperty& Property, UFunction*& OutFlushNetDormancy, UFunction*& OutMarkPropertyDirty, UFunction*& OutRepNotify) const override
		{
		}

		virtual UObject* ResolveScopeOwner(UObject* Object) override
		{
			return Object;
		}

		virtual const TSharedRef<verse::FContentScope>* FindScopeForObject(UObject* Object) override
		{
			return nullptr;
		}
	};

	FNoBPVerseEngineHooks GNoBPVerseEngineHooks;
	IBPVerseEngineHooks* GRegisteredBPVerseEngineHooks = nullptr;
	// Classes and tasks can outlive SolarisEngine; once it has unregistered at shutdown, what they still ask is answered
	// as in a program rather than reported.
	bool bBPVerseEngineHooksWereUnregistered = false;
}

void IBPVerseEngineHooks::Register(IBPVerseEngineHooks& Hooks)
{
	checkf(GRegisteredBPVerseEngineHooks == nullptr, TEXT("An IBPVerseEngineHooks implementation is already registered."));
	GRegisteredBPVerseEngineHooks = &Hooks;
}

void IBPVerseEngineHooks::Unregister(IBPVerseEngineHooks& Hooks)
{
	checkf(GRegisteredBPVerseEngineHooks == &Hooks, TEXT("Unregistering an IBPVerseEngineHooks implementation that is not the registered one."));
	GRegisteredBPVerseEngineHooks = nullptr;
	bBPVerseEngineHooksWereUnregistered = true;
}

IBPVerseEngineHooks& IBPVerseEngineHooks::Get()
{
	if (GRegisteredBPVerseEngineHooks)
	{
		return *GRegisteredBPVerseEngineHooks;
	}
#if WITH_ENGINE
	ensureMsgf(bBPVerseEngineHooksWereUnregistered, TEXT("IBPVerseEngineHooks used before an implementation was registered (the Solaris plugin's SolarisEngine module); answering as a program without Engine would."));
#endif
	return GNoBPVerseEngineHooks;
}
}
