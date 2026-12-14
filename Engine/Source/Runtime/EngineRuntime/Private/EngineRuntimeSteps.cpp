// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The steps EngineRuntime adds to the loop itself. They are registered, so they join every loop that adds the steps
// they require under the shared ids of MainLoopStepIds.h: the launch's RHI and shader steps, with or without Engine. A
// loop without those, such as a cook that starts no RHI, leaves them out. No host names EngineRuntime for them.

#include "CoreGlobals.h"
#include "EngineRuntimeModule.h"
#include "GlobalShader.h"
#include "GlobalShaderCache.h"
#include "GlobalShaderMapCompiling.h"
#include "HAL/LowLevelMemTracker.h"
#include "MainLoopContext.h"
#include "MainLoopStep.h"
#include "MainLoopStepIds.h"
#include "Misc/App.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "ShaderCompilerCore.h"
#include "ShaderCore.h"

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
#include "RenderUtils.h"
#include "RHIStrings.h"
#include "ShaderCodeLibrary.h"
#endif

namespace UE::EngineRuntime
{

using namespace UE::MainLoop;

#if WITH_EDITOR
// Scalability started before the RHI: hand it the RHI's shader platform before the pipeline state cache reads it.
static void RHIInitializedStep(FContext&)
{
	FEngineRuntimeModule::Get().OnRHIInitialized();
}

static FAutoStep GRHIInitializedStep({ .Id = "EngineRuntime.RHIInitialized", .Function = RHIInitializedStep, .Requires = { Steps::DynamicRHI }, .Before = { Steps::PipelineStateCache } }, nullptr);
#endif

#if WITH_ENGINE
// The engine compiles the map when there is no cooked one, and shuts it down itself.
static void LoadGlobalShadersStep(FContext& Context)
{
	if (!AllowGlobalShaderLoad())
	{
		return;
	}

	LLM_SCOPE(ELLMTag::Shaders);
	SCOPED_BOOT_TIMING("CompileGlobalShaderMap");
	LoadGlobalShaderMap(GMaxRHIFeatureLevel, false);
	if (IsEngineExitRequested())
	{
		// This means we can't continue without the global shader map.
		Context.RequestExit(TEXT("The global shader map did not load"), 1);
		return;
	}

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
	// The shader code library step made the secondary platform's global library resident, or turned the switch off.
	const EShaderPlatform SecondaryPlatform = GShaderPlatformForFeatureLevel[ERHIFeatureLevel::ES3_1];
	if (AllowRuntimeFeatureLevelSwitch() && FShaderCodeLibrary::IsLibraryOpenForPlatform(TEXT("Global"), SecondaryPlatform))
	{
		// The same treatment for the secondary global shaders. The launch gives up on the switch when they did not load.
		SCOPED_BOOT_TIMING("FLSwitch::CompileGlobalShaderMapES31");
		LoadGlobalShaderMap(SecondaryPlatform, false);
		if (IsEngineExitRequested())
		{
			Context.RequestExit(TEXT("The secondary global shader map did not load"), 1);
			return;
		}
		UE_CLOGF(GGlobalShaderMap[SecondaryPlatform] != nullptr, LogInit, Display, "FLSwitch: secondary global shader map loaded for %ls", *LexToString(SecondaryPlatform));
	}
#endif
}

static FAutoStep GGlobalShadersStep({ .Id = Steps::GlobalShaders, .Function = LoadGlobalShadersStep, .Requires = { Steps::ShaderTypes, Steps::RenderUtils, Steps::ShaderCodeLibrary }, .After = { Steps::UniformBufferStructs }, .Before = { Steps::DynamicRHIPostInit } }, nullptr);

#else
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
// shaders before the code library and the RHI go. A game that does not draw adds no shader steps, so it loads none.
static FAutoStep GGlobalShadersStep({ .Id = Steps::GlobalShaders, .Function = LoadGlobalShadersStep, .Requires = { Steps::ShaderTypes, Steps::UniformBufferStructs, Steps::RenderUtils, Steps::ShaderCodeLibrary }, .Before = { Steps::DynamicRHIPostInit } }, nullptr);
static FAutoStep GExitGlobalShadersStep({ .Id = Steps::GlobalShaders, .Phase = EPhase::Exit, .Function = ExitGlobalShadersStep, .After = { Steps::RenderingThread }, .Before = { Steps::ShaderCodeLibrary } }, nullptr);
#endif // WITH_ENGINE

} // namespace UE::EngineRuntime
