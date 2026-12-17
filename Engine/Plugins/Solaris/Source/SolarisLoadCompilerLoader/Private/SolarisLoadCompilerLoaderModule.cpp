// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"

// SolarisLoadCompiler was moved to an engine module, so no plugin descriptor starts it.
// This module exists to make sure it still loads at its previous timing while we complete more work in the area.
class FSolarisLoadCompilerLoaderModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		FModuleManager::Get().LoadModuleChecked("SolarisLoadCompiler");
	}
};

IMPLEMENT_MODULE(FSolarisLoadCompilerLoaderModule, SolarisLoadCompilerLoader)
