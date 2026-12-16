// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "ShaderCore.h"

class FBuoyancyNiagaraModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		// The mapping outlives the module, and adding it twice asserts: a module loaded again finds it in place
		if (!AllShaderSourceDirectoryMappings().Contains(TEXT("/Plugin/Buoyancy")))
		{
			const FString PluginShaderDir = FPaths::Combine(IPluginManager::Get().FindPlugin(TEXT("Buoyancy"))->GetBaseDir(), TEXT("Shaders"));
			AddShaderSourceDirectoryMapping(TEXT("/Plugin/Buoyancy"), PluginShaderDir);
		}
	}
};

IMPLEMENT_MODULE(FBuoyancyNiagaraModule, BuoyancyNiagara)
