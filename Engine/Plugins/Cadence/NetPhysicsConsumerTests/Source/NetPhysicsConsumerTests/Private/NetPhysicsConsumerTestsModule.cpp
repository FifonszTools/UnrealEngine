// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"

/** The module of the engine consumer cases: its specs register themselves, and its test actors are reflected types of this module. */
class FNetPhysicsConsumerTestsModule : public IModuleInterface
{
};

IMPLEMENT_MODULE(FNetPhysicsConsumerTestsModule, NetPhysicsConsumerTests)
