// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "NetPhysTestHost.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

class UClass;
class UNetPhysTestDriveComponent;

namespace UE::NetPhysics::Tests::Private
{

/** The class of a pawn with a settings component, after handing its settings to every pawn of that class constructed from here on; null for a combination no class is built for. */
UClass* SelectSettingsPawnClass(const FNetPhysPawnParams& Params);

/** What the server's drive is told between its construction and its initialization: its validation and whether its payload registration names a game thread half. */
void ConfigureDriveBeforeItInitializes(UNetPhysTestDriveComponent& Drive, const FNetPhysPawnParams& Params);

} // namespace UE::NetPhysics::Tests::Private

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
