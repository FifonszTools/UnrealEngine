// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Modules/ModuleManager.h"
#include "Recording/SceneCaptureRecorder.h"
#include "ToolsetRegistry/UToolsetRegistry.h"

#include "SceneCaptureToolset.h"
#include "RenderResourceCaptureSubsystem.h"
#include "SceneCaptureToolsetValidation.h"

class FSceneCaptureToolsetModule : public IModuleInterface
{
	virtual bool SupportsDynamicReloading() override
	{
		return false;
	}

	virtual void StartupModule() override
	{
		UE::SceneCaptureToolset::Recording::FSceneCaptureRecorder::Get().Initialize();
		UToolsetRegistry::RegisterToolsetClass(USceneCaptureToolset::StaticClass());
		UToolsetRegistry::RegisterToolsetClass(URenderResourceCaptureSubsystem::StaticClass());

		UE::SceneCaptureToolset::ValidateSfgVisualizeFlagNames();
	}

	virtual void ShutdownModule() override
	{
		UToolsetRegistry::UnregisterToolsetClass(URenderResourceCaptureSubsystem::StaticClass());
		UToolsetRegistry::UnregisterToolsetClass(USceneCaptureToolset::StaticClass());
		UE::SceneCaptureToolset::Recording::FSceneCaptureRecorder::Get().Shutdown();
	}
};

IMPLEMENT_MODULE(FSceneCaptureToolsetModule, SceneCaptureToolset)
