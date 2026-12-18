// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Modules/ModuleManager.h"
#include "NetPhysTestActorHost.h"
#include "NetPhysTestDriver.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestStockDriver.h"

DEFINE_LOG_CATEGORY(LogNetPhysicsTests);

class FNetPhysicsTestKitModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
#if WITH_EDITOR && WITH_AUTOMATION_WORKER
		using namespace UE::NetPhysics::Tests;
		FNetPhysDriverRegistry::Get().Register(GetStockDriverName(), []() -> TUniquePtr<IDriver> { return MakeUnique<FNetPhysStockDriver>(); });
		FNetPhysDriverRegistry::Get().RegisterOnRequest(GetStockThreadedDriverName(), []() -> TUniquePtr<IDriver> { return MakeUnique<FNetPhysStockThreadedDriver>(); });
		FNetPhysHostRegistry::Get().Register(GetActorHostName(), FNetPhysActorHost::GetStaticCapabilities(), []() -> TUniquePtr<IHost> { return MakeUnique<FNetPhysActorHost>(); });
#endif
	}

	virtual void ShutdownModule() override
	{
#if WITH_EDITOR && WITH_AUTOMATION_WORKER
		using namespace UE::NetPhysics::Tests;
		FNetPhysHostRegistry::Get().Unregister(GetActorHostName());
		FNetPhysDriverRegistry::Get().Unregister(GetStockThreadedDriverName());
		FNetPhysDriverRegistry::Get().Unregister(GetStockDriverName());
#endif
	}
};

IMPLEMENT_MODULE(FNetPhysicsTestKitModule, NetPhysicsTestKit)
