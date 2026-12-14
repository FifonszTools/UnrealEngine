// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EngineRuntimeModule.h"
#include "Modules/ModuleManager.h"
#include "RHIShaderPlatform.h"
#include "Scalability.h"

IMPLEMENT_MODULE(FEngineRuntimeModule, EngineRuntime);

FEngineRuntimeModule& FEngineRuntimeModule::Get()
{
	return FModuleManager::LoadModuleChecked<FEngineRuntimeModule>("EngineRuntime");
}

void FEngineRuntimeModule::OnRHIInitialized()
{
#if WITH_EDITOR
	Scalability::SetDefaultShaderPlatform(GMaxRHIShaderPlatform);
#endif
}
