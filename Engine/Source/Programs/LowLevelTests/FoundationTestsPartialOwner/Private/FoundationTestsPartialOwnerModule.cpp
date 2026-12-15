// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CrossModulePartialOwnerPartials.h"
#include "Modules/ModuleManager.h"

IMPLEMENT_MODULE(FDefaultModuleImpl, FoundationTestsPartialOwner)

FCrossModuleOwnerModulePartial::FCrossModuleOwnerModulePartial() = default;
FCrossModuleOwnerModulePartial::~FCrossModuleOwnerModulePartial() = default;

int32 FCrossModuleExportedBeginDestroyPartial::BeginDestroyCount = 0;

void FCrossModuleExportedBeginDestroyPartial::BeginDestroy()
{
	++BeginDestroyCount;
}
