// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Brings shader compiling to a cook process that links RenderCooker without Engine (Engine has its own shader steps):
// what has to be up before a global shader compiles, without an RHI.

#if !WITH_ENGINE

#include "DataDrivenShaderPlatformInfo.h"
#include "GlobalShaderCompileJobManager.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "MainLoop.h"
#include "MainLoopContext.h"
#include "MainLoopStepIds.h"
#include "Misc/DelayedAutoRegister.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "RenderCooker/ShaderCookStepIds.h"
#include "ShaderCompileJobManager.h"
#include "ShaderCore.h"
#include "ShaderPlatformConfig.h"

#include "MainLoopShaderSteps.inl"

#if WITH_EDITOR
#include "MaterialShared.h"
#include "Materials/MaterialShaderCompileJobManager.h"
#endif

namespace UE::Cook
{

static void InitShaderPlatformInfoStep(MainLoop::FContext&)
{
	FGenericDataDrivenShaderPlatformInfo::Initialize();
}

static void InitShaderPlatformConfigStep(MainLoop::FContext&)
{
	FShaderPlatformConfig::Initialize();
}

static void AddShaderSourceDirectoriesStep(MainLoop::FContext&)
{
	AddShaderSourceDirectoryMapping("/Engine", FPlatformProcess::ShaderDir());
	const FString ProjectDirectory = FPaths::ProjectDir() / "Shaders";
	if (FPaths::DirectoryExists(ProjectDirectory))
	{
		AddShaderSourceDirectoryMapping("/Project", ProjectDirectory);
	}
}

static void AddShaderAutogenDirectoryStep(MainLoop::FContext&)
{
	const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir() / "ShaderAutogen");
	if (!IFileManager::Get().MakeDirectory(*Directory, true))
	{
		UE_LOGF(LogShaders, Fatal, "Failed to create the shader autogen directory '%ls'.", *Directory);
	}
	AddShaderSourceDirectoryMapping("/ShaderAutogen", Directory);
}

static void CreateShaderCompilerStatsStep(MainLoop::FContext&)
{
	GShaderCompilerStats = new FShaderCompilerStats();
}

static void DestroyShaderCompilerStatsStep(MainLoop::FContext&)
{
	delete GShaderCompilerStats;
	GShaderCompilerStats = nullptr;
}

static void InitShaderHashCacheStep(MainLoop::FContext&)
{
	InitializeShaderHashCache();
}

static void InitShaderTypesStep(MainLoop::FContext&)
{
	InitializeShaderTypes();
	FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::ShaderTypesReady);
}

#if WITH_EDITOR
/** Finalizes the global shaders and the material shader maps of the cook, and gives each finished material shader map to its material. */
class FCookMaterialShaderCompileJobManager final : public FMaterialShaderCompileJobManager
{
	virtual void OnMaterialShaderMapsUpdated(TMap<TRefCountPtr<FMaterial>, TRefCountPtr<FMaterialShaderMap>>& MaterialsToUpdate) override
	{
		ApplyMaterialShaderMaps(MaterialsToUpdate, 0);
	}
};
#endif

// The manager is GShaderCompileJobManager while it lives. With editor code it also finalizes material shader maps; the
// global manager finalizes only the global shader map and drops the results of other shader maps.
static void CreateShaderCompileJobManagerStep(MainLoop::FContext&)
{
#if WITH_EDITOR
	new FCookMaterialShaderCompileJobManager();
#else
	new FGlobalShaderCompileJobManager();
#endif
}

// The manager stops its threads while the task graph is still up.
static void DestroyShaderCompileJobManagerStep(MainLoop::FContext&)
{
	delete GShaderCompileJobManager;
}

static const MainLoop::FStep GShaderCompileSteps[] =
{
	{ .Id = Steps::ShaderPlatformInfo, .Function = InitShaderPlatformInfoStep, .Requires = { MainLoop::Steps::Config } },
	{ .Id = Steps::ShaderPlatformConfig, .Function = InitShaderPlatformConfigStep, .Requires = { Steps::ShaderPlatformInfo, MainLoop::Steps::ConsoleVariables } },
	{ .Id = Steps::ShaderSourceDirectories, .Function = AddShaderSourceDirectoriesStep, .Requires = { MainLoop::Steps::FileSystem }, .After = { MainLoop::Steps::Project } },
	{ .Id = Steps::ShaderAutogenDirectory, .Function = AddShaderAutogenDirectoryStep, .Requires = { MainLoop::Steps::FileSystem }, .After = { MainLoop::Steps::Project } },
	{ .Id = Steps::ShaderCompilerStats, .Function = CreateShaderCompilerStatsStep, .Requires = { MainLoop::Steps::Config } },
	{ .Id = Steps::ShaderHashCache, .Function = InitShaderHashCacheStep, .Requires = { Steps::ShaderSourceDirectories, Steps::ShaderAutogenDirectory, Steps::ShaderPlatformInfo, MainLoop::Steps::Threads }, .After = { MainLoop::Steps::UObjectRegistration } },
	{ .Id = Steps::ShaderTypesInit, .Function = InitShaderTypesStep, .Requires = { MainLoop::Steps::ShaderTypes, MainLoop::Steps::UniformBufferStructs, Steps::ShaderHashCache, Steps::ShaderPlatformConfig } },
	{ .Id = Steps::ShaderCompileJobManager, .Function = CreateShaderCompileJobManagerStep, .Requires = { MainLoop::Steps::ConsoleVariables, MainLoop::Steps::Threads, Steps::ShaderCompilerStats, Steps::ShaderHashCache } },
	{ .Id = Steps::ShaderCompiling, .Requires = { Steps::ShaderTypesInit, Steps::ShaderCompileJobManager } },

	{ .Id = Steps::ShaderCompileJobManager, .Phase = MainLoop::EPhase::Exit, .Function = DestroyShaderCompileJobManagerStep, .Before = { Steps::ShaderCompilerStats, MainLoop::Steps::TaskGraph, MainLoop::Steps::ThreadPools } },
	{ .Id = Steps::ShaderCompilerStats, .Phase = MainLoop::EPhase::Exit, .Function = DestroyShaderCompilerStatsStep },
};

static void AddShaderCookSteps(MainLoop::FContext& Context)
{
	// The engine shaders include the view uniform buffers.
	FModuleManager::Get().LoadModuleChecked("RenderScene");

	MainLoop::FLoop& Loop = Context.GetLoop();
	Loop.Add(MainLoop::GetShaderSteps());
	Loop.Add(GShaderCompileSteps);
	Loop.Require({ Steps::ShaderCompiling });
}

// One registered step instead of the rows themselves: a registered row takes part without being required, and the rows
// that need an RHI must stay out.
static MainLoop::FAutoStep GAddShaderCookSteps({ .Id = "AddShaderCookSteps", .Function = AddShaderCookSteps, .Before = { MainLoop::Steps::Config } }, nullptr);

} // namespace UE::Cook

#endif // !WITH_ENGINE
