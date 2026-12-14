// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EngineRuntimeGlobalShaderSteps.h"
#include "GlobalShader.h"
#include "GlobalShaderCache.h"
#include "GlobalShaderMapCompiling.h"
#include "MainLoopContext.h"
#include "MainLoopStepIds.h"
#include "Misc/App.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "ShaderCore.h"

namespace UE::EngineRuntime
{

using namespace UE::MainLoop;

// The map exists but stays empty when nothing renders, as in the engine.
static void LoadGlobalShadersStep(FContext& Context)
{
	const EShaderPlatform Platform = GMaxRHIShaderPlatform;
	GGlobalShaderMap[Platform] = new FGlobalShaderMap(Platform);
	if (!FApp::CanEverRender())
	{
		return;
	}

	if (!TryLoadCookedGlobalShaderMap(Platform))
	{
		UE_LOGF(LogShaders, Error, "The global shader cache file '%ls' is missing. Cook the content for this build.", *GetGlobalShaderCacheFilename(Platform));
		Context.RequestExit(TEXT("Missing global shader cache"), 1);
		return;
	}
	VerifyCookedGlobalShaders(Platform, GGlobalShaderMap[Platform]->GetFirstSection()->GetPermutationFlags());

	if (!GRHISupportsMultithreadedShaderCreation)
	{
		ENQUEUE_RENDER_COMMAND(CreateRecursiveShaders)([](FRHICommandListImmediate&)
		{
			CreateRecursiveShaders();
		});
	}
}

static void ExitGlobalShadersStep(FContext&)
{
	ShutdownGlobalShaderMap();
}

// The global shaders load before the RHI finishes its init, which uses them on some platforms. On exit the map releases its
// shaders before the code library and the RHI go.
static const FStep GGlobalShaderSteps[] =
{
	{ .Id = Steps::GlobalShaders, .Function = LoadGlobalShadersStep, .Requires = { Steps::ShaderTypes, Steps::UniformBufferStructs, Steps::RenderUtils, Steps::ShaderCodeLibrary }, .Before = { Steps::DynamicRHIPostInit } },
	{ .Id = Steps::GlobalShaders, .Phase = EPhase::Exit, .Function = ExitGlobalShadersStep, .After = { Steps::RenderingThread }, .Before = { Steps::ShaderCodeLibrary } },
};

TConstArrayView<FStep> GetGlobalShaderSteps()
{
	return GGlobalShaderSteps;
}

} // namespace UE::EngineRuntime
