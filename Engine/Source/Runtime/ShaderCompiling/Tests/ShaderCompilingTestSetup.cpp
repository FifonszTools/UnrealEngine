// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Starts the process the tests in this folder share: what a shader compile job manager needs, without Engine or an RHI.
// A test executable built from a target such as an editor starts the process itself, and has room for one global setup only.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "DataDrivenShaderPlatformInfo.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/DelayedAutoRegister.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Shader.h"
#include "ShaderCompileJobManager.h"
#include "ShaderCore.h"
#include "ShaderGenerationUtil.h"
#include "ShaderParameterMetadata.h"
#include "ShaderPlatformConfig.h"
#include "TestRunner.h"

#include <catch2/catch_test_macros.hpp>
#define UE_MAINLOOP_PROJECT_STEPS 0
#include "MainLoopSteps.inl"

namespace UE::ShaderCompilingTests
{

static TOptional<MainLoop::FContext> GContext;
static TOptional<MainLoop::FLoop> GLoop;

// The sources live in a directory of their own, so the tests do not depend on what the engine shaders contain
// beyond the platform header every shader has to include.
static void MapTestShaders()
{
	const FString Directory = FPaths::EngineIntermediateDir() / "ShaderCompilingTests";
	IFileManager::Get().MakeDirectory(*Directory, true);
	const TCHAR* Header = TEXT("#include \"/Engine/Public/Platform.ush\"\n");
	verify(FFileHelper::SaveStringToFile(FString(Header)
		+ TEXT("void MainVS(in float4 InPosition : ATTRIBUTE0, out float4 OutPosition : SV_POSITION) { OutPosition = InPosition; }\n")
		+ TEXT("void MainPS(out float4 OutColor : SV_Target0) { OutColor = 1; }\n"), *(Directory / "Valid.usf")));
	verify(FFileHelper::SaveStringToFile(FString(Header) + TEXT("#include \"/ShaderCompilingTests/Missing.ush\"\n"), *(Directory / "MissingInclude.usf")));
	verify(FFileHelper::SaveStringToFile(FString(Header) + TEXT("void MainPS(out float4 OutColor : SV_Target0) { OutColor = Undeclared; }\n"), *(Directory / "Broken.usf")));
	AddShaderSourceDirectoryMapping("/ShaderCompilingTests", Directory);
}

} // namespace UE::ShaderCompilingTests

// Jobs compile in process unless a test launches workers, unattended keeps a failed compile from prompting,
// and a memory-only cache keeps the global shader map from coming out of a shared one. The -DDC graph has no other node;
// -DDC-ForceMemoryCache is only a fallback for when no graph can be built, so the default graph with its local and
// shared caches would still be used.
GROUP_BEFORE_GLOBAL(Catch::DefaultGroup)
{
	using namespace UE::MainLoop;
	using namespace UE::ShaderCompilingTests;

	GContext.Emplace(TEXTVIEW("-unattended -noshaderworker -DDC=(Memory(Type=Memory))"));
	GLoop.Emplace(*GContext);
	GLoop->Add(GetProcessSteps());
	GLoop->Add(GetCoreSteps());
	GLoop->Add(GetCoreUObjectSteps());
	GLoop->Require({ Steps::Config, Steps::Threads, Steps::ConsoleVariables, Steps::UObjectRegistration });
	verify(GLoop->Init());
	// RenderScene loads below with EngineCore and RenderAssets, whose registrations create objects of their classes:
	// without this, a module loaded from here on gets its registrations run but its classes never linked.
	FModuleManager::Get().StartProcessingNewlyLoadedObjects();

	// What RHIInit and the engine do before the first shader compiles.
	FGenericDataDrivenShaderPlatformInfo::Initialize();
	FShaderPlatformConfig::Initialize();
	if (!AllShaderSourceDirectoryMappings().Contains("/Engine"))
	{
		AddShaderSourceDirectoryMapping("/Engine", FPlatformProcess::ShaderDir());
	}
	const FString AutogenDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir() / "ShaderAutogen");
	IFileManager::Get().MakeDirectory(*AutogenDirectory, true);
	AddShaderSourceDirectoryMapping("/ShaderAutogen", AutogenDirectory);
	MapTestShaders();
	// The engine shaders include the view uniform buffers.
	FModuleManager::Get().LoadModuleChecked("RenderScene");
	FShaderParametersMetadataRegistration::CommitAll();
	FShaderTypeRegistration::CommitAll();
	FShaderParametersMetadata::InitializeAllUniformBufferStructs();
	GShaderCompilerStats = new FShaderCompilerStats();
	InitializeShaderHashCache();
#if WITH_EDITOR
	// Shader type initialization caches the generated header.
	FShaderCompileUtilities::GenerateBrdfHeaders(SP_PCD3D_SM6);
#endif
	InitializeShaderTypes();
	FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::ShaderTypesReady);
}

GROUP_AFTER_GLOBAL(Catch::DefaultGroup)
{
	using namespace UE::ShaderCompilingTests;

	delete GShaderCompilerStats;
	GShaderCompilerStats = nullptr;
	GLoop.Reset();
	GContext.Reset();
}

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
