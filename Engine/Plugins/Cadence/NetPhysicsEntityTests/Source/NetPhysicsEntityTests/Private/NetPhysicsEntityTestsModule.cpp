// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "NetPhysEntityHost.h"
#include "Templates/UniquePtr.h"

/** Registers the Entity host with the test kit for as long as the module is loaded. */
class FNetPhysicsEntityTestsModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
#if WITH_EDITOR && WITH_AUTOMATION_WORKER
		using namespace UE::NetPhysics::Tests;
		FNetPhysHostRegistry::Get().Register(GetEntityHostName(), FNetPhysEntityHost::GetStaticCapabilities(), []() -> TUniquePtr<IHost>
		{
			return MakeUnique<FNetPhysEntityHost>();
		});
#endif
	}

	virtual void ShutdownModule() override
	{
#if WITH_EDITOR && WITH_AUTOMATION_WORKER
		UE::NetPhysics::Tests::FNetPhysHostRegistry::Get().Unregister(UE::NetPhysics::Tests::GetEntityHostName());
#endif
	}
};

IMPLEMENT_MODULE(FNetPhysicsEntityTestsModule, NetPhysicsEntityTests)
