// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Modules/ModuleInterface.h"

#define UE_API ENGINERUNTIME_API

/** EngineRuntime: hands what the running engine knows to the lower modules that need it. */
class FEngineRuntimeModule : public IModuleInterface
{
public:
	static UE_API FEngineRuntimeModule& Get();

	/**
	 * Runs once the RHI is initialized, as a step EngineRuntime adds after Steps::DynamicRHI in the editor: the editor's
	 * scalability preview caches are keyed by the RHI's shader platform, which EngineCore can't read itself.
	 */
	UE_API void OnRHIInitialized();
};

#undef UE_API
