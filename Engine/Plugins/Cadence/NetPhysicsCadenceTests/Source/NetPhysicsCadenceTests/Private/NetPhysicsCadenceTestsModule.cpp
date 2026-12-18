// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "NetPhysCadenceDriver.h"
#include "Templates/UniquePtr.h"

/** Registers the Cadence drivers with the test kit for as long as the module is loaded. */
class FNetPhysicsCadenceTestsModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
#if WITH_EDITOR && WITH_AUTOMATION_WORKER
		using namespace UE::NetPhysics::Tests;
		using UE::Cadence::Tests::ECadenceMode;
		/** On request: only the specs that name a Cadence driver define cases for it, and a run that asks for it on the command line. */
		FNetPhysDriverRegistry::Get().RegisterOnRequest(GetCadenceOffDriverName(), []() -> TUniquePtr<IDriver> { return MakeUnique<FNetPhysCadenceDriver>(ECadenceMode::Off); });
		FNetPhysDriverRegistry::Get().RegisterOnRequest(GetCadenceFixedDriverName(), []() -> TUniquePtr<IDriver> { return MakeUnique<FNetPhysCadenceDriver>(ECadenceMode::FixedTick); });
		FNetPhysDriverRegistry::Get().RegisterOnRequest(GetCadenceVariableDriverName(), []() -> TUniquePtr<IDriver> { return MakeUnique<FNetPhysCadenceDriver>(ECadenceMode::VariableTick); });
#endif
	}

	virtual void ShutdownModule() override
	{
#if WITH_EDITOR && WITH_AUTOMATION_WORKER
		using namespace UE::NetPhysics::Tests;
		FNetPhysDriverRegistry::Get().Unregister(GetCadenceVariableDriverName());
		FNetPhysDriverRegistry::Get().Unregister(GetCadenceFixedDriverName());
		FNetPhysDriverRegistry::Get().Unregister(GetCadenceOffDriverName());
#endif
	}
};

IMPLEMENT_MODULE(FNetPhysicsCadenceTestsModule, NetPhysicsCadenceTests)
