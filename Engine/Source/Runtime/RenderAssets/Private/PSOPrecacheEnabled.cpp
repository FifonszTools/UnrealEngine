// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PSOPrecacheEnabled.h"

#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInterface.h"
#include "Misc/App.h"
#include "ShaderCodeLibrary.h"

static int32 GPSOPrecacheMode = 0;
FAutoConsoleVariableRef CVarPSOPrecacheMode(
	TEXT("r.PSOPrecache.Mode"),
	GPSOPrecacheMode,
	TEXT(" 0: Full PSO (default)\n")
	TEXT(" 1: Preload shaders\n"),
	ECVF_Default
);

EPSOPrecacheMode GetPSOPrecacheMode()
{
	switch (GPSOPrecacheMode)
	{
	case 1:
		return EPSOPrecacheMode::PreloadShader;
	case 0:
		[[fallthrough]];
	default:
		return EPSOPrecacheMode::PSO;
	}
}

bool IsPSOShaderPreloadingEnabled()
{
	return FApp::CanEverRender() && (GetPSOPrecacheMode() == EPSOPrecacheMode::PreloadShader) && !FShaderCodeLibrary::AreShaderMapsPreloadedAtLoadTime() && !GIsEditor && UMaterialInterface::IsDefaultMaterialInitialized();
}
